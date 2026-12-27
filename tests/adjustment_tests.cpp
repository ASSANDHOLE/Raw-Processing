#include "rawdev/editor.hpp"
#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <iostream>
#include <random>
#include <stdexcept>

using namespace rawdev;
namespace {
void require(bool ok, const char *message) {
    if (!ok)
        throw std::runtime_error(message);
}
template <class F> void rejects(F fn, const char *message) {
    bool failed = false;
    try {
        fn();
    } catch (const std::exception &) {
        failed = true;
    }
    require(failed, message);
}
RawFrame frame(int width = 128, int height = 96) {
    RawFrame result;
    result.width = width;
    result.height = height;
    result.cfa[0][0] = 0;
    result.cfa[0][1] = result.cfa[1][0] = 1;
    result.cfa[1][1] = 2;
    result.camera_to_srgb = {{{1, 0, 0}, {0, 1, 0}, {0, 0, 1}}};
    result.metadata = {{"orientation_libraw", 0}, {"focal_length_mm", 50.0}, {"aperture", 5.6}};
    result.mosaic.resize(std::size_t(width) * height, 0.18f * 65535);
    return result;
}
float luma(const Rgb &v) {
    return .2627f * v[0] + .6780f * v[1] + .0593f * v[2];
}
void color_tests() {
    auto f = frame();
    Image image(4, 1);
    image.pixels = {Rgb{-.2f, 1, 4}, Rgb{0, 0, 0}, Rgb{.18f, .18f, .18f}, Rgb{4, 4, 4}};
    require(apply_color(image, {}, {}, {}, f).pixels == image.pixels,
            "Identity color changed signed/HDR data");
    Grade grade;
    grade.exposure = 1;
    auto result = apply_color(image, grade, {}, {}, f);
    require(result.pixels[0] == Rgb{-.4f, 2, 8}, "Exposure clipped or changed its scale");
    grade.exposure_enabled = false;
    require(apply_color(image, grade, {}, {}, f).pixels == image.pixels, "Disabled exposure still applied");
    grade = {};
    grade.saturation = 0;
    auto gray = grade_pixel(image.pixels[0], grade);
    require(gray[0] == gray[1] && gray[1] == gray[2], "Desaturation is not neutral");
    WhiteBalance wb;
    wb.temperature = .4f;
    const auto neutral = srgb_to_rec2020({.2f, .2f, .2f});
    auto warm = rec2020_to_srgb(transform(white_balance_matrix(wb, f), neutral));
    require(warm[0] > warm[1] && warm[2] < warm[1], "Temperature does not warm camera channels");
    const auto sample = srgb_to_rec2020({.4f, .2f, .1f});
    wb = {};
    wb.neutral_gains = neutral_white_balance(sample, f);
    const auto picked = rec2020_to_srgb(transform(white_balance_matrix(wb, f), sample));
    require(std::abs(picked[0] - picked[1]) < 1e-5 && std::abs(picked[2] - picked[1]) < 1e-5,
            "Neutral picker failed to neutralize camera channels");
    rejects([&] { neutral_white_balance({0, 0, 0}, f); }, "Black neutral sample was accepted");
    // A camera's broad, overlapping sensitivities contain the warm white locus;
    // unlike identity sRGB primaries, which can require negative blue at 2000 K.
    f.camera_to_srgb = {{{1.8, -.6, -.2}, {-.25, 1.4, -.15}, {-.1, -.45, 1.55}}};
    f.metadata["daylight_white_balance_green_reference"] = Rgb{2, 1, 1.6f};
    f.metadata["white_balance_multipliers_green_reference"] = Rgb{2, 1, 1.6f};
    const auto daylight = white_balance_temperature({}, f);
    require(std::abs(daylight[0] - 6504) < 25, "D65 does not estimate near 6504 K");
    WhiteBalance kelvin;
    kelvin.kelvin = daylight[0];
    kelvin.tint_shift = daylight[1];
    const auto daylightGains = white_balance_gains(kelvin, f);
    for (float gain : daylightGains)
        require(std::abs(gain - 1) < .003f, "Estimated WB changed exact as-shot color");
    for (float temperature : {2000.0f, 2850.0f, 4000.0f, 5500.0f, 6500.0f, 10000.0f, 25000.0f}) {
        kelvin.kelvin = temperature;
        kelvin.tint_shift = 12;
        WhiteBalance fromGains;
        fromGains.neutral_gains = white_balance_gains(kelvin, f);
        const auto recovered = white_balance_temperature(fromGains, f);
        if (std::abs(recovered[0] - temperature) >= temperature * .005f || std::abs(recovered[1] - 12) >= .2f)
            std::cerr << "WB roundtrip " << temperature << " K / 12 -> " << recovered[0] << " K / "
                      << recovered[1] << '\n';
        require(std::abs(recovered[0] - temperature) < temperature * .005f &&
                    std::abs(recovered[1] - 12) < .2f,
                "Kelvin/tint camera conversion did not roundtrip");
    }
    kelvin.kelvin = 7500;
    kelvin.tint_shift = 0;
    const auto warmer = white_balance_gains(kelvin, f);
    kelvin.kelvin = 4500;
    const auto cooler = white_balance_gains(kelvin, f);
    require(warmer[0] > cooler[0] && warmer[2] < cooler[2], "Higher Kelvin should warm the image");
    kelvin.tint_shift = 30;
    const auto magenta = white_balance_gains(kelvin, f);
    require(magenta[0] > cooler[0] && magenta[2] > cooler[2], "Positive tint should add magenta");
    grade = {};
    grade.shadows = 1;
    require(luma(grade_pixel({.02f, .02f, .02f}, grade)) / .02f > luma(grade_pixel({4, 4, 4}, grade)) / 4,
            "Shadow control does not favor shadows");
    grade = {};
    grade.highlights = -1;
    require(luma(grade_pixel({4, 4, 4}, grade)) / 4 < luma(grade_pixel({.02f, .02f, .02f}, grade)) / .02f,
            "Highlight control does not favor highlights");
    grade = {};
    grade.blacks = 1;
    require(grade_pixel({0, 0, 0}, grade)[0] > 0, "Black lift does not lift black");
    grade = {};
    grade.contrast = .5f;
    require(grade_pixel({.03f, .03f, .03f}, grade)[0] < .03f && grade_pixel({1, 1, 1}, grade)[0] > 1,
            "Contrast pivot failed");
    require(std::abs(grade_pixel({.18f, .18f, .18f}, grade)[0] - .18f) < 1e-6, "Contrast moved middle gray");
    Curve curve{{0, 0}, {.5f, .65f}, {1, 1}};
    require(evaluate_curve(curve, .5f, 4) > .5f, "Curve control has no effect");
    require(evaluate_curve(curve, 20, 4) == 20 && evaluate_curve(curve, -.2f, 4) == -.2f,
            "Curve clipped signed/highlight headroom");
    const auto nearEndpoint = evaluate_curve(curve, std::nextafter(4.0f, 0.0f), 4);
    require(std::isfinite(nearEndpoint) && std::abs(nearEndpoint - 4) < 1e-5,
            "Curve endpoint rounding produced an invalid value");
    grade = {};
    grade.curves_enabled = true;
    grade.curves.channels[1] = curve;
    auto red = grade_pixel({.5f, .3f, .1f}, grade);
    require(red[0] > .5f && red[1] == .3f && red[2] == .1f, "RGB curve leaked into other channels");
    Vignette vignette;
    vignette.enabled = true;
    Image field(64, 64);
    std::fill(field.pixels.begin(), field.pixels.end(), Rgb{1, 1, 1});
    auto shaded = apply_color(field, {}, {}, vignette, f);
    require(shaded.pixels.front()[0] < .9f && shaded.pixels[32 * 64 + 32][0] == 1,
            "Vignette center/corner behavior failed");
}
void selective_layer_tests() {
    const Rgb orange = srgb_to_rec2020({1.15f, .6f, .3f});
    const Rgb gray{.4f, .4f, .4f};
    Grade grade;
    grade.curves_enabled = true;
    grade.curves.selective[HueSat].points = {{0, 0}, {1, 0}};
    const auto neutral = grade_pixel(orange, grade);
    require(std::abs(neutral[0] - luma(orange)) < 1e-5 && neutral[0] == neutral[2],
            "Hue vs Sat did not preserve luminance");
    require(grade_pixel(gray, grade) == gray, "Neutral color got a hue");
    grade.curves.selective[HueSat] = {};
    grade.curves.selective[SatLuma].points = {{0, .75f}, {1, .75f}};
    const auto brighter = grade_pixel(orange, grade);
    require(std::abs(brighter[0] - 2 * orange[0]) < 1e-6, "Selective curve clipped HDR");
    auto f = frame();
    Image image(f.width, f.height);
    std::fill(image.pixels.begin(), image.pixels.end(), orange);
    MaskGroup cloud;
    cloud.protect = true;
    MaskShape box;
    box.feather = 0;
    box.points = {{0, 0}, {64, 96}};
    cloud.shapes = {box};
    cloud.grade.exposure = -1;
    MaskGroup layer;
    layer.id = 2;
    layer.whole_image = true;
    layer.grade = grade;
    Edits edits;
    edits.masks = {cloud, layer};
    auto result = apply_masks(image, edits.masks, f);
    require(std::abs(result.pixels[10][0] - orange[0] / 2) < 1e-5 &&
                std::abs(result.pixels[100][0] - orange[0] * 2) < 1e-5, "Protected layer leaked");
    require(edits_from_json(edits_to_json(edits)) == edits, "Layer grade did not roundtrip");
    cloud.opacity = .5f;
    result = apply_masks(image, {cloud, layer}, f);
    require(std::abs(result.pixels[10][0] - orange[0] * 1.125f) < 1e-5, "Partial protection failed");
    cloud.enabled = false;
    result = apply_masks(image, {cloud, layer}, f);
    require(std::abs(result.pixels[10][0] - orange[0] * 2) < 1e-5, "A bypassed layer retained protection");
    edits.grade.curves.selective[HueHue].points.front().y = .75f;
    rejects([&] { validate_edits(edits, f.width, f.height); }, "Invalid hue seam accepted");
}
void refinement_tests() {
    Curve points{{0, 0}, {.2f, .7f}, {.4f, .2f}, {.65f, .8f}, {1, .45f}};
    const auto slopes = curve_slopes(points);
    for (const auto &point : points)
        require(std::abs(curve_coordinate(points, point.x, slopes) - point.y) < 1e-6,
                "Spline missed a control point");
    for (std::size_t i = 1; i < points.size(); ++i) {
        for (int sample = 0; sample <= 100; ++sample) {
            const float x = std::lerp(points[i - 1].x, points[i].x, sample / 100.f);
            const float y = curve_coordinate(points, x, slopes);
            require(y >= std::min(points[i - 1].y, points[i].y) - 1e-6 &&
                        y <= std::max(points[i - 1].y, points[i].y) + 1e-6,
                    "Spline rang past its local endpoints");
        }
    }
    require(std::abs(curve_coordinate(points, .1f, slopes) - curve_coordinate(points, .1f)) > .02f,
            "Smooth curve still uses straight segments");
    // Vertical edits must never push another tone the opposite way. Exercise
    // flat, descending and steep segments as well as edits across their limits.
    for (size_t i = 0; i < points.size(); ++i) {
        auto lowered = points;
        lowered[i].y = 0;
        for (int n = 0; n <= 1000; ++n) {
            const float x = n / 1000.f;
            const auto sample = [&](const Curve &curve) {
                return curve_coordinate(curve, x, {}, CurveInterpolation::LocalSmooth);
            };
            const auto before = sample(points), after = sample(lowered);
            require(after <= before + 1e-6f, "Lowering a local point lifted another tone");
            if ((i > 0 && x < points[i - 1].x) || (i + 1 < points.size() && x > points[i + 1].x))
                require(before == after, "Local curve changed beyond neighboring anchors");
        }
    }
    Edits saved;
    saved.grade.curves_enabled = true;
    saved.grade.curves.channels[0] = points;
    MaskGroup region;
    region.id = 1;
    region.grade.curves_enabled = true;
    region.grade.curves.channels[1] = points;
    saved.masks = {region};
    saved.grade.curves.amount[0] = .6f;
    saved.noise.detail = .7f;
    saved.defringe.enabled = true;
    saved.defringe.purple_hue = 285;
    auto json = edits_to_json(saved);
    require(edits_from_json(json) == saved, "Refinement settings did not roundtrip");
    json["grade"]["curves"].erase("interpolation");
    json["masks"][0]["grade"]["curves"].erase("interpolation");
    require(edits_from_json(json).masks[0].grade.curves.interpolation == CurveInterpolation::Smooth,
            "Existing local adjustment curves changed on load");
    require(edits_from_json(json).grade.curves.interpolation == CurveInterpolation::Smooth,
            "Existing smooth curves must retain their original interpolation");
    json["grade"]["curves"].erase("smooth");
    json["grade"]["curves"].erase("amount");
    json["noise"].erase("detail");
    json.erase("defringe");
    const auto legacy = edits_from_json(json);
    require(legacy.grade.curves.interpolation == CurveInterpolation::Linear &&
                legacy.grade.curves.amount[0] == 1 && legacy.noise.detail == .5f && !legacy.defringe.enabled,
            "Old project rendering defaults changed");
    auto invalid = edits_to_json(saved);
    invalid["defringe"]["radius"] = 2.5;
    rejects([&] { edits_from_json(invalid); }, "Fractional defringe radius accepted");
    invalid = edits_to_json(saved);
    invalid["grade"]["curves"]["amount"] = {1, 1};
    rejects([&] { edits_from_json(invalid); }, "Incomplete curve strengths accepted");

    Image edge(65, 17);
    for (int y = 0; y < edge.height; ++y)
        for (int x = 0; x < edge.width; ++x) {
            auto &v = edge.pixels[y * edge.width + x];
            v = x < 32 ? Rgb{.1f, .1f, .1f} : Rgb{4, 4, 4};
            if (x == 31 || (x >= 8 && x < 18))
                v = srgb_to_rec2020({1.4f, .7f, 1.4f});
            if (x == 33)
                v = srgb_to_rec2020({.6f, 1.2f, .6f});
        }
    Defringe fringe;
    fringe.enabled = true;
    fringe.purple = fringe.green = 1;
    fringe.protection = 0;
    const auto corrected = apply_color(edge, {}, {}, {}, frame(65, 17), {}, fringe);
    for (std::size_t i = 0; i < edge.pixels.size(); ++i)
        require(std::abs(luma(edge.pixels[i]) - luma(corrected.pixels[i])) < 2e-6,
                "Defringe changed luminance");
    for (int x : {31, 33}) {
        const auto &v = corrected.pixels[8 * 65 + x];
        require(*std::max_element(v.begin(), v.end()) - *std::min_element(v.begin(), v.end()) < 1e-5,
                "Purple/green edge color was not removed");
    }
    require(corrected.pixels[8 * 65 + 12] == edge.pixels[8 * 65 + 12], "Defringe changed a flat real color");
    require(corrected.pixels[8 * 65 + 60] == Rgb{4, 4, 4}, "Defringe clipped HDR white");
    fringe.enabled = false;
    require(apply_color(edge, {}, {}, {}, frame(65, 17), {}, fringe).pixels == edge.pixels,
            "Disabled defringe changed pixels");
    require(defringe_amount(srgb_to_rec2020({2, .1f, .1f}), 0, 4, saved.defringe) == 0,
            "Defringe changed a non-target red hue");
    Image texture(32, 32);
    for (std::size_t i = 0; i < texture.pixels.size(); ++i) {
        const float v = i % 2 ? .24f : .12f;
        texture.pixels[i] = {v, v, v};
    }
    NoiseReduction noise{true, 1, 0, 2};
    noise.detail = 0;
    const auto soft = apply_details(texture, noise, {});
    noise.detail = 1;
    const auto detailed = apply_details(texture, noise, {});
    require(std::abs(detailed.pixels[500][0] - detailed.pixels[501][0]) >
                std::abs(soft.pixels[500][0] - soft.pixels[501][0]) + .02f,
            "Keep fine detail did not preserve texture");
}
void detail_tests() {
    Image noisy(96, 260);
    std::mt19937 random(42);
    std::normal_distribution<float> noise(0, .012f);
    for (auto &pixel : noisy.pixels)
        pixel = {.18f + noise(random), .18f + noise(random), .18f + noise(random)};
    NoiseReduction nr;
    nr.enabled = true;
    nr.luminance = .8f;
    nr.chroma = .8f;
    const auto clean = apply_details(noisy, nr, {});
    double before = 0, after = 0;
    for (std::size_t i = 0; i < noisy.pixels.size(); ++i)
        for (int c = 0; c < 3; ++c) {
            before += std::pow(noisy.pixels[i][c] - .18, 2);
            after += std::pow(clean.pixels[i][c] - .18, 2);
        }
    require(after < before * .7, "Noise reduction did not lower flat-field variance");
    // A pure hue edge at identical luminance must survive color-only smoothing.
    Image chromaEdge(95, 63);
    for (int y = 0; y < chromaEdge.height; ++y)
        for (int x = 0; x < chromaEdge.width; ++x) {
            const float l = .15f + .02f * float((x + y) % 2);
            const float offset = x < 48 ? -.11f : .11f;
            chromaEdge.pixels[y * chromaEdge.width + x] = {l + offset, l - .2627f / .678f * offset, l};
        }
    NoiseReduction blotch = NoiseReduction::portrait();
    blotch.chroma = blotch.luminance = 0;
    blotch.blotches = 1;
    const auto guarded = apply_details(chromaEdge, blotch, {});
    for (size_t i = 0; i < guarded.pixels.size(); ++i) {
        const auto &p = guarded.pixels[i], &original = chromaEdge.pixels[i];
        const double error =
            .2627 * (p[0] - original[0]) + .678 * (p[1] - original[1]) + .0593 * (p[2] - original[2]);
        require(std::abs(error) < 1e-6, "Color-only cleanup changed brightness texture");
        require(std::abs(p[0] - original[0]) < .012f,
                "Color cleanup blurred an equal-luminance color boundary");
    }
    Image shifted(96, 262);
    for (int y = 0; y < 262; ++y)
        for (int x = 0; x < 96; ++x)
            shifted.pixels[y * 96 + x] = noisy.pixels[std::clamp(y - 1, 0, 259) * 96 + x];
    auto shiftedClean = apply_details(shifted, nr, {});
    for (int y = 8; y < 252; ++y)
        for (int x = 8; x < 88; ++x)
            for (int c = 0; c < 3; ++c)
                require(std::abs(clean.pixels[y * 96 + x][c] - shiftedClean.pixels[(y + 1) * 96 + x][c]) <
                            1e-5,
                        "Noise tiles introduced seams");
    Image edge(96, 64);
    for (int y = 0; y < 64; ++y)
        for (int x = 0; x < 96; ++x) {
            float value = x < 48 ? .1f : 4;
            edge.pixels[y * 96 + x] = {value, value, value};
        }
    auto denoised = apply_details(edge, nr, {});
    require(denoised.pixels[32 * 96 + 49][0] > 3.9f && denoised.pixels[32 * 96 + 46][0] < .15f,
            "Noise filter blurred a strong edge or clipped HDR");
    const auto hq = NoiseReduction::high_quality();
    require(nlohmann::json(hq).get<NoiseReduction>() == hq, "High-quality method did not round-trip");
    require(nlohmann::json{{"wavelet",true}}.get<NoiseReduction>().method == NoiseMethod::Wavelet &&
            nlohmann::json::object().get<NoiseReduction>().method == NoiseMethod::Bilateral,
            "Legacy noise method changed");
    auto hqEdge=apply_details(edge,hq,{});
    require(hqEdge.pixels[32*96+49][0]>3.99f && hqEdge.pixels[32*96+46][0]<.101f,
            "Patch denoise changed HDR step contrast");
    Image tiny(1,2);
    tiny.pixels={{-.1f,-.1f,-.1f},{3.f,3.f,3.f}};
    const auto tinyClean=apply_details(tiny,hq,{});
    require(std::abs(tinyClean.pixels[0][0]+.1f)<1e-4 && std::abs(tinyClean.pixels[1][0]-3)<1e-4,
            "Patch filter lost signed data or failed on a narrow crop");
    nr.method = NoiseMethod::Wavelet;
    const auto waveEdge = apply_details(edge,nr,{});
    require(waveEdge.pixels[32*96+49][0]>3.9f && waveEdge.pixels[32*96+46][0]<.15f, "Wavelet blurred HDR step");
    Sharpening halo{true,2,1,0,0,0};
    const auto overshoot = apply_details(edge,{},halo);
    halo.halo_limit = 1;
    const auto limited = apply_details(edge,{},halo);
    require(overshoot.pixels[32*96+48][0]>4.1f && limited.pixels[32*96+48][0]<4.0001f,
            "Sharpening halo suppression did not bound the bright edge");
    nr.enabled = false;
    require(apply_details(noisy, nr, {}).pixels == noisy.pixels, "Disabled noise filter changed pixels");
    Image impulse(33, 33);
    std::fill(impulse.pixels.begin(), impulse.pixels.end(), Rgb{.2f, .18f, .16f});
    impulse.pixels[16 * 33 + 16] = {.4f, .38f, .36f};
    Sharpening sharpen;
    sharpen.enabled = true;
    sharpen.amount = 1;
    sharpen.threshold = 0;
    auto sharpened = apply_details(impulse, {}, sharpen);
    require(sharpened.pixels[16 * 33 + 16][0] > .4f, "Sharpening did not increase detail");
    require(std::abs((sharpened.pixels[16 * 33 + 16][0] - sharpened.pixels[16 * 33 + 16][1]) - .02f) < 1e-6,
            "Luminance sharpening changed chroma");
    rejects([&] { apply_details(noisy, NoiseReduction{true, .8f, .8f, 3}, {}, [] { return true; }); },
            "Noise cancellation ignored");
}
void optics_geometry_scopes_tests() {
    const auto profiles = lens_profiles();
    require(!profiles.empty(), "Bundled lens database did not load");
    auto f = frame();
    Image grid(128, 96);
    for (int y = 0; y < 96; ++y)
        for (int x = 0; x < 128; ++x)
            grid.pixels[y * 128 + x] = srgb_to_rec2020({float(x) / 64, float(y) / 96, float(x) / 192});
    LensCorrection lens;
    lens.enabled = true;
    lens.profile = "none";
    lens.auto_scale = false;
    lens.manual_distortion = .15f;
    auto warped = correct_optics(grid, lens, {}, f);
    require(difference(grid, warped)["max_absolute_error"].get<double>() > .02,
            "Manual Lensfun distortion had no effect");
    lens.enabled = false;
    require(correct_optics(grid, lens, {}, f).pixels == grid.pixels,
            "Disabled lens module applied manual distortion");
    ChromaticAberration ca;
    ca.enabled = true;
    ca.profile = false;
    ca.red_scale = 1.01f;
    ca.blue_scale = .99f;
    auto corrected = correct_optics(grid, lens, ca, f);
    const int at = 48 * 128 + 15;
    const auto a = rec2020_to_srgb(grid.pixels[at]), b = rec2020_to_srgb(corrected.pixels[at]);
    require(std::abs(a[0] - b[0]) > 1e-4 && std::abs(a[2] - b[2]) > 1e-4,
            "CA did not shift red/blue channels");
    require(std::abs(a[1] - b[1]) < 1e-5, "CA shifted the green reference channel");
    for (int c = 0; c < 3; ++c) {
        Image values(33, 97);
        values.pixels.front() = {-12, 0, 1000};
        validate_finite(values);
        for (float invalid : {std::numeric_limits<float>::quiet_NaN(), std::numeric_limits<float>::infinity(),
                              -std::numeric_limits<float>::infinity()}) {
            values.pixels.back()[c] = invalid;
            rejects([&] { validate_finite(values); }, "Non-finite channel passed validation");
        }
    }
    // Exercise actual database calibration as well as the manual fallbacks.
    f.metadata["camera_make"] = "Sony";
    f.metadata["camera_model"] = "ILCE-7M2";
    f.metadata["lens_make"] = "Sony";
    f.metadata["lens_model"] = "FE 24-105mm f/4 G OSS";
    f.metadata["focal_length_mm"] = 24.0;
    f.metadata["aperture"] = 4.0;
    lens = {};
    lens.enabled = true;
    lens.auto_scale = false;
    const auto status = lens_status(lens, {}, f);
    require(!status.profile_id.empty() && status.distortion && status.ca && status.vignetting,
            "Lens metadata did not match the bundled calibration");
    const auto calibrated = correct_optics(grid, lens, {}, f);
    require(difference(grid, calibrated)["max_absolute_error"].get<double>() > .001,
            "Profile distortion had no effect");
    lens.distortion = false;
    lens.vignetting = true;
    Image signedField(128, 96);
    std::fill(signedField.pixels.begin(), signedField.pixels.end(), Rgb{-.2f, 1, 4});
    const auto brightened = correct_optics(signedField, lens, {}, f);
    const auto &corner = brightened.pixels.front();
    require(corner[0] < -.2f && corner[1] > 1 && corner[2] > 4,
            "Profile vignetting clipped signed or HDR values");
    require(std::abs(corner[2] / corner[0] + 20) < 1e-4, "Profile vignetting changed channel ratios");
    lens.vignetting_strength = .5f;
    const auto partial = correct_optics(signedField, lens, {}, f);
    require(std::abs(partial.pixels.front()[1] - std::sqrt(corner[1])) < 1e-5,
            "Half profile correction must apply half the measured EV");
    lens.enabled = false;
    ca = {};
    ca.enabled = true;
    const auto profileCa = correct_optics(grid, lens, ca, f);
    require(difference(grid, profileCa)["max_absolute_error"].get<double>() > 1e-5,
            "Profile CA had no effect when lens distortion was disabled");
    Image six(3, 2);
    for (int i = 0; i < 6; ++i)
        six.pixels[i] = {float(i), float(i), float(i)};
    Geometry geometry;
    geometry.enabled = true;
    geometry.quarter_turns = 1;
    const auto oriented = apply_geometry(six, geometry, 5);
    require(oriented.width == 3 && oriented.height == 2 && oriented.pixels == six.pixels,
            "Camera orientation plus rotation incorrect");
    Image eight(8, 6);
    for (int i = 0; i < 48; ++i)
        eight.pixels[i] = {float(i), float(i), float(i)};
    geometry = {};
    geometry.enabled = true;
    geometry.left = .25f;
    geometry.top = .25f;
    geometry.right = .75f;
    geometry.bottom = .75f;
    const auto cropped = apply_geometry(eight, geometry, 0);
    require(cropped.width == 4 && cropped.height == 4, "Crop output dimensions incorrect");
    require(cropped.pixels.front() == eight.pixels[10] && cropped.pixels.back() == eight.pixels[37],
            "Crop resampled or selected wrong pixels");
    Image hdr(16, 4);
    std::fill(hdr.pixels.begin(), hdr.pixels.end(), Rgb{4, 4, 4});
    auto scopes = calculate_scopes(hdr, 0);
    require(scopes->samples == 64 && scopes->sdr.histogram[0][255] == 64,
            "SDR histogram white clipping/binning failed");
    require(scopes->hdr.histogram[0][191] == 64 && scopes->above_white_samples == 192,
            "HDR histogram lost above-white placement");
}
void persistence_cache_tests() {
    Edits edits;
    edits.grade.exposure = 2;
    edits.grade.exposure_enabled = false;
    edits.white_balance.temperature = .2f;
    edits.white_balance.kelvin = 5200;
    edits.white_balance.tint_shift = 8;
    edits.noise = {true, .5f, .7f, 2};
    edits.grade.curves_enabled = true;
    edits.grade.curves.channels[0] = {{0, 0}, {.4f, .5f}, {1, 1}};
    edits.lens.profile = "none";
    edits.ca.red_scale = 1.001f;
    edits.geometry.left = .1f;
    edits.local_enabled = false;
    auto json = edits_to_json(edits);
    require(edits_from_json(json) == edits, "Adjustments/disabled values did not roundtrip");
    auto invalid = json;
    invalid["noise"]["radius"] = 2.5;
    rejects([&] { edits_from_json(invalid); }, "Fractional radius accepted");
    invalid = json;
    invalid["geometry"]["right"] = .1;
    rejects([&] { edits_from_json(invalid); }, "Empty crop accepted");
    invalid = json;
    invalid["grade"]["curves"]["channels"][0][1]["x"] = 0;
    rejects([&] { edits_from_json(invalid); }, "Overlapping curve points accepted");
    nlohmann::json legacy = {{"algorithm", "amaze"},
                             {"highlights", "none"},
                             {"grade", {{"exposure", 1}, {"saturation", 1}}},
                             {"regions", nlohmann::json::array()}};
    require(edits_from_json(legacy).grade.exposure == 1 && !edits_from_json(legacy).noise.enabled,
            "Legacy settings migration changed defaults");
    Session session(frame());
    Edits defaults;
    const auto baseline = session.develop(defaults);
    defaults.noise.enabled = true;
    const auto reduced = session.develop(defaults);
    require(session.counters().detail_passes == 1, "Noise cache not populated");
    defaults.noise.enabled = false;
    require(session.develop(defaults) == baseline, "Disabled adjustment did not restore baseline");
    defaults.noise.enabled = true;
    require(session.develop(defaults) == reduced && session.counters().detail_passes == 1,
            "Re-enabling noise failed to reuse cached result");
    defaults.grade.exposure = 1;
    session.develop(defaults);
    require(session.counters().reconstructions == 1 && session.counters().detail_passes == 1,
            "Exposure invalidated reconstruction/noise caches");
}
}
void mask_tests() {
    MaskShape a;
    a.points = {{10, 10}, {70, 70}};
    a.feather = 0;
    MaskShape b = a;
    b.id = 2;
    b.points = {{40, 40}, {90, 90}};
    MaskGroup g;
    g.shapes = {a, b};
    g.grade.exposure = -1;
    require(mask_group_weight(g, 50, 50, {4, 4, 4}) == 1, "Overlapping Add masks accumulated strength");
    g.shapes[1].operation = "subtract";
    require(mask_group_weight(g, 50, 50, {4, 4, 4}) == 0 && mask_group_weight(g, 20, 20, {4, 4, 4}) == 1,
            "Subtract mask failed");
    g.shapes[1].operation = "intersect";
    require(mask_group_weight(g, 50, 50, {4, 4, 4}) == 1 && mask_group_weight(g, 20, 20, {4, 4, 4}) == 0,
            "Intersect mask failed");
    g.shapes = {a};
    g.range.luminance = true;
    g.range.low = 2;
    g.range.high = 6;
    require(mask_group_weight(g, 20, 20, {4, 4, 4}) == 1 &&
                mask_group_weight(g, 20, 20, {.18f, .18f, .18f}) == 0,
            "Brightness range clipped HDR or included gray");
    g.range = {};
    Image input(128, 96);
    std::fill(input.pixels.begin(), input.pixels.end(), Rgb{-.2f, 1, 4});
    const auto result = apply_masks(input, {g}, frame());
    require(result.pixels[0] == input.pixels[0], "Mask changed outside pixels");
    require(result.pixels[20 * 128 + 20] == Rgb{-.1f, .5f, 2}, "Masked exposure clipped signed/HDR values");
    g.enabled = false;
    require(apply_masks(input, {g}, frame()).pixels == input.pixels, "Disabled set changed image");
    g.enabled = true;
    g.invert = true;
    g.shapes.clear();
    require(apply_masks(input, {g}, frame()).pixels == input.pixels, "Empty inverted set affected image");
    MaskShape poly;
    poly.kind = "polygon";
    poly.points = {{10, 10}, {70, 10}, {10, 70}};
    poly.feather = 0;
    require(mask_weight(poly, 20, 20) == 1 && mask_weight(poly, 60, 60) == 0, "Polygon fill wrong");
    poly.feather = 10;
    require(std::abs(mask_weight(poly, 15, 20) - .5f) < 1e-6, "Polygon feather wrong");
    Edits e;
    g.shapes = {a, poly};
    g.shapes[1].id = 2;
    e.masks = {g};
    Region r{1, 10, 10, 60, 60, "lmmse", 1, 0, true};
    r.polygon = poly.points;
    e.regions = {r};
    require(region_weight(r, 20, 20) == 1 && region_weight(r, 60, 60) == 0, "RAW polygon ignored");
    const auto json = edits_to_json(e);
    require(edits_from_json(json) == e, "Mask persistence lost edits");
    auto bad = json;
    bad["masks"][0]["shapes"][0]["id"] = 1.5;
    rejects([&] { edits_from_json(bad); }, "Fractional mask ID accepted");
    bad = json;
    bad["masks"][0]["shapes"][0]["points"][0]["x"] = -1;
    rejects([&] { edits_from_json(bad); }, "Negative mask coordinate accepted");
    Session session(frame());
    e = {};
    session.develop(e);
    const auto c = session.counters();
    g = {};
    g.shapes = {a};
    g.grade.exposure = -1;
    e.masks = {g};
    session.develop(e);
    e.masks[0].grade.exposure = -2;
    session.develop(e);
    require(session.counters().reconstructions == c.reconstructions &&
                session.counters().compositions == c.compositions,
            "Normal mask edit invalidated RAW reconstruction");
}
void isolation_tests() {
    Image raw(128, 96), global(128, 96);
    std::fill(raw.pixels.begin(), raw.pixels.end(), Rgb{-.2f, 1, 4});
    std::fill(global.pixels.begin(), global.pixels.end(), Rgb{-.8f, 4, 16});
    MaskShape shape;
    shape.points = {{10, 10}, {110, 80}};
    shape.feather = 0;
    MaskGroup a;
    a.name = "First";
    a.shapes = {shape};
    a.grade.exposure = 1;
    auto b = a;
    b.id = 2;
    b.name = "Second";
    b.grade.exposure = -1;
    b.ignore_global = true;
    const size_t center = 40 * 128 + 50;
    auto result = apply_masks(global, {a, b}, frame(), {}, &raw);
    require(result.pixels[center] == raw.pixels[center],
            "Ignore global removed preceding ordinary local edits");
    require(result.pixels[0] == global.pixels[0], "Isolation changed pixels outside coverage");
    b.exclusive = true;
    b.ignore_global = false;
    result = apply_masks(global, {b, a}, frame(), {}, &raw);
    require(result.pixels[center] == Rgb{-.4f, 2, 8}, "Exclusive set inherited another local edit");
    require(result.pixels == apply_masks(global, {a, b}, frame(), {}, &raw).pixels,
            "Exclusive depends on list order");
    b.ignore_global = true;
    result = apply_masks(global, {a, b}, frame(), {}, &raw);
    require(result.pixels[center] == Rgb{-.1f, .5f, 2},
            "Combined isolation did not use reconstruction baseline");
    b.opacity = .5;
    result = apply_masks(global, {a, b}, frame(), {}, &raw);
    require(std::abs(result.pixels[center][1] - 4.25f) < 1e-6,
            "Exclusive strength must blend against ordinary stack");
    a.exclusive = true;
    rejects([&] { validate_mask_exclusivity({a, b}, 128, 96); }, "Overlapping exclusive sets accepted");
    b.range.luminance = true;
    b.range.low = 14;
    rejects([&] { validate_mask_exclusivity({a, b}, 128, 96); },
            "Range changes bypassed geometric exclusivity");
    b.enabled = false;
    validate_mask_exclusivity({a, b}, 128, 96);
    b.enabled = true;
    b.opacity = 0;
    validate_mask_exclusivity({a, b}, 128, 96);
    b.opacity = 1;
    b.shapes[0].points = {{112, 10}, {126, 80}};
    validate_mask_exclusivity({a, b}, 128, 96);
    b.shapes[0].points = {{40, 30}, {70, 50}};
    auto hole = b.shapes[0];
    hole.id = 2;
    hole.operation = "subtract";
    a.shapes.push_back(hole);
    validate_mask_exclusivity({a, b}, 128, 96);
    a.shapes[1].feather = 3;
    rejects([&] { validate_mask_exclusivity({a, b}, 128, 96); }, "Feathered overlap was missed");
    Edits e;
    e.masks = {b};
    require(edits_from_json(edits_to_json(e)) == e, "Isolation flags did not persist");
    // A true baseline bypass includes global detail, not only global color.
    Session session(frame());
    const auto baseline = session.compose({});
    e = {};
    e.grade.exposure = 2;
    e.noise.enabled = true;
    e.sharpening.enabled = true;
    b.shapes = {shape};
    b.range = {};
    b.ignore_global = true;
    b.exclusive = true;
    b.grade = {};
    e.masks = {b};
    result = *session.develop(e);
    require(result.pixels[center] == baseline->pixels[center],
            "Ignore global retained global noise/sharpening");
    const auto scope = calculate_scopes(
        result, 5, {}, [&](int x, int y) { return mask_group_weight(b, x + .5f, y + .5f, {}) > 0; });
    require(scope->samples == 7000, "Local histogram did not select sensor-space coverage");
    const auto empty = calculate_scopes(result, 0, {}, [](int, int) { return false; });
    require(empty->samples == 0 && empty->minimum == 0 && empty->maximum == 0,
            "Empty local histogram has invalid statistics");
}
void coordinate_tests() {
    auto f = frame();
    Image xy(f.width, f.height);
    for (int y = 0; y < f.height; ++y)
        for (int x = 0; x < f.width; ++x)
            xy.pixels[y * f.width + x] = {(x + .5f) / f.width, (y + .5f) / f.height, 0};
    const MaskSpace sensorSpace{};
    for (int orientation = 0; orientation < 8; ++orientation)
        for (int turn = 0; turn < 4; ++turn) {
            MaskSpace view;
            view.orientation = orientation;
            view.geometry.enabled = true;
            view.geometry.quarter_turns = turn;
            view.geometry.flip_horizontal = turn % 2;
            view.geometry.flip_vertical = orientation % 2;
            view.geometry.straighten = 7;
            view.geometry.fill = turn % 2;
            view.geometry.left = .12f;
            view.geometry.right = .85f;
            view.geometry.top = .08f;
            view.geometry.bottom = .92f;
            MaskGeometry mapping(f, view);
            const auto developed = apply_geometry(xy, view.geometry, orientation);
            for (int y = 10; y < developed.height - 10; y += 11)
                for (int x = 10; x < developed.width - 10; x += 13) {
                    const auto q = mapping.into(sensorSpace, {x + .5, y + .5});
                    const auto back = mapping.outof(sensorSpace, q);
                    require(std::hypot(back[0] - x - .5, back[1] - y - .5) < 1e-8,
                            "Crop/rotation coordinate roundtrip drift");
                    if (q[0] > 4 && q[1] > 4 && q[0] < f.width - 4 && q[1] < f.height - 4) {
                        const auto p = developed.pixels[y * developed.width + x];
                        require(std::abs(p[0] * f.width - q[0]) < .08 &&
                                    std::abs(p[1] * f.height - q[1]) < .08,
                                "Mask projection disagrees with crop/straighten pixels");
                    }
                }
        }
    MaskSpace authored;
    authored.lens.enabled = true;
    authored.lens.source = "manual";
    authored.lens.auto_scale = false;
    authored.lens.manual_distortion = .18f;
    OpticalMap optical(authored.lens, {}, f);
    const auto warped = correct_optics(xy, authored.lens, {}, f);
    for (int y = 12; y < 84; y += 7)
        for (int x = 12; x < 116; x += 7) {
            const auto source = optical.to_sensor({x + .5, y + .5});
            const auto inverse = optical.from_sensor(source);
            require(std::hypot(inverse[0] - x - .5, inverse[1] - y - .5) < .01,
                    "Lens inverse does not track original photo geometry");
            const auto p = warped.pixels[y * f.width + x];
            if (std::abs(p[0] * f.width - source[0]) >= .08 || std::abs(p[1] * f.height - source[1]) >= .08)
                std::cerr << "Lens coordinate at " << x << "," << y << " expected " << source[0] << ","
                          << source[1] << " actual " << p[0] * f.width << "," << p[1] * f.height << "\n";
            require(std::abs(p[0] * f.width - source[0]) < .08 && std::abs(p[1] * f.height - source[1]) < .08,
                    "Mask lens mapping differs from photo remapping");
        }
    authored.orientation = 5;
    authored.geometry.enabled = true;
    authored.geometry.left = .1;
    authored.geometry.right = .9;
    authored.geometry.straighten = -9;
    MaskShape shape;
    shape.anchored = true;
    shape.space = authored;
    shape.points = {{20, 20}, {60, 80}};
    shape.feather = 3;
    const auto truth = shape;
    for (int repeat = 0; repeat < 12; ++repeat) {
        MaskSpace now;
        now.lens.enabled = repeat % 2;
        now.lens.source = "manual";
        now.lens.manual_distortion = -.12;
        now.lens.auto_scale = false;
        MaskGeometry mapping(f, now);
        const auto field = mapping.field(authored);
        const auto current = mapping.outof(authored, {40, 45});
        const auto exact = mapping.into(authored, current);
        const auto cached = field->at(float(current[0]), float(current[1]));
        require(std::hypot(exact[0] - 40, exact[1] - 45) < .01,
                "Authored selection changed after lens edits");
        require(std::hypot(cached[0] - 40, cached[1] - 45) < .035,
                "Cached mask projection error exceeds tolerance");
        require(projected_mask_weight(shape, float(current[0]), float(current[1]), field.get()) > .999f,
                "Mask no longer follows selected feature");
        require(shape == truth, "Reprojection rewrote the authored selection");
    }
    Edits e;
    MaskGroup group;
    group.shapes = {shape};
    e.masks = {group};
    require(edits_from_json(edits_to_json(e)) == e, "Authoring geometry did not persist");
    MaskShape brush;
    brush.kind = "brush";
    brush.points = {{40, 40}};
    brush.radius = 20;
    brush.feather = 10;
    require(mask_weight(brush, 40, 40) == 1 && std::abs(mask_weight(brush, 55, 40) - .5f) < 1e-6 &&
                mask_weight(brush, 60, 40) == 0,
            "Brush softness falloff is wrong");
    brush.feather = 0;
    require(mask_weight(brush, 59, 40) == 1, "Hard brush softened its interior");
}
void raster_tests() {
    MaskShape shape;
    shape.kind = "raster";
    shape.points = {{10, 20}, {30, 40}};
    shape.feather = 0;
    shape.raster = {
        2, 2,
        std::make_shared<const std::vector<unsigned char>>(std::vector<unsigned char>{0, 255, 128, 64})};
    validate_mask(shape, 128, 96);
    require(mask_weight(shape, 5, 25) == 0 && mask_weight(shape, 25, 25) == 1,
            "Raster mask bounds/sample wrong");
    require(std::abs(mask_weight(shape, 15, 35) - 128 / 255.f) < 1e-6, "Raster coverage lost precision");
    MaskGroup group;
    group.shapes = {shape};
    Edits e;
    e.masks = {group};
    const auto json = edits_to_json(e);
    require(edits_from_json(json) == e, "Raster project roundtrip changed pixels");
    auto bad = json;
    bad["masks"][0]["shapes"][0]["raster"]["rle"] = "ffff00";
    rejects([&] { edits_from_json(bad); }, "Raster run length overflow accepted");
    bad = json;
    bad["masks"][0]["shapes"][0]["raster"]["width"] = 99999;
    rejects([&] { edits_from_json(bad); }, "Oversized raster accepted");
}
void edge_tests() {
    for (const auto &curve : {"smooth", "linear", "hold", "taper"}) {
        MaskFeather f{true, -6, 2, curve, true};
        require(feather_weight(-6, f) == 1 && feather_weight(2, f) == 0, "Feather endpoints changed");
        float previous = 1;
        for (int i = -80; i <= 40; ++i) {
            const float v = feather_weight(i / 10.f, f);
            require(v >= 0 && v <= 1 && v <= previous + 1e-6, "Nonmonotone feather");
            previous = v;
        }
    }
    MaskFeather centered{true, -4, 4, "smooth", true};
    require(feather_weight(0, centered) == .5f, "Centered feather is not 50% at the outline");
    MaskShape rectangle;
    rectangle.points = {{20, 20}, {60, 60}};
    rectangle.feathering = {true, 0, 8, "linear", true};
    require(std::abs(mask_weight(rectangle, 64, 40) - .5f) < 1e-6,
            "Outward vector feather does not extend outside");
    require(mask_weight(rectangle, 66, 66) == 0, "Rectangular outside feather used square corner distance");
    MaskSource s;
    s.width = s.height = 64;
    auto logits = std::make_shared<std::vector<float>>(4096, -10.f);
    for (int y = 8; y < 56; ++y)
        for (int x = 8; x < 56; ++x)
            (*logits)[y * 64 + x] = 10;
    for (int y = 20; y < 22; ++y)
        for (int x = 20; x < 22; ++x)
            (*logits)[y * 64 + x] = -10;
    for (int y = 32; y < 40; ++y)
        for (int x = 32; x < 40; ++x)
            (*logits)[y * 64 + x] = -10;
    for (int y = 20; y < 24; ++y)
        for (int x = 8; x < 15; ++x)
            (*logits)[y * 64 + x] = -10;
    s.logits = logits;
    s.guide = {256, 256, std::make_shared<const std::vector<unsigned char>>(65536, 128)};
    const auto original = refine_mask(s, {}, {});
    MaskEdgeSettings clean{true, false, 12, 8, .7f};
    const auto filled = refine_mask(s, clean, {});
    const auto at = [](const RasterMask &r, int x, int y) { return (*r.pixels)[y * r.width + x]; };
    require(at(original, 84, 84) == 0 && at(filled, 84, 84) == 255, "Small enclosed hole was not filled");
    require(at(filled, 140, 140) == 0, "Cleanup filled a hole above the size limit");
    require(at(filled, 40, 88) == 0, "Cleanup filled a gap connected to the exterior");
    const auto soft = refine_mask(s, clean, centered);
    require(at(soft, 31, 60) > 0 && at(soft, 31, 60) < 128 && at(soft, 32, 60) > 128 &&
                at(soft, 32, 60) < 255,
            "Native pixel feather ramp is misplaced");
    require(refine_mask(s, {}, {}) == original, "Reversible cleanup changed original scores");
    rejects([&] { refine_mask(s, clean, centered, [] { return true; }); }, "Refinement ignored cancellation");
    MaskShape shape;
    shape.kind = "raster";
    shape.points = {{0, 0}, {256, 256}};
    shape.source = s;
    shape.raster = soft;
    shape.edges = clean;
    shape.feathering = centered;
    shape.source.repairs = {{{{10.5f, 12.5f}, {70.5f, 12.5f}}, 6, 6, .5f, false},
                            {{{60.5f, 60.5f}, {60.5f, 60.5f}}, 8, 8, .5f, true}};
    shape.raster = refine_mask(shape.source, clean, centered);
    require(at(shape.raster, 44, 12) == 255 && at(shape.raster, 60, 60) == 0, "Mask repair failed");
    require(at(shape.raster, 44, 17) > 0 && at(shape.raster, 44, 17) < 255,
            "Soft painting lost fractional coverage");
    require(at(shape.raster, 66, 60) == 127, "Overlapping parts of one erase were applied twice");
    const auto changed = refine_mask(shape.source, {}, {});
    require(at(changed, 44, 12) == 255 && at(changed, 60, 60) == 0, "Refinement lost paint");
    auto reversed = shape.source.repairs;
    reversed.push_back({{{60.5f, 60.5f}}, 2, 2, 0, false});
    require(at(apply_repairs(soft, reversed), 60, 60) == 255, "Repainting a removed area failed");
    rejects([&] { apply_repairs(soft, reversed, [] { return true; }); }, "Repair ignored cancellation");
    reversed.front().radius_y = -1;
    rejects([&] { apply_repairs(soft, reversed); }, "Negative brush radius accepted");
    const auto json = nlohmann::json(shape);
    require(json.get<MaskShape>() == shape, "Refinement/source project roundtrip changed mask");
    Edits project;
    MaskGroup group;
    group.shapes = {shape, shape};
    group.shapes[1].id = 2;
    project.masks = {group};
    const auto saved = edits_to_json(project);
    require(saved.at("mask_guides").size() == 1, "Shared reference image was saved twice");
    const auto reopened = edits_from_json(saved);
    const auto &repaired = reopened.masks[0].shapes[0];
    require(refine_mask(repaired.source, repaired.edges, repaired.feathering) == repaired.raster,
            "Reopened repairs could not be regenerated from saved settings");
    require(reopened == project && reopened.masks[0].shapes[0].source.guide.pixels ==
                                       reopened.masks[0].shapes[1].source.guide.pixels,
            "Shared mask guide roundtrip failed");
    auto ai = project;
    auto &matte = ai.masks.front().shapes.front();
    matte.source.matte = {256,256,std::make_shared<const std::vector<unsigned char>>(65536,87)};
    matte.source.matte_radius = 160;
    matte.edges.use_matte = true;
    matte.raster = refine_mask(matte.source,matte.edges,matte.feathering);
    require(at(matte.raster,100,100)==87 && at(matte.raster,60,60)==0 && at(matte.raster,44,12)==255,
            "Saved matte lost fractional coverage or manual overrides");
    require(edits_from_json(edits_to_json(ai)) == ai,"Matte round trip changed coverage");
    matte.edges.use_matte = false;
    require(refine_mask(matte.source,matte.edges,matte.feathering)==shape.raster,
            "Standard edges were not restored");
    {
        auto stack = ai;
        stack.geometry.enabled = true;
        stack.geometry.quarter_turns = 1;
        stack.geometry.top = .15f;
        EditLayer first, second;
        first.name = "Matte";
        first.adjustments.masks = stack.masks;
        first.adjustments.masks.front().shapes.front().edges.use_matte = true;
        auto &selected = first.adjustments.masks.front().shapes.front();
        selected.raster = refine_mask(selected.source, selected.edges, selected.feathering);
        second.id = 2;
        second.name = "Standard";
        second.adjustments.masks = project.masks;
        stack.layers = {first, second};
        auto restored = edits_from_json(edits_to_json(stack));
        require(restored == stack, "Layer mask edits did not survive rotation/crop round trip");
        auto stage = restored.stage(1);
        auto &target = stage.masks.front().shapes.front();
        target.source.repairs.clear();
        target.raster = refine_mask(target.source, target.edges, target.feathering);
        restored.setStage(1, stage);
        require(restored.masks == stack.masks && restored.layers.back() == second &&
                    restored.layers.front() != first, "Repair propagated across equal mask IDs");
    }
    {
        auto painted = ai;
        auto &m = painted.masks.front().shapes.front();
        m.source.paint_input = true;
        m.source.repairs = {{{{100.5f, 100.5f}}, 9, 9, 0, true}, {{{12.5f,12.5f}}, 7, 7, 0, false}};
        const auto binary = refine_mask(m.source, {}, {});
        require(at(binary, 109, 100) == 0 && at(binary, 110, 100) == 255 &&
                at(binary, 19, 12) == 255 && at(binary, 20, 12) == 0, "Paint boundaries are not binary");
        // Ordinary cleanup treats painted pixels and SAM's original pixels equally.
        const auto cleaned = refine_mask(m.source, {true,false,32,8,0}, {});
        require(at(cleaned,100,100)==255, "Hole cleanup did not see a painted opening");
        const auto softened = refine_mask(m.source, {}, centered);
        require(at(softened,109,100)>0 && at(softened,109,100)<255,
                "The shared feather must follow a painted edge");
        m.edges.use_matte = true;
        m.raster = refine_mask(m.source, m.edges, m.feathering);
        require(m.raster == m.source.matte && at(m.raster,100,100)==87 && at(m.raster,12,12)==87,
                "Paint overrode the refined alpha");
        require(edits_from_json(edits_to_json(painted)) == painted, "Edited SAM source failed to round trip");
    }
    matte.source.matte.width = 255;
    rejects([&] { validate_edits(ai); }, "Incompatible matte extent accepted");
    auto invalid = saved;
    invalid["masks"][0]["shapes"][0]["source"]["guide_ref"] = -1;
    rejects([&] { edits_from_json(invalid); }, "Invalid reference index accepted");
    auto bad = json;
    bad["raster"]["width"] = 255;
    rejects([&] { bad.get<MaskShape>(); }, "Compressed raster accepted wrong decompressed size");
    auto edgeScores = std::make_shared<std::vector<float>>(4096);
    for (int y = 0; y < 64; ++y)
        for (int x = 0; x < 64; ++x)
            (*edgeScores)[y * 64 + x] = std::clamp((31.5f - x) * 2, -10.f, 10.f);
    auto guide = std::make_shared<std::vector<unsigned char>>(65536);
    for (int y = 0; y < 256; ++y)
        for (int x = 0; x < 256; ++x)
            (*guide)[y * 256 + x] = x < 120 ? 220 : 30;
    s.logits = edgeScores;
    s.guide.pixels = guide;
    const auto before = refine_mask(s, {}, {}), after = refine_mask(s, {false, true, 12, 16, 1}, {});
    int errorBefore = 0, errorAfter = 0;
    for (int x = 0; x < 256; ++x) {
        errorBefore += ((at(before, x, 128) > 127) != (x < 120));
        errorAfter += ((at(after, x, 128) > 127) != (x < 120));
    }
    require(errorAfter < errorBefore,
            "Image-guided edge refinement did not improve the displaced synthetic boundary");
    std::cout << "Edge refinement boundary error: " << errorBefore << " -> " << errorAfter << " pixels\n";
}
void coverage_cache_tests() {
    auto f = frame();
    Image input(f.width, f.height);
    for (int y = 0; y < f.height; ++y)
        for (int x = 0; x < f.width; ++x)
            input.pixels[size_t(y) * f.width + x] = {x * .04f - .3f, y * .03f, (x + y) * .01f};
    LensCorrection current;
    current.enabled = true;
    current.source = "manual";
    current.auto_scale = false;
    current.manual_distortion = -.12f;
    MaskCoverageCache cache(f, current);
    MaskGeometry geometry(f, {current, {}, {}, 0});
    for (const std::string kind : {"rectangle", "ellipse", "polygon", "brush", "linear", "raster"})
        for (bool anchored : {false, true})
            for (bool invert : {false, true}) {
                MaskShape s;
                s.kind = kind;
                s.points = {{30, 35}, {90, 47}};
                s.feathering = {true, -3, 9, "smooth"};
                if (kind == "polygon")
                    s.points = {{30, 20}, {95, 40}, {60, 70}};
                if (kind == "brush") {
                    s.points = {{30, 30}, {60, 40}, {70, 60}};
                    s.radius = 7;
                }
                if (kind == "raster") {
                    s.raster = {4, 4,
                                std::make_shared<const std::vector<unsigned char>>(std::vector<unsigned char>{
                                    0, 30, 80, 0, 30, 255, 255, 50, 0, 255, 128, 30, 0, 0, 0, 0})};
                }
                s.anchored = anchored;
                s.space.orientation = 5;
                s.space.geometry.enabled = true;
                s.space.geometry.straighten = 9;
                s.space.lens = current;
                s.space.lens.manual_distortion = .18f;
                MaskGroup g;
                g.shapes = {s};
                g.invert = invert;
                g.opacity = .8f;
                g.range.luminance = true;
                g.range.low = -2;
                g.range.high = 3;
                g.grade.exposure = -.7f;
                g.grade.saturation = .65f;
                g.defringe.enabled = true;
                g.defringe.purple = .6f;
                g.defringe.radius = 3;
                auto expected = input;
                const auto full = apply_color(input, g.grade, g.white_balance, {}, f, {}, g.defringe);
                const auto fields = mask_fields(g, geometry);
                for (int y = 0; y < f.height; ++y)
                    for (int x = 0; x < f.width; ++x) {
                        const auto j = size_t(y) * f.width + x;
                        float w = mask_group_weight(g, x + .5f, y + .5f, input.pixels[j], fields);
                        for (int c = 0; c < 3; ++c)
                            expected.pixels[j][c] = std::lerp(input.pixels[j][c], full.pixels[j][c], w);
                    }
                auto result = apply_masks(input, {g}, f, {}, nullptr, current, {}, &cache);
                require(result.pixels == expected.pixels,
                        "Bounded CPU mask changed color/feather/range/defringe pixels");
                const auto coverage = cache.coverage(g);
                g.grade.exposure = 2;
                require(cache.coverage(g) == coverage, "Color edit rebuilt geometric coverage");
            }
    cache.prune({});
    require(cache.bytes() == 0, "Deleted mask coverage retained memory");
    MaskGroup a, b;
    a.exclusive = b.exclusive = true;
    b.id = 2;
    MaskShape s;
    s.anchored = true;
    s.feather = 0;
    s.points = {{2, 2}, {8, 8}};
    a.shapes = {s};
    s.points = {{100, 80}, {110, 90}};
    b.shapes = {s};
    MaskCoverageCache bounded(f);
    bounded.validate({a, b});
    require(bounded.bytes() < 4096, "Anchored identity masks allocated full-image coverage");
    b.shapes[0] = a.shapes[0];
    rejects([&] { bounded.validate({a, b}); }, "Changed mask reused stale exclusive validation");

    a.invert = b.invert = true;
    const auto budget = size_t(f.width) * f.height * sizeof(float);
    MaskCoverageCache tiled(f, {}, {}, budget);
    const auto first = tiled.coverage(a);
    const auto full = bounded.coverage(b);
    const std::array tile = {3, 4, 12, 14};
    const auto clipped = tiled.coverage(b, {}, tile);
    require(clipped->bounds == tile, "Oversized mask was rasterized beyond the requested tile");
    for (int y = tile[1]; y < tile[3]; ++y)
        for (int x = tile[0]; x < tile[2]; ++x)
            require(clipped->weights[size_t(y - tile[1]) * (tile[2] - tile[0]) + x - tile[0]] ==
                        full->weights[size_t(y) * f.width + x],
                    "Clipped mask coverage changed a pixel within the tile");
    require(tiled.bytes() == budget && tiled.coverage(a, {}, tile) == first,
            "An uncached tile evicted coverage needed by neighboring tiles");

    bool cancelled = false;
    auto logits = std::make_shared<std::vector<float>>(16, 1.f);
    auto guide = std::make_shared<std::vector<unsigned char>>(256, 128);
    std::weak_ptr<const std::vector<unsigned char>> weak = guide;
    MaskSource source{4, 4, true, logits, {16, 16, guide}};
    {
        MaskRefinement refinement;
        refinement.refine(source, {}, {true, -2, 2, "smooth"});
        try {
            refinement.refine(source, {}, {}, [] { return true; });
        } catch (const Cancelled &) {
            cancelled = true;
        }
    }
    source = {};
    guide.reset();
    require(weak.expired(), "Closed refinement cache retained its guide");
    require(cancelled, "Mask refinement did not use the shared cancellation type");
}
void sparse_mask_benchmark() {
    if (!std::getenv("RAWDEV_MASK_BENCHMARK"))
        return;
    auto f = frame();
    f.width = 4000;
    f.height = 3000;
    f.metadata["width"] = f.width;
    f.metadata["height"] = f.height;
    Image input(f.width, f.height);
    std::fill(input.pixels.begin(), input.pixels.end(), Rgb{-.2f, .7f, 3});
    MaskShape s;
    s.kind = "brush";
    s.radius = 20;
    s.feather = 10;
    s.anchored = true;
    for (int i = 0; i < 32; ++i)
        s.points.push_back({1800.f + i * 3, 1400.f + std::sin(float(i)) * 20});
    MaskGroup g;
    g.shapes = {s};
    g.grade.exposure = -1;
    std::vector<StageTiming> measures;
    StageClock clock(measures);
    auto expected = input;
    const auto adjusted = apply_color(input, g.grade, g.white_balance, {}, f);
    for (int y = 0; y < f.height; ++y)
        for (int x = 0; x < f.width; ++x) {
            const auto j = size_t(y) * f.width + x;
            const float w = mask_group_weight(g, x + .5f, y + .5f, input.pixels[j]);
            for (int c = 0; c < 3; ++c)
                expected.pixels[j][c] = std::lerp(input.pixels[j][c], adjusted.pixels[j][c], w);
        }
    clock.mark("Previous full-image scalar mask");
    MaskCoverageCache cache(f);
    const auto result = apply_masks(input, {g}, f, {}, nullptr, {}, {}, &cache);
    clock.mark("Bounded coverage cold");
    const auto again = apply_masks(input, {g}, f, {}, nullptr, {}, {}, &cache);
    clock.mark("Bounded coverage reused");
    require(result.pixels == expected.pixels && again.pixels == expected.pixels, "Benchmark changed image");
    for (const auto &m : measures)
        std::cout << m.stage << ": " << m.milliseconds << " ms\n";
    std::cout << "Coverage retained: " << cache.bytes() << " bytes for 12 MP, 32-point brush\n";
}
int main() {
    try {
        sparse_mask_benchmark();
        coverage_cache_tests();
        color_tests();
        selective_layer_tests();
        refinement_tests();
        detail_tests();
        optics_geometry_scopes_tests();
        persistence_cache_tests();
        mask_tests();
        isolation_tests();
        coordinate_tests();
        raster_tests();
        edge_tests();
        std::cout << "Color, WB, noise, optics, geometry, scopes, persistence and cache checks passed\n";
        return 0;
    } catch (const std::exception &e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
