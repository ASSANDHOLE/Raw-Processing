#include "rawdev/auto_estimate.hpp"
#include "rawdev/reconstruction.hpp"
#include <algorithm>
#include <cmath>
#include <limits>
#include <numeric>
#include <tuple>
#include <string_view>

namespace rawdev {
namespace {
double quantile(std::vector<double> values, double p) {
    if (values.empty())
        return 0;
    const auto index = size_t(std::lround((values.size() - 1) * p));
    std::nth_element(values.begin(), values.begin() + index, values.end());
    return values[index];
}
double yOf(const Rgb &v) {
    return .2627 * v[0] + .678 * v[1] + .0593 * v[2];
}
double stableY(const Rgb &v) {
    return 2 * std::sqrt(std::max(0., yOf(v)) + .004);
}
double chroma(const Rgb &v, int c) {
    const double y = yOf(v);
    return (v[c] - y) / (.06 + std::abs(y));
}
Rgb cell(const RawFrame &f, int x, int y) {
    Rgb cam{};
    for (int dy = 0; dy < 2; ++dy)
        for (int dx = 0; dx < 2; ++dx) {
            const auto c = f.cfa[(y + dy) & 1][(x + dx) & 1];
            cam[c] += f.mosaic[size_t(y + dy) * f.width + x + dx] * (c == 1 ? .5f : 1.f);
        }
    for (auto &v : cam)
        v *= f.reconstruction_scale / 65535.f;
    return srgb_to_rec2020(transform(f.camera_to_srgb, cam));
}
struct NoiseSample {
    unsigned iso;
    std::array<float, 3> a, b;
};
struct NoiseCamera {
    std::string_view model, maker, display;
    size_t start, count;
};
#include "noise_profiles.inc"
struct Profile {
    std::array<double, 3> a, b;
    std::string camera;
};
std::string cameraKey(std::string_view text) {
    std::string key;
    for (char c : text) {
        if (c >= 'a' && c <= 'z')
            c = char(c - 'a' + 'A');
        if ((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9'))
            key += c;
    }
    return key;
}
const NoiseCamera *findCamera(std::string_view model, std::string_view maker) {
    auto it = std::lower_bound(std::begin(noiseCameras), std::end(noiseCameras), model,
                               [](const auto &c, auto key) { return c.model < key; });
    if (it == std::end(noiseCameras) || it->model != model)
        return nullptr;
    // The generated keys are unique. Accept missing maker metadata, never a conflicting make.
    if (!maker.empty() && maker != it->maker && !(maker == "RICOH" && it->maker == "PENTAX"))
        return nullptr;
    return it;
}
std::optional<Profile> profileFor(const RawFrame &f) {
    const double iso = f.metadata.value("iso", 0.);
    if (!std::isfinite(iso) || iso <= 0)
        return {};
    auto maker = cameraKey(f.metadata.value("camera_make", std::string{}));
    const auto model = cameraKey(f.metadata.value("camera_model", std::string{}));
    if (maker == "NIKONCORPORATION") maker = "NIKON";
    if (maker == "OLYMPUSIMAGINGCORP" || maker == "OLYMPUSCORPORATION") maker = "OLYMPUS";
    if (maker == "OMDIGITAL" || maker == "OMDIGITALSOLUTIONS") maker = "OMSYSTEM";
    if (maker == "RICOHIMAGINGCOMPANYLTD") maker = "RICOH";
    if (maker == "PENTAXRICOHIMAGING") maker = "PENTAX";
    const auto *camera = findCamera(model, maker);
    if (!camera && !maker.empty() && model.starts_with(maker))
        camera = findCamera(std::string_view(model).substr(maker.size()), maker);
    if (!camera && maker == "RICOH" && model.starts_with("PENTAX"))
        camera = findCamera(std::string_view(model).substr(6), maker);
    if (!camera)
        return {};
    const auto first = noiseSamples + camera->start, end = first + camera->count;
    if (iso < first->iso || iso > end[-1].iso)
        return {};
    const auto hi = std::lower_bound(first, end, iso, [](const auto &p, double value) { return p.iso < value; });
    const auto lo = hi->iso == iso ? hi : hi - 1;
    const double t = lo == hi ? 0 : std::log(iso / lo->iso) / std::log(double(hi->iso) / lo->iso);
    Profile out{{}, {}, std::string(camera->display)};
    for (int c = 0; c < 3; ++c) {
        out.a[c] = std::lerp(double(lo->a[c]), double(hi->a[c]), t);
        out.b[c] = std::lerp(double(lo->b[c]), double(hi->b[c]), t);
    }
    return out;
}
struct Site {
    int x, y;
    double light, texture, color, usable_fraction;
};
std::vector<Site> sites(const RawFrame &f, int side, const CancelCheck &cancel) {
    const auto whites = prepared_phase_whites(f);
    std::vector<Site> out;
    for (int iy = 0; iy < 7; ++iy)
        for (int ix = 0; ix < 9; ++ix) {
            check_cancelled(cancel);
            const int x0 = ((f.width - side) * ix / 8) & ~1, y0 = ((f.height - side) * iy / 6) & ~1;
            if (std::any_of(out.begin(), out.end(), [&](auto &s) { return s.x == x0 && s.y == y0; }))
                continue;
            std::vector<double> light, detail, color;
            int usable = 0;
            for (int y = y0 + 8; y < y0 + side - 8; y += 8)
                for (int x = x0 + 8; x < x0 + side - 8; x += 8) {
                    const auto p = cell(f, x, y), q = cell(f, x + 6, y), r = cell(f, x, y + 6);
                    int channelsWithSignal = 0, channelsBelowClip = 0;
                    for (int dy = 0; dy < 2; ++dy)
                        for (int dx = 0; dx < 2; ++dx) {
                            const float value =
                                f.mosaic[size_t(y + dy) * f.width + x + dx] / whites[2 * dy + dx];
                            channelsWithSignal += value > .0001f;
                            channelsBelowClip += value < .97f;
                        }
                    usable += channelsWithSignal >= 2 && channelsBelowClip >= 2;
                    light.push_back(yOf(p));
                    detail.push_back(std::hypot(stableY(q) - stableY(p), stableY(r) - stableY(p)));
                    color.push_back(
                        std::max(std::hypot(chroma(q, 0) - chroma(p, 0), chroma(q, 2) - chroma(p, 2)),
                                 std::hypot(chroma(r, 0) - chroma(p, 0), chroma(r, 2) - chroma(p, 2))));
                }
            out.push_back({x0, y0, quantile(light, .5), quantile(detail, .80), quantile(color, .90),
                           double(usable) / light.size()});
        }
    return out;
}
struct Sample {
    std::string role;
    Site site;
    RawFrame raw;
};
std::vector<Sample> selectCrops(const RawFrame &f, int side, const std::vector<Site> &all) {
    std::vector<Sample> out;
    const auto pick = [&](const char *name, auto rank) {
        const Site *best = nullptr;
        double score = -1e30;
        for (const auto &s : all) {
            if (std::any_of(out.begin(), out.end(), [&](auto &p) {
                    return std::abs(s.x - p.site.x) < side && std::abs(s.y - p.site.y) < side;
                }))
                continue;
            const double v = rank(s) - (s.light < .002 || s.usable_fraction < .4 ? 1000. : 0.);
            if (v > score) {
                best = &s;
                score = v;
            }
        }
        if (!best)
            return;
        RawFrame tile;
        tile.width = tile.height = side;
        tile.reconstruction_scale = f.reconstruction_scale;
        tile.camera_to_srgb = f.camera_to_srgb;
        tile.sensor_clip = f.sensor_clip;
        tile.metadata["sensor_white_by_phase"] = prepared_phase_whites(f);
        for (int y = 0; y < 2; ++y)
            for (int x = 0; x < 2; ++x)
                tile.cfa[y][x] = f.cfa[y][x];
        tile.mosaic.resize(size_t(side) * side);
        for (int y = 0; y < side; ++y)
            std::copy_n(&f.mosaic[size_t(best->y + y) * f.width + best->x], side, &tile.mosaic[y * side]);
        out.push_back({name, *best, std::move(tile)});
    };
    pick("Smooth",
         [](auto &s) { return -s.texture - .08 * std::abs(std::log2(std::max(.002, s.light) / .12)); });
    pick("Shadow",
         [](auto &s) { return -s.texture - .07 * std::abs(std::log2(std::max(.002, s.light) / .028)); });
    pick("Fine detail", [](auto &s) { return s.texture; });
    pick("Color boundary", [](auto &s) { return s.color; });
    return out;
}
void measureNoise(const RawFrame &frame, const std::vector<Site> &sites, int side, EstimateResult &result) {
    auto sorted = sites;
    std::sort(sorted.begin(), sorted.end(), [](auto &a, auto &b) { return a.texture < b.texture; });
    const auto prof = profileFor(frame);
    std::array<std::vector<double>, 4> measured, ratios;
    const auto phaseWhite = prepared_phase_whites(frame);
    size_t usable = 0;
    for (const auto &s : sorted) {
        if (s.light < .003 || s.light > .85 || s.usable_fraction < .65)
            continue;
        for (int y = s.y + 4; y < s.y + side - 4; y += 8)
            for (int x = s.x + 4; x < s.x + side - 4; x += 8)
                for (int dy = 0; dy < 2; ++dy)
                    for (int dx = 0; dx < 2; ++dx) {
                        const int c = frame.cfa[dy][dx], phase = 2 * dy + dx;
                        const double clip = phaseWhite[phase];
                        const auto *p = &frame.mosaic[size_t(y + dy) * frame.width + x + dx];
                        const double a = p[0] / clip, b = p[2] / clip, d = p[2 * frame.width] / clip,
                                     e = p[2 * frame.width + 2] / clip;
                        const auto signal = (a + b + d + e) * .25;
                        if (std::min({a, b, d, e}) <= .0001 || std::max({a, b, d, e}) >= .95)
                            continue;
                        const double residual = std::abs(a - b - d + e) * .5;
                        measured[phase].push_back(residual * std::sqrt(.044 / (signal + .004)));
                        if (prof) {
                            const double variance = prof->a[c] * signal + prof->b[c];
                            if (variance > 0)
                                ratios[phase].push_back(residual / std::sqrt(variance));
                        }
                    }
        if (++usable >= 12)
            break;
    }
    std::vector<double> sigmas, match, prior;
    for (int k = 0; k < 4; ++k)
        if (measured[k].size() >= 32) {
            sigmas.push_back(quantile(measured[k], .5) / .67448975);
            if (prof && ratios[k].size() >= 32) {
                match.push_back(quantile(ratios[k], .5) / .67448975);
                const int c = frame.cfa[k / 2][k % 2];
                prior.push_back(std::sqrt(std::max(0., prof->a[c] * .04 + prof->b[c])));
            }
        }
    result.measured_sigma = quantile(sigmas, .5);
    result.used_sigma = result.measured_sigma;
    result.profile_ratio = quantile(match, .5);
    result.noise_source = sigmas.empty() ? "Insufficient usable flat samples" : "Measured from Bayer phases";
    // Imported curves were fitted to linear RGB. Treat them as priors only if the
    // independently measured, black-subtracted, sensor-white-normalized phases agree.
    if (prof && match.size() == 4) {
        const auto [lo, hi] = std::minmax_element(match.begin(), match.end());
        if (*lo >= .5 && *hi <= 2.) {
            result.used_sigma = .75 * result.measured_sigma + .25 * quantile(prior, .5);
            result.noise_source = prof->camera + " ISO profile + measured Bayer residuals";
        } else
            result.noise_source = "Measured Bayer residuals (" + prof->camera + " profile disagreed)";
    }
}

struct Metrics {
    double lnoise{}, cnoise{}, loss{}, colorError{};
};
Metrics metrics(const Image &im, const RawFrame &raw) {
    Metrics m;
    int n = 0, edges = 0;
    const int w = im.width, rim = std::min(32, w / 4);
    double edgeWeight = 0;
    for (int y = rim; y < im.height - rim; y += 2)
        for (int x = rim; x < w - rim; x += 2) {
            const int i = y * w + x;
            const auto &p = im.pixels[i];
            double l = 0, r = 0, b = 0;
            for (int d : {-1, 1, -w, w})
                l += stableY(im.pixels[i + d]) * .25;
            for (int d : {-4, 4, -4 * w, 4 * w}) {
                r += chroma(im.pixels[i + d], 0) * .25;
                b += chroma(im.pixels[i + d], 2) * .25;
            }
            m.lnoise += std::min(.3, std::abs(stableY(p) - l));
            m.cnoise += std::min(.5, std::hypot(chroma(p, 0) - r, chroma(p, 2) - b));
            ++n;
            if ((x - rim) % 4 || (y - rim) % 4)
                continue;
            // Average both the reconstruction and the measured CFA over the same cells.
            // Use a wider derivative so interpolation noise cannot masquerade as edge contrast.
            const auto avg = [&](int at) {
                Rgb v{};
                for (int d : {0, 1, w, w + 1})
                    for (int c = 0; c < 3; ++c)
                        v[c] += .25f * im.pixels[at + d][c];
                return v;
            };
            const auto rx = cell(raw, x + 4, y), lx = cell(raw, x - 4, y), uy = cell(raw, x, y - 4),
                       dy = cell(raw, x, y + 4);
            const auto ox = avg(i + 4), ax = avg(i - 4), oy = avg(i + 4 * w), ay = avg(i - 4 * w);
            const double gx = stableY(rx) - stableY(lx), gy = stableY(dy) - stableY(uy),
                         g = std::hypot(gx, gy);
            if (g > .025) {
                const double projected =
                    ((stableY(ox) - stableY(ax)) * gx + (stableY(oy) - stableY(ay)) * gy) / g;
                m.loss += std::abs(g - projected);
                edgeWeight += g;
            }
            for (int c : {0, 2}) {
                m.colorError +=
                    std::min(.5, std::abs((chroma(ox, c) - chroma(ax, c)) - (chroma(rx, c) - chroma(lx, c))));
                m.colorError +=
                    std::min(.5, std::abs((chroma(oy, c) - chroma(ay, c)) - (chroma(dy, c) - chroma(uy, c))));
            }
            ++edges;
        }
    m.lnoise /= std::max(n, 1);
    m.cnoise /= std::max(n, 1);
    m.loss /= std::max(.01, edgeWeight);
    m.colorError /= std::max(1, 4 * edges);
    return m;
}
struct Scores {
    double noise{}, structure{}, total{};
};
using Batch = std::vector<Image>;
std::vector<Metrics> assess(const Batch &batch, const std::vector<Sample> &crops) {
    std::vector<Metrics> m;
    for (size_t i = 0; i < batch.size(); ++i)
        m.push_back(metrics(batch[i], crops[i].raw));
    return m;
}
Scores score(const std::vector<Metrics> &m, const std::vector<Metrics> &ref, EstimatePreference pref) {
    const double lTarget = pref == EstimatePreference::Texture ? .94 : .77;
    const double cTarget = pref == EstimatePreference::Clean     ? .30
                           : pref == EstimatePreference::Texture ? .70
                                                                 : .50;
    Scores s;
    for (size_t i = 0; i < m.size(); ++i) {
        if (i < 2) {
            s.noise += std::max(0., m[i].lnoise / std::max(.006, ref[i].lnoise * lTarget) - 1.);
            s.noise += std::max(0., m[i].cnoise / std::max(.012, ref[i].cnoise * cTarget) - 1.);
        }
        const double w = i < 2 ? .12 : 1.;
        s.structure += w * (2.5 * m[i].loss + 2 * m[i].colorError);
    }
    s.total = s.structure + .65 * s.noise;
    return s;
}

void grade(const RawFrame &f, const EstimateOptions &o, EstimateResult &res, const CancelCheck &cancel) {
    auto &e = res.edits;
    struct Neutral {
        Rgb sum{};
        int n{};
    };
    std::array<Neutral, 48> areas{};
    const auto phaseWhite = prepared_phase_whites(f);
    std::vector<Rgb> scene;
    const int step = 2 * std::max(1, std::max(f.width, f.height) / 384);
    for (int y = 0; y < f.height - 1; y += step) {
        check_cancelled(cancel);
        for (int x = 0; x < f.width - 1; x += step) {
            const auto rgb = cell(f, x, y);
            scene.push_back(rgb);
            const double l = yOf(rgb);
            const auto [low, high] = std::minmax_element(rgb.begin(), rgb.end());
            if (l < .045 || l > .7 || *low < .01 || *high - *low > .14 * l)
                continue;
            bool clipped = false;
            for (int dy = 0; dy < 2; ++dy)
                for (int dx = 0; dx < 2; ++dx) {
                    const float white = phaseWhite[2 * dy + dx];
                    clipped |= f.mosaic[size_t(y + dy) * f.width + x + dx] >= .96f * white;
                }
            if (clipped)
                continue;
            auto &a = areas[(6 * y / f.height) * 8 + 8 * x / f.width];
            ++a.n;
            for (int c = 0; c < 3; ++c)
                a.sum[c] += rgb[c];
        }
    }
    if (o.white_balance) {
        std::vector<double> red, blue, levels;
        std::array<bool, 4> quadrants{};
        for (int i = 0; i < 48; ++i)
            if (areas[i].n >= 8) {
                Rgb mean = areas[i].sum;
                for (auto &v : mean)
                    v /= areas[i].n;
                try {
                    auto gains = neutral_white_balance(mean, f);
                    levels.push_back(yOf(mean));
                    red.push_back(std::log2(gains[0]));
                    blue.push_back(std::log2(gains[2]));
                    quadrants[(i % 8 >= 4) + 2 * (i / 8 >= 3)] = true;
                } catch (const std::invalid_argument &) {
                }
            }
        if (red.size() >= 4 && std::count(quadrants.begin(), quadrants.end(), true) >= 3 &&
            quantile(levels, .9) > 1.4 * quantile(levels, .1) &&
            quantile(red, .9) - quantile(red, .1) < .08 && quantile(blue, .9) - quantile(blue, .1) < .08) {
            e.white_balance = {};
            e.white_balance.neutral_gains = {float(std::exp2(std::clamp(quantile(red, .5), -.15, .15))), 1,
                                             float(std::exp2(std::clamp(quantile(blue, .5), -.15, .15)))};
            res.wb_reason = "Small neutral correction from " + std::to_string(red.size()) + " agreeing areas";
        } else
            res.wb_reason = "Kept current white balance; near-neutral areas lacked agreement or coverage";
    } else
        res.wb_reason = "Current white balance locked";
    const auto matrix = white_balance_matrix(e.white_balance, f);
    std::vector<double> yvals, saturation;
    for (const auto &in : scene) {
        const auto rgb = transform(matrix, in);
        yvals.push_back(std::max(0., yOf(rgb)));
        const auto [lo, hi] = std::minmax_element(rgb.begin(), rgb.end());
        if (*hi > .025)
            saturation.push_back((*hi - *lo) / *hi);
    }
    constexpr double floor = 1e-6;
    res.percentile = .90;
    res.exposure_anchor = quantile(yvals, res.percentile);
    const bool dark = quantile(yvals, .5) < .025 && res.exposure_anchor < .15;
    const auto roundEV = [](double ev) { return std::round(ev * 20.) / 20.; };
    res.shared_ev =
        roundEV(std::clamp(std::log2(.50 / std::max(res.exposure_anchor, floor)), -2.5, dark ? .5 : 2.5));
    res.p97_after_shared = quantile(yvals, .97) * std::exp2(res.shared_ev);
    const double tail = std::clamp(std::log2(std::max(res.p97_after_shared, floor)), 0., .35);
    const double sdrEV = roundEV(std::max(-2.5, res.shared_ev - tail));
    res.sdr_trim = res.shared_ev - sdrEV;
    if (o.exposure) {
        e.grade.exposure_enabled = true;
        e.grade.exposure = float(o.hdr ? res.shared_ev : sdrEV);
        e.output_rolloff = true;
        res.exposure_reason = dark ? "Low-key guard active; upward correction limited to 0.50 EV"
                                   : "Shared diffuse exposure targets 0.50 at P90";
    } else {
        res.exposure_reason = "Current exposure and output curve locked";
    }
    if (o.punchier) {
        e.grade.contrast_enabled = e.grade.color_enabled = true;
        e.grade.contrast = quantile(yvals, .9) < 6 * std::max(.002, quantile(yvals, .1)) ? .075f : .035f;
        const double sat = quantile(saturation, .75);
        e.grade.vibrance = sat < .20 ? .12f : sat < .50 ? .06f : 0.f;
        e.grade.saturation = 1.f;
    }
    // Estimate output headroom after the proposed global grade. Local masks, crop,
    // and spatial effects are deliberately outside this full-RAW sampling pass.
    for (auto &p : scene)
        p = transform(matrix, p);
    grade_samples(scene, e.grade);
    for (auto rgb : scene) {
        if (!o.hdr)
            rgb = rec2020_to_srgb(rgb);
        for (int c = 0; c < 3; ++c)
            if (rgb[c] > 1)
                res.above_white[c] += 100. / scene.size();
        if (o.hdr && o.headroom > 0 && *std::max_element(rgb.begin(), rgb.end()) > o.headroom)
            res.above_peak += 100. / scene.size();
    }
}
Image thumbnail(const Image &in, int flip) {
    const int rim = std::min(32, in.width / 4);
    const int side = in.width - 2 * rim;
    Image out(side, side);
    for (int y = 0; y < side; ++y)
        for (int x = 0; x < side; ++x) {
            const auto p = display_to_sensor({x + .5, y + .5}, side, side, flip);
            out.pixels[y * side + x] = in.pixels[(rim + int(p.y)) * in.width + rim + int(p.x)];
        }
    return out;
}
} // namespace

EstimateResult estimate_raw(const RawFrame &frame, const Edits &initial, const EstimateOptions &o,
                            const CancelCheck &cancel, const std::function<void(std::string)> &progress) {
    if (frame.layout != RawLayout::Bayer || frame.width < 64 || frame.height < 64 ||
        frame.mosaic.size() != pixel_count(frame.width, frame.height))
        throw std::invalid_argument("Auto Estimate needs a decoded single Bayer RAW.");
    validate_edits(initial, frame.width, frame.height);
    for (const auto &row : frame.cfa)
        for (auto c : row)
            if (c > 2 || !std::isfinite(frame.sensor_clip[c]) || frame.sensor_clip[c] <= 0)
                throw std::invalid_argument("Invalid camera calibration for Auto Estimate");
    const auto stage = [&](const std::string &s) {
        check_cancelled(cancel);
        if (progress)
            progress(s);
    };
    stage("Measuring Bayer noise and locating representative crops…");
    EstimateResult result;
    result.edits = initial;
    result.iso = int(std::lround(frame.metadata.value("iso", 0.)));
    const int side = std::min({160, frame.width & ~1, frame.height & ~1});
    auto locations = sites(frame, side, cancel);
    measureNoise(frame, locations, side, result);
    if (std::none_of(locations.begin(), locations.end(),
                     [](const Site &s) { return s.light > .001 && s.usable_fraction > .15; })) {
        result.detail_reason = "Insufficient usable exposure across the frame; kept current settings";
        result.wb_reason = result.exposure_reason = "Kept current settings";
        return result;
    }
    grade(frame, o, result, cancel);
    const auto crops = selectCrops(frame, side, locations);
    const auto fullVariance = estimate_cfa_variance(frame, cancel);
    const auto initialDetail = initial.active_raw_detail();
    using Levels = std::pair<float, float>;
    const Levels initialLevels{initial.raw_detail.rawnind_strength, initial.raw_detail.rawnind_color};
    using Key = std::tuple<std::string, float, Levels>;
    std::map<float, std::vector<std::shared_ptr<const RawNindBasis>>> bases;
    std::map<Key, Batch> cache;
    const auto reconstructCrops = [&](const std::string &algorithm, float pre,
                                      std::optional<Levels> requested = {}) -> const Batch & {
        const auto levels = algorithm == "rawnind" ? requested.value_or(initialLevels) : Levels{};
        const Key key{algorithm, pre, levels};
        if (auto it = cache.find(key); it != cache.end())
            return it->second;
        stage("Trying " + algorithm + " on native-resolution crops…");
        auto detail = initial.raw_detail;
        detail.mosaic_strength = pre;
        std::vector<std::shared_ptr<const RawNindBasis>> *basis = nullptr;
        if (algorithm == "rawnind") {
            detail.rawnind_strength = levels.first;
            detail.rawnind_color = levels.second;
            basis = &bases[pre];
            basis->resize(crops.size());
        }
        Batch batch;
        for (const auto &crop : crops) {
            check_cancelled(cancel);
            batch.push_back(reconstruct(crop.raw, algorithm, initial.highlights, detail, cancel,
                                        &fullVariance, basis ? &(*basis)[batch.size()] : nullptr));
        }
        return cache.emplace(key, std::move(batch)).first->second;
    };
    const auto develop = [&](const Batch &source, const NoiseReduction &noise) {
        Batch batch;
        for (const auto &im : source) {
            check_cancelled(cancel);
            batch.push_back(noise.active() ? apply_details(im, noise, {}, cancel) : im);
        }
        return batch;
    };
    const auto blend = [&](const Batch &a, const Batch &b, float threshold) {
        Batch batch;
        for (size_t i = 0; i < a.size(); ++i)
            batch.push_back(blend_demosaic(a[i], b[i], threshold, cancel));
        return batch;
    };
    const auto baseFor = [&](const Edits &e) {
        const auto &primary = reconstructCrops(e.primary_algorithm(), initialDetail.mosaic_strength);
        if (e.dual.enabled && e.dual.smooth_algorithm != e.primary_algorithm())
            return blend(primary, reconstructCrops(e.dual.smooth_algorithm, initialDetail.mosaic_strength),
                         e.dual.threshold);
        return Batch(primary);
    };
    auto before = develop(baseFor(initial), initial.noise);
    const auto reference = assess(
        reconstructCrops(initial.algorithm, o.bayer_cleanup ? 0.f : initialDetail.mosaic_strength), crops);
    double best = std::numeric_limits<double>::infinity();
    Batch after;
    const auto consider = [&](Scores s, const std::string &alg, float pre, const NoiseReduction &n,
                              const DualDemosaic &dual, Batch &output, std::optional<Levels> levels = {}) {
        ++result.recipes;
        // Prefer simpler recipes once residual grain and color have met their targets.
        if (!std::isfinite(s.total))
            throw std::runtime_error("Unable to score non-finite reconstruction metrics");
        const double cost = s.total + .025 * pre + (dual.enabled ? .018 : 0) +
                            (alg != initial.primary_algorithm() ? .01 : 0) +
                            (n.active() ? .011 * n.luminance + .004 * n.chroma + .005 * n.blotches : 0);
        if (cost >= best - 1e-7)
            return;
        best = cost;
        // Each winning recipe starts from the current edit so a previous candidate cannot leak settings.
        result.edits.algorithm = alg == "rawnind" ? initial.algorithm : alg;
        result.edits.raw_detail = initial.raw_detail;
        result.edits.raw_denoising = initial.raw_denoising;
        if (o.bayer_cleanup) {
            const bool model = alg == "rawnind";
            result.edits.raw_denoising.enabled = model || pre > 0;
            if (result.edits.raw_denoising.enabled) {
                result.edits.raw_denoising.model = model;
                result.edits.raw_detail.mosaic_strength = pre;
            }
            if (model && levels) {
                result.edits.raw_detail.rawnind_strength = levels->first;
                result.edits.raw_detail.rawnind_color = levels->second;
            }
        }
        result.edits.dual = dual;
        result.edits.noise = n;
        after = std::move(output);
    };
    if (initial.dual.enabled && (!o.reconstruction || o.allow_dual)) {
        Batch baseline = before;
        consider(score(assess(baseline, crops), reference, o.preference), initial.primary_algorithm(),
                 initialDetail.mosaic_strength, initial.noise, initial.dual, baseline);
    }
    const auto unique = [](auto &items, const auto &value) {
        if (std::find(items.begin(), items.end(), value) == items.end())
            items.push_back(value);
    };
    const bool lockedModel = !o.bayer_cleanup && initial.primary_algorithm() == "rawnind";
    std::vector<std::string> algorithms{lockedModel ? initial.primary_algorithm() : initial.algorithm};
    std::vector<float> strengths{initialDetail.mosaic_strength};
    if (o.reconstruction && !lockedModel) {
        for (const char *name : {"rcd", "vng4", "lmmse", "amaze"})
            unique(algorithms, std::string(name));
    }
    if (o.bayer_cleanup) {
        unique(strengths, 0.f);
        if (result.used_sigma > .0008 && crops.size() > 1)
            unique(strengths, .20f);
    }
    std::vector<NoiseReduction> filters{initial.noise};
    if (o.denoise) {
        if (initial.noise.active())
            unique(filters, NoiseReduction{});
        NoiseReduction gentle;
        gentle.enabled = true;
        gentle.method = NoiseMethod::Wavelet;
        gentle.luminance = .12f;
        gentle.chroma = .42f;
        gentle.detail = .65f;
        gentle.coarse = .35f;
        unique(filters, gentle);
        unique(filters, NoiseReduction::portrait());
        auto stronger = NoiseReduction::portrait();
        stronger.luminance = .40f;
        if (o.preference == EstimatePreference::Clean) {
            if (result.used_sigma > .0008)
                unique(filters, NoiseReduction::high_quality());
            auto colorOnly = NoiseReduction::portrait();
            colorOnly.luminance = 0;
            colorOnly.blotches = 1;
            unique(filters, colorOnly);
        }
        stronger.detail = .48f;
        unique(filters, stronger);
    }
    for (float pre : strengths) {
        for (const auto &n : filters) {
            std::vector<Scores> scores;
            for (const auto &alg : algorithms) {
                stage("Comparing " + alg + " and noise settings…");
                const auto &primary = reconstructCrops(alg, pre);
                const auto dual = o.reconstruction ? DualDemosaic{} : initial.dual;
                auto output =
                    develop(dual.enabled && dual.smooth_algorithm != alg
                                ? blend(primary, reconstructCrops(dual.smooth_algorithm, pre), dual.threshold)
                                : primary,
                            n);
                const auto s = score(assess(output, crops), reference, o.preference);
                scores.push_back(s);
                consider(s, alg, pre, n, dual, output);
            }
            if (!o.reconstruction || !o.allow_dual || crops.size() < 3)
                continue;
            const size_t d = std::min_element(scores.begin(), scores.end(),
                                              [](auto &a, auto &b) { return a.structure < b.structure; }) -
                             scores.begin();
            const size_t f = std::min_element(scores.begin(), scores.end(),
                                              [](auto &a, auto &b) { return a.noise < b.noise; }) -
                             scores.begin();
            if (d == f || scores[d].structure + .005 >= scores[f].structure ||
                scores[f].noise + .015 >= scores[d].noise)
                continue;
            const auto threshold = float(
                std::clamp(std::max(1.4 * reference.front().lnoise, 4. * result.used_sigma), .004, .12));
            ++result.dual_trials;
            const DualDemosaic dual{true, algorithms[f], threshold};
            auto output = develop(
                blend(reconstructCrops(algorithms[d], pre), reconstructCrops(algorithms[f], pre), threshold),
                n);
            consider(score(assess(output, crops), reference, o.preference), algorithms[d], pre, n, dual,
                     output);
        }
    }
    if (o.bayer_cleanup && algorithm_valid("rawnind")) {
        // Test the model even when the conventional demosaicer or post-RGB filter is locked.
        // The tiled GPU prediction is reused on each crop for all blend strengths.
        std::vector<Levels> candidates{initialLevels};
        for (float luma : {.50f, .70f, .85f}) {
            unique(candidates,
                   Levels{luma, initial.raw_denoising.separate_color ? initialLevels.second : luma});
        }
        const auto dual = o.reconstruction ? DualDemosaic{} : initial.dual;
        const float pre = initial.primary_algorithm() == "rawnind" ? initialDetail.mosaic_strength : 0.f;
        for (const auto &levels : candidates) {
            const Batch *primary{};
            try {
                primary = &reconstructCrops("rawnind", pre, levels);
            } catch (const Cancelled &) {
                throw;
            } catch (const std::runtime_error &error) {
                result.rawnind_error = error.what();
                break;
            }
            const auto composed =
                dual.enabled && dual.smooth_algorithm != "rawnind"
                    ? blend(*primary, reconstructCrops(dual.smooth_algorithm, pre), dual.threshold)
                    : *primary;
            for (const auto &filter : filters) {
                check_cancelled(cancel);
                auto output = develop(composed, filter);
                auto rank = score(assess(output, crops), reference, o.preference);
                ++result.rawnind_trials;
                consider(rank, "rawnind", pre, filter, dual, output, levels);
            }
        }
    }
    result.detail_reason =
        result.edits.dual.enabled
            ? "Dual base: detailed reconstruction on stronger edges, smoother reconstruction in flat areas"
            : "Single reconstruction selected by crop scores and a preference for simpler recipes";
    const auto oldMetrics = assess(before, crops), newMetrics = assess(after, crops);
    const auto count = std::min<size_t>(2, crops.size());
    for (size_t i = 0; i < count; ++i) {
        result.before_chroma += oldMetrics[i].cnoise / count;
        result.after_chroma += newMetrics[i].cnoise / count;
        result.before_grain += oldMetrics[i].lnoise / count;
        result.after_grain += newMetrics[i].lnoise / count;
    }
    const int flip = frame.metadata.value("orientation_libraw", 0);
    for (size_t i = 0; i < crops.size(); ++i)
        result.crops.push_back({crops[i].role, crops[i].site.x + side / 2, crops[i].site.y + side / 2,
                                thumbnail(before[i], flip), thumbnail(after[i], flip)});
    return result;
}
} // namespace rawdev
