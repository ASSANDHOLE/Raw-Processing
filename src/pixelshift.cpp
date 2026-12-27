// Native port of the image-only pixel-shift prototype. No camera APIs.
// MHC guide reconstruction reuses classical_demosaic.cpp and its retained
// Colour Demosaicing BSD-3-Clause notice in licenses/colour-demosaicing.txt.
#include "rawdev/pixelshift.hpp"
#include "classical_demosaic.hpp"
#include "rawdev/editor.hpp"
#include <algorithm>
#include <atomic>
#include <chrono>
#include <fstream>
#include <numeric>
#include <optional>
#include <opencv2/core.hpp>
#include <opencv2/imgproc.hpp>
#include <opencv2/video/tracking.hpp>
#include <set>
#include "platform/engine_files.hpp"

namespace rawdev {
namespace {
using Noise = std::array<std::array<float, 2>, 3>;
using Offset = PixelShiftPosition;
constexpr int phase[4][2]{{0, 0}, {-1, 0}, {-1, 1}, {0, 1}};
void progress(const PixelShiftProgress &p, const std::string &s) {
    if (p)
        p(s);
}
float smooth(float a, float b, float x) {
    const float t = std::clamp((x - a) / (b - a), 0.f, 1.f);
    return t * t * (3 - 2 * t);
}
double median(std::vector<double> v) {
    if (v.empty())
        return 0;
    auto m = v.begin() + v.size() / 2;
    std::nth_element(v.begin(), m, v.end());
    return *m;
}
double quantile(std::vector<double> v, double q) {
    if (v.empty())
        return 0;
    auto m = v.begin() + std::size_t(q * (v.size() - 1));
    std::nth_element(v.begin(), m, v.end());
    return *m;
}
float sample(const cv::Mat &m, double y, double x, int c = 0) {
    x = std::clamp(x, 0., double(m.cols - 1));
    y = std::clamp(y, 0., double(m.rows - 1));
    const int ix = int(x), iy = int(y), jx = std::min(ix + 1, m.cols - 1), jy = std::min(iy + 1, m.rows - 1),
              n = m.channels();
    const float fx = float(x - ix), fy = float(y - iy);
    return std::lerp(std::lerp(m.ptr<float>(iy)[ix * n + c], m.ptr<float>(iy)[jx * n + c], fx),
                     std::lerp(m.ptr<float>(jy)[ix * n + c], m.ptr<float>(jy)[jx * n + c], fx), fy);
}
cv::Mat blur(const cv::Mat &input, double sigma) {
    cv::Mat out;
    cv::GaussianBlur(input, out, {}, sigma, sigma, cv::BORDER_REFLECT_101);
    return out;
}
cv::Mat proxy(const cv::Mat &m, const RawFrame &frame) {
    const cv::Mat kernel = (cv::Mat_<float>(3, 3) << 1, 2, 1, 2, 4, 2, 1, 2, 1);
    std::vector<cv::Mat> channels;
    for (int c = 0; c < 3; ++c) {
        cv::Mat mask(m.size(), CV_32F), samples(m.size(), CV_32F), num, den;
        for (int y = 0; y < m.rows; ++y)
            for (int x = 0; x < m.cols; ++x) {
                const float a = frame.cfa[y & 1][x & 1] == unsigned(c) ? 1.f : 0.f;
                mask.at<float>(y, x) = a;
                samples.at<float>(y, x) = a * m.at<float>(y, x);
            }
        cv::filter2D(samples, num, -1, kernel, {-1, -1}, 0, cv::BORDER_REFLECT_101);
        cv::filter2D(mask, den, -1, kernel, {-1, -1}, 0, cv::BORDER_REFLECT_101);
        cv::divide(num, den, num);
        channels.push_back(blur(num, .8));
    }
    cv::Mat result;
    cv::merge(channels, result);
    return result;
}
cv::Mat guide(const cv::Mat &m, const RawFrame &frame) {
    RawFrame tile;
    tile.width = m.cols;
    tile.height = m.rows;
    std::copy(&frame.cfa[0][0], &frame.cfa[0][0] + 4, &tile.cfa[0][0]);
    tile.mosaic.assign(m.ptr<float>(), m.ptr<float>() + m.total());
    std::array<std::vector<float>, 3> planes;
    for (auto &plane : planes)
        plane.resize(m.total());
    classical_demosaic(tile, "mhc", planes);
    std::vector<cv::Mat> channels;
    for (auto &p : planes)
        channels.emplace_back(m.rows, m.cols, CV_32F, p.data());
    cv::Mat result;
    cv::merge(channels, result);
    return result;
}
float variance(const Noise &n, int c, float signal) {
    return std::max(n[c][0] * std::max(signal, 0.f) + n[c][1], 1e-10f);
}
void repair_negative(cv::Mat &m, const RawFrame &f, const Noise &noise) {
    for (int py = 0; py < 2; ++py)
        for (int px = 0; px < 2; ++px) {
            cv::Mat plane(m.rows / 2, m.cols / 2, CV_32F), med;
            for (int y = 0; y < plane.rows; ++y)
                for (int x = 0; x < plane.cols; ++x)
                    plane.at<float>(y, x) = m.at<float>(2 * y + py, 2 * x + px);
            cv::medianBlur(plane, med, 3);
            const int c = int(f.cfa[py][px]);
            for (int y = 0; y < plane.rows; ++y)
                for (int x = 0; x < plane.cols; ++x) {
                    auto &v = m.at<float>(2 * y + py, 2 * x + px);
                    const float center = med.at<float>(y, x);
                    if (v < 0 && v < center - 6 * std::sqrt(variance(noise, c, center)))
                        v = center;
                }
        }
}
// Interpolating cubic B-splines, mirror boundary, pole sqrt(3)-2. Prefilter
// each same-colour lattice; a >=24-native-pixel halo makes tile edge influence negligible.
void spline_line(std::vector<float> &line) {
    const int n = int(line.size());
    if (n < 2)
        return;
    constexpr double z = -.26794919243112270647;
    thread_local std::map<int, std::vector<double>> initials;
    auto &weights = initials[n];
    if (weights.empty()) {
        weights.resize(n);
        const double den = 1 - std::pow(z, 2 * n - 2);
        weights[0] = 1 / den;
        weights[n - 1] = std::pow(z, n - 1) / den;
        for (int i = 1; i < n - 1; ++i)
            weights[i] = (std::pow(z, i) + std::pow(z, 2 * n - 2 - i)) / den;
    }
    thread_local std::vector<double> a;
    a.resize(n);
    double first = 0;
    for (int i = 0; i < n; ++i) {
        a[i] = 6. * line[i];
        first += weights[i] * a[i];
    }
    a[0] = first;
    for (int i = 1; i < n; ++i)
        a[i] += z * a[i - 1];
    a[n - 1] = z / (z * z - 1) * (z * a[n - 2] + a[n - 1]);
    for (int i = n - 2; i >= 0; --i)
        a[i] = z * (a[i + 1] - a[i]);
    for (int i = 0; i < n; ++i)
        line[i] = float(a[i]);
}
cv::Mat spline_coefficients(const cv::Mat &input) {
    cv::Mat a = input.clone();
    const int channels = a.channels();
    std::vector<float> line(std::max(a.rows, a.cols));
    for (int y = 0; y < a.rows; ++y)
        for (int c = 0; c < channels; ++c) {
            line.resize(a.cols);
            for (int x = 0; x < a.cols; ++x)
                line[x] = a.ptr<float>(y)[x * channels + c];
            spline_line(line);
            for (int x = 0; x < a.cols; ++x)
                a.ptr<float>(y)[x * channels + c] = line[x];
        }
    for (int x = 0; x < a.cols; ++x)
        for (int c = 0; c < channels; ++c) {
            line.resize(a.rows);
            for (int y = 0; y < a.rows; ++y)
                line[y] = a.ptr<float>(y)[x * channels + c];
            spline_line(line);
            for (int y = 0; y < a.rows; ++y)
                a.ptr<float>(y)[x * channels + c] = line[y];
        }
    return a;
}
float cubic(const cv::Mat &a, double y, double x, int c = 0) {
    const int iy = int(std::floor(y)), ix = int(std::floor(x));
    const double ty = y - iy, tx = x - ix;
    const auto weights = [](double t) {
        const double a = 1 - t, t2 = t * t, t3 = t2 * t;
        return std::array<double, 4>{a * a * a / 6, (3 * t3 - 6 * t2 + 4) / 6,
                                     (-3 * t3 + 3 * t2 + 3 * t + 1) / 6, t3 / 6};
    };
    const auto wy = weights(ty), wx = weights(tx);
    double sum = 0;
    if (ix >= 1 && iy >= 1 && ix + 2 < a.cols && iy + 2 < a.rows) {
        const int stride = a.channels();
        for (int y0 = 0; y0 < 4; ++y0) {
            const auto *row = a.ptr<float>(iy + y0 - 1) + (ix - 1) * stride + c;
            sum += wy[y0] *
                   (wx[0] * row[0] + wx[1] * row[stride] + wx[2] * row[2 * stride] + wx[3] * row[3 * stride]);
        }
        return float(sum);
    }
    for (int dy = 0; dy < 4; ++dy) {
        const int yy = cv::borderInterpolate(iy + dy - 1, a.rows, cv::BORDER_REFLECT_101);
        for (int dx = 0; dx < 4; ++dx) {
            const int xx = cv::borderInterpolate(ix + dx - 1, a.cols, cv::BORDER_REFLECT_101);
            sum += wy[dy] * wx[dx] * a.ptr<float>(yy)[xx * a.channels() + c];
        }
    }
    return float(sum);
}
}

void validate_pixel_shift(const PixelShiftSettings &s, std::size_t count) {
    if (count && count != 4 && count != 16)
        throw std::invalid_argument("Select one complete four- or sixteen-frame pixel-shift group");
    if (s.scale != 1 && s.scale != 2)
        throw std::invalid_argument("Pixel-shift output must use native or 2x sampling");
    if (count == 4 && s.scale != 1)
        throw std::invalid_argument(
            "Four-shot pixel shift provides native-size full colour; 2x requires sixteen shots");
    if (s.reference < 0 || (count && std::size_t(s.reference) >= count))
        throw std::invalid_argument("Invalid pixel-shift reference");
    if (s.method != "cubic" && s.method != "adaptive" && s.method != "detail")
        throw std::invalid_argument("Unknown pixel-shift reconstruction method");
    for (float v : {s.motion, s.detail, s.chroma})
        if (!std::isfinite(v) || v < 0 || v > 1)
            throw std::invalid_argument("Pixel-shift controls must be between zero and one");
}
PixelShiftOrder order_pixel_shift_sources(const std::vector<std::filesystem::path> &paths,
                                          const PixelShiftCancel &cancel) {
    if (paths.size() != 4 && paths.size() != 16)
        throw std::invalid_argument("Select one complete four- or sixteen-frame group");
    validate_pixel_shift({}, paths.size());
    PixelShiftOrder result;
    std::map<int, std::size_t> indices;
    for (std::size_t i = 0; i < paths.size(); ++i) {
        check_cancelled(cancel);
        auto m = inspect_pixel_shift_source(paths[i]);
        if (m.at("count") != paths.size() || m.at("group") == 0)
            throw std::invalid_argument("Pixel-shift metadata does not describe this complete group: " +
                                        paths[i].filename().string());
        const int index = m.at("index");
        if (index < 1 || std::size_t(index) > paths.size() || !indices.emplace(index, i).second)
            throw std::invalid_argument("Missing or duplicated pixel-shift frame number");
        if (i && (m.at("group") != result.group.at("group") || m.at("prefix") != result.group.at("prefix") ||
                  m.at("camera_model") != result.group.at("camera_model") ||
                  m.at("camera_make") != result.group.at("camera_make") ||
                  m.at("body_serial") != result.group.at("body_serial")))
            throw std::invalid_argument("Selected RAWs belong to different pixel-shift groups or cameras");
        if (!i)
            result.group = m;
    }
    for (auto [index, i] : indices) {
        result.paths.push_back(paths[i]);
        result.input_indices.push_back(i);
    }
    return result;
}

struct PixelShiftData::Impl {
    MosaicStorage storage;
    std::vector<RawFrame> frames;
    std::vector<Offset> positions;
    std::array<std::vector<std::pair<double, double>>, 3> noise_samples;
    Noise noise{{{0, 1e-8f}, {0, 1e-8f}, {0, 1e-8f}}};
    int width{}, height{};
    std::size_t stride{};
    bool aligned{};
    void add(RawFrame f, std::size_t index) {
        if (f.metadata.is_null())
            f.metadata = nlohmann::json::object();
        if (!f.metadata.is_object())
            throw std::invalid_argument("Invalid RAW metadata object");
        if (index == 0) {
            width = f.width;
            height = f.height;
            stride = pixel_count(width, height);
        }
        if (f.width != width || f.height != height || width < 64 || height < 64 || (width & 1) ||
            (height & 1) || f.mosaic.size() != stride)
            throw std::invalid_argument(
                "Pixel-shift RAW dimensions must match and have an even Bayer layout");
        std::array<int, 3> counts{};
        for (const auto &row : f.cfa)
            for (unsigned c : row) {
                if (c > 2)
                    throw std::invalid_argument("Invalid pixel-shift CFA");
                ++counts[c];
            }
        if (counts != std::array<int, 3>{1, 2, 1} ||
            !((f.cfa[0][0] == 1 && f.cfa[1][1] == 1) || (f.cfa[0][1] == 1 && f.cfa[1][0] == 1)))
            throw std::invalid_argument("Pixel-shift reconstruction requires a Bayer CFA");
        for (const auto &row : f.camera_to_srgb)
            for (double value : row)
                if (!std::isfinite(value))
                    throw std::invalid_argument("Invalid pixel-shift camera matrix");
        auto referenceWB =
            f.metadata.value("white_balance_multipliers_green_reference", std::vector<float>{1, 1, 1, 1});
        const auto ownWB = referenceWB;
        double exposure = 1;
        if (index) {
            const auto &ref = frames.front();
            if (f.metadata.value("camera_model", std::string()) !=
                    ref.metadata.value("camera_model", std::string()) ||
                f.metadata.value("orientation_libraw", 0) != ref.metadata.value("orientation_libraw", 0) ||
                f.camera_to_srgb != ref.camera_to_srgb ||
                !std::equal(&f.cfa[0][0], &f.cfa[0][0] + 4, &ref.cfa[0][0]))
                throw std::invalid_argument(
                    "Pixel-shift sources must share camera, orientation, profile and CFA");
            referenceWB = ref.metadata.value("white_balance_multipliers_green_reference", referenceWB);
            if (f.metadata.contains("shutter_seconds")) {
                exposure = capture_exposure(ref) / capture_exposure(f);
                if (std::abs(std::log2(exposure)) > .1 ||
                    std::abs(std::log2(f.metadata.at("iso").get<double>() /
                                       ref.metadata.at("iso").get<double>())) > .01 ||
                    std::abs(std::log2(f.metadata.at("shutter_seconds").get<double>() /
                                       ref.metadata.at("shutter_seconds").get<double>())) > .01 ||
                    std::abs(f.metadata.value("focal_length_mm", 0.f) -
                             ref.metadata.value("focal_length_mm", 0.f)) > .05 ||
                    std::abs(f.metadata.value("aperture", 0.f) - ref.metadata.value("aperture", 0.f)) > .01)
                    throw std::invalid_argument("Pixel-shift inputs must use the same exposure, aperture and "
                                                "focal length; use bracket merge for exposure changes");
            }
        }
        std::array<float, 3> factors{};
        if (ownWB.size() < 3 || referenceWB.size() < 3 || !std::isfinite(f.reconstruction_scale) ||
            f.reconstruction_scale <= 0)
            throw std::invalid_argument("Invalid pixel-shift RAW normalization");
        for (int c = 0; c < 3; ++c) {
            if (!std::isfinite(ownWB[c]) || ownWB[c] <= 0 || !std::isfinite(referenceWB[c]) ||
                referenceWB[c] <= 0 || !std::isfinite(f.sensor_clip[c]) || f.sensor_clip[c] <= 0)
                throw std::invalid_argument("Invalid pixel-shift WB/white level");
            factors[c] = float(f.reconstruction_scale / 65535. * exposure * referenceWB[c] / ownWB[c]);
            f.sensor_clip[c] *= factors[c];
        }
        auto *dest = storage.data() + index * stride;
        for (int y = 0; y < height; ++y)
            for (int x = 0; x < width; ++x) {
                const auto i = std::size_t(y) * width + x;
                const unsigned c = f.cfa[y & 1][x & 1];
                if (c > 2 || !std::isfinite(f.mosaic[i]))
                    throw std::invalid_argument("Invalid pixel-shift CFA sample");
                dest[i] = f.mosaic[i] * factors[c];
            }
        f.mosaic.clear();
        f.mosaic.shrink_to_fit();
        f.reconstruction_scale = 65535;
        f.metadata["pixel_shift_normalization"] = {{"exposure_multiplier", exposure},
                                                   {"common_wb", referenceWB}};
        frames.push_back(std::move(f));
    }
    cv::Mat tile(std::size_t f, int x0, int y0, int w, int h) const {
        cv::Mat out(h, w, CV_32F);
        const auto *p = storage.data() + f * stride;
        for (int y = 0; y < h; ++y) {
            const int sy = cv::borderInterpolate(y0 + y, height, cv::BORDER_REFLECT_101);
            for (int x = 0; x < w; ++x)
                out.at<float>(y, x) =
                    p[std::size_t(sy) * width + cv::borderInterpolate(x0 + x, width, cv::BORDER_REFLECT_101)];
        }
        return out;
    }
    void fit_noise(const PixelShiftCancel &cancel) {
        for (std::size_t f = 0; f < frames.size(); f += 4)
            for (int gy = 1; gy <= 6; ++gy)
                for (int gx = 1; gx <= 8; ++gx) {
                    check_cancelled(cancel);
                    const int x0 = std::clamp(width * gx / 9 - 32, 0, width - 64) & ~1,
                              y0 = std::clamp(height * gy / 7 - 32, 0, height - 64) & ~1;
                    auto m = tile(f, x0, y0, 64, 64);
                    for (int py = 0; py < 2; ++py)
                        for (int px = 0; px < 2; ++px) {
                            cv::Mat plane(32, 32, CV_32F);
                            std::vector<double> values, differences;
                            for (int y = 0; y < 32; ++y)
                                for (int x = 0; x < 32; ++x) {
                                    const float v = m.at<float>(2 * y + py, 2 * x + px);
                                    plane.at<float>(y, x) = v;
                                    values.push_back(v);
                                }
                            for (int y = 1; y < 31; ++y)
                                for (int x = 1; x < 31; ++x) {
                                    differences.push_back(plane.at<float>(y - 1, x) -
                                                          2 * plane.at<float>(y, x) +
                                                          plane.at<float>(y + 1, x));
                                    differences.push_back(plane.at<float>(y, x - 1) -
                                                          2 * plane.at<float>(y, x) +
                                                          plane.at<float>(y, x + 1));
                                }
                            const double center = median(differences);
                            for (auto &v : differences)
                                v = std::abs(v - center);
                            const double sigma = median(differences) / (.67448975 * std::sqrt(6.)),
                                         level = median(values);
                            cv::Scalar mu, sd;
                            cv::meanStdDev(blur(plane, 2), mu, sd);
                            if (level > 0 && sd[0] < std::max(2 * sigma, .015 * level))
                                noise_samples[frames[f].cfa[py][px]].emplace_back(level, sigma * sigma);
                        }
                }
        for (int c = 0; c < 3; ++c) {
            auto rows = noise_samples[c];
            if (rows.empty()) {
                noise[c] = {1e-5f, 1e-7f};
                continue;
            }
            std::sort(rows.begin(), rows.end());
            std::vector<std::pair<double, double>> points;
            for (int b = 0; b < 8; ++b) {
                std::vector<double> x, y;
                for (std::size_t i = rows.size() * b / 8; i < rows.size() * (b + 1) / 8; ++i) {
                    x.push_back(rows[i].first);
                    y.push_back(rows[i].second);
                }
                if (!x.empty())
                    points.emplace_back(median(x), quantile(y, .4));
            }
            double sx = 0, sy = 0, sxx = 0, sxy = 0;
            for (auto [x, y] : points) {
                sx += x;
                sy += y;
                sxx += x * x;
                sxy += x * y;
            }
            const double n = double(points.size()), den = n * sxx - sx * sx;
            double a = den > 1e-20 ? (n * sxy - sx * sy) / den : 0, b = n ? (sy - a * sx) / n : 1e-7;
            if (a < 0) {
                a = 0;
                b = sy / n;
            }
            if (b < 0) {
                b = 0;
                a = sxx ? sxy / sxx : 0;
            }
            noise[c] = {float(std::max(0., a)), float(std::max(1e-8, b))};
        }
    }
};
PixelShiftData::PixelShiftData() : impl_(std::make_unique<Impl>()) {}
PixelShiftData::~PixelShiftData() = default;
std::size_t PixelShiftData::size() const {
    return impl_->frames.size();
}
const RawFrame &PixelShiftData::source(std::size_t i) const {
    return impl_->frames.at(i);
}
std::shared_ptr<PixelShiftData> PixelShiftData::load(const std::vector<std::filesystem::path> &paths,
                                                     const std::filesystem::path &cache,
                                                     const PixelShiftCancel &cancel,
                                                     const PixelShiftProgress &notify) {
    if (paths.size() != 4 && paths.size() != 16)
        throw std::invalid_argument("Select one complete four- or sixteen-frame group");
    validate_pixel_shift({}, paths.size());
    auto result = std::shared_ptr<PixelShiftData>(new PixelShiftData);
    for (std::size_t i = 0; i < paths.size(); ++i) {
        check_cancelled(cancel);
        progress(notify, "Decoding pixel-shift RAW " + std::to_string(i + 1) + "/" +
                             std::to_string(paths.size()) + "…");
        auto f = decode(paths[i], true);
        check_cancelled(cancel);
        const auto &group = f.metadata.at("pixel_shift_group");
        if (group.at("count") != paths.size() || group.at("index") != i + 1 || group.at("group") == 0 ||
            (i && (group.at("group") !=
                       result->impl_->frames.front().metadata.at("pixel_shift_group").at("group") ||
                   group.at("prefix") !=
                       result->impl_->frames.front().metadata.at("pixel_shift_group").at("prefix"))))
            throw std::invalid_argument("Pixel-shift RAWs must be a complete group in capture order");
        if (!i)
            result->impl_->storage.allocate(paths.size() * pixel_count(f.width, f.height), cache);
        result->impl_->add(std::move(f), i);
    }
    progress(notify, "Estimating pixel-shift sensor noise…");
    result->impl_->fit_noise(cancel);
    return result;
}
std::shared_ptr<PixelShiftData> PixelShiftData::from_frames(std::vector<RawFrame> frames) {
    if (frames.size() != 4 && frames.size() != 16)
        throw std::invalid_argument("Pixel-shift frame count must be four or sixteen");
    validate_pixel_shift({}, frames.size());
    auto result = std::shared_ptr<PixelShiftData>(new PixelShiftData);
    result->impl_->storage.allocate(frames.size() * pixel_count(frames[0].width, frames[0].height), {});
    for (std::size_t i = 0; i < frames.size(); ++i)
        result->impl_->add(std::move(frames[i]), i);
    result->impl_->fit_noise({});
    return result;
}
RawFrame PixelShiftData::canvas(int scale) const {
    PixelShiftSettings s;
    s.scale = scale;
    validate_pixel_shift(s, size());
    auto f = source(0);
    f.width *= scale;
    f.height *= scale;
    pixel_count(f.width, f.height);
    f.metadata["width"] = f.width;
    f.metadata["height"] = f.height;
    f.metadata["pixel_shift_sampling"] = {{"scale", scale},
                                          {"native_width", source(0).width},
                                          {"native_height", source(0).height},
                                          {"origin_x", 0},
                                          {"origin_y", 0},
                                          {"coordinate_reference", 0}};
    return f;
}
namespace {
// Rank windows across the whole reference, including the borders. Averaging the
// Bayer greens before scoring reduces the preference for noisy, blank surfaces.
// A corner response favors structure that constrains translation on both axes.
std::vector<cv::Rect> textured_windows(const cv::Mat &raw, const RawFrame &frame, int side,
                                       const PixelShiftCancel &cancel) {
    const int cell = side >= 128 ? 8 : 2;
    cv::Mat overview(raw.rows / cell, raw.cols / cell, CV_32F);
    for (int y = 0; y < overview.rows; ++y) {
        check_cancelled(cancel);
        auto *out = overview.ptr<float>(y);
        std::fill_n(out, overview.cols, 0.f);
        for (int dy = 0; dy < cell; ++dy) {
            const int sy = y * cell + dy;
            const auto *row = raw.ptr<float>(sy);
            const int green = frame.cfa[sy & 1][0] == 1 ? 0 : 1;
            for (int x = 0; x < overview.cols; ++x)
                for (int dx = green; dx < cell; dx += 2)
                    out[x] += row[x * cell + dx];
        }
    }
    overview *= 2.f / (cell * cell);
    cv::Mat corners, sums;
    cv::cornerMinEigenVal(overview, corners, 5);
    cv::integral(corners, sums, CV_64F);
    struct Candidate {
        cv::Rect area;
        double score;
    };
    std::vector<Candidate> candidates;
    const int step = (side / 2) & ~1;
    for (int y = 0;; y = std::min(y + step, raw.rows - side)) {
        check_cancelled(cancel);
        for (int x = 0;; x = std::min(x + step, raw.cols - side)) {
            const int x0 = x / cell, x1 = (x + side) / cell, y0 = y / cell, y1 = (y + side) / cell;
            const double score = sums.at<double>(y1, x1) - sums.at<double>(y0, x1) - sums.at<double>(y1, x0) +
                                 sums.at<double>(y0, x0);
            candidates.push_back({{x, y, side, side}, score});
            if (x + side == raw.cols)
                break;
        }
        if (y + side == raw.rows)
            break;
    }
    std::stable_sort(candidates.begin(), candidates.end(),
                     [](const Candidate &a, const Candidate &b) { return a.score > b.score; });
    std::vector<cv::Rect> regions;
    for (const auto &c : candidates) {
        if (c.score <= 0 || c.score < .01 * candidates.front().score)
            break;
        if (std::none_of(regions.begin(), regions.end(),
                         [&](const auto &r) { return !(r & c.area).empty(); }))
            regions.push_back(c.area);
        if (regions.size() == 10)
            break;
    }
    return regions;
}
}
std::vector<Offset> PixelShiftData::align(const PixelShiftCancel &cancel, const PixelShiftProgress &notify) {
    auto &p = *impl_;
    if (p.aligned)
        return p.positions;
    struct Patch {
        int x, y;
        cv::Mat green;
        double texture;
    };
    std::vector<Patch> patches;
    const int side =
        (std::min({384, p.width, p.height, std::max(64, std::min(p.width, p.height) / 2)}) / 2) * 2;
    const auto reference_patch = [&](int x, int y, int width) {
        cv::Mat g, lap;
        cv::extractChannel(proxy(p.tile(0, x, y, width, width), source(0)), g, 1);
        cv::Laplacian(g, lap, CV_32F);
        cv::Scalar mu, sd;
        cv::meanStdDev(lap, mu, sd);
        return Patch{x, y, std::move(g), sd[0]};
    };
    for (int gy = 1; gy <= 4; ++gy)
        for (int gx = 1; gx <= 5; ++gx) {
            check_cancelled(cancel);
            const int x = std::clamp(p.width * gx / 6 - side / 2, 0, p.width - side) & ~1,
                      y = std::clamp(p.height * gy / 5 - side / 2, 0, p.height - side) & ~1;
            patches.push_back(reference_patch(x, y, side));
        }
    std::sort(patches.begin(), patches.end(),
              [](const Patch &a, const Patch &b) { return a.texture > b.texture; });
    if (patches.size() > 7)
        patches.resize(7);
    const auto measure = [&](std::size_t f, const std::vector<Patch> &windows) -> Offset {
        std::vector<double> xs, ys, correlations;
        for (const auto &patch : windows) {
            if (patch.texture < 1e-6)
                continue;
            check_cancelled(cancel);
            cv::Mat moving;
            cv::extractChannel(
                proxy(p.tile(f, patch.x, patch.y, patch.green.cols, patch.green.rows), source(f)), moving, 1);
            cv::Mat hann;
            cv::createHanningWindow(hann, patch.green.size(), CV_32F);
            double response = 0;
            auto a = patch.green.clone(), b = moving.clone();
            const auto shift = cv::phaseCorrelate(a, b, hann, &response);
            if (!std::isfinite(shift.x) || !std::isfinite(shift.y) || std::abs(shift.x) > 32 ||
                std::abs(shift.y) > 32)
                continue;
            cv::Mat warp = (cv::Mat_<float>(2, 3) << 1, 0, float(shift.x), 0, 1, float(shift.y));
            try {
                const double corr = cv::findTransformECC(
                    patch.green, moving, warp, cv::MOTION_TRANSLATION,
                    {cv::TermCriteria::COUNT | cv::TermCriteria::EPS, 70, 1e-7}, cv::noArray(), 5);
                if (corr > .8 && std::abs(warp.at<float>(0, 2)) < 32 && std::abs(warp.at<float>(1, 2)) < 32) {
                    xs.push_back(warp.at<float>(0, 2));
                    ys.push_back(warp.at<float>(1, 2));
                    correlations.push_back(corr);
                }
            } catch (const cv::Exception &) {
            }
        }
        if (xs.empty())
            return {0, 0, 0, 0, false, 0};
        const double dx = median(xs), dy = median(ys);
        std::vector<double> deviations;
        for (std::size_t i = 0; i < xs.size(); ++i)
            deviations.push_back(std::hypot(xs[i] - dx, ys[i] - dy));
        const double spread = median(deviations);
        return {dy, dx, median(correlations), spread, xs.size() >= 2 && spread < .4, int(xs.size())};
    };
    std::vector<Offset> positions(size());
    positions[0].correlation = 1;
    std::optional<std::vector<Patch>> extra;
    for (std::size_t f = 1; f < size(); ++f) {
        check_cancelled(cancel);
        progress(notify, "Measuring actual pixel shift " + std::to_string(f + 1) + "/" +
                             std::to_string(size()) + "…");
        auto measured = measure(f, patches);
        // Retry a lack of evidence. A disagreement between measured regions
        // remains a reason to fall back, even if a textured subject looks sharp.
        if (measured.matched_patches < 2) {
            if (!extra) {
                extra.emplace();
                const int retrySide = std::max(64, (side / 2) & ~1);
                cv::Mat raw(p.height, p.width, CV_32F, p.storage.data());
                for (const auto &r : textured_windows(raw, source(0), retrySide, cancel))
                    extra->push_back(reference_patch(r.x, r.y, r.width));
            }
            auto retry = measure(f, *extra);
            if (retry.matched_patches >= measured.matched_patches) {
                if (measured.matched_patches &&
                    std::hypot(retry.dx - measured.dx, retry.dy - measured.dy) >= .4)
                    retry.reliable = false;
                measured = retry;
            }
            measured.texture_search = true;
        }
        positions[f] = measured;
    }
    check_cancelled(cancel);
    p.positions = positions;
    p.aligned = true;
    return positions;
}

namespace {
struct TileFrame {
    cv::Mat raw, repaired, proxy, headroom, aligned, confidence;
    std::array<cv::Mat, 4> splines;
};
cv::Mat headroom(const cv::Mat &raw, const RawFrame &f) {
    cv::Mat peak(raw.size(), CV_32F), maximum;
    for (int y = 0; y < raw.rows; ++y)
        for (int x = 0; x < raw.cols; ++x)
            peak.at<float>(y, x) = raw.at<float>(y, x) / f.sensor_clip[f.cfa[y & 1][x & 1]];
    cv::dilate(peak, maximum, cv::getStructuringElement(cv::MORPH_RECT, {7, 7}), {-1, -1}, 1,
               cv::BORDER_REFLECT_101);
    for (int y = 0; y < raw.rows; ++y)
        for (int x = 0; x < raw.cols; ++x)
            maximum.at<float>(y, x) = 1 - smooth(.90f, .98f, maximum.at<float>(y, x));
    return maximum;
}
cv::Mat align_tile(const cv::Mat &source, const Offset &p) {
    cv::Mat out, warp = (cv::Mat_<double>(2, 3) << 1, 0, p.dx, 0, 1, p.dy);
    cv::warpAffine(source, out, warp, source.size(), cv::INTER_LINEAR | cv::WARP_INVERSE_MAP,
                   cv::BORDER_REFLECT_101);
    return out;
}
cv::Mat align_headroom(const cv::Mat &source, const Offset &p) {
    cv::Mat out(source.size(), CV_32F);
    for (int y = 0; y < source.rows; ++y)
        for (int x = 0; x < source.cols; ++x) {
            const double sx = std::clamp(x + p.dx, 0., double(source.cols - 1)),
                         sy = std::clamp(y + p.dy, 0., double(source.rows - 1));
            const int x0 = int(std::floor(sx)), y0 = int(std::floor(sy)), x1 = int(std::ceil(sx)),
                      y1 = int(std::ceil(sy));
            out.at<float>(y, x) = std::min({source.at<float>(y0, x0), source.at<float>(y0, x1),
                                            source.at<float>(y1, x0), source.at<float>(y1, x1)});
        }
    return out;
}
std::pair<cv::Mat, cv::Mat> kernels(const cv::Mat &reference, const Noise &noise) {
    cv::Mat xx = cv::Mat::zeros(reference.size(), CV_32F), xy = xx.clone(), yy = xx.clone();
    for (int c = 0; c < 3; ++c) {
        cv::Mat channel, gx, gy;
        cv::extractChannel(reference, channel, c);
        channel = blur(channel, .7);
        cv::Sobel(channel, gx, CV_32F, 1, 0, 1, .5, 0, cv::BORDER_REFLECT_101);
        cv::Sobel(channel, gy, CV_32F, 0, 1, 1, .5, 0, cv::BORDER_REFLECT_101);
        for (int y = 0; y < reference.rows; ++y)
            for (int x = 0; x < reference.cols; ++x) {
                const float v = 3 * variance(noise, c, channel.at<float>(y, x)), a = gx.at<float>(y, x),
                            b = gy.at<float>(y, x);
                xx.at<float>(y, x) += a * a / v;
                xy.at<float>(y, x) += a * b / v;
                yy.at<float>(y, x) += b * b / v;
            }
    }
    xx = blur(xx, 1);
    xy = blur(xy, 1);
    yy = blur(yy, 1);
    cv::Mat precision(reference.size(), CV_32FC3), strength(reference.size(), CV_32F);
    for (int y = 0; y < reference.rows; ++y)
        for (int x = 0; x < reference.cols; ++x) {
            const float a = xx.at<float>(y, x), b = xy.at<float>(y, x), d = yy.at<float>(y, x);
            const float delta = std::hypot(a - d, 2 * b), majorEigen = (a + d + delta) * .5f,
                        minorEigen = (a + d - delta) * .5f;
            const float strong = 1 - std::exp(-std::max(majorEigen - .24f, 0.f) / .96f),
                        coherence = std::clamp((majorEigen - minorEigen) / (majorEigen + minorEigen + .24f),
                                               0.f, 1.f);
            const float normal = .7f * (1 - strong) + .27f * strong,
                        tangent = .7f * (1 - strong) + (.27f + .83f * coherence) * strong;
            const float theta = .5f * std::atan2(2 * b, a - d), co = std::cos(theta), si = std::sin(theta),
                        n = 1 / (normal * normal), t = 1 / (tangent * tangent);
            precision.at<cv::Vec3f>(y, x) = {co * co * n + si * si * t, co * si * (n - t),
                                             si * si * n + co * co * t};
            strength.at<float>(y, x) = strong;
        }
    return {precision, strength};
}
void chroma_cleanup(cv::Mat &rgb, float amount, int scale) {
    if (amount <= 0)
        return;
    const auto original = rgb.clone();
    cv::Mat lum(rgb.size(), CV_32F), norm(lum.size(), CV_32F), g(lum.size(), CV_32F);
    for (int y = 0; y < rgb.rows; ++y)
        for (int x = 0; x < rgb.cols; ++x) {
            const auto p = rgb.at<cv::Vec3f>(y, x);
            const float l = .2627f * p[0] + .6780f * p[1] + .0593f * p[2];
            lum.at<float>(y, x) = l;
            norm.at<float>(y, x) = std::abs(l) + .05f;
            g.at<float>(y, x) = std::asinh(l / .18f);
        }
    const double sigma = .9 * scale;
    const cv::Mat mean = blur(g, sigma), var = blur(g.mul(g), sigma) - mean.mul(mean);
    for (int c : {0, 2}) {
        cv::Mat channel;
        cv::extractChannel(rgb, channel, c);
        channel = (channel - lum) / norm;
        const cv::Mat meanC = blur(channel, sigma), cov = blur(g.mul(channel), sigma) - mean.mul(meanC);
        cv::Mat a = cov / (var + .01), b = meanC - a.mul(mean),
                result = lum + (blur(a, sigma).mul(g) + blur(b, sigma)).mul(norm);
        for (int y = 0; y < rgb.rows; ++y)
            for (int x = 0; x < rgb.cols; ++x)
                rgb.at<cv::Vec3f>(y, x)[c] =
                    std::lerp(original.at<cv::Vec3f>(y, x)[c], result.at<float>(y, x), amount);
    }
    for (int y = 0; y < rgb.rows; ++y)
        for (int x = 0; x < rgb.cols; ++x) {
            auto &p = rgb.at<cv::Vec3f>(y, x);
            p[1] = (lum.at<float>(y, x) - .2627f * p[0] - .0593f * p[2]) / .6780f;
        }
}
}
PixelShiftResult PixelShiftData::reconstruct(const PixelShiftSettings &settings,
                                             const PixelShiftCancel &cancel, const PixelShiftProgress &notify,
                                             const std::vector<Offset> *known, const Noise *providedNoise,
                                             std::array<int, 4> roi, int tileSide) {
    validate_pixel_shift(settings, size());
    check_cancelled(cancel);
    auto &data = *impl_;
    if (tileSide < 32 || tileSide > 512 || tileSide % 2)
        throw std::invalid_argument("Invalid pixel-shift tile size");
    const auto offsets = known ? *known : align(cancel, notify);
    if (offsets.size() != size())
        throw std::invalid_argument("Pixel-shift position count differs");
    double excursion = 0;
    for (const auto &p : offsets) {
        if (!std::isfinite(p.dx) || !std::isfinite(p.dy) || std::abs(p.dx) > 32 || std::abs(p.dy) > 32)
            throw std::invalid_argument("Invalid measured pixel-shift position");
        excursion = std::max({excursion, std::abs(p.dx), std::abs(p.dy)});
    }
    if (!offsets[settings.reference].reliable)
        throw std::invalid_argument(
            "Selected reference has weak image alignment; choose capture 1 or another reliable capture");
    if (std::hypot(offsets[0].dx, offsets[0].dy) > 1e-6)
        throw std::invalid_argument("Internal pixel-shift canvas must be anchored to the first source");
    const auto noise = providedNoise ? *providedNoise : data.noise;
    for (const auto &n : noise)
        if (!std::isfinite(n[0]) || !std::isfinite(n[1]) || n[0] < 0 || n[1] <= 0)
            throw std::invalid_argument("Invalid pixel-shift noise model");
    if (roi[2] == 0 && roi[3] == 0)
        roi = {0, 0, data.width, data.height};
    if (roi[0] < 0 || roi[1] < 0 || roi[2] < 1 || roi[3] < 1 || roi[0] + roi[2] > data.width ||
        roi[1] + roi[3] > data.height)
        throw std::invalid_argument("Invalid pixel-shift output region");
    const int scale = settings.scale, ow = roi[2] * scale, oh = roi[3] * scale;
    auto image = std::make_shared<Image>(ow, oh);
    const int halo = (32 + int(std::ceil(excursion)) + 1) & ~1, finishHalo = 8;
    std::atomic_uint64_t fallbackPixels{}, alternatePixels{}, clipPixels{}, unsupportedPixels{},
        borderPixels{};
    std::atomic_uint64_t rejectedNegative{};
    std::uint64_t unreliable = 0;
    for (const auto &p : offsets)
        unreliable += !p.reliable;
    const auto convert = [&](cv::Vec3f p) {
        const auto rgb = srgb_to_rec2020(transform(source(0).camera_to_srgb, {p[0], p[1], p[2]}));
        return cv::Vec3f(rgb[0], rgb[1], rgb[2]);
    };
    for (int row = 0; row < roi[3]; row += tileSide) {
        check_cancelled(cancel);
        progress(notify, "Reconstructing pixel shift · " + std::to_string(100 * row / roi[3]) + "% · " +
                             settings.method + "…");
        const int columns = (roi[2] + tileSide - 1) / tileSide;
        cv::parallel_for_(
            cv::Range(0, columns),
            [&](const cv::Range &range) {
                for (int col = range.start; col < range.end; ++col) {
                    std::uint64_t fallbackCount = 0, alternateCount = 0, clipCount = 0, unsupportedCount = 0,
                                  borderCount = 0, negativeCount = 0;
                    check_cancelled(cancel);
                    const int tx = col * tileSide, tw = std::min(tileSide, roi[2] - tx),
                              th = std::min(tileSide, roi[3] - row);
                    const int workX = roi[0] + tx - finishHalo, workY = roi[1] + row - finishHalo;
                    const int rawX = (workX - halo) & ~1, rawY = (workY - halo) & ~1;
                    const int rw = ((tw + 2 * finishHalo + 2 * halo + 2) / 2) * 2,
                              rh = ((th + 2 * finishHalo + 2 * halo + 2) / 2) * 2;
                    std::vector<TileFrame> frames(size());
                    const int reference = settings.reference;
                    for (std::size_t f = 0; f < size(); ++f) {
                        if (!settings.enabled && int(f) != reference)
                            continue;
                        check_cancelled(cancel);
                        auto &t = frames[f];
                        t.raw = data.tile(f, rawX, rawY, rw, rh);
                        t.repaired = t.raw.clone();
                        repair_negative(t.repaired, source(f), noise);
                        t.proxy = proxy(t.repaired, source(f));
                        t.aligned = align_tile(t.proxy, offsets[f]);
                        t.headroom = align_headroom(headroom(t.raw, source(f)), offsets[f]);
                        if (!offsets[f].reliable)
                            t.headroom.setTo(0);
                    }
                    auto referenceGuide =
                        align_tile(guide(frames[reference].repaired, source(reference)), offsets[reference]);
                    cv::Mat anchorProxy = frames[reference].aligned.clone(),
                            anchorGuide = referenceGuide.clone();
                    cv::Mat anchor(rh, rw, CV_8U, cv::Scalar(reference)),
                        best = frames[reference].headroom.clone();
                    std::vector<cv::Mat> otherGuides(size());
                    if (settings.enabled) {
                        // Original CFA headroom is resolved BEFORE consistency tests.
                        // A clipped reference must not reject valid alternate observations.
                        for (std::size_t f = 0; f < size(); ++f)
                            if (int(f) != reference && offsets[f].reliable) {
                                for (int y = 0; y < rh; ++y)
                                    for (int x = 0; x < rw; ++x) {
                                        if (frames[reference].headroom.at<float>(y, x) > .5f ||
                                            frames[f].headroom.at<float>(y, x) <= best.at<float>(y, x))
                                            continue;
                                        if (otherGuides[f].empty())
                                            otherGuides[f] =
                                                align_tile(guide(frames[f].repaired, source(f)), offsets[f]);
                                        best.at<float>(y, x) = frames[f].headroom.at<float>(y, x);
                                        anchor.at<uint8_t>(y, x) = uint8_t(f);
                                        anchorProxy.at<cv::Vec3f>(y, x) =
                                            frames[f].aligned.at<cv::Vec3f>(y, x);
                                        anchorGuide.at<cv::Vec3f>(y, x) = otherGuides[f].at<cv::Vec3f>(y, x);
                                    }
                            }
                    }
                    std::array<cv::Mat, 3> gradient;
                    for (int c = 0; c < 3; ++c) {
                        cv::Mat v, gx, gy;
                        cv::extractChannel(anchorProxy, v, c);
                        cv::Sobel(v, gx, CV_32F, 1, 0, 1, .5);
                        cv::Sobel(v, gy, CV_32F, 0, 1, 1, .5);
                        gradient[c] = gx.mul(gx) + gy.mul(gy);
                    }
                    cv::Mat motion = cv::Mat::zeros(rh, rw, CV_32F), clipUnsafe = motion.clone();
                    if (settings.enabled)
                        for (std::size_t f = 0; f < size(); ++f) {
                            check_cancelled(cancel);
                            auto &t = frames[f];
                            cv::Mat chi(rh, rw, CV_32F);
                            for (int y = 0; y < rh; ++y)
                                for (int x = 0; x < rw; ++x) {
                                    const auto a = anchorProxy.at<cv::Vec3f>(y, x),
                                               b = t.aligned.at<cv::Vec3f>(y, x);
                                    float error = 0;
                                    for (int c = 0; c < 3; ++c) {
                                        const float v = .5f * variance(noise, c, (a[c] + b[c]) * .5f) +
                                                        .04f * gradient[c].at<float>(y, x) + 1e-9f;
                                        error += (a[c] - b[c]) * (a[c] - b[c]) / (3 * v);
                                    }
                                    chi.at<float>(y, x) = error;
                                }
                            chi = blur(chi, .7);
                            t.confidence = cv::Mat(rh, rw, CV_32F);
                            const float threshold = std::lerp(16.f, 5.f, settings.motion);
                            for (int y = 0; y < rh; ++y)
                                for (int x = 0; x < rw; ++x) {
                                    const float reliability =
                                        settings.motion == 0
                                            ? 1.f
                                            : std::clamp((threshold - chi.at<float>(y, x)) / (threshold - 2),
                                                         0.f, 1.f);
                                    t.confidence.at<float>(y, x) = reliability * reliability;
                                }
                            cv::erode(t.confidence, t.confidence,
                                      cv::getStructuringElement(cv::MORPH_RECT, {3, 3}), {-1, -1}, 1,
                                      cv::BORDER_REFLECT_101);
                            for (int y = 0; y < rh; ++y)
                                for (int x = 0; x < rw; ++x) {
                                    const float head = t.headroom.at<float>(y, x);
                                    const bool isAnchor = anchor.at<uint8_t>(y, x) == f;
                                    if (isAnchor)
                                        t.confidence.at<float>(y, x) = 1;
                                    if (!isAnchor && head > .5f && best.at<float>(y, x) > .5f)
                                        motion.at<float>(y, x) =
                                            std::max(motion.at<float>(y, x),
                                                     1 - smooth(.05f, .5f, t.confidence.at<float>(y, x)));
                                    // Unregistered frames have their confidence masked out above.
                                    // Only actual measured CFA headroom belongs in the clipping diagnostic.
                                    if (offsets[f].reliable)
                                        clipUnsafe.at<float>(y, x) =
                                            std::max(clipUnsafe.at<float>(y, x), 1 - head);
                                    t.confidence.at<float>(y, x) *= head;
                                }
                        }
                    if (settings.enabled) {
                        cv::dilate(motion, motion, cv::getStructuringElement(cv::MORPH_RECT, {5, 5}),
                                   {-1, -1}, 1, cv::BORDER_REFLECT_101);
                        motion = blur(motion, 1.2);
                    }
                    cv::Mat precision, strength;
                    double maximumClip = 0;
                    cv::minMaxLoc(clipUnsafe, nullptr, &maximumClip);
                    if (settings.enabled && (settings.method != "cubic" || maximumClip > .01)) {
                        auto k = kernels(anchorGuide, noise);
                        precision = k.first;
                        strength = k.second;
                    }
                    std::vector<cv::Mat> quartets;
                    if (settings.enabled && settings.method != "adaptive") {
                        for (std::size_t f = 0; f < size(); ++f) {
                            for (int py = 0; py < 2; ++py)
                                for (int px = 0; px < 2; ++px) {
                                    cv::Mat plane(rh / 2, rw / 2, CV_32F);
                                    for (int y = 0; y < plane.rows; ++y)
                                        for (int x = 0; x < plane.cols; ++x)
                                            plane.at<float>(y, x) =
                                                frames[f].repaired.at<float>(2 * y + py, 2 * x + px);
                                    frames[f].splines[2 * py + px] = spline_coefficients(plane);
                                }
                        }
                        for (std::size_t q = 0; q < size() / 4; ++q) {
                            cv::Mat rgb = cv::Mat::zeros(rh, rw, CV_32FC3);
                            for (int y = 0; y < rh; ++y) {
                                check_cancelled(cancel);
                                for (int x = 0; x < rw; ++x) {
                                    auto &p = rgb.at<cv::Vec3f>(y, x);
                                    for (int i = 0; i < 4; ++i) {
                                        const auto f = q * 4 + i;
                                        const int py = (y + phase[i][0] + 2) & 1,
                                                  px = (x + phase[i][1] + 2) & 1,
                                                  c = int(source(f).cfa[py][px]);
                                        const double sy = (y + offsets[f].dy - offsets[q * 4].dy - py) * .5,
                                                     sx = (x + offsets[f].dx - offsets[q * 4].dx - px) * .5;
                                        p[c] += cubic(frames[f].splines[2 * py + px], sy, sx) *
                                                (c == 1 ? .5f : 1.f);
                                    }
                                }
                            }
                            quartets.push_back(spline_coefficients(rgb));
                        }
                    }
                    const int fw = (tw + 2 * finishHalo) * scale, fh = (th + 2 * finishHalo) * scale;
                    cv::Mat fused(fh, fw, CV_32FC3), fallback(fh, fw, CV_32FC3), blend(fh, fw, CV_32F);
                    for (int y = 0; y < fh; ++y) {
                        check_cancelled(cancel);
                        for (int x = 0; x < fw; ++x) {
                            const double py = workY + double(y) / scale, px = workX + double(x) / scale,
                                         ly = py - rawY, lx = px - rawX;
                            cv::Vec3f refPixel;
                            for (int c = 0; c < 3; ++c)
                                refPixel[c] = sample(anchorGuide, ly, lx, c);
                            float protection = settings.enabled ? sample(motion, ly, lx) : 1.f;
                            const bool border = px < 3 + excursion || py < 3 + excursion ||
                                                px > data.width - 4 - excursion ||
                                                py > data.height - 4 - excursion;
                            if (border || unreliable)
                                protection = 1;
                            cv::Vec3f result = refPixel, sharp = refPixel;
                            bool unsupported = false;
                            const bool clipped = settings.enabled && sample(clipUnsafe, ly, lx) > .01f;
                            if (settings.enabled && protection < .999f) {
                                if (settings.method != "adaptive") {
                                    sharp = cv::Vec3f(0, 0, 0);
                                    if (size() == 4) {
                                        for (int c = 0; c < 3; ++c)
                                            sharp[c] = cubic(quartets[0], ly, lx, c);
                                    } else if (scale == 2) {
                                        const int q = ((int(std::llround(py * 2)) & 1) ? 2 : 0) +
                                                      ((int(std::llround(px * 2)) & 1) ? 1 : 0);
                                        for (int c = 0; c < 3; ++c)
                                            sharp[c] = cubic(quartets[q], ly + offsets[q * 4].dy,
                                                             lx + offsets[q * 4].dx, c);
                                    } else
                                        for (int q = 0; q < 4; ++q)
                                            for (int c = 0; c < 3; ++c)
                                                sharp[c] += .25f * cubic(quartets[q], ly + offsets[q * 4].dy,
                                                                         lx + offsets[q * 4].dx, c);
                                }
                                result = sharp;
                                if (settings.method != "cubic" || clipped) {
                                    double sums[3][9]{};
                                    float lo[3]{INFINITY, INFINITY, INFINITY},
                                        hi[3]{-INFINITY, -INFINITY, -INFINITY};
                                    float totalTrust = 0;
                                    int colourFrames[3]{};
                                    const float aa = sample(precision, ly, lx, 0),
                                                bb = sample(precision, ly, lx, 1),
                                                dd = sample(precision, ly, lx, 2);
                                    for (std::size_t f = 0; f < size(); ++f) {
                                        const float trust = sample(frames[f].confidence, ly, lx);
                                        totalTrust += trust;
                                        if (trust < .001f)
                                            continue;
                                        bool contributed[3]{};
                                        const double sy = ly + offsets[f].dy, sx = lx + offsets[f].dx;
                                        for (int ry = 0; ry < 2; ++ry)
                                            for (int rx = 0; rx < 2; ++rx) {
                                                const int color = int(source(f).cfa[ry][rx]);
                                                const int y0 = int(std::floor((sy - ry) * .5)) * 2 + ry,
                                                          x0 = int(std::floor((sx - rx) * .5)) * 2 + rx;
                                                for (int iy = 0; iy < 2; ++iy)
                                                    for (int ix = 0; ix < 2; ++ix) {
                                                        const int yy = y0 + 2 * iy, xx = x0 + 2 * ix;
                                                        if (yy < 0 || xx < 0 || yy >= rh || xx >= rw)
                                                            continue;
                                                        const float dx = float(xx - sx), dy = float(yy - sy),
                                                                    q = aa * dx * dx + 2 * bb * dx * dy +
                                                                        dd * dy * dy;
                                                        if (q > 20)
                                                            continue;
                                                        const float signal = sample(
                                                                        anchorGuide, yy - offsets[f].dy,
                                                                        xx - offsets[f].dx, color),
                                                                    v = frames[f].raw.at<float>(yy, xx),
                                                                    var = variance(noise, color, signal);
                                                        if (v >= .98f * source(f).sensor_clip[color])
                                                            continue;
                                                        if (v < 0 &&
                                                            v < std::max(signal, 0.f) - 6 * std::sqrt(var)) {
                                                            ++negativeCount;
                                                            continue;
                                                        }
                                                        const double weight =
                                                            trust * std::exp(-.5f * q) / var;
                                                        auto *s = sums[color];
                                                        s[0] += weight;
                                                        s[1] += weight * dx;
                                                        s[2] += weight * dy;
                                                        s[3] += weight * dx * dx;
                                                        s[4] += weight * dx * dy;
                                                        s[5] += weight * dy * dy;
                                                        s[6] += weight * v;
                                                        s[7] += weight * dx * v;
                                                        s[8] += weight * dy * v;
                                                        lo[color] = std::min(lo[color], v);
                                                        hi[color] = std::max(hi[color], v);
                                                        contributed[color] = true;
                                                    }
                                            }
                                        for (int c = 0; c < 3; ++c)
                                            colourFrames[c] += contributed[c];
                                    }
                                    unsupported = totalTrust < 1.01f;
                                    for (int c = 0; c < 3; ++c) {
                                        auto *s = sums[c];
                                        if (s[0] < 1e-12 || colourFrames[c] == 0) {
                                            unsupported = true;
                                            continue;
                                        }
                                        const double mean = s[6] / s[0], ridge = .001 * s[0],
                                                     xx = s[3] - s[1] * s[1] / s[0] + ridge,
                                                     xy = s[4] - s[1] * s[2] / s[0],
                                                     yy = s[5] - s[2] * s[2] / s[0] + ridge,
                                                     vx = s[7] - s[1] * mean, vy = s[8] - s[2] * mean,
                                                     det = xx * yy - xy * xy;
                                        const double estimate = det > 1e-12 * s[0] * s[0]
                                                                    ? mean - ((vx * yy - vy * xy) * s[1] +
                                                                              (vy * xx - vx * xy) * s[2]) /
                                                                                 (det * s[0])
                                                                    : mean;
                                        result[c] = std::clamp(float(estimate), lo[c], hi[c]);
                                    }
                                    if (unsupported)
                                        protection = 1;
                                }
                            }
                            auto working = convert(result), referenceWorking = convert(refPixel);
                            if (settings.enabled && settings.method == "detail" && !clipped &&
                                protection < 1) {
                                const auto detail = convert(sharp);
                                const float y0 = .2627f * working[0] + .6780f * working[1] +
                                                 .0593f * working[2],
                                            y1 = .2627f * detail[0] + .6780f * detail[1] + .0593f * detail[2],
                                            amount = settings.detail * sample(strength, ly, lx);
                                working += cv::Vec3f::all((y1 - y0) * amount);
                            }
                            fused.at<cv::Vec3f>(y, x) = working;
                            fallback.at<cv::Vec3f>(y, x) = referenceWorking;
                            blend.at<float>(y, x) = protection;
                            if (x >= finishHalo * scale && x < (finishHalo + tw) * scale &&
                                y >= finishHalo * scale && y < (finishHalo + th) * scale) {
                                fallbackCount += protection > .5f;
                                clipCount += clipped;
                                unsupportedCount += unsupported;
                                borderCount += border;
                                alternateCount +=
                                    anchor.at<uint8_t>(std::clamp(int(ly), 0, rh - 1),
                                                       std::clamp(int(lx), 0, rw - 1)) != reference;
                            }
                        }
                    }
                    chroma_cleanup(fused, settings.chroma, scale);
                    // Process the coherent reference independently, then apply the
                    // fallback last. It must not reintroduce untreated colour noise
                    // or borrow rejected multi-frame detail across a motion boundary.
                    chroma_cleanup(fallback, settings.chroma, scale);
                    for (int y = 0; y < th * scale; ++y)
                        for (int x = 0; x < tw * scale; ++x) {
                            const int sy = y + finishHalo * scale, sx = x + finishHalo * scale;
                            const float alpha = blend.at<float>(sy, sx);
                            const auto a = fused.at<cv::Vec3f>(sy, sx), b = fallback.at<cv::Vec3f>(sy, sx);
                            auto &target = image->pixels[std::size_t(row * scale + y) * ow + tx * scale + x];
                            for (int c = 0; c < 3; ++c)
                                target[c] = std::lerp(a[c], b[c], alpha);
                        }
                    fallbackPixels += fallbackCount;
                    alternatePixels += alternateCount;
                    clipPixels += clipCount;
                    unsupportedPixels += unsupportedCount;
                    borderPixels += borderCount;
                    rejectedNegative += negativeCount;
                }
            },
            8);
    }
    check_cancelled(cancel);
    statistics(*image);
    nlohmann::json report = {
        {"frames", size()},
        {"reference", settings.reference},
        {"coordinate_reference", 0},
        {"method", settings.method},
        {"merged", settings.enabled && !unreliable},
        {"alignment_fallback", settings.enabled && unreliable != 0},
        {"scale", scale},
        {"native_origin", {roi[0], roi[1]}},
        {"motion_protection", settings.motion},
        {"detail_blend", settings.detail},
        {"chroma_cleanup", settings.chroma},
        {"reference_demosaicer", "MHC"},
        {"native_spacing", 1. / scale},
        {"output_dimensions", {ow, oh}},
        {"noise_model", noise},
        {"noise_model_note", "Empirical normalized-CFA estimate, not laboratory calibration"},
        {"fallback_pixels", fallbackPixels.load()},
        {"fallback_fraction", double(fallbackPixels) / image->pixels.size()},
        {"clipping_guard_pixels", clipPixels.load()},
        {"alternate_anchor_pixels", alternatePixels.load()},
        {"insufficient_colour_support_pixels", unsupportedPixels.load()},
        {"border_fallback_pixels", borderPixels.load()},
        {"negative_sample_rejections", rejectedNegative.load()},
        {"weak_alignment_sources", unreliable},
        {"tile_native_side", tileSide},
        {"cfa_cache_bytes", data.stride * size() * sizeof(float)},
        {"clipping_confidence", "Original CFA headroom before consistency rejection"},
        {"motion_note", "Expanded/feathered coherent single-reference fallback, also after the cubic-detail "
                        "hybrid; no dense flow"},
        {"colour_space", "Scene-linear Rec.2020/D65; common WB applied once before fusion"}};
    const auto &ref = offsets[settings.reference];
    report["canvas_origin_in_reference"] = {ref.dy + roi[1], ref.dx + roi[0]};
    std::array<double, 3> sampleDistance{};
    for (int y = 0; y < 2 * scale; ++y)
        for (int x = 0; x < 2 * scale; ++x)
            for (int c = 0; c < 3; ++c) {
                double nearest = 1e9;
                for (std::size_t f = 0; f < size(); ++f)
                    if (offsets[f].reliable)
                        for (int py = 0; py < 2; ++py)
                            for (int px = 0; px < 2; ++px)
                                if (source(f).cfa[py][px] == unsigned(c)) {
                                    const double sy = double(y) / scale + offsets[f].dy,
                                                 sx = double(x) / scale + offsets[f].dx;
                                    const double dy = 2 * std::round((sy - py) * .5) + py - sy,
                                                 dx = 2 * std::round((sx - px) * .5) + px - sx;
                                    nearest = std::min(nearest, std::hypot(dx, dy));
                                }
                sampleDistance[c] = std::max(sampleDistance[c], nearest);
            }
    report["maximum_nearest_cfa_distance_rgb"] = sampleDistance;
    report["uneven_sampling"] =
        *std::max_element(sampleDistance.begin(), sampleDistance.end()) > (scale == 2 ? .45 : .75);
    for (const auto &p : offsets) {
        nlohmann::json position = {{"dy", p.dy - ref.dy},
                                   {"dx", p.dx - ref.dx},
                                   {"correlation", p.correlation},
                                   {"regional_spread", p.spread},
                                   {"reliable", p.reliable}};
        if (p.matched_patches >= 0) {
            position["matched_patches"] = p.matched_patches;
            position["texture_search"] = p.texture_search;
        }
        report["positions"].push_back(std::move(position));
    }
    progress(notify, "Pixel-shift reconstruction complete");
    return {image, report};
}
}
