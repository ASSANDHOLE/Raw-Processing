#include "rawdev/editor.hpp"
#include <algorithm>
#include <cmath>
#include <iostream>
#include <stdexcept>

using namespace rawdev;
namespace {
void require(bool condition, const char *message) {
    if (!condition)
        throw std::runtime_error(message);
}
template <class F> void rejects(F fn, const char *message) {
    bool rejected = false;
    try {
        fn();
    } catch (const std::exception &) {
        rejected = true;
    }
    require(rejected, message);
}
std::shared_ptr<RawFrame> frame(int w, int h, double exposure, int index) {
    auto f = std::make_shared<RawFrame>();
    f->width = w;
    f->height = h;
    f->camera_to_srgb = {{{1, 0, 0}, {0, 1, 0}, {0, 0, 1}}};
    f->metadata = {{"shutter_seconds", .01 * exposure},
                   {"aperture", 4.},
                   {"iso", 100.},
                   {"focal_length_mm", 28.},
                   {"camera_model", "synthetic"},
                   {"source", std::to_string(index)},
                   {"white_balance_multipliers_green_reference", {2., 1., 1.5, 1.}}};
    return f;
}
std::shared_ptr<Image> expose(const Image &sensor, double exposure, const RawFrame &raw, int dx = 0,
                              int dy = 0) {
    auto image = std::make_shared<Image>(sensor.width, sensor.height);
    const auto wb = raw.metadata.at("white_balance_multipliers_green_reference").get<std::vector<float>>();
    for (int y = 0; y < sensor.height; ++y)
        for (int x = 0; x < sensor.width; ++x) {
            const int sx = std::clamp(x - dx, 0, sensor.width - 1),
                      sy = std::clamp(y - dy, 0, sensor.height - 1);
            auto p = sensor.pixels[std::size_t(sy) * sensor.width + sx];
            for (int c = 0; c < 3; ++c)
                p[c] = std::clamp(float(p[c] * exposure), 0.f, 1.f) * wb[c];
            image->pixels[std::size_t(y) * sensor.width + x] = srgb_to_rec2020(p);
        }
    return image;
}
void radiance_and_validation() {
    rejects([] { validate_bracket_sources({}); }, "Empty source stack accepted");
    rejects([] { bracket_reference({}, {}); }, "Empty reference lookup accepted");
    Image scene(128, 96);
    for (int y = 0; y < scene.height; ++y)
        for (int x = 0; x < scene.width; ++x) {
            const float v = .002f + 3.5f * x / (scene.width - 1);
            scene.pixels[y * scene.width + x] = {v, v * .85f, v * .65f};
        }
    std::vector<std::shared_ptr<RawFrame>> frames;
    std::vector<std::shared_ptr<const Image>> images;
    for (int i = 0; i < 3; ++i) {
        const double e = std::exp2(2. * (i - 1));
        frames.push_back(frame(128, 96, e, i));
        if (i == 2)
            frames.back()->metadata["white_balance_multipliers_green_reference"] = {1.8, 1., 2.1, 1.};
        images.push_back(expose(scene, e, *frames.back()));
    }
    BracketSettings settings;
    settings.align = false;
    settings.match_exposure = false;
    settings.deghost = 0;
    const auto merged = merge_bracket(frames, images, settings);
    require(merged.report.at("reference") == 1, "Automatic reference is not the median exposure");
    require(merged.report.at("reference_clipped_pixels_replaced").get<std::size_t>() > 0,
            "Clipped reference samples were not replaced");
    for (std::size_t i = 0; i < scene.pixels.size(); ++i) {
        auto p = scene.pixels[i];
        p[0] *= 2;
        p[2] *= 1.5f;
        p = srgb_to_rec2020(p);
        for (int c = 0; c < 3; ++c)
            require(std::abs(merged.image->pixels[i][c] - p[c]) < 2e-5f,
                    "Merge altered linear radiance, WB or HDR headroom");
    }
    require(statistics(*merged.image).at("samples_above_one").get<std::size_t>() > 0,
            "HDR merge was clipped to SDR");
    settings.exposure_bias = {1, 0, 0};
    const auto corrected = merge_bracket(frames, images, settings);
    for (int c = 0; c < 3; ++c)
        require(std::abs(corrected.image->pixels[127][c] * 2 - merged.image->pixels[127][c]) < 2e-5f,
                "Input EV correction has the wrong sign or changes the reference scale");
    settings.exposure_bias.clear();
    settings.reference = 0;
    const auto lower = merge_bracket(frames, images, settings);
    for (std::size_t i = 0; i < scene.pixels.size(); ++i)
        for (int c = 0; c < 3; ++c)
            require(std::abs(lower.image->pixels[i][c] * 4 - merged.image->pixels[i][c]) < 2e-5f,
                    "Selecting a different reference broke the exposure scale");
    settings.reference = -1;
    settings.match_exposure = true;
    const auto original = images[0];
    images[0] = expose(scene, .25 * std::exp2(.15), *frames[0]);
    const auto matched = merge_bracket(frames, images, settings);
    require(std::abs(matched.report["sources"][0]["merge_ev"].get<double>() + 1.85) < .002,
            "Midtone matching did not correct a known exposure error");
    images[0] = original;
    settings.match_exposure = false;
    Edits edits;
    edits.bracket.reference = 1;
    edits.bracket.exposure_bias = {0, .1f, .2f};
    require(edits_from_json(edits_to_json(edits)) == edits,
            "Bracket settings did not survive project serialization");
    settings.enabled = false;
    require(merge_bracket(frames, images, settings).image == images[1], "Reference comparison is not exact");
    settings.enabled = true;
    for (int i = 0; i < 3; ++i) {
        frames[i]->metadata["shutter_seconds"] = .01;
        frames[i]->metadata["iso"] = 100 * std::exp2(2. * (i - 1));
    }
    const auto iso = merge_bracket(frames, images, settings);
    require(iso.report.at("iso_bracket") == true, "ISO bracketing was not identified");
    require(difference(*iso.image, *merged.image).at("max_absolute_error").get<double>() < 1e-6,
            "ISO normalization differs from shutter normalization");
    rejects([&] { merge_bracket(frames, images, settings, [] { return true; }); },
            "Cancelled merge still ran");
    settings.reference = 3;
    rejects([&] { merge_bracket(frames, images, settings); }, "Invalid reference accepted");
    settings = {};
    settings.exposure_bias = {0};
    rejects([&] { merge_bracket(frames, images, settings); }, "Invalid exposure override count accepted");
    frames[2]->metadata["aperture"] = 0.;
    rejects([&] { validate_bracket_sources(frames); }, "Invalid aperture accepted");
    frames[2]->metadata["aperture"] = 4.;
    frames[2]->metadata["iso"] = 0.;
    rejects([&] { validate_bracket_sources(frames); }, "Missing exposure metadata accepted");
}
void variable_aperture() {
    Image scene(128, 96);
    for (int y = 0; y < scene.height; ++y)
        for (int x = 0; x < scene.width; ++x) {
            const float v = .002f + 3.5f * x / (scene.width - 1);
            scene.pixels[y * scene.width + x] = {v, v * .85f, v * .65f};
        }
    // The reported four-shot capture: both shutter and aperture change, ISO does not.
    const std::array<double, 4> shutters{1. / 320, 1. / 160, 1. / 40, 1. / 13}, apertures{8, 5.6, 5, 5};
    std::vector<std::shared_ptr<RawFrame>> frames;
    std::vector<std::shared_ptr<const Image>> images;
    for (int i = 0; i < 4; ++i) {
        auto f = frame(scene.width, scene.height, shutters[i] / .01, i);
        f->metadata["aperture"] = apertures[i];
        frames.push_back(f);
        const double exposure = shutters[i] / shutters[2] * std::pow(apertures[2] / apertures[i], 2);
        images.push_back(expose(scene, exposure, *f));
    }
    BracketSettings settings;
    settings.align = settings.match_exposure = false;
    settings.deghost = 0;
    const auto merged = merge_bracket(frames, images, settings);
    require(merged.report.at("reference") == 2, "Variable-aperture reference is not median exposure");
    require(merged.report.at("varying_aperture") == true, "Aperture change was not reported");
    require(merged.report.at("iso_bracket") == false, "Shutter/aperture bracket identified as ISO only");
    require(merged.report.at("warnings").dump().find("Aperture varies") != std::string::npos,
            "Aperture advisory is missing");
    require(std::abs(merged.report["sources"][0]["metadata_ev"].get<double>() - std::log2(1. / 20.48)) <
                1e-10,
            "Aperture squared is missing from exposure normalization");
    for (std::size_t i = 0; i < scene.pixels.size(); ++i) {
        auto p = scene.pixels[i];
        p[0] *= 2;
        p[2] *= 1.5f;
        p = srgb_to_rec2020(p);
        for (int c = 0; c < 3; ++c)
            require(std::abs(merged.image->pixels[i][c] - p[c]) < 2e-5f,
                    "Variable-aperture merge changed radiance or failed to recover clipped highlights");
    }
    settings.reference = 0;
    const auto darker = merge_bracket(frames, images, settings);
    for (std::size_t i = 0; i < scene.pixels.size(); ++i)
        for (int c = 0; c < 3; ++c)
            require(std::abs(darker.image->pixels[i][c] * 20.48 - merged.image->pixels[i][c]) < 2e-5,
                    "Aperture change broke reference exposure scaling");
    settings.enabled = false;
    require(merge_bracket(frames, images, settings).image == images[0],
            "Variable-aperture reference-only view changed the source");
    settings.enabled = true;
    // Equal shutter plus changed aperture and ISO is not a pure gain bracket.
    frames[0]->metadata["iso"] = 200.;
    for (auto &f : frames)
        f->metadata["shutter_seconds"] = .01;
    require(merge_bracket(frames, images, settings).report.at("iso_bracket") == false,
            "Changed light collection incorrectly reported as an ISO-only bracket");
    const nlohmann::json incompatible_metadata{{"camera_model", "other"},
                                               {"camera_make", "other"},
                                               {"orientation_libraw", 5},
                                               {"focal_length_mm", 35}};
    for (const auto &[key, value] : incompatible_metadata.items()) {
        const auto saved = frames[2]->metadata;
        frames[2]->metadata[key] = value;
        rejects([&] { validate_bracket_sources(frames); }, "Incompatible source metadata accepted");
        frames[2]->metadata = saved;
    }
    --frames[2]->width;
    rejects([&] { validate_bracket_sources(frames); }, "Different active dimensions accepted");
}
void deghost_and_limits() {
    Image scene(96, 96);
    std::fill(scene.pixels.begin(), scene.pixels.end(), Rgb{.05f, .05f, .05f});
    std::vector<std::shared_ptr<RawFrame>> frames;
    std::vector<std::shared_ptr<const Image>> images;
    for (int i = 0; i < 3; ++i) {
        const double e = std::exp2(2. * (i - 1));
        frames.push_back(frame(96, 96, e, i));
        auto copy = scene;
        if (i == 2)
            for (int y = 30; y < 60; ++y)
                for (int x = 30; x < 60; ++x)
                    copy.pixels[y * 96 + x] = {.15f, .15f, .15f};
        images.push_back(expose(copy, e, *frames.back()));
    }
    BracketSettings s;
    s.align = false;
    s.match_exposure = false;
    s.deghost = 0;
    auto off = merge_bracket(frames, images, s);
    s.deghost = 1;
    auto on = merge_bracket(frames, images, s);
    const auto &reference = images[1]->pixels[45 * 96 + 45];
    require(std::abs(on.image->pixels[45 * 96 + 45][1] - reference[1]) < 1e-5f,
            "Ghost reduction did not preserve reference motion");
    require(off.image->pixels[45 * 96 + 45][1] > reference[1] * 1.2f,
            "Ghost fixture did not exercise rejection");
    require(on.report.at("consistency_rejected_pixels").get<std::size_t>() > 0, "Ghost diagnostics missing");
    std::fill(scene.pixels.begin(), scene.pixels.end(), Rgb{10, 10, 10});
    for (int i = 0; i < 3; ++i)
        images[i] = expose(scene, std::exp2(2. * (i - 1)), *frames[i]);
    auto clipped = merge_bracket(frames, images, s);
    const auto fallback = srgb_to_rec2020({8, 4, 6});
    for (int c = 0; c < 3; ++c)
        require(std::abs(clipped.image->pixels[0][c] - fallback[c]) < 2e-5f,
                "All-clipped fallback invented recovered data");
    require(clipped.report.at("no_reliable_exposure_pixels").get<std::size_t>() == scene.pixels.size(),
            "All-clipped warning count missing");
    std::fill(scene.pixels.begin(), scene.pixels.end(), Rgb{});
    for (int i = 0; i < 3; ++i)
        images[i] = expose(scene, std::exp2(2. * (i - 1)), *frames[i]);
    require(statistics(*merge_bracket(frames, images, s).image).at("all_finite") == true,
            "Black merge produced non-finite values");
}
void clipped_interpolation_anchor() {
    // A captured failure: demosaicing a clipped screen lowers the RGB peak enough
    // for the middle exposure to pass quality(), then deghost rejects the clean
    // short exposure. The original CFA has the evidence that RGB interpolation lost.
    constexpr int w = 96, h = 96, x = 48, y = 48;
    std::vector<std::shared_ptr<RawFrame>> frames{frame(w, h, .05, 0), frame(w, h, 1, 1)};
    const auto working = [](Rgb p) {
        p[0] *= 2;
        p[2] *= 1.5f;
        return srgb_to_rec2020(p);
    };
    const auto short_pixel = working({.0443f, .1411f, .0971f});
    const auto damaged = working({.7937f, .8559f, .9086f});
    auto short_image = std::make_shared<Image>(w, h), middle_image = std::make_shared<Image>(w, h);
    std::fill(short_image->pixels.begin(), short_image->pixels.end(), short_pixel);
    std::fill(middle_image->pixels.begin(), middle_image->pixels.end(), damaged);
    std::vector<std::shared_ptr<const Image>> images{short_image, middle_image};
    BracketSettings settings;
    settings.align = false;
    settings.match_exposure = false;
    settings.reference = 1;
    const auto unguarded = merge_bracket(frames, images, settings);
    for (int c = 0; c < 3; ++c)
        require(std::abs(unguarded.image->pixels[y * w + x][c] - damaged[c]) < 2e-6,
                "Regression fixture does not reproduce clipped-reference anchoring");
    for (auto &f : frames) {
        f->cfa[0][0] = 0;
        f->cfa[0][1] = f->cfa[1][0] = 1;
        f->cfa[1][1] = 2;
        f->sensor_clip = {32767.5f, 16383.75f, 24575.625f};
        f->mosaic.resize(size_t(w) * h);
        for (int yy = 0; yy < h; ++yy)
            for (int xx = 0; xx < w; ++xx)
                f->mosaic[yy * w + xx] = .2f * f->sensor_clip[f->cfa[yy & 1][xx & 1]];
    }
    for (int phase = 0; phase < 4; ++phase) {
        auto &f = *frames[1];
        const int xx = x + 2 + phase % 2, yy = y + 2 + phase / 2;
        const auto c = f.cfa[yy & 1][xx & 1];
        f.mosaic[yy * w + xx] =
            f.sensor_clip[c]; // Actual sensor white can be far below 65535 after WB scaling.
        for (float deghost : {0.f, .5f, 1.f}) {
            settings.deghost = deghost;
            auto guarded = merge_bracket(frames, images, settings);
            for (int k = 0; k < 3; ++k)
                require(std::abs(guarded.image->pixels[y * w + x][k] - short_pixel[k] * 20) < 1e-5,
                        "Clipped CFA neighborhood contaminated a bracket / rejected clean exposure");
            require(guarded.report.at("raw_clipping_guard_rejections").get<size_t>() > 0,
                    "Sensor clipping rejections were not reported");
            require(guarded.report.at("sources")[1].at("clipping_confidence") ==
                        "original CFA neighborhood + RGB",
                    "Raw clipping provenance missing");
            if (deghost == .5f)
                for (int k = 0; k < 3; ++k)
                    require(std::abs(guarded.image->pixels[0][k] - unguarded.image->pixels[0][k]) < 1e-6,
                            "Guard changed an unrelated unclipped area");
        }
        f.mosaic[yy * w + xx] = .2f * f.sensor_clip[c];
    }
    settings.enabled = false;
    require(merge_bracket(frames, images, settings).image == images[1],
            "Reference-only comparison was modified");
    settings.enabled = true;
    for (auto &f : frames)
        for (int yy = y - 4; yy <= y + 4; ++yy)
            for (int xx = x - 4; xx <= x + 4; ++xx)
                f->mosaic[yy * w + xx] = f->sensor_clip[f->cfa[yy & 1][xx & 1]];
    const auto all_clipped = merge_bracket(frames, images, settings);
    for (int k = 0; k < 3; ++k)
        require(std::abs(all_clipped.image->pixels[y * w + x][k] - short_pixel[k] * 20) < 1e-5,
                "All-clipped guard fallback changed the shortest available exposure");
    require(all_clipped.report.at("all_near_clipping_pixels").get<size_t>() > 0,
            "All-clipped original samples were concealed by interpolation");
    frames[0]->sensor_clip[1] = 0;
    rejects([&] { merge_bracket(frames, images, settings); }, "Invalid per-channel sensor white accepted");
}

void alignment() {
    Image scene(384, 256);
    for (int y = 0; y < scene.height; ++y)
        for (int x = 0; x < scene.width; ++x) {
            const unsigned hash = (unsigned(x + y * scene.width) * 1664525u + 1013904223u) ^
                                  (unsigned(x * x + y * y) * 1103515245u);
            const float v = .04f + float(hash % 101) / 600.f;
            scene.pixels[y * scene.width + x] = {v * .8f, v, v * .6f};
        }
    std::vector<std::shared_ptr<RawFrame>> frames{frame(384, 256, .5, 0), frame(384, 256, 1, 1),
                                                  frame(384, 256, 2, 2)};
    std::vector<std::shared_ptr<const Image>> images{expose(scene, .5, *frames[0], 3, -2),
                                                     expose(scene, 1, *frames[1]),
                                                     expose(scene, 2, *frames[2], -4, 3)};
    BracketSettings s;
    s.match_exposure = false;
    s.deghost = 0;
    s.align = false;
    auto off = merge_bracket(frames, images, s);
    s.align = true;
    auto on = merge_bracket(frames, images, s);
    const auto &sources = on.report.at("sources");
    const auto a = sources[0].at("offset_pixels").get<std::array<double, 2>>(),
               b = sources[2].at("offset_pixels").get<std::array<double, 2>>();
    std::cout << "Alignment offsets: " << a[0] << "," << a[1] << " and " << b[0] << "," << b[1] << "\n";
    require(std::abs(a[0] - 3) < .25 && std::abs(a[1] + 2) < .25 && std::abs(b[0] + 4) < .25 &&
                std::abs(b[1] - 3) < .25,
            "Translation estimate is inaccurate or has wrong sign");
    const auto before = difference(*images[1], *off.image).at("rmse").get<double>();
    const auto after = difference(*images[1], *on.image).at("rmse").get<double>();
    require(after < before * .2, "Alignment did not improve the reconstruction");
}
}
int main() {
    try {
        radiance_and_validation();
        variable_aperture();
        deghost_and_limits();
        alignment();
        clipped_interpolation_anchor();
        std::cout << "Bracket numerical checks passed\n";
        return 0;
    } catch (const std::exception &e) {
        std::cerr << e.what() << "\n";
        return 1;
    }
}
