// SPDX-License-Identifier: MIT OR GPL-3.0-or-later
// Copyright (c) 2026 Raw Processing contributors
#include "export_metadata.hpp"
#include "export_internal.hpp"
#include <QFile>
#include <algorithm>
#include <exiv2/exiv2.hpp>
#include <mutex>
#include <set>

namespace rawdev::gui {
namespace {
std::mutex metadataMutex;
void initialize() {
    // All Exiv2/XMP calls in this adapter are serialized, including initialization.
    static const bool ready = Exiv2::XmpParser::initialize();
    if (!ready)
        throw std::runtime_error("Cannot initialize capture metadata support");
}
QByteArray bytes(const QString &path) {
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        throw std::runtime_error("Cannot read capture metadata: " + file.errorString().toStdString());
    const auto data = file.readAll();
    if (file.error() != QFile::NoError || data.isEmpty())
        throw std::runtime_error("Cannot read capture metadata file");
    return data;
}
Exiv2::Image::UniquePtr open(const QByteArray &data) {
    // Keep data alive while using the returned copy-on-write MemIo. Qt handles
    // Unicode paths; Exiv2's narrow Windows FileIo cannot reliably open them.
    auto image = Exiv2::ImageFactory::open(reinterpret_cast<const Exiv2::byte *>(data.constData()),
                                           std::size_t(data.size()));
    image->readMetadata();
    return image;
}
void erase(Exiv2::ExifData &data, const std::string &key) {
    for (auto it = data.begin(); it != data.end();)
        if (it->key() == key)
            it = data.erase(it);
        else
            ++it;
}
bool locationTag(const std::string &key) {
    return key == "Exif.Image.ExifTag" || key == "Exif.Image.GPSTag" ||
           key == "Exif.Photo.InteroperabilityTag" || key == "Exif.MakerNote.Offset" ||
           key == "Exif.Photo.MakerNote";
}
nlohmann::json values(const Exiv2::ExifData &data) {
    auto result = nlohmann::json::object();
    for (const auto &item : data)
        if (!locationTag(item.key()))
            result[item.key()] = QString::fromStdString(item.toString()).toStdString();
    return result;
}
Exiv2::ExifData decodeExif(const QByteArray &data) {
    Exiv2::ExifData exif;
    if (!data.isEmpty())
        Exiv2::ExifParser::decode(exif, reinterpret_cast<const Exiv2::byte *>(data.constData()),
                                  std::size_t(data.size()));
    return exif;
}
Exiv2::IptcData decodeIptc(const QByteArray &data) {
    Exiv2::IptcData iptc;
    if (!data.isEmpty() &&
        Exiv2::IptcParser::decode(iptc, reinterpret_cast<const Exiv2::byte *>(data.constData()),
                                  std::size_t(data.size())) != 0)
        throw std::runtime_error("Cannot decode capture IPTC metadata");
    return iptc;
}
}
nlohmann::json ExportMetadata::provenance() const {
    return {{"exif_tiff_base64", exif.toBase64().toStdString()},
            {"xmp", xmp.toStdString()},
            {"iptc_base64", iptc.toBase64().toStdString()},
            {"tags", tags}};
}
ExportMetadata read_export_metadata(const QString &source, QSize output, bool srgb,
                                    const CancelCheck &cancel) {
    check_cancelled(cancel);
    if (output.width() <= 0 || output.height() <= 0)
        throw std::invalid_argument("Invalid metadata output dimensions");
    const auto data = bytes(source);
    std::lock_guard lock(metadataMutex);
    initialize();
    auto image = open(data);
    auto exif = image->exifData();
    auto xmp = image->xmpData();
    const auto iptc = image->iptcData();
    // A camera JPEG thumbnail/preview would show the pre-edit photo and can also
    // carry an old rotation. Retain capture tags and maker notes, not those pixels.
    Exiv2::ExifThumb(exif).erase();
    const std::set<std::string> pixelLayoutTags{"NewSubfileType",
                                                "SubfileType",
                                                "Compression",
                                                "PhotometricInterpretation",
                                                "BitsPerSample",
                                                "FillOrder",
                                                "StripOffsets",
                                                "RowsPerStrip",
                                                "StripByteCounts",
                                                "SamplesPerPixel",
                                                "PlanarConfiguration",
                                                "Predictor",
                                                "TileWidth",
                                                "TileLength",
                                                "TileOffsets",
                                                "TileByteCounts",
                                                "SubIFDs",
                                                "JPEGTables",
                                                "JPEGInterchangeFormat",
                                                "JPEGInterchangeFormatLength",
                                                "YCbCrCoefficients",
                                                "YCbCrSubSampling",
                                                "YCbCrPositioning",
                                                "ReferenceBlackWhite",
                                                "WhitePoint",
                                                "PrimaryChromaticities",
                                                "TransferFunction",
                                                "InterColorProfile",
                                                "PrintImageMatching",
                                                "DNGPrivateData",
                                                "XMLPacket",
                                                "IPTCNAA",
                                                "ImageResources"};
    for (auto it = exif.begin(); it != exif.end();) {
        const auto key = it->key();
        if (key.find("PreviewImage") != std::string::npos || key.find("JpgFromRaw") != std::string::npos ||
            (key.starts_with("Exif.Image.") && pixelLayoutTags.contains(key.substr(11))) ||
            key == "Exif.Photo.ComponentsConfiguration" || key == "Exif.Photo.CompressedBitsPerPixel")
            it = exif.erase(it);
        else
            ++it;
    }
    exif["Exif.Image.Orientation"] = uint16_t(1);
    exif["Exif.Image.ImageWidth"] = uint32_t(output.width());
    exif["Exif.Image.ImageLength"] = uint32_t(output.height());
    exif["Exif.Photo.PixelXDimension"] = uint32_t(output.width());
    exif["Exif.Photo.PixelYDimension"] = uint32_t(output.height());
    exif["Exif.Photo.ColorSpace"] = uint16_t(srgb ? 1 : 65535);
    if (srgb && exif.findKey(Exiv2::ExifKey("Exif.Iop.InteroperabilityIndex")) != exif.end())
        exif["Exif.Iop.InteroperabilityIndex"] = "R98";
    if (!srgb) {
        erase(exif, "Exif.Iop.InteroperabilityIndex");
        erase(exif, "Exif.Iop.InteroperabilityVersion");
    }
    // IPTC captions/keywords have standard XMP equivalents in AVIF/HEIC/JXL, which do
    // not define a standalone IPTC block. Preserve existing XMP on conflicts.
    Exiv2::XmpData fromIptc;
    Exiv2::copyIptcToXmp(iptc, fromIptc);
    for (const auto &entry : fromIptc)
        if (xmp.findKey(Exiv2::XmpKey(entry.key())) == xmp.end())
            xmp.add(entry);
    for (auto it = xmp.begin(); it != xmp.end();) {
        const auto key = it->key();
        if ((key.starts_with("Xmp.tiff.") && pixelLayoutTags.contains(key.substr(9))) ||
            key == "Xmp.photoshop.ICCProfile" || key == "Xmp.exif.ComponentsConfiguration" ||
            key == "Xmp.exif.CompressedBitsPerPixel")
            it = xmp.erase(it);
        else
            ++it;
    }
    if (!xmp.empty()) {
        xmp["Xmp.tiff.Orientation"] = "1";
        xmp["Xmp.tiff.ImageWidth"] = std::to_string(output.width());
        xmp["Xmp.tiff.ImageLength"] = std::to_string(output.height());
        xmp["Xmp.exif.PixelXDimension"] = std::to_string(output.width());
        xmp["Xmp.exif.PixelYDimension"] = std::to_string(output.height());
        xmp["Xmp.exif.ColorSpace"] = srgb ? "1" : "65535";
    }
    ExportMetadata result;
    Exiv2::Blob blob;
    Exiv2::ExifParser::encode(blob, Exiv2::littleEndian, exif);
    if (blob.size() > 65527)
        throw std::runtime_error("Capture EXIF exceeds the portable metadata size limit");
    result.exif = QByteArray(reinterpret_cast<const char *>(blob.data()), qsizetype(blob.size()));
    // Canonicalize after TIFF serialization: RAW-only layout tags are omitted by
    // Exiv2, and pointers/offsets are regenerated for the new packet.
    result.tags = values(decodeExif(result.exif));
    std::string packet;
    if (!xmp.empty() && Exiv2::XmpParser::encode(packet, xmp) != 0)
        throw std::runtime_error("Cannot serialize capture XMP metadata");
    result.xmp = QByteArray::fromStdString(packet);
    const auto iptcBytes = Exiv2::IptcParser::encode(iptc);
    result.iptc = QByteArray(reinterpret_cast<const char *>(iptcBytes.c_data()), qsizetype(iptcBytes.size()));
    check_cancelled(cancel);
    return result;
}
void attach_export_metadata(const QString &temporary, const ExportMetadata &metadata,
                            const CancelCheck &cancel) {
    if (metadata.empty())
        return;
    check_cancelled(cancel);
    const auto original = bytes(temporary);
    std::lock_guard lock(metadataMutex);
    initialize();
    auto image = open(original);
    image->setExifData(decodeExif(metadata.exif));
    image->setXmpPacket(metadata.xmp.toStdString());
    image->setIptcData(decodeIptc(metadata.iptc));
    image->writeMetadata();
    check_cancelled(cancel);
    auto &io = image->io();
    const auto size = qsizetype(io.size());
    const auto *updated = reinterpret_cast<const char *>(io.mmap());
    QFile file(temporary);
    if (!file.open(QIODevice::WriteOnly) || file.write(updated, size) != size || !file.flush())
        throw std::runtime_error("Cannot write capture metadata to export");
}
void verify_export_metadata(const QString &temporary, const ExportMetadata &metadata,
                            const CancelCheck &cancel) {
    if (metadata.empty())
        return;
    check_cancelled(cancel);
    const auto data = bytes(temporary);
    if (verify_heic_metadata_if_applicable(data,metadata))
        return;
    std::lock_guard lock(metadataMutex);
    initialize();
    const auto image = open(data);
    const auto actual = values(image->exifData());
    for (const auto &[key, value] : metadata.tags.items())
        if (!actual.contains(key) || actual.at(key) != value)
            throw std::runtime_error("Export capture metadata verification failed: " + key);
    if (!metadata.xmp.isEmpty()) {
        Exiv2::XmpData expected;
        if (Exiv2::XmpParser::decode(expected, metadata.xmp.toStdString()) != 0)
            throw std::runtime_error("Cannot verify capture XMP metadata");
        for (const auto &entry : expected) {
            const auto found = image->xmpData().findKey(Exiv2::XmpKey(entry.key()));
            if (found == image->xmpData().end() || found->toString() != entry.toString())
                throw std::runtime_error("Export XMP verification failed: " + entry.key());
        }
    }
    // JPEG and PNG can also carry the original IPTC block. AVIF/HEIC/JXL use
    // the mapped XMP descriptions instead.
    if (!metadata.iptc.isEmpty() && (image->checkMode(Exiv2::mdIptc) & Exiv2::amWrite)) {
        const auto expected = decodeIptc(metadata.iptc);
        auto expectedValues = nlohmann::json::object(), actualValues = nlohmann::json::object();
        for (const auto &entry : expected)
            expectedValues[entry.key()].push_back(entry.toString());
        for (const auto &entry : image->iptcData())
            actualValues[entry.key()].push_back(entry.toString());
        for (const auto &[key, value] : expectedValues.items())
            if (!actualValues.contains(key) || actualValues.at(key) != value)
                throw std::runtime_error("Export IPTC verification failed: " + key);
    }
    check_cancelled(cancel);
}
}
