// SPDX-License-Identifier: MIT OR GPL-3.0-or-later
// Copyright (c) 2026 Raw Processing contributors
#include "backend.hpp"
#include <QColorSpace>
#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QImageReader>
#include <QImageWriter>
#include <QSaveFile>
#include <QStandardPaths>
#include <QUuid>
#include <QtConcurrentRun>
#include <algorithm>
#include <cmath>

namespace rawdev::gui {
std::filesystem::path native_path(const QString &path) {
    return QFileInfo(path).filesystemFilePath();
}
QString file_sha256(const QString &path, const CancelCheck &cancel) {
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        throw std::runtime_error(file.errorString().toStdString());
    QCryptographicHash hash(QCryptographicHash::Sha256);
    while (!file.atEnd()) {
        check_cancelled(cancel);
        const auto bytes = file.read(4 * 1024 * 1024);
        if (bytes.isEmpty() && file.error() != QFile::NoError)
            throw std::runtime_error("Cannot read RAW for fingerprinting");
        hash.addData(bytes);
    }
    return QString::fromLatin1(hash.result().toHex());
}
void require_distinct_destination(const QString &source, const QString &destination) {
    std::error_code error;
    const auto target = native_path(destination);
    const bool exists = std::filesystem::exists(target, error);
    if (error)
        throw std::runtime_error("Cannot inspect the destination safely");
    if (!exists)
        return;
    const bool same = std::filesystem::equivalent(native_path(source), target, error);
    if (error)
        throw std::runtime_error("Cannot verify that the destination is separate from the original RAW");
    if (same)
        throw std::runtime_error(
            "The original RAW (including another path to the same file) cannot be overwritten");
}
QImage to_linear_surface(const Image &image, const std::vector<unsigned char> *alpha) {
    if (alpha && alpha->size() != image.pixels.size())
        throw std::invalid_argument("Preview alpha dimensions differ");
    QImage linear(image.width, image.height, QImage::Format_RGBA32FPx4);
    if (linear.isNull())
        throw std::bad_alloc();
    for (int y = 0; y < image.height; ++y) {
        auto *row = reinterpret_cast<float *>(linear.scanLine(y));
        for (int x = 0; x < image.width; ++x) {
            const auto i = static_cast<std::size_t>(y) * image.width + x;
            row[4 * x] = image.pixels[i][0];
            row[4 * x + 1] = image.pixels[i][1];
            row[4 * x + 2] = image.pixels[i][2];
            row[4 * x + 3] = alpha ? (*alpha)[i] / 255.0f : 1.0f;
        }
    }
    linear.setColorSpace(QColorSpace(QColorSpace::Primaries::Bt2020, QColorSpace::TransferFunction::Linear));
    return linear;
}
static QImage sdr_surface(const QImage &linear, bool rolloff) {
    if (rolloff) {
        auto display =
            linear.convertedToColorSpace(QColorSpace(QColorSpace::SRgbLinear), QImage::Format_RGBA32FPx4);
        if (display.isNull())
            throw std::runtime_error("SDR linear conversion failed");
        for (int y = 0; y < display.height(); ++y) {
            auto *p = reinterpret_cast<float *>(display.scanLine(y));
            for (int x = 0; x < display.width(); ++x, p += 4) {
                const auto rgb = output_highlights({p[0], p[1], p[2]}, 1, false);
                std::copy(rgb.begin(), rgb.end(), p);
            }
        }
        return display.convertedToColorSpace(QColorSpace(QColorSpace::SRgb), QImage::Format_ARGB32);
    }
    // Qt supplies the primary conversion and sRGB transfer function. Quantizing
    // this separate SDR surface clips display values; the float source survives.
    auto output = linear.convertedToColorSpace(QColorSpace(QColorSpace::SRgb), QImage::Format_ARGB32);
    if (output.isNull())
        throw std::runtime_error("SDR color conversion failed");
    return output;
}
QImage to_srgb(const Image &image, const std::vector<unsigned char> *alpha, bool rolloff) {
    return sdr_surface(to_linear_surface(image, alpha), rolloff);
}
static PixelNeighborhood readPixelNeighborhood(const Edits &effective, const RawFrame &frame, Size storage,
                                               int orientation, Point position, const auto &read) {
    PixelNeighborhood patch;
    patch.target = {int(std::floor(position.x)), int(std::floor(position.y))};
    const auto size = oriented_size(storage.width, storage.height, orientation);
    for (int dy = 0; dy < 5; ++dy) {
        for (int dx = 0; dx < 5; ++dx) {
            const int x = patch.target.x() + dx - 2, y = patch.target.y() + dy - 2;
            if (x >= 0 && y >= 0 && x < size.width && y < size.height)
                patch.values[5 * dy + dx] = read(x, y, dx, dy);
        }
    }
    if (!patch.values[12])
        throw std::invalid_argument("Select a pixel inside the photo");
    const auto target = display_to_sensor({patch.target.x() + .5, patch.target.y() + .5}, storage.width,
                                          storage.height, orientation);
    for (const auto &site : locate_pixels(effective, frame, storage, orientation))
        if (site.x == int(target.x) && site.y == int(target.y))
            patch.editIndex = site.index;
    return patch;
}

PixelNeighborhood hostPixelNeighborhood(const GpuFrame &displayed, const Edits &edits, const RawFrame &frame,
                                        Point position) {
    const auto &image = *displayed.levels.at(0);
    return readPixelNeighborhood(edits, frame, {image.width, image.height}, displayed.orientation, position,
                                 [&](int x, int y, int, int) {
                                     const auto p = display_to_sensor({x + .5, y + .5}, image.width,
                                                                      image.height, displayed.orientation);
                                     return displayed.sample(0, uint32_t(p.y) * image.width + int(p.x));
                                 });
}

static PixelNeighborhood sampleOutputPixels(const Result &result, GpuProcessor &gpu, const Edits &effective,
                                            const RawFrame &frame, Point position, int scopeId,
                                            const CancelCheck &cancel) {
    if (result.gpu_frame && !result.gpu_frame->levels.empty())
        return hostPixelNeighborhood(*result.gpu_frame, effective, frame, position);
    const View area{5, 5, std::floor(position.x) + .5, std::floor(position.y) + .5, 1};
    const auto samples =
#ifdef Q_OS_WIN
        gpu.process(result.composed, effective, frame, area, false, cancel, false, false, scopeId, true,
                    false, result.request.edit_layer)
#else
        gpu.process(result.composed, effective, frame, area, false, cancel, false, false, scopeId, true)
#endif
            .linear;
    if (samples.size() != QSize(5, 5))
        throw std::runtime_error("Pixel neighborhood readback failed");
    return readPixelNeighborhood(
        effective, frame, result.storage_size, result.orientation, position, [&](int, int, int dx, int dy) {
            const auto *p = reinterpret_cast<const float *>(samples.constScanLine(dy)) + 4 * dx;
            return Rgb{p[0], p[1], p[2]};
        });
}
Controller::State::State()
    : session([this](std::shared_ptr<const Image> source, const OpticalMap &map, const RawFrame &frame,
                     float strength, const CancelCheck &cancel) {
        try {
            return gpu->correctOptics(std::move(source), map, frame, strength, cancel);
        } catch (const Cancelled &) {
            throw;
        } catch (const std::exception &e) {
            gpu.reset();
            throw std::runtime_error(std::string("GPU lens correction failed. ") + e.what());
        }
    }) {}
Controller::Controller(QObject *parent, std::function<void()> gpu_attempt)
    : QObject(parent), state_(std::make_shared<State>()) {
    state_->gpu_attempt = std::move(gpu_attempt);
    pool_.setMaxThreadCount(1);
    connect(&watcher_, &QFutureWatcher<Result>::finished, this, [this] {
        auto result = watcher_.result();
        running_ = false;
        const bool current = result.request.generation == state_->generation.load();
        if (!result.cancelled && (current || result.request.kind != Request::Kind::Preview)) {
            if (!result.error.isEmpty())
                emit failed(result.error);
            else
                emit completed(result);
        }
        start_next();
    });
}
Controller::~Controller() {
    ++state_->generation;
    ++state_->cancel_epoch;
    pending_preview_.reset();
    pending_export_.reset();
    pool_.waitForDone(); // At worst finishes the current non-interruptible library stage.
}
quint64 Controller::submit(Request request) {
    state_->requested_source = request.source_token;
    request.generation = ++state_->generation;
    request.cancel_epoch = state_->cancel_epoch.load();
    const auto generation = request.generation;
    if (request.kind == Request::Kind::Preview)
        pending_preview_ = std::move(request);
    else {
        if (pending_export_)
            throw std::logic_error("An export is already queued");
        pending_export_ = std::move(request);
    }
    start_next();
    return generation;
}
bool Controller::busy() const {
    return running_ || pending_preview_ || pending_export_;
}
void Controller::cancel() {
    ++state_->generation;
    ++state_->cancel_epoch;
    pending_preview_.reset();
    pending_export_.reset();
    if (!running_)
        emit busyChanged(false, false);
}
void Controller::start_next() {
    if (running_)
        return;
    std::optional<Request> request;
    if (pending_export_) {
        request = std::move(pending_export_);
        pending_export_.reset();
    } else if (pending_preview_) {
        request = std::move(pending_preview_);
        pending_preview_.reset();
    }
    if (!request) {
        emit busyChanged(false, false);
        return;
    }
    running_ = true;
    emit busyChanged(true, request->kind != Request::Kind::Preview);
    watcher_.setFuture(QtConcurrent::run(&pool_, [this, state = state_, request = *request] {
        const auto progress = [this, generation = request.generation](const QString &stage) {
            QMetaObject::invokeMethod(
                this,
                [this, generation, stage] {
                    if (running_ && generation == state_->generation.load())
                        emit progressChanged(stage);
                },
                Qt::QueuedConnection);
        };
        return process(state, request, progress);
    }));
}
Result Controller::process(const std::shared_ptr<State> &state, Request request,
                           const std::function<void(const QString &)> &progress) {
    QElapsedTimer elapsed;
    elapsed.start();
    Result result;
    result.request = request;
    qint64 stage_started = 0;
    const auto timing = [&](const QString &stage, const QString &backend, bool cached = false) {
        const auto now = elapsed.nsecsElapsed();
        result.timings.append(QString("%1 · %2 · %3 ms%4")
                                  .arg(stage, backend)
                                  .arg(double(now - stage_started) / 1e6, 0, 'f', 2)
                                  .arg(cached ? " · cache reused" : ""));
        stage_started = now;
    };
    state->session.timings.clear();
    const auto previous_counters = state->session.counters();
    const auto cancelled = [state, request] {
        return state->cancel_epoch.load() != request.cancel_epoch ||
               (request.kind == Request::Kind::Preview && state->generation.load() != request.generation);
    };
    // A viewport resize/zoom supersedes the preview, not the decoded photograph.
    // Retain that expensive load unless the source changes or Cancel is explicit.
    const auto source_cancelled = [state, request] {
        return state->cancel_epoch.load() != request.cancel_epoch ||
               state->requested_source.load() != request.source_token;
    };
    QString partial;
    try {
        check_cancelled(cancelled);
        if (request.kind != Request::Kind::Preview) {
            require_distinct_destination(request.path, request.destination);
            for (const auto &source : request.sources)
                require_distinct_destination(source, request.destination);
        }
        try {
            if (state->source_token != request.source_token)
                state->gpu.reset();
            if (state->gpu_attempt)
                state->gpu_attempt();
            if (!state->gpu)
                state->gpu = std::make_unique<GpuProcessor>();
        } catch (const std::exception &error) {
            state->gpu.reset();
            throw std::runtime_error(std::string("Photo processing requires a hardware GPU. ") + error.what());
        }
        if (state->source_token != request.source_token) {
            if (request.pixel_shift) {
                std::vector<std::filesystem::path> inputs;
                for (const auto &path : request.sources)
                    inputs.push_back(native_path(path));
                progress("Checking pixel-shift group and capture order…");
                const auto ordered = order_pixel_shift_sources(inputs, source_cancelled);
                const auto originalPaths = request.sources, originalHashes = request.expected_hashes;
                if (!originalHashes.isEmpty() && originalHashes.size() != originalPaths.size())
                    throw std::runtime_error("Pixel-shift fingerprints are incomplete");
                request.sources.clear();
                request.expected_hashes.clear();
                for (const auto i : ordered.input_indices) {
                    request.sources.append(originalPaths[qsizetype(i)]);
                    if (!originalHashes.isEmpty())
                        request.expected_hashes.append(originalHashes[qsizetype(i)]);
                }
                request.path = request.sources.front();
                request.expected_hash =
                    request.expected_hashes.isEmpty() ? QString() : request.expected_hashes.front();
                result.request = request;
            }
            const auto paths = request.sources.isEmpty() ? QStringList{request.path} : request.sources;
            const auto expected =
                request.sources.isEmpty() ? QStringList{request.expected_hash} : request.expected_hashes;
            if (!request.sources.isEmpty()) {
                if (request.pixel_shift)
                    validate_pixel_shift(request.edits.pixel_shift, paths.size());
                else
                    validate_bracket(request.edits.bracket, paths.size());
            }
            if (!expected.isEmpty() && expected.size() != paths.size())
                throw std::runtime_error("Bracket fingerprints are incomplete");
            QList<QFileInfo> before;
            QStringList hashes;
            std::vector<std::filesystem::path> native;
            for (qsizetype i = 0; i < paths.size(); ++i) {
                before.append(QFileInfo(paths[i]));
                if (!before.back().exists() || !before.back().isFile())
                    throw std::runtime_error("RAW photograph not found: " + paths[i].toStdString());
                for (qsizetype j = 0; j < i; ++j)
                    if (std::filesystem::equivalent(native_path(paths[i]), native_path(paths[j])))
                        throw std::runtime_error("Select different RAW files for the bracket");
                progress(QString("Checking RAW source %1/%2…").arg(i + 1).arg(paths.size()));
                hashes.append(file_sha256(paths[i], source_cancelled));
                if (!expected.isEmpty() && !expected[i].isEmpty() &&
                    expected[i].compare(hashes.back(), Qt::CaseInsensitive) != 0)
                    throw std::runtime_error("RAW fingerprint mismatch: " + paths[i].toStdString() +
                                             ". Locate the unchanged original.");
                native.push_back(native_path(paths[i]));
            }
            progress(request.sources.isEmpty() ? "Decoding RAW…" : "Decoding exposure bracket…");
            if (request.sources.isEmpty())
                state->session.load(native.front(), source_cancelled);
            else if (request.pixel_shift)
                state->session.load_pixel_shift(
                    native, native_path(QDir(QStandardPaths::writableLocation(QStandardPaths::CacheLocation)).filePath("pixel-shift")), source_cancelled,
                    [progress](const std::string &s) { progress(QString::fromStdString(s)); });
            else
                state->session.load_bracket(native, source_cancelled);
            for (qsizetype i = 0; i < paths.size(); ++i) {
                const QFileInfo after(paths[i]);
                if (before[i].size() != after.size() || before[i].lastModified() != after.lastModified())
                    throw std::runtime_error(
                        "A RAW changed while opening. Please reopen the photograph or bracket.");
            }
            state->hashes = hashes;
            state->source_paths = paths;
            state->hash = hashes.front();
            state->source_token = request.source_token;
        }
        if (request.pixel_shift) {
            // A resize can supersede the first preview after its ordered source
            // load. Every later request must use that same order and identity.
            request.sources = state->source_paths;
            request.path = state->source_paths.front();
            request.expected_hashes = state->hashes;
            request.expected_hash = state->hash;
            result.request = request;
        }
        timing("Source verification / decode", "CPU",
               previous_counters.decodes == state->session.counters().decodes);
        result.source_hash = state->hash;
        result.source_hashes = state->hashes;
        result.layout = state->session.frame().layout;
        adapt_raw_controls(request.edits, result.layout);
        if (result.layout != RawLayout::Bayer)
            result.request.edits = request.edits;
        auto effective = request.edits;
        if (request.bypass && request.kind == Request::Kind::Preview) {
            effective = Edits{};
            effective.algorithm = request.edits.algorithm;
            effective.raw_detail = request.edits.raw_detail;
            effective.dual = request.edits.dual;
            effective.highlights = request.edits.highlights;
            effective.bracket = request.edits.bracket;
            effective.pixel_shift = request.edits.pixel_shift;
        }
        progress(request.pixel_shift         ? "Preparing pixel-shift reconstruction…"
                 : request.sources.isEmpty() ? "Reconstructing and combining regions…"
                                             : "Reconstructing and merging exposures…");
        state->session.pixel_shift_progress = [progress](const std::string &s) {
            progress(QString::fromStdString(s));
        };
        result.composed = state->session.compose(effective, cancelled);
        result.single_raw = state->session.single_raw();
        const bool learned =
            effective.primary_algorithm() == "rawnind" ||
            (effective.dual.enabled && effective.dual.smooth_algorithm == "rawnind") ||
            (effective.local_enabled &&
             std::any_of(effective.regions.begin(), effective.regions.end(), [](const auto &r) {
                 return r.enabled && r.strength > 0 && r.mode != "cleanup" && r.algorithm == "rawnind";
             }));
        timing("Reconstruction / optics / RAW regions / validation",
               learned                                          ? "GPU RawNIND + CPU"
               : effective.lens.enabled || effective.ca.enabled ? "CPU + GPU optics"
                                                                : "CPU",
               previous_counters.compositions == state->session.counters().compositions);
        result.metadata = state->session.frame().metadata;
        if (!request.sources.isEmpty()) {
            const auto key =
                request.pixel_shift ? "pixel_shift_source_fingerprints" : "bracket_source_fingerprints";
            result.metadata[key] = nlohmann::json::array();
            for (qsizetype i = 0; i < request.sources.size(); ++i)
                result.metadata[key].push_back(
                    {{"path", request.sources[i].toStdString()}, {"sha256", state->hashes[i].toStdString()}});
        }
        progress("Applying adjustments…");
        result.lens = lens_status(effective.lens, effective.ca, state->session.frame());
        try {
            auto prepared = result.composed;
            const bool exporting = request.kind != Request::Kind::Preview;
            progress(exporting ? "GPU full-resolution export…" : "GPU adjustments and presentation…");
            const auto gpu =
                state->gpu->process(prepared, effective, state->session.frame(), request.view,
                                    request.fit, cancelled, request.direct_gpu && !exporting, exporting,
                                    exporting ? 0 : request.mask_scope_id, true, true, request.edit_layer);
            result.gpu = true;
            result.processing_device = state->gpu->adapter();
#ifdef Q_OS_MACOS
            if (gpu.frame && gpu.frame->native)
                result.processing_device += QStringLiteral(" · Shared Metal frame");
            else
#endif
            if (gpu.host_image || (gpu.frame && !gpu.frame->levels.empty()))
                result.processing_device += QStringLiteral(" · Tiled GPU development, host-backed preview");
            result.gpu_counters = gpu.counters;
            for (const auto &t : gpu.timings)
                result.timings.append(QString("  %1 · %2 ms%3")
                                          .arg(QString::fromStdString(t.stage))
                                          .arg(t.milliseconds, 0, 'f', 2)
                                          .arg(t.cached ? " · cache reused" : ""));
            result.gpu_frame = gpu.frame;
            result.linear_image = gpu.linear;
            result.view = gpu.view;
            result.scopes = gpu.scopes;
            result.local_scopes = gpu.local_scopes;
            result.orientation = gpu.orientation;
            result.storage_size = gpu.storage_size;
            result.white_balance_source = gpu.layer_input ? gpu.layer_input : prepared;
#ifdef Q_OS_WIN
            if (request.preview_channel >= 0 && !request.bypass && !exporting) {
                try {
                    result.curve_preview = state->gpu->curvePreview(effective.stage(request.edit_layer),
                        state->session.frame(), gpu, request.preview_group, request.preview_channel, cancelled);
                } catch (const Cancelled &) {
                    throw;
                } catch (const std::exception &error) {
                    result.curve_preview_error = QString::fromUtf8(error.what());
                }
            }
#endif
            const auto orientedHost = [&]() -> std::shared_ptr<const Image> {
                if (gpu.orientation == 0)
                    return gpu.host_image;
                return std::make_shared<Image>(
                    state->session.export_image(*gpu.host_image, {}, cancelled, gpu.orientation));
            };
            if (request.selection_source && !exporting && !gpu.frame && gpu.host_image)
                result.selection_image = orientedHost();
            else if (request.selection_source && !exporting && !gpu.frame) {
                const auto full =
                    state->gpu->process(prepared, effective, state->session.frame(), request.view, false,
                                        cancelled, false, true, 0, true, false, request.edit_layer);
                auto source = std::make_shared<Image>(full.linear.width(), full.linear.height());
                for (int y = 0; y < source->height; ++y) {
                    check_cancelled(cancelled);
                    const auto *row = reinterpret_cast<const float *>(full.linear.constScanLine(y));
                    for (int x = 0; x < source->width; ++x)
                        source->pixels[size_t(y) * source->width + x] = {row[4 * x], row[4 * x + 1],
                                                                         row[4 * x + 2]};
                }
                result.selection_image = std::move(source);
            }
            if (exporting && gpu.host_image) {
                result.processed = orientedHost();
                result.orientation = 0;
                result.storage_size = {result.processed->width, result.processed->height};
            } else if (exporting) {
                auto image = std::make_shared<Image>(gpu.linear.width(), gpu.linear.height());
                for (int y = 0; y < image->height; ++y) {
                    check_cancelled(cancelled);
                    const auto *row = reinterpret_cast<const float *>(gpu.linear.constScanLine(y));
                    for (int x = 0; x < image->width; ++x)
                        image->pixels[std::size_t(y) * image->width + x] = {row[4 * x], row[4 * x + 1],
                                                                            row[4 * x + 2]};
                }
                result.processed = image;
                result.orientation = 0;
                result.storage_size = {image->width, image->height};
                result.linear_image = {};
            }
        } catch (const Cancelled &) {
            throw;
        } catch (const std::exception &error) {
            state->gpu.reset();
            throw std::runtime_error(std::string("GPU processing failed. ") + error.what());
        }
#ifdef Q_OS_MACOS
        if (request.preview_channel >= 0 && result.gpu_frame && !request.bypass &&
            request.kind == Request::Kind::Preview) {
            try {
                result.curve_preview = state->gpu->curvePreview(effective.stage(request.edit_layer),
                    state->session.frame(), *result.gpu_frame, request.preview_group, request.preview_channel, cancelled);
            } catch (const Cancelled &) {
                throw;
            } catch (const std::exception &error) {
                result.curve_preview_error = QString::fromUtf8(error.what());
            }
        }
#endif
        if (request.photo_pick && request.kind == Request::Kind::Preview) {
            try {
                const auto &pick = *request.photo_pick;
                const auto &frame = state->session.frame();
                if (pick.target == PhotoPickTarget::Pixel) {
                    result.pixel_neighborhood =
                        sampleOutputPixels(result, *state->gpu, effective, frame,
                                           pick.position, request.mask_scope_id, cancelled);
                } else {
                    MaskGeometry mapping(frame, {effective.lens, effective.ca, effective.geometry,
                                                 frame.metadata.value("orientation_libraw", 0)});
                    const auto q = mapping.into({effective.lens, effective.ca, {}, 0, sampling_scale(frame)},
                                                {pick.position.x, pick.position.y});
                    if (!std::isfinite(q[0]) || !std::isfinite(q[1]) || q[0] < 0 || q[1] < 0 ||
                        q[0] >= frame.width || q[1] >= frame.height)
                        throw std::invalid_argument("Pick a point inside the photograph");
                    const int x = int(std::floor(q[0])), y = int(std::floor(q[1]));
                    const auto stage = effective.stage(request.edit_layer);
                    if (pick.target == PhotoPickTarget::MaskBrightness) {
                        const auto found = std::find_if(stage.masks.begin(), stage.masks.end(),
                                                        [&](const auto &g) { return g.id == pick.group; });
                        if (found == stage.masks.end())
                            throw std::runtime_error("The selected mask set is no longer available");
                        const auto index = size_t(y) * frame.width + x;
                        Rgb reference;
                        if (found->ignore_global)
                            reference = result.white_balance_source->pixels.at(index);
                        else
                            reference = state->gpu->sampleGlobal(stage, frame, x, y, cancelled);
                        result.pick_value = mask_brightness_ev(reference);
                    } else
                        result.pick_value = state->gpu->sampleCurve(stage, frame, pick.group, pick.channel,
                                                                    x, y, cancelled);
                }
            } catch (const Cancelled &) {
                throw;
            } catch (const std::exception &e) {
                result.pick_error = QString::fromUtf8(e.what());
            }
        }
        timing("Development / masks / geometry / scopes", "GPU (wall time)");
        if (request.kind == Request::Kind::Preview && !result.gpu_frame) {
            result.image = sdr_surface(result.linear_image,effective.output_rolloff);
            if (result.image.isNull())
                throw std::runtime_error("SDR color conversion failed");
        } else if (request.kind != Request::Kind::Preview) {
            require_distinct_destination(request.path, request.destination);
            for (const auto &source : request.sources)
                require_distinct_destination(source, request.destination);
            const auto suffix = QFileInfo(request.destination).suffix().toLower();
            if (suffix != export_extension(request.kind) &&
                !(request.kind == Request::Kind::Jpeg && suffix == "jpeg") &&
                !(request.kind == Request::Kind::Heic && suffix == "heif"))
                throw std::runtime_error("Export filename must use the selected format's extension");
            validate_export_settings(request.export_settings);
            const auto &image = *result.processed;
            partial = request.destination + ".partial-" + QUuid::createUuid().toString(QUuid::Id128);
            const int reference =
                request.sources.isEmpty()
                    ? 0
                    : result.metadata.at(request.pixel_shift ? "pixel_shift" : "exposure_bracket")
                          .at("reference")
                          .get<int>();
            ExportMetadata capture;
            if (request.export_settings.keep_original_metadata) {
                progress("Preserving original capture metadata…");
                if (reference < 0 || reference >= state->hashes.size() ||
                    (!request.sources.isEmpty() && reference >= request.sources.size()))
                    throw std::runtime_error("Capture metadata reference is invalid");
                const auto source = request.sources.isEmpty() ? request.path : request.sources.at(reference);
                if (file_sha256(source, cancelled) != state->hashes.at(reference))
                    throw std::runtime_error("Source RAW changed before metadata export; reopen the photo");
                const bool srgb = request.kind == Request::Kind::Jpeg || request.kind == Request::Kind::Png ||
                                  (request.kind != Request::Kind::Exr && !request.export_settings.hdr);
                capture = read_export_metadata(source, QSize(image.width, image.height), srgb, cancelled);
            }
            if (request.kind == Request::Kind::Exr) {
                auto metadata = request.export_settings.keep_original_metadata ? result.metadata
                                                                               : nlohmann::json::object();
                metadata["orientation_applied"] = true;
                if (request.export_settings.keep_original_metadata) {
                    metadata["source_sha256"] = state->hashes.at(reference).toStdString();
                    if(request.pixel_shift) {
                        metadata["coordinate_reference_source"]={{"path",request.sources.front().toStdString()},
                            {"sha256",state->hashes.front().toStdString()},{"index",0}};
                        metadata["source"]=request.sources.at(reference).toStdString();
                        metadata["working_white_balance_reference"]=0;
                    }
                    metadata["original_metadata"] = capture.provenance();
                }
                metadata["editor_edits"] = edits_to_json(effective, true);
                metadata["editor_edits"]["provenance_only"] = true;
                metadata["editor_edits"]["mask_payloads_omitted"] = true;
                write_exr(native_path(partial), image, metadata);
                auto reopened = read_exr(native_path(partial));
                if (difference(image, reopened)["max_absolute_error"].get<double>() != 0)
                    throw std::runtime_error("EXR roundtrip verification failed");
            } else if (supports_hdr_sdr(request.kind)) {
                progress("Encoding and verifying " + export_extension(request.kind).toUpper() + "…");
                write_modern_export(partial, image, request.kind, request.export_settings, cancelled, capture, effective.effective_output_peak());
            } else {
                const auto rendered = to_srgb(image,nullptr,effective.output_rolloff);
                const bool jpeg = request.kind == Request::Kind::Jpeg;
                const QByteArray format = jpeg ? "jpeg" : "png";
                if (jpeg && request.export_settings.sampling != ChromaSampling::Auto) {
                    write_sampled_jpeg(partial, rendered, request.export_settings);
                } else {
                    // Close the encoder's file before the metadata adapter rewrites it.
                    QImageWriter writer(partial, format);
                    if (jpeg)
                        writer.setQuality(request.export_settings.quality);
                    if (!writer.write(rendered))
                        throw std::runtime_error(writer.errorString().toStdString());
                }
                attach_export_metadata(partial, capture, cancelled);
                if (jpeg)
                    verify_jpeg_sampling(partial, export_sampling(ExportKind::Jpeg, request.export_settings));
                QImageReader reader(partial, format);
                const auto reopened = reader.read();
                if (reopened.isNull() || reopened.size() != rendered.size() ||
                    reopened.colorSpace() != QColorSpace(QColorSpace::SRgb) ||
                    (!jpeg && reopened.convertToFormat(QImage::Format_ARGB32) != rendered))
                    throw std::runtime_error("SDR pixels/profile verification failed");
                verify_export_metadata(partial, capture, cancelled);
            }
            check_cancelled(cancelled);
            // QSaveFile atomically replaces an explicitly selected export, after
            // successful verification. Failed/cancelled work keeps old files intact.
            QFile verified(partial);
            QSaveFile destination(request.destination);
            if (!verified.open(QIODevice::ReadOnly) || !destination.open(QIODevice::WriteOnly))
                throw std::runtime_error("Cannot open verified export destination");
            while (!verified.atEnd()) {
                check_cancelled(cancelled);
                const auto bytes = verified.read(4 * 1024 * 1024);
                if (bytes.isEmpty() && verified.error() != QFile::NoError)
                    throw std::runtime_error("Export read error");
                if (destination.write(bytes) != bytes.size())
                    throw std::runtime_error("Export write error");
            }
            if (!destination.commit())
                throw std::runtime_error(destination.errorString().toStdString());
            verified.close();
            QFile::remove(partial);
            partial.clear();
        }
    } catch (const Cancelled &) {
        result.cancelled = true;
    } catch (const std::exception &e) {
        result.error = QString::fromUtf8(e.what());
    }
    if (!partial.isEmpty())
        QFile::remove(partial);
    for (const auto &t : state->session.timings)
        result.timings.append(QString("  %1 · %2 · %3 ms%4")
                                  .arg(QString::fromStdString(t.stage), t.gpu ? "GPU" : "CPU")
                                  .arg(t.milliseconds, 0, 'f', 2)
                                  .arg(t.cached ? " · cache reused" : ""));
    result.counters = state->session.counters();
    timing(request.kind == Request::Kind::Preview ? "Presentation transfer" : "Encode / verify / commit",
           "CPU");
    result.elapsed_ms = elapsed.elapsed();
    return result;
}
}
