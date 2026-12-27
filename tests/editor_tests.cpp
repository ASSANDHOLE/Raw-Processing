#include "rawdev/editor.hpp"
#include "rawdev/reconstruction.hpp"
#include "rawdev/auto_estimate.hpp"
#ifdef RAWDEV_HAS_RAWNIND
#include "../src/rawnind.hpp"
#endif
#include <random>
#include <cmath>
#include <fstream>
#include <iostream>

namespace {
void require(bool ok, const char *message) {
    if (!ok)
        throw std::runtime_error(message);
}
template <class F> void rejects(F f, const char *message) {
    try {
        f();
    } catch (const std::exception &) {
        return;
    }
    throw std::runtime_error(message);
}
rawdev::RawFrame sensor(int width = 128, int height = 96, int flip = 0) {
    rawdev::RawFrame frame;
    frame.width = width;
    frame.height = height;
    frame.cfa[0][0] = 0;
    frame.cfa[0][1] = 1;
    frame.cfa[1][0] = 1;
    frame.cfa[1][1] = 2;
    frame.camera_to_srgb = {{{1, 0, 0}, {0, 1, 0}, {0, 0, 1}}};
    frame.metadata = {{"orientation_libraw", flip}};
    frame.mosaic.resize(rawdev::pixel_count(width, height));
    for (int y = 0; y < height; ++y)
        for (int x = 0; x < width; ++x) {
            const int c = frame.cfa[y % 2][x % 2];
            float value = 0.1f + 0.55f * ((x / 3 + y / 5) % 2) + 0.04f * c + 0.02f * std::sin(float(x + y));
            frame.mosaic[std::size_t(y) * width + x] = value * 65535;
        }
    return frame;
}
void raw_layout_tests() {
    using namespace rawdev;
    RawFrame linear;
    linear.layout = RawLayout::Linear;
    linear.width = linear.height = 128;
    linear.metadata = {{"orientation_libraw", 0}};
    linear.camera_to_srgb = {{{1, 0, 0}, {0, 1, 0}, {0, 0, 1}}};
    auto rgb = std::make_shared<Image>(128, 128);
    rgb->pixels[0] = {-0.01f, 0.5f, 2.5f};
    linear.linear = rgb;
    Edits defaults;
    defaults.raw_denoising.enabled = defaults.dual.enabled = true;
    defaults.highlights = HighlightMode::Inpaint;
    auto adjusted = defaults;
    adapt_raw_controls(adjusted, linear.layout);
    require(adjusted.algorithm == "linear" && !adjusted.raw_denoising.enabled &&
            !adjusted.dual.enabled && adjusted.highlights == HighlightMode::None,
            "Bayer controls leaked into linear RGB");
    Session session(linear);
    require(session.compose(defaults) == rgb && session.compose(adjusted) == rgb,
            "Linear RGB was copied, clipped or demosaiced");
    require(edits_from_json(edits_to_json(adjusted)) == adjusted, "Linear settings did not round-trip");
    require(defaults.raw_denoising.enabled && defaults.dual.enabled, "Changed Bayer defaults");
    rejects([&] { prepared_phase_whites(linear); }, "Estimated Bayer whites for RGB data");
    rejects([&] { auto bad = adjusted; bad.algorithm = "markesteijn3"; session.compose(bad); },
            "Accepted X-Trans processing of linear pixels");

    auto raw = sensor(240, 192);
    raw.layout = RawLayout::XTrans;
    const char *pattern[] = {"110112", "112110", "201021", "112110", "110112", "021201"};
    for (int y = 0; y < 6; ++y)
        for (int x = 0; x < 6; ++x)
            raw.xtrans[y][x] = pattern[y][x] - '0';
    const Rgb color{.21f, .42f, .32f};
    const auto expected = srgb_to_rec2020(color);
    for (int y = 0; y < raw.height; ++y)
        for (int x = 0; x < raw.width; ++x)
            raw.mosaic[y * raw.width + x] = color[raw.channel(y, x)] * 65535.f;
    auto fuji = defaults;
    adapt_raw_controls(fuji, raw.layout);
    require(fuji.algorithm == "markesteijn3" && !fuji.raw_denoising.enabled && !fuji.dual.enabled &&
            fuji.highlights == HighlightMode::Inpaint, "Wrong X-Trans defaults");
    for (const auto &choice : demosaicers(raw.layout)) {
        fuji.algorithm = choice.id;
        require(edits_from_json(edits_to_json(fuji)) == fuji, "X-Trans settings did not round-trip");
        auto image = reconstruct(raw, choice.id);
        validate_finite(image);
        for (int y = 16; y < raw.height - 16; ++y)
            for (int x = 16; x < raw.width - 16; ++x)
                for (int c = 0; c < 3; ++c)
                    require(std::abs(image.pixels[y * raw.width + x][c] - expected[c]) < .001f,
                            "X-Trans interpolation changed a constant color");
    }
    raw.xtrans[0][0] = 7;
    rejects([&] { reconstruct(raw, "markesteijn3"); }, "Accepted invalid X-Trans channel");
}
void estimate_tests() {
    using namespace rawdev;
    auto frame = sensor(512, 384);
    frame.metadata["camera_model"] = "ILCE-7CM2";
    frame.metadata["iso"] = 2000;
    frame.sensor_clip = {42000, 30000, 60000};
    const std::array<double, 3> slope{5.3161388594196e-5, 1.87973356547611e-5, 3.35057377373553e-5};
    const std::array<double, 3> intercept{1.60912595975191e-8, 1.69958510824893e-8, 2.01901047098283e-8};
    std::mt19937 gen(568);
    std::normal_distribution<double> normal;
    for (int y = 0; y < frame.height; ++y)
        for (int x = 0; x < frame.width; ++x) {
            const int c = frame.cfa[y & 1][x & 1];
            const double signal = .02 + .10 * x / frame.width;
            frame.mosaic[size_t(y) * frame.width + x] = float(
                frame.sensor_clip[c] * (signal + normal(gen) * std::sqrt(slope[c] * signal + intercept[c])));
        }
    Edits initial;
    initial.algorithm = "rcd";
    initial.grade.saturation = .82f;
    initial.grade.exposure = -.25f;
    EstimateOptions locks;
    locks.reconstruction = locks.bayer_cleanup = locks.denoise = locks.exposure = locks.white_balance = false;
    const auto matched = estimate_raw(frame, initial, locks);
    require(matched.edits == initial && !matched.crops.empty(), "Locked settings changed");
    require(matched.noise_source.find("profile +") != std::string::npos && matched.profile_ratio > .8 &&
                matched.profile_ratio < 1.2,
            "Camera profile failed sensor-white normalization / phase agreement");
    auto nikon = frame;
    nikon.metadata["camera_model"] = "NIKON Z 6";
    nikon.metadata["camera_make"] = "NIKON CORPORATION";
    nikon.metadata["iso"] = 1900;
    const auto interpolated = estimate_raw(nikon, initial, locks);
    require(interpolated.noise_source.find("Nikon Z 6 ISO profile +") != std::string::npos &&
                interpolated.used_sigma != interpolated.measured_sigma, "Nikon profile interpolation failed");
    nikon.metadata["camera_make"] = "Canon";
    require(estimate_raw(nikon, initial, locks).profile_ratio == 0, "Mismatched maker accepted");
    nikon.metadata["camera_model"] = "Canon EOS 5D Mark IV";
    require(estimate_raw(nikon, initial, locks).noise_source.find("Canon EOS 5D Mark IV") != std::string::npos,
            "Canon maker prefix lookup failed");
    nikon.metadata["iso"] = 999999;
    require(estimate_raw(nikon, initial, locks).profile_ratio == 0, "Extrapolated a camera profile");
    auto om = frame;
    om.metadata["camera_make"] = "OM Digital";
    om.metadata["camera_model"] = "OM-1";
    om.metadata["iso"] = 200;
    require(estimate_raw(om, initial, locks).noise_source.find("OM System OM-1") != std::string::npos,
            "LibRaw OM Digital maker alias was missed");
    auto wrong = frame;
    for (int y = 0; y < wrong.height; ++y)
        for (int x = 0; x < wrong.width; ++x) {
            const int c = wrong.cfa[y & 1][x & 1];
            const float mean = float((.02 + .10 * x / wrong.width) * wrong.sensor_clip[c]);
            auto &p = wrong.mosaic[size_t(y) * wrong.width + x];
            p = mean + 4 * (p - mean);
        }
    require(estimate_raw(wrong, initial, locks).noise_source.find("disagreed") != std::string::npos,
            "Incompatible profile overrode measured sensor noise");
    frame.metadata["camera_model"] = "Unknown model";
    require(estimate_raw(frame, initial, locks).noise_source.find("Sony") == std::string::npos,
            "Wrong camera matched");
    rejects([&] { estimate_raw(frame, initial, locks, [] { return true; }); }, "Cancellation ignored");
    std::fill(frame.mosaic.begin(), frame.mosaic.end(), 1000);
    locks.exposure = true;
    locks.white_balance = true;
    auto manual=initial;
    manual.white_balance.kelvin=5000;manual.white_balance.tint_shift=8;
    const auto kept=estimate_raw(frame,manual,locks);
    require(kept.edits.white_balance==manual.white_balance && kept.wb_reason.find("Kept current")!=std::string::npos,
            "Low-confidence estimate replaced the manual white balance");
    const auto dark = estimate_raw(frame, initial, locks);
    require(dark.edits.grade.exposure <= .5f && dark.edits.grade.saturation == .82f,
            "Lifted low-key scene or changed creative grade");
    frame.sensor_clip = {65535, 65535, 65535};
    locks.white_balance=false;
    const auto tailTest = [&](float tail, double expectedSdr) {
        for (int y = 0; y < frame.height; ++y)
            for (int x = 0; x < frame.width; ++x)
                frame.mosaic[size_t(y) * frame.width + x] = 65535.f * (x > frame.width * .96 ? tail : .25f);
        locks.hdr = false;
        const auto sdr = estimate_raw(frame, initial, locks);
        locks.hdr = true;
        locks.headroom = 2.3;
        const auto hdr = estimate_raw(frame, initial, locks);
        require(sdr.percentile == .90 && hdr.percentile == .90 &&
                    std::abs(hdr.edits.grade.exposure - 1.f) < 1e-5,
                "P90 diffuse exposure anchor incorrect");
        require(std::abs(sdr.edits.grade.exposure - expectedSdr) < 1e-5 &&
                    std::abs(sdr.sdr_trim - (1. - expectedSdr)) < 1e-5,
                "SDR P97 tail trim incorrect");
        require(hdr.edits.output_rolloff && hdr.edits.output_peak_nits == 1000 && edits_from_json(edits_to_json(hdr.edits)) == hdr.edits,
                "Output roll-off did not persist");
    };
    tailTest(.4f, 1.);
    tailTest(.55f, .85);
    tailTest(.85f, .65);
    require(std::abs(dark.edits.grade.exposure - .50f) < 1e-6, "Low-key upward cap incorrect");
    require(!matched.edits.output_rolloff, "Exposure lock enabled output roll-off");
    for (float peak : {1.f, 470.f / 203.f, 1000.f / 203.f}) {
        const bool hdr = peak > 1;
        const float knee = hdr ? std::max(1.f, .8f * peak) : .8f;
        Rgb at{knee, knee * .75f, -.03f};
        require(output_highlights(at, peak, hdr) == at, "Shoulder changed values at the knee");
        float previous = knee;
        for (float v : {knee + .001f, knee + .1f, peak + .5f, 10 * peak, 50 * peak}) {
            const auto out = output_highlights({v, .5f * v, -.25f * v}, peak, hdr);
            require(out[0] > previous && out[0] < peak && std::abs(out[1] / out[0] - .5) < 1e-5 &&
                        std::abs(out[2] / out[0] + .25) < 1e-5,
                    "Invalid shoulder or shifted RGB ratios");
            previous = out[0];
        }
    }
    std::fill(frame.mosaic.begin(), frame.mosaic.end(), 0);
    require(estimate_raw(frame, initial, locks).edits == initial, "Black image changed");

    std::fill(frame.mosaic.begin(), frame.mosaic.end(), 65535.f);
    require(estimate_raw(frame, initial, locks).edits == initial, "Clipped white field changed");
    Image detailed(63, 257), smooth(63, 257);
    for (int y = 0; y < 257; ++y)
        for (int x = 0; x < 63; ++x) {
            const float level = x < 32 ? .12f : 3.f;
            detailed.pixels[y * 63 + x] = {level, level, level};
            smooth.pixels[y * 63 + x] = {level * .5f, level * .5f, level * .5f};
        }
    const auto mixed = blend_demosaic(detailed, smooth, .02f);
    for (int y = 0; y < 257; ++y) {
        require(mixed.pixels[y * 63 + 10] == smooth.pixels[y * 63 + 10], "Flat dual mask");
        require(std::abs(mixed.pixels[y * 63 + 32][0] - 3.f) < 1e-5, "HDR detail or strip seam");
    }
    Session session(sensor());
    Edits base;
    base.algorithm = "rcd";
    const auto primary = session.compose(base);
    base.dual = {true, "vng4", .12f};
    const auto dual = session.compose(base);
    require(dual->pixels != primary->pixels, "Dual base was skipped");
    Region patch;
    patch.x = 15;
    patch.y = 17;
    patch.width = 80;
    patch.height = 60;
    patch.feather = 0;
    patch.algorithm = "rcd";
    base.regions = {patch};
    auto overridden = session.compose(base);
    require(overridden->pixels[41 * 128 + 52] == primary->pixels[41 * 128 + 52],
            "Primary-method patch did not override dual");
    require(overridden->pixels[4 * 128 + 4] == dual->pixels[4 * 128 + 4], "Patch leaked outside its bounds");
    Edits alternate;
    alternate.algorithm = "vng4";
    const auto low = session.compose(alternate);
    base.regions[0].algorithm = "vng4";
    require(session.compose(base)->pixels[41 * 128 + 52] == low->pixels[41 * 128 + 52],
            "Secondary-method patch did not override dual");
    require(edits_from_json(edits_to_json(base)) == base, "Dual recipe did not round-trip");
}
void tests() {
    estimate_tests();
    {
        rawdev::Edits e;
        auto legacy = rawdev::edits_to_json(e);
        legacy.erase("configured_output_peak_nits");
        legacy.erase("output_peak_nits");
        require(rawdev::edits_from_json(legacy) == e, "Pre-roll-off project migration failed");
        legacy["output_peak_nits"] = 0;
        require(rawdev::edits_from_json(legacy) == e, "Old disabled shoulder migration failed");
        legacy["output_peak_nits"] = 470;
        e.output_rolloff = true;
        e.output_peak_nits = 470;
        require(rawdev::edits_from_json(legacy) == e, "Old enabled shoulder migration failed");
        e.output_rolloff = false;
        const auto stored = rawdev::edits_to_json(e);
        require(stored.at("output_peak_nits") == 0 && rawdev::edits_from_json(stored) == e,
                "Off peak lost or activated");
    }
    {
        rawdev::Session session(sensor());
        rawdev::Edits e;
        std::vector<std::weak_ptr<const rawdev::Image>> history;
        decltype(rawdev::Image::pixels) firstRaw;
        for (const auto *name : {"mhc", "rcd", "ddfapd", "vng4"}) {
            e.algorithm = name;
            e.lens.enabled = false;
            auto raw = session.compose(e);
            history.push_back(raw);
            if (firstRaw.empty())
                firstRaw = raw->pixels;
            e.lens.enabled = true;
            e.lens.source = "manual";
            e.lens.manual_distortion = .04f;
            history.push_back(session.compose(e));
        }
        const auto live =
            std::count_if(history.begin(), history.end(), [](const auto &p) { return !p.expired(); });
        require(live <= 3, "Dormant full-resolution reconstruction history is still retained");
        rawdev::Region patch;
        patch.id = 1;
        patch.x = 20;
        patch.y = 20;
        patch.width = 40;
        patch.height = 30;
        patch.algorithm = "ddfapd";
        e.regions = {patch};
        session.compose(e);
        const auto before = session.counters();
        e.regions[0].strength = .35f;
        session.compose(e);
        require(session.counters().reconstructions == before.reconstructions &&
                    session.counters().optical_corrections == before.optical_corrections,
                "Active base/alternative failed to reuse cached images");
        e.regions.clear();
        e.lens.enabled = false;
        e.algorithm = "mhc";
        require(history.front().expired(), "Earliest raw unexpectedly remained in history");
        require(session.compose(e)->pixels == firstRaw,
                "Reconstructed deterministic MHC image changed after eviction");
        require(session.counters().reconstructions == before.reconstructions + 1,
                "Evicted image did not reconstruct");
        e.highlights = rawdev::HighlightMode::Inpaint;
        session.compose(e);
        require(session.counters().reconstructions == before.reconstructions + 2,
                "Highlight variants shared a cache key");
    }
    {
        rawdev::Session s(sensor(128, 96, 5));
        rawdev::Edits e;
        e.algorithm = "rcd";
        const auto base = s.develop(e);
        const rawdev::Rgb value{-.125f, 1.75f, .375f};
        e.pixels.push_back({32, 64, rawdev::pixel_space(e, s.frame()), value});
        const auto repaired = s.develop(e);
        const auto q = rawdev::display_to_sensor({32.5, 64.5}, 128, 96, 5);
        const auto index = size_t(q.y) * 128 + int(q.x);
        for (size_t i = 0; i < base->pixels.size(); ++i)
            require(repaired->pixels[i] == (i == index ? value : base->pixels[i]),
                    "Pixel edit touched wrong sample");
        require(s.develop(e) == repaired, "Unchanged pixel image was rebuilt");
        require(rawdev::edits_from_json(rawdev::edits_to_json(e)) == e, "Pixel edits did not roundtrip");
        e.geometry.enabled = true;
        e.geometry.left = .25f;
        const auto trimmed = s.develop(e);
        require(trimmed->pixels[64 * trimmed->width + 8] == value, "Pixel edit failed to follow crop");
        e.geometry.left = .5f;
        const auto outside = s.develop(e);
        require(std::find(outside->pixels.begin(), outside->pixels.end(), value) == outside->pixels.end(),
                "Cropped-out edit leaked");
        e.geometry = {};
        e.pixels.clear();
        require(s.develop(e)->pixels == base->pixels, "Clearing pixel edits failed to restore source");
    }
    {
        rawdev::Session session(sensor(128,96,0));
        rawdev::Edits e; e.algorithm="dcb";
        const auto original=session.compose(e);
        e.raw_detail={.35f,3,4,true};
        const auto changed=session.compose(e);
        require(original->pixels!=changed->pixels,"RAW detail settings reused stale reconstruction");
        require(session.compose(e)==changed,"RAW detail reconstruction was not cached");
        require(rawdev::edits_from_json(rawdev::edits_to_json(e))==e,"RAW detail settings did not roundtrip");
        e.raw_detail={};
        require(session.compose(e)->pixels==original->pixels,"Disabling RAW detail failed to restore original");
    }
    // Explicit expected rotation, not just a roundtrip through inverse functions.
    rawdev::Session orientation(sensor(3, 2, 5));
    rawdev::Image values(3, 2);
    for (int i = 0; i < 6; ++i)
        values.pixels[i] = {float(i + 1), float(i + 1), float(i + 1)};
    auto oriented = orientation.export_image(values, {});
    require(oriented.width == 2 && oriented.height == 3, "Portrait export dimensions");
    const float expected[] = {3, 6, 2, 5, 1, 4};
    for (int i = 0; i < 6; ++i)
        require(oriented.pixels[i][0] == expected[i], "90 degree export orientation");
    auto one = orientation.preview(values, {}, {2, 3, 1, 1.5, 1});
    require(one.image.pixels == oriented.pixels, "100% preview must use exact export pixels");
    auto two = orientation.preview(values, {}, {4, 6, 1, 1.5, 2});
    for (int y = 0; y < 6; ++y)
        for (int x = 0; x < 4; ++x)
            require(two.image.pixels[y * 4 + x] == oriented.pixels[(y / 2) * 2 + x / 2],
                    "200% must replicate pixels");
    for (int flip = 0; flip < 8; ++flip) {
        auto p = rawdev::sensor_to_display({1.5, 0.5}, 3, 2, flip);
        auto q = rawdev::display_to_sensor(p, 3, 2, flip);
        require(q.x == 1.5 && q.y == 0.5, "Orientation inverse");
    }
    rawdev::Session filter(sensor(4, 1));
    rawdev::Image ramp(4, 1);
    for (int x = 0; x < 4; ++x)
        ramp.pixels[x] = {float(x), float(x), float(x)};
    auto down = filter.preview(ramp, {}, {3, 1, 2, 0.5, 0.75});
    require(std::abs(down.image.pixels[0][0] - 0.25f) < 1e-6f && down.image.pixels[1][0] == 1.5f &&
                std::abs(down.image.pixels[2][0] - 2.75f) < 1e-6f,
            "Fractional area average in linear light");

    rawdev::Session session(sensor());
    rawdev::Edits edits;
    auto baseline = session.compose(edits);
    auto counts = session.counters();
    require(counts.reconstructions == 1 && counts.compositions == 1, "Initial cache counts");
    edits.grade = {1.25f, 1.2f};
    require(session.compose(edits) == baseline, "Grading must retain cached composition");
    require(session.counters().reconstructions == 1 && session.counters().compositions == 1,
            "Grading invalidated RAW stages");
    edits.regions.push_back({1, 24, 20, 60, 48, "rcd", 1, 0, true});
    auto local = session.compose(edits);
    auto alternativeEdits = edits;
    alternativeEdits.regions.clear();
    alternativeEdits.algorithm = "rcd";
    auto alternative = session.compose(alternativeEdits);
    bool changed = false;
    for (int y = 0; y < 96; ++y)
        for (int x = 0; x < 128; ++x) {
            auto i = std::size_t(y) * 128 + x;
            bool inside = x >= 24 && x < 84 && y >= 20 && y < 68;
            require(local->pixels[i] == (inside ? alternative->pixels[i] : baseline->pixels[i]),
                    "Mask endpoint or outside-mask pixels changed");
            changed |= inside && local->pixels[i] != baseline->pixels[i];
        }
    require(changed, "Real alternative did not affect selected pixels");
    require(session.counters().reconstructions == 2, "Alternative should reconstruct only once");
    edits.regions.push_back({2, 40, 30, 16, 16, "amaze", 1, 0, true});
    auto overlap = session.compose(edits);
    require(overlap->pixels[35 * 128 + 45] == baseline->pixels[35 * 128 + 45],
            "Later base-algorithm region should restore base");
    require(overlap->pixels[25 * 128 + 30] == alternative->pixels[25 * 128 + 30],
            "Unrelated region portion changed");
    require(session.counters().reconstructions == 2, "Mask changes re-demosaiced");
    edits.regions[0].strength = 0;
    edits.regions[1].enabled = false;
    require(session.compose(edits)->pixels == baseline->pixels,
            "Zero strength/disabled regions changed image");
    edits.regions[0].strength = 0.6f;
    edits.regions[0].feather = 12;
    auto serialized = rawdev::edits_to_json(edits);
    require(rawdev::edits_from_json(serialized) == edits, "Edits did not roundtrip");
    auto oldRectangles = serialized;
    for (auto &region : oldRectangles["regions"]) {
        region.erase("mask");
        region.erase("polygon");
        region.erase("mode");
    }
    const auto migrated = rawdev::edits_from_json(oldRectangles);
    for (const auto &region : migrated.regions) {
        const std::vector<rawdev::MaskPoint> corners{{float(region.x), float(region.y)},
            {float(region.x + region.width), float(region.y + region.height)}};
        require(region.mask.anchored && region.mask.kind == "rectangle" && region.mask.points == corners,
                "Legacy sensor rectangle did not migrate to the live RAW mask");
    }
    auto invalid = serialized;
    invalid["regions"][0]["rect"][0] = 1.5;
    rejects([&] { rawdev::edits_from_json(invalid); }, "Fractional coordinates silently truncated");
    invalid = serialized;
    invalid["regions"][1]["id"] = 1;
    rejects([&] { rawdev::edits_from_json(invalid); }, "Duplicate region accepted");
    auto r = edits.regions[0];
    require(rawdev::region_weight(r, r.x, r.y + 20) == 0 &&
                rawdev::region_weight(r, r.x + 30, r.y + 20) == r.strength,
            "Feather endpoints");
    auto a = rawdev::region_weight(r, r.x + 0.5, r.y + 20), b = rawdev::region_weight(r, r.x + 6, r.y + 20);
    require(a > 0 && a < b && b < r.strength, "Feather must rise smoothly inward");
    rejects([&] { session.preview(*baseline, {}, {100, 100, 64, 48, 1}, [] { return true; }); },
            "Cancelled preview completed");
    rejects([&] { session.export_image(*baseline, {}, [] { return true; }); }, "Cancelled export completed");
    const rawdev::Rgb hdr{-0.2f, 1, 4};
    require(rawdev::grade_pixel(hdr, {}) == hdr, "Identity grade changed signed/HDR pixels");
    auto gray = rawdev::grade_pixel(hdr, {0, 0});
    require(gray[0] == gray[1] && gray[1] == gray[2], "Zero saturation not neutral");
}
void reconstruction_tests() {
    using namespace rawdev;
    const auto luma = [](const Rgb &p) { return .2627f * p[0] + .678f * p[1] + .0593f * p[2]; };
    const Rgb base{-1, 2, 7}, alternative{4, -2, 1};
    require(std::abs(luma(replace_chroma(base, alternative)) - luma(base)) < 1e-6,
            "Chroma replacement changed HDR luminance");
    Image color(128, 96);
    double before = 0, after = 0;
    for (int y = 0; y < 96; ++y)
        for (int x = 0; x < 128; ++x) {
            const float level = x < 64 ? .2f : 3.f, c = (x + y) % 2 ? .2f : -.2f;
            color.pixels[y * 128 + x] = {level + c, level - c * .2627f / .678f, level};
        }
    const auto clean = suppress_chroma(color, 2);
    for (size_t i = 0; i < color.pixels.size(); ++i) {
        require(std::abs(luma(color.pixels[i]) - luma(clean.pixels[i])) < 2e-6,
                "Cleanup changed fine luminance");
        before += std::abs(color.pixels[i][0] - luma(color.pixels[i]));
        after += std::abs(clean.pixels[i][0] - luma(clean.pixels[i]));
    }
    require(after < before * .2, "Cleanup failed to suppress high-frequency chroma");
    auto f = sensor();
    for (int phase = 0; phase < 4; ++phase) {
        const unsigned pattern[2][2] = {{0, 1}, {1, 2}};
        for (int y = 0; y < 2; ++y)
            for (int x = 0; x < 2; ++x)
                f.cfa[y][x] = pattern[y ^ (phase / 2)][x ^ (phase % 2)];
        for (int y = 0; y < f.height; ++y)
            for (int x = 0; x < f.width; ++x)
                f.mosaic[size_t(y) * f.width + x] = (f.cfa[y & 1][x & 1] == 0   ? .25f
                                                     : f.cfa[y & 1][x & 1] == 1 ? .4f
                                                                                : .6f) *
                                                    65535;
        for (const auto &algorithm : demosaicers()) {
            auto developed = reconstruct(f, algorithm.id);
            const auto expected = srgb_to_rec2020({.25f, .4f, .6f});
            for (int y = 20; y < 76; y += 9)
                for (int x = 20; x < 108; x += 11)
                    for (int c = 0; c < 3; ++c)
                        // Learned reconstruction can slightly alter chroma on a flat field.
                        require(std::abs(developed.pixels[y * 128 + x][c] - expected[c]) <
                                    (std::string_view(algorithm.id) == "rawnind" ? .025f : .002f),
                                "Demosaicer changed constant color/CFA phase");
            statistics(developed);
        }
    }
#ifdef RAWDEV_HAS_RAWNIND
    {
        // The two bright lines have identical fringes, one spanning a processing-strip boundary.
        RawNindBasis fringes{Image(129, 257), Image(129, 257), HighlightMode::None};
        for (int y = 0; y < 257; ++y)
            for (int x = 0; x < 129; ++x) {
                const int d = std::min(std::abs(y - 127), std::abs(y - 170));
                const float tone = d < 2 ? 1.4f : .07f;
                const size_t i = size_t(y) * 129 + x;
                fringes.native.pixels[i] = {tone, tone, tone};
                fringes.learned.pixels[i] = d == 2 ? Rgb{.16f, .03f, .19f} : fringes.native.pixels[i];
                if (y < 50) {
                    // A genuine colored edge, with reduced chroma on a constant-luminance ray.
                    const float level = x < 60 ? .07f : .7f;
                    fringes.native.pixels[i] = {2 * level, level, .5f * level};
                    const auto ref = fringes.native.pixels[i];
                    const float luma = .2627f * ref[0] + .678f * ref[1] + .0593f * ref[2];
                    for (int c = 0; c < 3; ++c)
                        fringes.learned.pixels[i][c] = .75f * ref[c] + .25f * luma;
                } else if (y > 210) {
                    fringes.learned.pixels[i] = {.08f, .05f, .1f};
                }
            }
        const auto original = fringes.learned;
        protect_rawnind_edges(fringes, {});
        for (int center : {127, 170}) {
            const auto i = size_t(center - 2) * 129 + 64;
            require(std::abs(fringes.learned.pixels[i][0] - fringes.learned.pixels[i][1]) < .012f,
                    "RawNIND retained a false-color rim on a neutral line");
            require(fringes.learned.pixels[center * 129 + 64][0] > 1, "Edge protection clipped HDR data");
        }
        for (int dy = -8; dy <= 8; ++dy)
            require(fringes.learned.pixels[(127 + dy) * 129 + 64] ==
                        fringes.learned.pixels[(170 + dy) * 129 + 64],
                    "RawNIND edge protection changed across strip boundary");
        require(fringes.learned.pixels[230 * 129 + 64] == original.pixels[230 * 129 + 64],
                "Edge protection changed a smooth denoised patch");
        for (int x = 56; x < 65; ++x)
            require(fringes.learned.pixels[25 * 129 + x] == original.pixels[25 * 129 + x],
                    "Edge protection undid valid color denoising at a colored boundary");
        std::mt19937 rng(8681);
        std::normal_distribution<float> grain(.025f,.013f);
        for (size_t i=0;i<fringes.native.pixels.size();++i) {
            const float v=grain(rng);
            fringes.native.pixels[i]={v,v,v};
            fringes.learned.pixels[i]={.035f,.023f,.030f};
        }
        protect_rawnind_edges(fringes,{});
        require(std::all_of(fringes.learned.pixels.begin(),fringes.learned.pixels.end(),
                            [](const Rgb &p){return p==Rgb{.035f,.023f,.030f};}),
                "Noise fluctuations were mistaken for resolved edges");
        auto raw = sensor(789, 129);
        RawDetail settings;
        settings.rawnind_texture = false;
        std::shared_ptr<const RawNindBasis> cache;
        auto output = reconstruct(raw, "rawnind", HighlightMode::None, settings, {}, nullptr, &cache);
        require(cache && output.width == 789 && output.height == 129, "Incomplete tiled RawNIND output");
        validate_finite(output);
        auto first = cache;
        settings.rawnind_strength = settings.rawnind_color = 0;
        auto zero = reconstruct(raw, "rawnind", HighlightMode::None, settings, {}, nullptr, &cache);
        require(cache == first && zero.pixels == reconstruct(raw, "rcd").pixels,
                "RawNIND zero strength or cache reuse failed");
        settings.rawnind_strength = .70f;
        settings.rawnind_color = .85f;
        Edits project;
        project.algorithm = "rcd";
        project.raw_denoising = {true, true, true};
        project.raw_detail = settings;
        require(edits_from_json(edits_to_json(project)) == project, "RawNIND settings did not round-trip");
        auto legacy = edits_to_json(project);
        legacy.erase("raw_denoising");
        legacy["algorithm"] = "rawnind";
        require(edits_from_json(legacy) == project, "1.2.0 RawNIND migration changed settings");
        legacy["algorithm"] = "vng4";
        legacy["raw_detail"]["mosaic_strength"] = .2f;
        auto classical = edits_from_json(legacy);
        require(classical.raw_denoising.enabled && !classical.raw_denoising.model &&
                    classical.primary_algorithm() == "vng4" &&
                    classical.active_raw_detail().mosaic_strength == .2f,
                "Old Bayer cleanup settings were lost");
        classical.raw_denoising.enabled = false;
        require(classical.active_raw_detail().mosaic_strength == 0 &&
                    edits_from_json(edits_to_json(classical)) == classical,
                "Bypassing sensor cleanup lost its retained strength");
        EstimateOptions onlyRaw;
        onlyRaw.reconstruction = onlyRaw.allow_dual = onlyRaw.denoise = onlyRaw.white_balance =
            onlyRaw.exposure = false;
        const auto compared = estimate_raw(raw, classical, onlyRaw);
        require(compared.rawnind_trials >= 3 && compared.edits.algorithm == classical.algorithm &&
                    compared.edits.noise == classical.noise,
                "RAW estimation failed to score model strengths independently");
        onlyRaw.bayer_cleanup = false;
        const auto locked = estimate_raw(raw, project, onlyRaw);
        require(!locked.rawnind_trials && locked.edits == project,
                "A locked RAW denoiser changed during estimation");
        int checkpoints = 0;
        std::shared_ptr<const RawNindBasis> cancelled;
        rejects(
            [&] {
                reconstruct(
                    raw, "rawnind", HighlightMode::None, settings, [&] { return ++checkpoints >= 2; },
                    nullptr, &cancelled);
            },
            "RawNIND ignored tile cancellation");
        require(!cancelled, "Published an incomplete RawNIND prediction");
    }
#endif
    std::ifstream file(std::filesystem::path(RAWDEV_SOURCE_DIR) / "tests/fixtures/classical-demosaic.json");
    nlohmann::json reference;
    file >> reference;
    for (const auto &test : reference.at("cases")) {
        f = sensor(96, 80);
        f.mosaic = test.at("mosaic").get<std::vector<float>>();
        for (int y = 0; y < 2; ++y)
            for (int x = 0; x < 2; ++x)
                f.cfa[y][x] = test.at("cfa")[y][x].get<unsigned>();
        for (const auto &name : {"ddfapd", "mhc"}) {
            const auto output = reconstruct(f, name);
            for (const auto &sample : test.at(name)) {
                const auto target = srgb_to_rec2020(sample.at("rgb").get<Rgb>());
                const auto actual = output.pixels[sample.at("y").get<int>() * 96 + sample.at("x").get<int>()];
                for (int c = 0; c < 3; ++c)
                    require(std::abs(actual[c] - target[c]) < 3e-6,
                            "Native classical demosaic differs from Colour v0.2.6");
            }
        }
    }
    Session session(sensor());
    Edits e;
    const auto original = session.compose(e);
    Region r{1, 24, 20, 60, 48, "vng4", .7f, 6, true};
    r.mode = "chroma";
    e.regions = {r};
    auto composed = session.compose(e);
    for (size_t i = 0; i < composed->pixels.size(); ++i)
        require(std::abs(luma(composed->pixels[i]) - luma(original->pixels[i])) < 1e-6,
                "Feathered chroma region changed luminance");
    e.regions[0].mode = "cleanup";
    e.regions[0].chroma_scale = 3;
    const auto counts = session.counters();
    composed = session.compose(e);
    require(session.counters().reconstructions == counts.reconstructions,
            "Cleanup unexpectedly reconstructed an alternative");
    for (size_t i = 0; i < composed->pixels.size(); ++i)
        require(std::abs(luma(composed->pixels[i]) - luma(original->pixels[i])) < 1e-6,
                "Feathered cleanup changed luminance");
    e.regions[0].strength = .4;
    session.compose(e);
    require(edits_from_json(edits_to_json(e)) == e, "RAW operation did not persist");
    e.regions[0].mode = "invalid";
    rejects([&] { validate_edits(e); }, "Unknown reconstruction mode accepted");
}

}
int main() {
    try {
        tests();
        raw_layout_tests();
        reconstruction_tests();
        std::cout << "Editor cache, region, orientation, sampling and serialization checks passed\n";
        return 0;
    } catch (const std::exception &e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
