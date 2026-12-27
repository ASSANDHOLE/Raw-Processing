// SPDX-License-Identifier: MIT OR GPL-3.0-or-later
// Copyright (c) 2026 Raw Processing contributors
#include "project_storage.hpp"
#include "project_codec.hpp"
#include <QCryptographicHash>
#include <QFile>
#include <QSaveFile>
#include <QtEndian>
#include <algorithm>
#include <zlib.h>

namespace rawdev::gui {
namespace {
using Json = nlohmann::json;
constexpr char magic[] = "RPROC\x01\r\n";
constexpr qint64 MiB = 1024 * 1024;
constexpr qint64 maxManifest = 64 * MiB, maxText = 512 * MiB, maxDecoded = 2048 * MiB;
constexpr size_t maxPlanes = 8192;

void require(bool condition, const char *message) {
    if (!condition)
        throw std::runtime_error(message);
}
void put(QSaveFile &file, QByteArrayView bytes) {
    if (file.write(bytes.data(), bytes.size()) != bytes.size())
        throw std::runtime_error(file.errorString().toStdString());
}
void putLength(QSaveFile &file, qsizetype length) {
    const auto word = qToLittleEndian(quint32(length));
    put(file, QByteArrayView(reinterpret_cast<const char *>(&word), sizeof(word)));
}
QByteArray take(QFile &file, qint64 size) {
    require(size >= 0 && size <= file.bytesAvailable(), "Truncated project");
    auto data = file.read(size);
    require(data.size() == size, "Incomplete project read");
    return data;
}
quint32 takeLength(QFile &file) {
    return qFromLittleEndian<quint32>(take(file, 4).constData());
}
size_t planeSize(int w, int h) {
    require(w > 0 && h > 0 && w <= 16384 && h <= 16384 && qint64(w)*h <= 64*MiB,
            "Invalid project image dimensions");
    return size_t(w)*h;
}
int dimension(const Json &v) {
    require(v.is_number_integer() && v > 0 && v <= 16384, "Invalid project image dimensions");
    return v.get<int>();
}
// Predict horizontally within each row or from the same pixel of an earlier
// image. Consecutive object selections often differ only in a small area.
void residuals(unsigned char *out, const unsigned char *row, const unsigned char *reference, int width) {
    if (reference) {
        for (int x = 0; x < width; ++x)
            out[x] = static_cast<unsigned char>(row[x] - reference[x]);
    } else {
        out[0] = row[0];
        for (int x = 1; x < width; ++x)
            out[x] = static_cast<unsigned char>(row[x] - row[x-1]);
    }
}
int chooseReference(const std::vector<RasterMask> &planes, int index) {
    const auto &plane = planes[index];
    if (index == 0 || plane.pixels->size() < 65536)
        return -1;
    // Sample strips across the image to avoid compressing every possible pair.
    const int rows = std::min(plane.height, 48), width = std::min(plane.width, 512);
    QByteArray sample(rows * width, Qt::Uninitialized);
    const auto cost = [&](const unsigned char *reference) {
        for (int i = 0; i < rows; ++i) {
            const int y = (2*i+1) * plane.height / (2*rows);
            const int x = (i*29 % rows) * (plane.width-width) / rows;
            const size_t start = size_t(y)*plane.width+x;
            residuals(reinterpret_cast<unsigned char *>(sample.data()) + i*width,
                      plane.pixels->data()+start, reference ? reference+start : nullptr, width);
        }
        return qCompress(sample, 1).size();
    };
    auto best = cost(nullptr);
    int reference = -1;
    for (int k = index-1; k >= 0 && k >= index-8; --k) {
        if (planes[k].width != plane.width || planes[k].height != plane.height)
            continue;
        const auto estimate = cost(planes[k].pixels->data());
        if (estimate * 10 < best * 9) {
            best = estimate;
            reference = k;
        }
    }
    return reference;
}
RasterMask decodeLegacy(QByteArrayView data, int w, int h, const RasterMask *reference) {
    const size_t expected = planeSize(w,h);
    uLongf count = uLongf(expected);
    uLong consumed = uLong(data.size());
    auto pixels = std::make_shared<std::vector<unsigned char>>(expected);
    require(uncompress2(pixels->data(), &count, reinterpret_cast<const Bytef *>(data.data()), &consumed) == Z_OK &&
                count == expected && consumed == size_t(data.size()), "Damaged or incomplete project mask");
    if (reference) {
        for (size_t i = 0; i < expected; ++i)
            (*pixels)[i] = static_cast<unsigned char>((*pixels)[i] + (*reference->pixels)[i]);
    } else {
        for (size_t y = 0; y < expected; y += w)
            for (size_t i = y + 1; i < y + w; ++i)
                (*pixels)[i] = static_cast<unsigned char>((*pixels)[i] + (*pixels)[i-1]);
    }
    return {w,h,std::move(pixels)};
}
QByteArray readZ85(const Json &payload, size_t limit) {
    const auto &size = payload.at("bytes");
    require(size.is_number_unsigned() && size > 0 && size <= limit, "Invalid Z85 mask byte count");
    const auto &text = payload.at("z85").get_ref<const std::string &>();
    return decodeZ85(QByteArrayView(text.data(), qsizetype(text.size())), size.get<qsizetype>());
}

// The engine also serializes scores for legacy projects and metadata. Keep
// its format stable and translate only at the project JSON boundary.
void transcodeScores(Json &edits, bool writing) {
    const auto stage = [writing](Json &part) {
        if (!part.contains("masks"))
            return;
        for (auto &group : part.at("masks"))
            for (auto &shape : group.at("shapes")) {
                if (!shape.contains("source") || !shape.at("source").is_object())
                    continue;
                auto &source = shape.at("source");
                if (writing && source.contains("scores_f32_zlib")) {
                    const auto &str = source.at("scores_f32_zlib").get_ref<const std::string &>();
                    auto data = QByteArray::fromBase64(QByteArray::fromRawData(str.data(), qsizetype(str.size())));
                    source["scores_f32_zlib85"] = {{"bytes",data.size()}, {"z85",encodeZ85(data).toStdString()}};
                    source.erase("scores_f32_zlib");
                } else if (!writing && source.contains("scores_f32_zlib85")) {
                    auto data = readZ85(source.at("scores_f32_zlib85"), compressBound(4*1024*1024));
                    source["scores_f32_zlib"] = data.toBase64().toStdString();
                    source.erase("scores_f32_zlib85");
                }
            }
    };
    stage(edits);
    if (edits.contains("layers"))
        for (auto &layer : edits.at("layers"))
            stage(layer);
}

quint32 planeChecksum(const RasterMask &plane) {
    return quint32(crc32(0, plane.pixels->data(), uInt(plane.pixels->size())));
}
void checkTable(const Json &table) {
    require(table.is_array() && !table.empty() && table.size() <= maxPlanes, "Invalid project mask table");
    qint64 total = 0;
    for (size_t i = 0; i < table.size(); ++i) {
        const auto &image = table[i];
        total += qint64(planeSize(dimension(image.at("width")), dimension(image.at("height"))));
        const auto &checksum = image.at("crc32");
        require(checksum.is_number_integer() && checksum >= 0 && checksum <= 0xffffffffu,
                "Invalid project image checksum");
        if (image.contains("predict_from")) {
            const auto &ref = image.at("predict_from");
            require(ref.is_number_integer() && ref >= 0 && ref < i, "Invalid project image predictor");
            const auto &other = table.at(ref.get<size_t>());
            require(other.at("width") == image.at("width") && other.at("height") == image.at("height"),
                    "Incompatible project image predictor");
        }
        require(total <= maxDecoded, "Unique mask images exceed the 2 GiB decoded project limit");
    }
}
}

bool isProjectPath(const QString &path) {
    return path.endsWith(".rawproc", Qt::CaseInsensitive) || path.endsWith(".rawproc.json", Qt::CaseInsensitive);
}

QString projectSavePath(QString name, bool json) {
    // Both extensions describe the same project stem. Cocoa can append
    // .json to a name already bearing a full compound suffix.
    while (name.endsWith(".json", Qt::CaseInsensitive) || name.endsWith(".rawproc", Qt::CaseInsensitive))
        name.chop(name.endsWith(".json", Qt::CaseInsensitive) ? 5 : 8);
    return name + (json ? ".rawproc.json" : ".rawproc");
}

void writeProjectFile(const QString &path, Json document, const Edits &edits) {
    require(isProjectPath(path), "Choose a .rawproc or .rawproc.json project");
    const bool binary = path.endsWith(".rawproc", Qt::CaseInsensitive);
    std::vector<RasterMask> planes;
    document["edits"] = edits_to_json(edits, false, &planes);
    if (!planes.empty()) {
        document["pipeline_version"] = 26;
        document["mask_codec"] = binary ? "jxl" : "jxl-z85";
        if (!binary)
            transcodeScores(document.at("edits"), true);
        auto &table = document["mask_planes"] = Json::array();
        for (int i = 0; i < int(planes.size()); ++i) {
            const auto &plane = planes[i];
            require(plane.pixels && plane.pixels->size() == planeSize(plane.width, plane.height),
                    "Incomplete project mask");
            Json info = {{"width", plane.width}, {"height", plane.height}, {"crc32", planeChecksum(plane)}};
            const int reference = chooseReference(planes,i);
            if (reference >= 0)
                info["predict_from"] = reference;
            table.push_back(std::move(info));
        }
        checkTable(table);
    }
    // Protect new spatial edits from silently rendering differently in older readers.
    const auto requireVersion = [&](const LayerAdjustments &stage) {
        for (const auto &group : stage.masks)
            for (const auto &shape : group.shapes) {
                if (shape.within || !shape.gradient_stops.empty())
                    document["pipeline_version"] = 29;
                else if ((shape.gradient_linear || shape.gradient_midpoint != .5f) && document.at("pipeline_version") < 28)
                    document["pipeline_version"] = 28;
                else if (shape.rotation != 0 && document.at("pipeline_version") < 27)
                    document["pipeline_version"] = 27;
            }
    };
    if (edits.highlights == HighlightMode::WhiteCeiling)
        document["pipeline_version"] = 29;
    requireVersion(edits);
    for (const auto &layer : edits.layers)
        requireVersion(layer.adjustments);
    auto header = document.dump(binary ? -1 : 2);
    require(header.size() <= size_t(maxManifest), "Project settings exceed 64 MiB excluding mask images");
    QSaveFile file(path);
    file.setDirectWriteFallback(false);
    if (!file.open(QIODevice::WriteOnly))
        throw std::runtime_error(file.errorString().toStdString());
    // Write one image at a time, so temporary memory stays proportional to
    // the largest individual image rather than the size of the entire project.
    if (binary) {
        put(file, QByteArrayView(magic, sizeof(magic)-1));
        putLength(file, qsizetype(header.size()));
        const QByteArrayView view(header.data(), qsizetype(header.size()));
        put(file, QCryptographicHash::hash(view, QCryptographicHash::Sha256));
        put(file, view);
    } else {
        if (!planes.empty()) {
            header.pop_back();
            if (header.back() == '\n')
                header.pop_back();
            header += ",\n  \"mask_payloads\": [\n";
        }
        put(file, QByteArrayView(header.data(), qsizetype(header.size())));
    }
    for (size_t i = 0; i < planes.size(); ++i) {
        const auto &info = document.at("mask_planes").at(i);
        const int reference = info.value("predict_from", -1);
        const auto bytes = encodeMaskPlane(planes[i], reference >= 0 ? &planes[reference] : nullptr);
        require(!bytes.isEmpty() && size_t(bytes.size()) <= planes[i].pixels->size()+1,
                "Unexpected JPEG XL mask length");
        if (binary) {
            putLength(file, bytes.size());
            put(file, bytes);
        } else {
            const auto text = encodeZ85(bytes);
            require(file.pos() + text.size() + 80 < maxText,
                    "Use Save As and choose .rawproc for projects over 512 MiB of JSON");
            if (i)
                put(file, ",\n");
            put(file, "    {\"bytes\":");
            put(file, QByteArray::number(bytes.size()));
            put(file, ",\"z85\":\"");
            put(file, text);
            put(file, "\"}");
        }
    }
    if (!binary) {
        if (!planes.empty())
            put(file, "\n  ]\n}");
        put(file, "\n");
    }
    if (!file.commit())
        throw std::runtime_error(file.errorString().toStdString());
}

ProjectData readProjectFile(const QString &path) {
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        throw std::runtime_error(file.errorString().toStdString());
    require(isProjectPath(path), "Choose a .rawproc or .rawproc.json project");
    const bool binary = path.endsWith(".rawproc", Qt::CaseInsensitive);
    ProjectData result;
    auto &document = result.document;
    {
        QByteArray bytes;
        if (binary) {
            require(take(file, sizeof(magic)-1) == QByteArray(magic, sizeof(magic)-1),
                    "Unsupported compact project format");
            const auto size = takeLength(file);
            require(size > 0 && size <= maxManifest, "Invalid compact project header length");
            const auto checksum = take(file, 32);
            bytes = take(file, size);
            require(QCryptographicHash::hash(bytes, QCryptographicHash::Sha256) == checksum,
                    "Corrupt compact project settings");
        } else {
            require(file.size() <= maxText, "JSON project exceeds 512 MiB");
            bytes = take(file, file.size());
        }
        document = Json::parse(bytes.constData(), bytes.constData()+bytes.size());
    }
    require(document.is_object() && document.value("format", "") == "rawprocessing-project",
            "Not a Raw Processing project");
    require(!binary || !document.contains("mask_payloads"), "Unexpected JSON images in compact project");
    if (document.contains("mask_planes")) {
        const bool jxl = document.at("pipeline_version") == 26 || document.at("pipeline_version") == 27 ||
                         document.at("pipeline_version") == 28 || document.at("pipeline_version") == 29;
        require(jxl || document.at("pipeline_version") == 25, "Unsupported mask storage format");
        if (jxl)
            require(document.at("mask_codec") == (binary ? "jxl" : "jxl-z85"), "Invalid mask encoding");
        const auto &table = document.at("mask_planes");
        checkTable(table);
        Json payloads;
        if (!binary) {
            payloads = std::move(document.at("mask_payloads"));
            document.erase("mask_payloads");
            require(payloads.is_array() && payloads.size() == table.size(), "Invalid project mask payload table");
            require(document.dump().size() <= size_t(maxManifest), "Project settings exceed 64 MiB");
            if (jxl)
                transcodeScores(document.at("edits"), false);
        }
        for (size_t i = 0; i < table.size(); ++i) {
            const auto &info = table[i];
            int w = dimension(info.at("width")), h = dimension(info.at("height"));
            const auto limit = jxl ? planeSize(w,h)+1 : compressBound(uLong(planeSize(w,h)));
            QByteArray bytes;
            if (binary) {
                const auto size = takeLength(file);
                require(size > 0 && size <= limit, "Invalid project mask length");
                bytes = take(file, size);
            } else if (jxl) {
                bytes = readZ85(payloads.at(i), limit);
                payloads[i] = nullptr;
            } else {
                const auto &text = payloads.at(i).get_ref<const std::string &>();
                require(!text.empty() && text.size() % 4 == 0 && text.size() <= ((limit+2)/3)*4,
                        "Invalid JSON mask length");
                auto decoded = QByteArray::fromBase64Encoding(
                    QByteArray::fromRawData(text.data(), qsizetype(text.size())), QByteArray::AbortOnBase64DecodingErrors);
                require(bool(decoded) && size_t(decoded.decoded.size()) <= limit, "Invalid JSON mask data");
                bytes = std::move(decoded.decoded);
                payloads[i] = nullptr;
            }
            const int ref = info.value("predict_from", -1);
            const auto *reference = ref >= 0 ? &result.planes.at(size_t(ref)) : nullptr;
            auto plane = jxl ? decodeMaskPlane(bytes, w, h, reference) : decodeLegacy(bytes, w, h, reference);
            require(planeChecksum(plane) == info.at("crc32").get<quint32>(), "Project mask checksum mismatch");
            result.planes.push_back(std::move(plane));
        }
    } else {
        require(document.at("pipeline_version") != 25 && document.at("pipeline_version") != 26 &&
                !document.contains("mask_codec") && !document.contains("mask_payloads"),
                "Missing project mask table");
    }
    require(file.atEnd(), "Unexpected data at end of project");
    return result;
}
}
