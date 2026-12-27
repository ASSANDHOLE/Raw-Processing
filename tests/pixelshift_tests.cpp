#include "rawdev/coordinates.hpp"
#include "rawdev/editor.hpp"
#include "rawdev/pixelshift.hpp"
#include <cmath>
#include <fstream>
#include <iostream>
#include <random>
#include <stdexcept>

using namespace rawdev;
namespace {
void require(bool ok, const char *why) {
    if (!ok)
        throw std::runtime_error(why);
}
using Positions = std::vector<PixelShiftPosition>;
constexpr int phase[4][2]{{0, 0}, {-1, 0}, {-1, 1}, {0, 1}};
Positions positions(int count, bool irregular) {
    Positions p(count);
    for (int i = 0; i < count; ++i) {
        p[i].dy = phase[i % 4][0] - (i / 8) * .5;
        p[i].dx = phase[i % 4][1] + ((i / 4) % 2) * .5;
        p[i].correlation = 1;
        if (i && irregular) {
            p[i].dy += .07 * std::sin(i * 1.7);
            p[i].dx += .09 * std::cos(i * 1.3);
        }
    }
    return p;
}
std::vector<RawFrame> make(int count, const Positions &p,
                           const std::function<Rgb(double, double, int)> &scene, float sigma = 0,
                           int width = 112, int height = 96, int cfaFlip = 0) {
    std::mt19937 rng(57);
    std::normal_distribution<float> noise(0, sigma);
    std::vector<RawFrame> frames(count);
    unsigned pattern[2][2]{{0, 1}, {1, 2}};
    for (int f = 0; f < count; ++f) {
        auto &r = frames[f];
        r.width = width;
        r.height = height;
        r.reconstruction_scale = 65535;
        r.sensor_clip = {4, 4, 4};
        r.camera_to_srgb = {{{1, 0, 0}, {0, 1, 0}, {0, 0, 1}}};
        for (int y = 0; y < 2; ++y)
            for (int x = 0; x < 2; ++x)
                r.cfa[y][x] = pattern[y ^ ((cfaFlip >> 1) & 1)][x ^ (cfaFlip & 1)];
        r.mosaic.resize(width * height);
        for (int y = 0; y < height; ++y)
            for (int x = 0; x < width; ++x)
                r.mosaic[y * width + x] =
                    scene(x - p[f].dx, y - p[f].dy, f)[r.cfa[y & 1][x & 1]] + (sigma ? noise(rng) : 0);
    }
    return frames;
}
double error(const Image &image, const std::function<Rgb(double, double, int)> &scene, int scale,
             int margin = 14) {
    double maximum = 0;
    for (int y = margin * scale; y < image.height - margin * scale; ++y)
        for (int x = margin * scale; x < image.width - margin * scale; ++x) {
            const auto truth = srgb_to_rec2020(scene(double(x) / scale, double(y) / scale, 0));
            for (int c = 0; c < 3; ++c)
                maximum =
                    std::max(maximum, std::abs(double(image.pixels[y * image.width + x][c] - truth[c])));
        }
    return maximum;
}
}
int main(int argc, char **argv) {
    try {
        const std::array<std::array<float, 2>, 3> noise{
            {{.0001f, .000001f}, {.0001f, .000001f}, {.0001f, .000001f}}};
        int checks = 0;
        for (int flip = 0; flip < 4; ++flip) {
            const auto p = positions(4, true);
            auto flat = [](double, double, int) { return Rgb{.12f, .24f, .36f}; };
            auto d = PixelShiftData::from_frames(make(4, p, flat, 0, 112, 96, flip));
            for (const auto *method : {"cubic", "adaptive", "detail"}) {
                PixelShiftSettings s;
                s.method = method;
                auto result = d->reconstruct(s, {}, {}, &p, &noise);
                require(error(*result.image, flat, 1) < 3e-6, "Flat colour / Bayer phase failure");
                ++checks;
            }
        }
        auto ramp = [](double x, double y, int) {
            return Rgb{float(.1 + .001 * x + .0005 * y), float(.2 + .0007 * x + .001 * y),
                       float(.3 + .0012 * x + .0008 * y)};
        };
        auto p = positions(4, true);
        // The old grid's leftmost window starts at x=148. Texture in the
        // left margin is real registration evidence, even against a blank field.
        enum class SparseScene { Strip, Corner, ConflictingCorners };
        for (const auto scene : {SparseScene::Strip, SparseScene::Corner, SparseScene::ConflictingCorners}) {
            const bool longSubject = scene == SparseScene::Strip,
                       conflicting = scene == SparseScene::ConflictingCorners;
            const auto edgeSubject = [longSubject, conflicting](double x, double y, int frame) {
                double v = .25;
                const bool bottom = conflicting && y > 860 && y < 925;
                if (bottom && frame)
                    x -= 3;
                if (x > 8 && x < 120 && ((y > 12 && y < (longSubject ? 915 : 65)) || bottom))
                    v += .05 * std::sin(.12 * x + .034 * y) + .04 * std::cos(.043 * x - .164 * y) +
                         .025 * std::sin(.003 * x * y);
                return Rgb{float(v), float(v), float(v)};
            };
            auto group = PixelShiftData::from_frames(make(4, p, edgeSubject, .002f, 2048, 960));
            auto measured = group->align();
            for (int f = 1; f < 4; ++f) {
                require(measured[f].texture_search,
                        "Sparse subject did not exercise automatic texture search");
                require(measured[f].reliable == longSubject,
                        "Independent registration evidence misclassified");
                if (conflicting)
                    require(measured[f].matched_patches >= 2, "Conflicting patches not exercised");
                if (longSubject) {
                    require(measured[f].matched_patches >= 2 &&
                                std::hypot(measured[f].dx - p[f].dx, measured[f].dy - p[f].dy) < .15,
                            "Full-frame search missed known sparse-scene shift");
                }
            }
            const auto rendered = group->reconstruct({}, {}, {}, nullptr, &noise, {16, 18, 80, 80});
            require(rendered.report.at("merged") == longSubject &&
                        rendered.report.at("alignment_fallback") == !longSubject,
                    "Incorrect reported fusion status");
            if (!longSubject) {
                require(rendered.report.at("fallback_fraction") == 1.,
                        "Insufficient agreement incorrectly enabled fusion");
                require(rendered.report.at("clipping_guard_pixels") == 0,
                        "Weak alignment was counted as clipped RAW data");
            }
            ++checks;
        }
        auto d = PixelShiftData::from_frames(make(4, p, ramp));
        for (const auto *method : {"cubic", "adaptive", "detail"}) {
            PixelShiftSettings s;
            s.method = method;
            s.motion = 0;
            auto result = d->reconstruct(s, {}, {}, &p, &noise);
            const double e = error(*result.image, ramp, 1);
            std::cout << method << " fractional ramp " << e << '\n';
            require(e < .001, "Fractional coordinates were not reconstructed correctly");
            ++checks;
        }
        // Arbitrary independent RGB values on a half-pixel grid: a genuine 16-phase
        // reconstruction must recover these, rather than resize a demosaiced frame.
        std::mt19937 rng(416);
        std::uniform_real_distribution<float> uniform(.05f, .75f);
        std::vector<Rgb> truth(224 * 192);
        for (auto &v : truth)
            for (auto &c : v)
                c = uniform(rng);
        auto randomScene = [&](double x, double y, int) {
            const int ix = std::clamp(int(std::llround(2 * x)), 0, 223),
                      iy = std::clamp(int(std::llround(2 * y)), 0, 191);
            return truth[iy * 224 + ix];
        };
        auto p16 = positions(16, false);
        auto data16 = PixelShiftData::from_frames(make(16, p16, randomScene));
        PixelShiftSettings s;
        s.scale = 2;
        s.motion = 0;
        s.chroma = 0;
        auto exact = data16->reconstruct(s, {}, {}, &p16, &noise);
        const double exactError = error(*exact.image, randomScene, 2, 20);
        std::cout << "Sixteen independent half-pixel phases " << exactError << '\n';
        require(exactError < 1e-5, "Sixteen-shot cubic output is not a genuine phase reconstruction");
        ++checks;
        auto signedScene = [](double, double, int) { return Rgb{-.02f, -.02f, -.02f}; };
        auto signedData = PixelShiftData::from_frames(make(4, p, signedScene));
        s = {};
        s.motion = 0;
        require(error(*signedData->reconstruct(s, {}, {}, &p, &noise).image, signedScene, 1) < 2e-6,
                "Signed values lost");
        ++checks;
        auto bright = [](double, double, int) { return Rgb{2.f, 2.f, 2.f}; };
        auto hdr = PixelShiftData::from_frames(make(4, p, bright));
        require(error(*hdr->reconstruct(s, {}, {}, &p, &noise).image, bright, 1) < 2e-5,
                "HDR values clipped");
        ++checks;
        auto dark = [](double, double, int) { return Rgb{.008f, .008f, .008f}; };
        auto negative = make(4, p, dark);
        negative[0].mosaic[48 * 112 + 56] = -.017f;
        auto bad = PixelShiftData::from_frames(std::move(negative));
        const std::array<std::array<float, 2>, 3> darkNoise{
            {{.0011f, 2.3e-8f}, {.0005f, 8.7e-7f}, {.00061f, 1.3e-6f}}};
        for (const auto *method : {"cubic", "adaptive", "detail"}) {
            s.method = method;
            require(error(*bad->reconstruct(s, {}, {}, &p, &darkNoise).image, dark, 1) < .002,
                    "Negative reference outlier leaked into reconstruction");
            ++checks;
        }
        auto moving = [](double x, double y, int f) {
            if (f && x > 38 && x < 75 && y > 28 && y < 68)
                return Rgb{.7f, .05f, .4f};
            return Rgb{.15f, .15f, .15f};
        };
        auto motion = PixelShiftData::from_frames(make(16, p16, moving));
        for (const auto *method : {"cubic", "adaptive", "detail"}) {
            s = {};
            s.scale = 2;
            s.method = method;
            s.chroma = .6f;
            const auto result = motion->reconstruct(s, {}, {}, &p16, &noise);
            const auto expected = srgb_to_rec2020({.15f, .15f, .15f});
            double e = 0;
            for (int y = 38 * 2; y < 56 * 2; ++y)
                for (int x = 47 * 2; x < 64 * 2; ++x)
                    for (int c = 0; c < 3; ++c)
                        e = std::max(e, std::abs(double(result.image->pixels[y * result.image->width + x][c] -
                                                        expected[c])));
            std::cout << method << " moving region " << e << '\n';
            require(e < .002, "Motion or detail hybrid reintroduced coloured ghosts");
            ++checks;
        }
        auto constant = [](double, double, int) { return Rgb{.2f, .2f, .2f}; };
        auto clips = make(4, p, constant);
        std::fill(clips[0].mosaic.begin(), clips[0].mosaic.end(), .7f);
        clips[0].sensor_clip = {.6f, .6f, .6f};
        auto clipped = PixelShiftData::from_frames(std::move(clips));
        s = {};
        auto recovered = clipped->reconstruct(s, {}, {}, &p, &noise);
        require(error(*recovered.image, constant, 1) < .002, "Clipped reference rejected valid other frames");
        ++checks;
        s = {};
        s.method = "detail";
        s.chroma = .5f;
        const auto one = d->reconstruct(s, {}, {}, &p, &noise, {}, 128),
                   many = d->reconstruct(s, {}, {}, &p, &noise, {}, 32);
        require(difference(*one.image, *many.image)["max_absolute_error"].get<double>() < 1e-4,
                "Tile seams / geometry changed output");
        ++checks;
        bool cancelled = false;
        try {
            d->reconstruct(s, [] { return true; }, {}, &p, &noise);
        } catch (const Cancelled &) {
            cancelled = true;
        }
        require(cancelled, "Pixel-shift cancellation ignored");
        ++checks;
        bool rejected = false;
        try {
            s.scale = 2;
            validate_pixel_shift(s, 4);
        } catch (const std::invalid_argument &) {
            rejected = true;
        }
        require(rejected, "Four-shot 2x incorrectly accepted");
        ++checks;
        rejected = false;
        try {
            PixelShiftData::from_frames({});
        } catch (const std::invalid_argument &) {
            rejected = true;
        }
        require(rejected, "Empty frame set was accepted");
        ++checks;
        rejected = false;
        try {
            order_pixel_shift_sources({});
        } catch (const std::invalid_argument &) {
            rejected = true;
        }
        require(rejected, "Empty import was accepted");
        ++checks;
        auto saturated = [](double, double, int) { return Rgb{.7f, .7f, .7f}; };
        auto allClipped = make(4, p, saturated);
        for (auto &frame : allClipped)
            frame.sensor_clip = {.6f, .6f, .6f};
        auto saturatedData = PixelShiftData::from_frames(std::move(allClipped));
        s = {};
        const auto retained = saturatedData->reconstruct(s, {}, {}, &p, &noise);
        require(error(*retained.image, saturated, 1) < 3e-6,
                "All-clipped fallback did not retain a coherent reference");
        ++checks;
        {
            auto native = data16->canvas(1), doubled = data16->canvas(2);
            LensCorrection lens;
            lens.enabled = true;
            lens.profile = "none";
            lens.manual_distortion = .08f;
            lens.auto_scale = false;
            ChromaticAberration ca;
            ca.enabled = true;
            ca.red_scale = 1.003f;
            ca.blue_scale = .998f;
            OpticalMap a(lens, ca, native), b(lens, ca, doubled);
            for (const Coordinate point :
                 std::array<Coordinate, 3>{{{18.5, 22.5}, {51.5, 42.5}, {92.5, 73.5}}}) {
                const auto qa = a.to_sensor(point),
                           qb = b.to_sensor({2 * (point[0] - .5) + .5, 2 * (point[1] - .5) + .5});
                require(std::hypot(qb[0] - (2 * (qa[0] - .5) + .5), qb[1] - (2 * (qa[1] - .5) + .5)) < 1e-4,
                        "2x optics used a different native lens geometry");
            }
            MaskSpace authored{lens, ca, {}, 0, 1};
            MaskGeometry geometry(doubled, {lens, ca, {}, 0, 2});
            const Coordinate point{36.5, 41.5};
            const auto mapped = geometry.outof(authored, point), back = geometry.into(authored, mapped);
            require(std::hypot(mapped[0] - 72.5, mapped[1] - 82.5) < .01, "Mask did not follow 2x sampling");
            require(std::hypot(back[0] - point[0], back[1] - point[1]) < .01,
                    "Mask sampling transform is not reversible");
            ++checks;
            Image low(native.width, native.height), high(doubled.width, doubled.height);
            for (int y = 0; y < low.height; ++y)
                for (int x = 0; x < low.width; ++x)
                    low.pixels[y * low.width + x] = srgb_to_rec2020(ramp(x, y, 0));
            for (int y = 0; y < high.height; ++y)
                for (int x = 0; x < high.width; ++x)
                    high.pixels[y * high.width + x] = srgb_to_rec2020(ramp(x * .5, y * .5, 0));
            const auto checkImages = [&](const LensCorrection &correction,
                                         const ChromaticAberration &aberration) {
                const auto a = correct_optics(low, correction, aberration, native),
                           b = correct_optics(high, correction, aberration, doubled);
                double maximum = 0;
                for (int y = 12; y < low.height - 12; ++y)
                    for (int x = 12; x < low.width - 12; ++x)
                        for (int c = 0; c < 3; ++c)
                            maximum = std::max(maximum,
                                               std::abs(double(a.pixels[y * low.width + x][c] -
                                                               b.pixels[(2 * y) * high.width + 2 * x][c])));
                require(maximum < 2e-4, "Native/2x optical image correction differs");
            };
            checkImages(lens, ca);
            ++checks;
            EmbeddedLens embedded;
            embedded.make = "SONY";
            embedded.width = embedded.raw_width = native.width;
            embedded.height = embedded.raw_height = native.height;
            embedded.transmission.x = {0, 1};
            embedded.transmission.y = {1, .7f};
            native.embedded_lens = doubled.embedded_lens = embedded;
            LensCorrection vignette;
            vignette.enabled = true;
            vignette.source = "embedded";
            vignette.distortion = false;
            vignette.vignetting = true;
            checkImages(vignette, {});
            ++checks;
        }
        if (argc == 2) {
            const auto handoff = std::filesystem::u8path(argv[1]);
            const auto readFloat = [](const std::filesystem::path &path, std::size_t count) {
                std::vector<float> values(count);
                std::ifstream file(path, std::ios::binary);
                if (!file.read(reinterpret_cast<char *>(values.data()), count * sizeof(float)))
                    throw std::runtime_error("Cannot read synthetic fixture");
                return values;
            };
            for (const char *name :
                 {"static-irregular-four", "static-irregular-sixteen", "moving-occluding-sixteen"}) {
                const auto folder = handoff / "synthetic" / name;
                nlohmann::json spec;
                std::ifstream(folder / "fixture.json") >> spec;
                const int n = spec.at("frames"), w = spec.at("width"), h = spec.at("height");
                require(w <= 1024 && h <= 1024, "Synthetic fixture unexpectedly large");
                auto raw = readFloat(folder / "raw-noisy.f32", std::size_t(n) * w * h);
                Positions pos(n);
                std::vector<RawFrame> frames(n);
                for (int i = 0; i < n; ++i) {
                    pos[i].dy = spec["offsets_dy_dx"][i][0];
                    pos[i].dx = spec["offsets_dy_dx"][i][1];
                    pos[i].correlation = 1;
                    auto &f = frames[i];
                    f.width = w;
                    f.height = h;
                    f.reconstruction_scale = 65535;
                    f.sensor_clip = {1, 1, 1};
                    f.camera_to_srgb = {{{1, 0, 0}, {0, 1, 0}, {0, 0, 1}}};
                    for (int y = 0; y < 2; ++y)
                        for (int x = 0; x < 2; ++x)
                            f.cfa[y][x] = spec["cfa"][y][x];
                    f.mosaic.assign(raw.begin() + std::size_t(i) * w * h,
                                    raw.begin() + std::size_t(i + 1) * w * h);
                }
                const auto fixtureNoise = spec.at("noise_model").get<std::array<std::array<float, 2>, 3>>();
                auto source = PixelShiftData::from_frames(std::move(frames));
                if (std::string(name).starts_with("static")) {
                    const auto measured = source->align();
                    double worst = 0;
                    for (int i = 0; i < n; ++i) {
                        require(measured[i].reliable, "Synthetic registration lacks confidence");
                        worst = std::max(worst,
                                         std::hypot(measured[i].dx - pos[i].dx, measured[i].dy - pos[i].dy));
                    }
                    std::cout << name << " measured-position maximum error " << worst << '\n';
                    require(worst < .12, "Image-derived shifts disagree with known coordinates");
                    ++checks;
                }
                for (int scale : {1, 2}) {
                    if (n == 4 && scale == 2)
                        continue;
                    const int ow = w * scale, oh = h * scale;
                    auto truthBuffer =
                        readFloat(folder / (scale == 1 ? "reference-native.f32" : "reference-2x.f32"),
                                  std::size_t(ow) * oh * 3);
                    std::vector<unsigned char> mask(std::size_t(ow) * oh);
                    std::ifstream mf(folder / (scale == 1 ? "motion-union.u8" : "motion-union-2x.u8"),
                                     std::ios::binary);
                    require(bool(mf.read(reinterpret_cast<char *>(mask.data()), mask.size())),
                            "Cannot read fixture mask");
                    PixelShiftSettings settings;
                    settings.scale = scale;
                    settings.enabled = false;
                    settings.chroma = .4f;
                    const auto reference = source->reconstruct(settings, {}, {}, &pos, &fixtureNoise);
                    for (const auto *method : {"cubic", "adaptive", "detail"}) {
                        settings.enabled = true;
                        settings.method = method;
                        settings.chroma = .4f;
                        auto result = source->reconstruct(settings, {}, {}, &pos, &fixtureNoise);
                        double stable = 0, motionError = 0;
                        std::size_t stableCount = 0, motionCount = 0;
                        for (int y = 16 * scale; y < oh - 16 * scale; ++y)
                            for (int x = 16 * scale; x < ow - 16 * scale; ++x) {
                                const auto i = std::size_t(y) * ow + x;
                                bool nearMotion = false, insideMotion = true;
                                for (int dy = -6 * scale; dy <= 6 * scale; dy += scale)
                                    for (int dx = -6 * scale; dx <= 6 * scale; dx += scale) {
                                        const bool m = mask[std::size_t(y + dy) * ow + x + dx] != 0;
                                        nearMotion |= m;
                                        insideMotion &= m;
                                    }
                                if (!nearMotion) {
                                    const auto truth = srgb_to_rec2020(
                                        {truthBuffer[3 * i], truthBuffer[3 * i + 1], truthBuffer[3 * i + 2]});
                                    for (int c = 0; c < 3; ++c)
                                        stable += std::pow(double(result.image->pixels[i][c] - truth[c]), 2);
                                    stableCount += 3;
                                }
                                if (insideMotion) {
                                    for (int c = 0; c < 3; ++c)
                                        motionError += std::pow(double(result.image->pixels[i][c] -
                                                                       reference.image->pixels[i][c]),
                                                                2);
                                    motionCount += 3;
                                }
                            }
                        const double staticRms = std::sqrt(stable / std::max<std::size_t>(1, stableCount)),
                                     motionRms =
                                         std::sqrt(motionError / std::max<std::size_t>(1, motionCount));
                        std::cout << name << ' ' << method << ' ' << scale << "x static RMSE " << staticRms
                                  << " coherent motion RMSE " << motionRms << '\n';
                        require(staticRms < .02, "Static fixture reconstruction lost detail/colour");
                        require(motionRms < .004, "Occlusion fixture contains added multi-frame ghosts");
                        ++checks;
                    }
                }
            }
        }
        std::cout << "Passed " << checks << " native pixel-shift checks\n";
        return 0;
    } catch (const std::exception &e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
