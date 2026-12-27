// SPDX-License-Identifier: MIT OR GPL-3.0-or-later
// Copyright (c) 2026 Raw Processing contributors
#include "rawdev/bracket.hpp"
#include "rawdev/editor.hpp"
#include <algorithm>
#include <atomic>
#include <cmath>
#include <numeric>
#include <opencv2/core.hpp>
#include <opencv2/imgproc.hpp>

namespace rawdev {
namespace {
using Mat = std::array<std::array<float, 3>, 3>;
Mat sensor_matrix(const RawFrame &f, bool inverse) {
    const auto wb = f.metadata.at("white_balance_multipliers_green_reference").get<std::vector<float>>();
    if (wb.size() < 3)
        throw std::invalid_argument("Bracket source has no usable white balance");
    cv::Mat matrix(3, 3, CV_64F);
    for (int c = 0; c < 3; ++c) {
        if (!std::isfinite(wb[c]) || wb[c] <= 0)
            throw std::invalid_argument("Invalid bracket white balance");
        Rgb unit{};
        unit[c] = wb[c];
        const auto working = srgb_to_rec2020(transform(f.camera_to_srgb, unit));
        for (int r = 0; r < 3; ++r)
            matrix.at<double>(r, c) = working[r];
    }
    if (std::abs(cv::determinant(matrix)) < 1e-8)
        throw std::invalid_argument("Invalid bracket camera matrix");
    if (inverse)
        matrix = matrix.inv();
    Mat result{};
    for (int r = 0; r < 3; ++r)
        for (int c = 0; c < 3; ++c)
            result[r][c] = float(matrix.at<double>(r, c));
    return result;
}
Rgb convert_pixel(const Mat &m, const Rgb &p) {
    return {m[0][0] * p[0] + m[0][1] * p[1] + m[0][2] * p[2],
            m[1][0] * p[0] + m[1][1] * p[1] + m[1][2] * p[2],
            m[2][0] * p[0] + m[2][1] * p[1] + m[2][2] * p[2]};
}
Rgb sample(const Image &im, double x, double y, const Mat &m) {
    const int ix = int(x), iy = int(y), jx = std::min(ix + 1, im.width - 1),
              jy = std::min(iy + 1, im.height - 1);
    const float fx = float(x - ix), fy = float(y - iy);
    const auto &a = im.pixels[std::size_t(iy) * im.width + ix],
               &b = im.pixels[std::size_t(iy) * im.width + jx],
               &c = im.pixels[std::size_t(jy) * im.width + ix],
               &d = im.pixels[std::size_t(jy) * im.width + jx];
    Rgb p{};
    for (int k = 0; k < 3; ++k)
        p[k] = std::lerp(std::lerp(a[k], b[k], fx), std::lerp(c[k], d[k], fx), fy);
    return convert_pixel(m, p);
}
double median(std::vector<double> values) {
    if (values.empty())
        return 0;
    auto middle = values.begin() + values.size() / 2;
    std::nth_element(values.begin(), middle, values.end());
    return *middle;
}
float smooth(float a, float b, float x) {
    const float t = std::clamp((x - a) / (b - a), 0.f, 1.f);
    return t * t * (3 - 2 * t);
}
float quality(const Rgb &p) {
    const float peak = std::max({p[0], p[1], p[2]});
    return smooth(.001f, .02f, peak) * (1 - smooth(.7f, .98f, peak));
}
struct Source {
    const Image *image{};
    Mat matrix;
    cv::Mat raw_peak; // Original CFA headroom over the interpolation neighborhood, before demosaicing.
    double exposure{}, metadata_exposure{}, dx{}, dy{}, response{};
    bool aligned{true};
};
cv::Mat raw_clipping_neighborhood(const RawFrame &frame, const std::function<bool()> &cancel) {
    // RGB interpolation can hide clipped CFA samples (especially at dark text on a
    // clipped white background). Such pixels must not become the deghost anchor.
    // Empty mosaics support callers supplying reconstructed synthetic/reference data.
    if (frame.mosaic.empty())
        return {};
    if (frame.mosaic.size() != pixel_count(frame.width, frame.height))
        throw std::invalid_argument("Bracket source has an invalid sensor buffer");
    const int period = frame.layout == RawLayout::XTrans ? 6 : 2;
    for (int y = 0; y < period; ++y)
        for (int x = 0; x < period; ++x)
            if (const auto color = frame.channel(y, x); color > 2 ||
                !std::isfinite(frame.sensor_clip[color]) || frame.sensor_clip[color] <= 0)
                throw std::invalid_argument("Bracket source has an invalid sensor clipping threshold");
    cv::Mat peak(frame.height, frame.width, CV_32F);
    cv::parallel_for_(cv::Range(0, frame.height), [&](const cv::Range &rows) {
        for (int y = rows.start; y < rows.end; ++y) {
            check_cancelled(cancel);
            auto *row = peak.ptr<float>(y);
            for (int x = 0; x < frame.width; ++x) {
                const float sample = frame.mosaic[std::size_t(y) * frame.width + x];
                if (!std::isfinite(sample))
                    throw std::invalid_argument("Bracket source has non-finite sensor samples");
                row[x] = sample / frame.sensor_clip[frame.channel(y, x)];
            }
        }
    });
    cv::dilate(peak, peak, cv::getStructuringElement(cv::MORPH_RECT, {7, 7}));
    check_cancelled(cancel);
    return peak;
}
float raw_peak_at(const Source &source, double x, double y) {
    if (source.raw_peak.empty())
        return 0;
    const int ix = int(x), iy = int(y), jx = int(std::ceil(x)), jy = int(std::ceil(y));
    // Conservatively cover each texel actually contributing to aligned RGB. A
    // bilinear average of confidence could dilute a clipped contributing sample.
    return std::max({source.raw_peak.at<float>(iy, ix), source.raw_peak.at<float>(iy, jx),
                     source.raw_peak.at<float>(jy, ix), source.raw_peak.at<float>(jy, jx)});
}
cv::Mat alignment_gray(const Source &s, cv::Rect roi, cv::Size size, double ceiling) {
    cv::Mat result(size, CV_32F);
    const double sx = double(roi.width) / size.width, sy = double(roi.height) / size.height;
    for (int y = 0; y < size.height; ++y) {
        auto *row = result.ptr<float>(y);
        for (int x = 0; x < size.width; ++x) {
            const auto p = sample(*s.image, roi.x + (x + .5) * sx - .5, roi.y + (y + .5) * sy - .5, s.matrix);
            row[x] = float(std::log1p(std::clamp(double(p[1]) / s.exposure, 0.0, ceiling) * 32));
        }
    }
    cv::GaussianBlur(result, result, {3, 3}, .7);
    return result;
}
void align_source(const Source &anchor, Source &moving, double ceiling, const std::function<bool()> &cancel) {
    const int w = anchor.image->width, h = anchor.image->height;
    const double scale = std::min(1.0, 1024.0 / std::max(w, h));
    const cv::Size size(std::max(32, int(w * scale)), std::max(32, int(h * scale)));
    auto a = alignment_gray(anchor, {0, 0, w, h}, size, ceiling),
         b = alignment_gray(moving, {0, 0, w, h}, size, ceiling);
    cv::Mat hann;
    cv::createHanningWindow(hann, size, CV_32F);
    auto shift = cv::phaseCorrelate(a, b, hann, &moving.response);
    shift.x *= double(w) / size.width;
    shift.y *= double(h) / size.height;
    const double limit = std::min(128.0, std::min(w, h) * .08);
    if (!std::isfinite(shift.x) || !std::isfinite(shift.y) || moving.response < .08 ||
        std::abs(shift.x) > limit || std::abs(shift.y) > limit) {
        moving.aligned = false;
        return;
    }
    check_cancelled(cancel);
    // Full-resolution patch estimates refine the downsampled translation without
    // requiring a large full-resolution FFT. Median rejects flat/moving patches.
    std::vector<double> xs, ys;
    const int side = std::min({512, w / 3, h / 3}), sx = int(std::round(shift.x)),
              sy = int(std::round(shift.y));
    if (side >= 64)
        for (const auto fraction : {cv::Point2d(.5, .5), cv::Point2d(.25, .25), cv::Point2d(.75, .25),
                                    cv::Point2d(.25, .75), cv::Point2d(.75, .75)}) {
            const cv::Rect first(int(w * fraction.x) - side / 2, int(h * fraction.y) - side / 2, side, side);
            const cv::Rect second(first.x + sx, first.y + sy, side, side);
            if (second.x < 0 || second.y < 0 || second.br().x > w || second.br().y > h)
                continue;
            a = alignment_gray(anchor, first, first.size(), ceiling);
            b = alignment_gray(moving, second, second.size(), ceiling);
            cv::Scalar mean, spread;
            cv::meanStdDev(a, mean, spread);
            if (spread[0] < .015)
                continue;
            cv::createHanningWindow(hann, first.size(), CV_32F);
            double confidence{};
            const auto fine = cv::phaseCorrelate(a, b, hann, &confidence);
            if (confidence > .15 && std::abs(fine.x) < 8 && std::abs(fine.y) < 8) {
                xs.push_back(sx + fine.x);
                ys.push_back(sy + fine.y);
            }
            check_cancelled(cancel);
        }
    moving.dx = xs.empty() ? shift.x : median(xs);
    moving.dy = ys.empty() ? shift.y : median(ys);
    if (std::abs(moving.dx) < .03)
        moving.dx = 0;
    if (std::abs(moving.dy) < .03)
        moving.dy = 0;
}
double exposure_match(const Source &anchor, const Source &moving, const std::function<bool()> &cancel) {
    std::vector<double> ratios;
    const int step = std::max(1, std::max(anchor.image->width, anchor.image->height) / 320);
    for (int y = 16; y < anchor.image->height - 16; y += step) {
        check_cancelled(cancel);
        for (int x = 16; x < anchor.image->width - 16; x += step) {
            const double mx = x + moving.dx, my = y + moving.dy;
            if (mx < 0 || my < 0 || mx > moving.image->width - 1 || my > moving.image->height - 1)
                continue;
            const auto a = sample(*anchor.image, x, y, anchor.matrix),
                       b = sample(*moving.image, mx, my, moving.matrix);
            if (a[1] > .015f && a[1] < .65f && b[1] > .015f && b[1] < .65f && quality(a) > .8f &&
                quality(b) > .8f) {
                const double stop = std::log2(double(b[1]) / a[1] / moving.metadata_exposure);
                if (std::abs(stop) < 1)
                    ratios.push_back(stop);
            }
        }
    }
    return ratios.size() >= 128 ? std::clamp(median(ratios), -.5, .5) : 0;
}
}
void validate_bracket(const BracketSettings &s, std::size_t count) {
    if (!std::isfinite(s.deghost) || s.deghost < 0 || s.deghost > 1 || s.reference < -1 || s.reference > 8 ||
        s.exposure_bias.size() > 9 ||
        (count && (count < 2 || count > 9 || s.reference >= int(count) ||
                   (!s.exposure_bias.empty() && s.exposure_bias.size() != count))))
        throw std::invalid_argument(
            "Invalid bracket settings (2–9 sources, valid reference and strengths required)");
    for (float bias : s.exposure_bias)
        if (!std::isfinite(bias) || std::abs(bias) > 4)
            throw std::invalid_argument("Bracket exposure corrections must be within ±4 stops");
}
double capture_exposure(const RawFrame &f) {
    const double t = f.metadata.value("shutter_seconds", 0.0), n = f.metadata.value("aperture", 0.0),
                 iso = f.metadata.value("iso", 0.0);
    if (!std::isfinite(t) || !std::isfinite(n) || !std::isfinite(iso) || t <= 0 || t > 36000 || n <= 0 ||
        n > 128 || iso <= 0 || iso > 1e7)
        throw std::invalid_argument("Exposure brackets require valid shutter, aperture and ISO metadata");
    const double exposure = t * iso / (n * n);
    if (!std::isfinite(exposure) || exposure <= 0)
        throw std::invalid_argument("Invalid bracket exposure scale");
    return exposure;
}
int bracket_reference(const std::vector<std::shared_ptr<RawFrame>> &frames, const BracketSettings &s) {
    if (frames.size() < 2 || frames.size() > 9)
        throw std::invalid_argument("A bracket requires 2–9 RAW sources");
    validate_bracket(s, frames.size());
    if (s.reference >= 0)
        return s.reference;
    std::vector<int> order(frames.size());
    std::iota(order.begin(), order.end(), 0);
    std::stable_sort(order.begin(), order.end(), [&](int a, int b) {
        return capture_exposure(*frames[a]) < capture_exposure(*frames[b]);
    });
    return order[order.size() / 2];
}
void validate_bracket_sources(const std::vector<std::shared_ptr<RawFrame>> &frames) {
    if (frames.size() < 2 || frames.size() > 9 ||
        std::any_of(frames.begin(), frames.end(), [](const auto &f) { return !f; }))
        throw std::invalid_argument("A bracket requires 2–9 valid RAW sources");
    validate_bracket({}, frames.size());
    const auto &first = *frames.front();
    for (std::size_t i = 0; i < frames.size(); ++i) {
        const auto &f = *frames[i];
        capture_exposure(f);
        std::string mismatch;
        if (f.layout != first.layout)
            mismatch = "RAW layout";
        else if (f.width != first.width || f.height != first.height)
            mismatch = "active image dimensions";
        else if (f.metadata.value("camera_model", "") != first.metadata.value("camera_model", "") ||
                 f.metadata.value("camera_make", "") != first.metadata.value("camera_make", ""))
            mismatch = "camera make/model";
        else if (f.metadata.value("orientation_libraw", 0) != first.metadata.value("orientation_libraw", 0))
            mismatch = "image orientation";
        else if (std::abs(f.metadata.value("focal_length_mm", 0.0) -
                          first.metadata.value("focal_length_mm", 0.0)) > .1)
            mismatch = "focal length";
        if (!mismatch.empty())
            throw std::invalid_argument("Bracket source " + std::to_string(i + 1) +
                                        " differs from source 1 in " + mismatch +
                                        ". These must match for translation alignment.");
    }
}
BracketMerge merge_bracket(const std::vector<std::shared_ptr<RawFrame>> &frames,
                           const std::vector<std::shared_ptr<const Image>> &images,
                           const BracketSettings &settings, const std::function<bool()> &cancel) {
    validate_bracket_sources(frames);
    validate_bracket(settings, frames.size());
    check_cancelled(cancel);
    if (images.size() != frames.size())
        throw std::invalid_argument("Bracket source count differs");
    const int reference = bracket_reference(frames, settings), w = frames[reference]->width,
              h = frames[reference]->height;
    const auto count = frames.size();
    std::vector<Source> sources(count);
    nlohmann::json report = {{"reference", reference},
                             {"merged", settings.enabled},
                             {"alignment", "translation"},
                             {"sources", nlohmann::json::array()},
                             {"warnings", nlohmann::json::array()}};
    double ceiling = 1;
    const double reference_exposure = capture_exposure(*frames[reference]);
    for (std::size_t i = 0; i < count; ++i) {
        if (!images[i] || images[i]->width != w || images[i]->height != h)
            throw std::invalid_argument("Bracket image dimensions differ");
        auto &s = sources[i];
        s.image = images[i].get();
        s.matrix = sensor_matrix(*frames[i], true);
        if (settings.enabled)
            s.raw_peak = raw_clipping_neighborhood(*frames[i], cancel);
        s.metadata_exposure = capture_exposure(*frames[i]) / reference_exposure;
        s.exposure = s.metadata_exposure;
        if (s.exposure < 1. / 65536 || s.exposure > 65536)
            throw std::invalid_argument("Bracket span exceeds 16 stops from its reference");
        ceiling = std::min(ceiling, .65 / s.exposure);
    }
    if (settings.enabled && settings.align)
        for (std::size_t i = 0; i < count; ++i)
            if (int(i) != reference)
                align_source(sources[reference], sources[i], ceiling, cancel);
    for (std::size_t i = 0; i < count; ++i) {
        auto &s = sources[i];
        if (settings.enabled && settings.match_exposure && int(i) != reference)
            s.exposure *= std::exp2(exposure_match(sources[reference], s, cancel));
        if (!settings.exposure_bias.empty())
            s.exposure *= std::exp2(settings.exposure_bias[i] - settings.exposure_bias[reference]);
        const auto &m = frames[i]->metadata;
        report["sources"].push_back(
            {{"source", m.value("source", "")},
             {"iso", m.at("iso")},
             {"shutter_seconds", m.at("shutter_seconds")},
             {"aperture", m.at("aperture")},
             {"sensor_samples_clipped", m.value("samples_at_or_above_sensor_white", std::size_t(0))},
             {"clipping_confidence",
              s.raw_peak.empty() ? "reconstructed RGB" : "original CFA neighborhood + RGB"},
             {"metadata_ev", std::log2(s.metadata_exposure)},
             {"merge_ev", std::log2(s.exposure)},
             {"offset_pixels", {s.dx, s.dy}},
             {"alignment_response", s.response},
             {"alignment_reliable", s.aligned}});
        if (!s.aligned)
            report["warnings"].push_back(
                "Alignment uncertain for source " + std::to_string(i + 1) +
                "; no shift applied. Inspect edges or disable alignment for tripod frames.");
    }
    bool same_shutter = true, different_iso = false, varying_aperture = false;
    const double first_t = frames[0]->metadata.at("shutter_seconds"),
                 first_iso = frames[0]->metadata.at("iso"), first_n = frames[0]->metadata.at("aperture");
    for (const auto &f : frames) {
        same_shutter &= std::abs(f->metadata.at("shutter_seconds").get<double>() / first_t - 1) < .005;
        different_iso |= std::abs(f->metadata.at("iso").get<double>() / first_iso - 1) > .01;
        varying_aperture |= std::abs(f->metadata.at("aperture").get<double>() - first_n) > .01;
    }
    report["varying_aperture"] = varying_aperture;
    if (varying_aperture)
        report["warnings"].push_back(
            "Aperture varies across the bracket. Brightness is normalized using each f-number, but depth "
            "of field, diffraction and vignetting can differ. Inspect edges and out-of-focus areas; lens "
            "correction uses the reference frame.");
    report["iso_bracket"] = same_shutter && !varying_aperture && different_iso;
    if (same_shutter && !varying_aperture && different_iso)
        report["warnings"].push_back(
            "ISO bracket: shutter time is unchanged. Higher ISO does not collect more shadow light; do not "
            "expect the same shadow improvement as longer exposures.");
    if (!settings.enabled)
        return {images[reference], report};
    auto merged = std::make_shared<Image>(w, h);
    const auto to_working = sensor_matrix(*frames[reference], false);
    std::atomic<std::size_t> rescued{}, rejected{}, fallback{}, all_clipped{}, guarded{};
    cv::parallel_for_(cv::Range(0, h), [&](const cv::Range &rows) {
        std::size_t local_rescued = 0, local_rejected = 0, local_fallback = 0, local_clipped = 0,
                    local_guarded = 0;
        for (int y = rows.start; y < rows.end; ++y) {
            check_cancelled(cancel);
            for (int x = 0; x < w; ++x) {
                std::array<Rgb, 9> values{};
                std::array<float, 9> weights{};
                int anchor = reference, best = reference, shortest = reference, dark = -1;
                bool reference_clipped = false;
                float best_weight = -1;
                for (std::size_t i = 0; i < count; ++i) {
                    const auto &s = sources[i];
                    const double sx = x + s.dx, sy = y + s.dy;
                    if (sx < 0 || sy < 0 || sx > w - 1 || sy > h - 1)
                        continue;
                    const auto pixel = sample(*s.image, sx, sy, s.matrix);
                    const float peak = std::max({pixel[0], pixel[1], pixel[2]});
                    const float raw_peak = raw_peak_at(s, sx, sy);
                    const float headroom = 1 - smooth(.90f, .98f, raw_peak);
                    local_guarded += headroom == 0 && quality(pixel) > 0;
                    if (int(i) == reference)
                        reference_clipped = peak >= .98f || raw_peak >= .98f;
                    if (peak < .7f && raw_peak < .98f && (dark < 0 || s.exposure > sources[dark].exposure))
                        dark = int(i);
                    weights[i] = quality(pixel) * headroom;
                    for (int c = 0; c < 3; ++c)
                        values[i][c] = float(pixel[c] / s.exposure);
                    if (weights[i] > best_weight) {
                        best_weight = weights[i];
                        best = int(i);
                    }
                    if (s.exposure < sources[shortest].exposure)
                        shortest = int(i);
                }
                if (weights[reference] < .05f)
                    anchor = best;
                Rgb sum{};
                float total = 0;
                bool ghost = false;
                for (std::size_t i = 0; i < count; ++i)
                    if (weights[i] > 0) {
                        float weight = weights[i];
                        if (settings.deghost > 0 && int(i) != anchor) {
                            float diff = 0, level = .01f;
                            for (int c = 0; c < 3; ++c) {
                                diff = std::max(diff, std::abs(values[i][c] - values[anchor][c]));
                                level = std::max(level, std::abs(values[anchor][c]));
                            }
                            const float threshold = std::lerp(.6f, .08f, settings.deghost);
                            const float gate = 1 - smooth(threshold, threshold * 2, diff / (level + .01f));
                            weight *= gate;
                            ghost |= gate < .5f;
                        }
                        for (int c = 0; c < 3; ++c)
                            sum[c] += values[i][c] * weight;
                        total += weight;
                    }
                if (total > 1e-8f) {
                    for (float &c : sum)
                        c /= total;
                    local_rescued += reference_clipped;
                } else {
                    sum = values[dark >= 0 ? dark : shortest];
                    ++local_fallback;
                    local_clipped += dark < 0;
                }
                local_rejected += ghost;
                merged->pixels[std::size_t(y) * w + x] = convert_pixel(to_working, sum);
            }
        }
        rescued += local_rescued;
        rejected += local_rejected;
        fallback += local_fallback;
        all_clipped += local_clipped;
        guarded += local_guarded;
    });
    check_cancelled(cancel);
    report["reference_clipped_pixels_replaced"] = rescued.load();
    report["consistency_rejected_pixels"] = rejected.load();
    report["no_reliable_exposure_pixels"] = fallback.load();
    report["all_near_clipping_pixels"] = all_clipped.load();
    report["raw_clipping_guard_rejections"] = guarded.load();
    report["raw_clipping_guard"] =
        "7x7 original CFA neighborhood, per-channel sensor white; confidence fades at 90..98%";
    if (all_clipped.load() > 0)
        report["warnings"].push_back("Some pixels are near clipping in every available exposure; their "
                                     "missing highlight data cannot be recovered.");
    report["scale"] = "Scene-linear radiance at the reference exposure; no tone mapping or auto brightness";
    return {merged, report};
}
}
