// SPDX-License-Identifier: MIT OR GPL-3.0-or-later
// Copyright (c) 2026 Raw Processing contributors
#include "rawdev/raw.hpp"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <fstream>
#include <iostream>
#include <optional>
#include <set>
#include <sstream>
#include <stdexcept>

namespace fs = std::filesystem;
using Clock = std::chrono::steady_clock;
using nlohmann::json;
namespace {
constexpr auto help = R"(rawdev - native floating-point RAW feasibility prototype

  rawdev inspect INPUT.RAW
  rawdev develop INPUT.RAW --out DIRECTORY [--algorithms amaze,rcd,lmmse|all]
                 [--ev STOPS] [--highlights none|inpaint|white] [--reference]
  rawdev compare FIRST.exr SECOND.exr
  rawdev crop INPUT.exr OUTPUT.ppm X Y WIDTH HEIGHT

Bayer defaults to AMaZE and RCD. X-Trans uses markesteijn3, markesteijn1 or xtransfast.
Linear RAW uses linear. Develop reopens and verifies every EXR.
Output: 32-bit FLOAT RGB ZIP EXR, explicit linear Rec.2020/D65 tags,
SDR sRGB diagnostic PPMs, camera JPEG when available, and report.json.
The output directory must not already exist. Originals are never modified.
--reference also runs LibRaw AHD as a clipped 16-bit color sanity check.
--highlights inpaint estimates local color. white gives blown light cores a neutral HDR peak.
Its default is none; inpainting does not restore lost sensor measurements.
Sensor orientation is retained so every algorithm shares identical coordinates.
)";
void write_json(const fs::path& path, const json& value) {
    std::ofstream stream(path);
    stream.exceptions(std::ios::failbit | std::ios::badbit);
    stream << value.dump(2) << '\n'; stream.close();
}
double seconds(Clock::time_point start) {
    return std::chrono::duration<double>(Clock::now() - start).count();
}
json compare_reference(const rawdev::Image& image, const rawdev::Image& reference) {
    if (image.width != reference.width || image.height != reference.height)
        throw std::runtime_error("Reference dimensions differ");
    std::array<double, 3> ours{}, theirs{}, errors{};
    std::size_t count = 0;
    for (int y = 16; y < image.height - 16; ++y) for (int x = 16; x < image.width - 16; ++x) {
        const auto i = static_cast<std::size_t>(y) * image.width + x;
        const auto a = rawdev::rec2020_to_srgb(image.pixels[i]);
        const auto b = rawdev::rec2020_to_srgb(reference.pixels[i]);
        bool valid = true;
        for (int c = 0; c < 3; ++c) valid &= b[c] > 0.01f && b[c] < 0.8f;
        if (!valid) continue;
        ++count;
        for (int c = 0; c < 3; ++c) { ours[c] += a[c]; theirs[c] += b[c]; errors[c] += std::abs(a[c] - b[c]); }
    }
    if (count) for (int c = 0; c < 3; ++c) { ours[c] /= count; theirs[c] /= count; errors[c] /= count; }
    return {{"reference", "LibRaw AHD, linear sRGB, camera WB, no auto brightness, 16-bit clipped"},
            {"selection", "16px border excluded; all reference sRGB channels in (0.01,0.8)"},
            {"selected_pixels", count}, {"our_mean_linear_srgb", ours},
            {"reference_mean_linear_srgb", theirs}, {"mean_absolute_error_linear_srgb", errors}};
}
int run(const std::vector<std::string>& args) {
    if (args.size() == 1 || args[1] == "--help") { std::cout << help; return 0; }
    const auto& command = args[1];
    if (command == "inspect" && args.size() == 3) {
        auto frame = rawdev::decode(fs::u8path(args[2]));
        std::cout << frame.metadata.dump(2) << '\n'; return 0;
    }
    if (command == "compare" && args.size() == 4) {
        auto a = rawdev::read_exr(fs::u8path(args[2])), b = rawdev::read_exr(fs::u8path(args[3]));
        std::cout << rawdev::difference(a, b).dump(2) << '\n'; return 0;
    }
    if (command == "crop" && args.size() == 8) {
        const auto out = fs::u8path(args[3]);
        if (fs::exists(out)) throw std::runtime_error("Crop output already exists");
        int values[4]{};
        for (int i = 0; i < 4; ++i) {
            std::size_t n{}; values[i] = std::stoi(args[i+4], &n);
            if (n != args[i+4].size()) throw std::invalid_argument("Invalid crop coordinate");
        }
        auto image = rawdev::read_exr(fs::u8path(args[2]));
        const auto [x,y,w,h] = std::array<int,4>{values[0],values[1],values[2],values[3]};
        if (x < 0 || y < 0 || w < 1 || h < 1 || w > image.width || h > image.height ||
            x > image.width - w || y > image.height - h) throw std::invalid_argument("Crop outside image");
        rawdev::Image crop(w,h);
        for (int row = 0; row < h; ++row)
            std::copy_n(image.pixels.begin() + static_cast<std::size_t>(y+row)*image.width + x,
                w, crop.pixels.begin() + static_cast<std::size_t>(row)*w);
        rawdev::write_preview(out, crop, std::max(w,h)); return 0;
    }
    if (command != "develop" || args.size() < 5) throw std::invalid_argument(help);
    const fs::path input = fs::u8path(args[2]);
    fs::path output;
    std::string algorithm_list;
    float ev = 0;
    bool reference = false;
    auto highlights = rawdev::HighlightMode::None;
    std::string highlight_name = "none";
    for (std::size_t i = 3; i < args.size(); ++i) {
        if (args[i] == "--reference") { reference = true; continue; }
        if (i+1 == args.size()) throw std::invalid_argument("Missing option value: " + args[i]);
        const auto option = args[i++];
        if (option == "--out") output = fs::u8path(args[i]);
        else if (option == "--algorithms") {
            algorithm_list = args[i];
            if (algorithm_list.empty()) throw std::invalid_argument("Empty algorithm selection");
        }
        else if (option == "--highlights") {
            highlight_name = args[i];
            if (highlight_name != "none" && highlight_name != "inpaint" && highlight_name != "white")
                throw std::invalid_argument("Highlights must be none, inpaint or white");
            highlights = highlight_name == "white" ? rawdev::HighlightMode::WhiteCeiling :
                         highlight_name == "inpaint" ? rawdev::HighlightMode::Inpaint : rawdev::HighlightMode::None;
        }
        else if (option == "--ev") {
            std::size_t n{}; ev = std::stof(args[i], &n);
            if (n != args[i].size() || !std::isfinite(ev) || ev < -20 || ev > 20)
                throw std::invalid_argument("Exposure must be between -20 and 20 stops");
        } else throw std::invalid_argument("Unknown option: " + option);
    }
    if (output.empty() || fs::exists(output)) throw std::invalid_argument("Specify a new output directory with --out");
    auto start = Clock::now();
    std::cerr << "Decoding and normalizing sensor data...\n";
    auto frame = rawdev::decode(input);
    if (frame.layout != rawdev::RawLayout::Bayer && reference)
        throw std::invalid_argument("The AHD reference requires a Bayer source");
    if (frame.layout == rawdev::RawLayout::Linear && highlights != rawdev::HighlightMode::None)
        throw std::invalid_argument("Linear RAW has no mosaic for highlight reconstruction");
    if (algorithm_list.empty())
        algorithm_list = frame.layout == rawdev::RawLayout::Bayer ? "amaze,rcd" : rawdev::demosaicers(frame.layout).front().id;
    std::vector<std::string> algorithms;
    std::set<std::string> seen;
    std::istringstream list(algorithm_list);
    std::string item;
    while (std::getline(list, item, ',')) {
        if (item == "all" && algorithm_list == "all") {
            for (const auto &choice : rawdev::demosaicers(frame.layout)) algorithms.emplace_back(choice.id);
            break;
        }
        if (!rawdev::algorithm_valid(item, frame.layout)) throw std::invalid_argument("Unknown algorithm: " + item);
        if (!seen.insert(item).second) throw std::invalid_argument("Duplicate algorithm");
        algorithms.push_back(item);
    }
    if (algorithms.empty() || algorithm_list.back() == ',') throw std::invalid_argument("Empty algorithm selection");
    json report{{"schema_version",1}, {"raw",frame.metadata}, {"decode_seconds",seconds(start)},
                {"exposure_stops",ev}, {"highlight_recovery",highlight_name}, {"algorithms",json::object()},
                {"librtprocess_commit","9a858270acb2096e2e403d932760ee688fcac425"},
                {"preview","SDR diagnostic only: box average in linear light, sRGB OETF, explicit gamut/highlight clipping; no tone mapping"}};
    fs::create_directories(output);
    try {
        rawdev::extract_thumbnail(input, output / "camera.jpg");
        report["embedded_camera_preview"] = "camera.jpg (camera tone rendering, not a linear reference)";
    } catch (const std::exception& error) { report["thumbnail_warning"] = error.what(); }
    std::optional<rawdev::Image> ref;
    if (reference) {
        std::cerr << "Rendering LibRaw AHD reference path...\n";
        ref = rawdev::reference_libraw(input);
        rawdev::apply_exposure(*ref, ev);
        rawdev::write_preview(output / "libraw-ahd.preview.ppm", *ref);
    }
    std::optional<rawdev::Image> baseline;
    for (const auto& algorithm : algorithms) {
        std::cerr << "Reconstructing " << algorithm << " at " << frame.width << 'x' << frame.height << "...\n";
        start = Clock::now();
        auto image = rawdev::reconstruct(frame, algorithm, highlights);
        rawdev::apply_exposure(image, ev);
        auto& result = report["algorithms"][algorithm];
        result["reconstruction_seconds"] = seconds(start);
        result["statistics"] = rawdev::statistics(image);
        auto provenance = frame.metadata;
        provenance["algorithm"] = algorithm; provenance["exposure_stops"] = ev;
        provenance["highlight_recovery"] = highlight_name;
        if (frame.layout == rawdev::RawLayout::Bayer)
            provenance["common_border"] = "librtprocess Bayer border interpolation, 16 pixels";
        provenance["librtprocess_commit"] = report["librtprocess_commit"];
        start = Clock::now();
        const auto partial = output / (algorithm + ".partial.exr"), destination = output / (algorithm + ".exr");
        rawdev::write_exr(partial, image, provenance);
        {
            const auto reopened = rawdev::read_exr(partial);
            result["export_roundtrip"] = rawdev::difference(image, reopened);
            if (result["export_roundtrip"]["max_absolute_error"].get<double>() != 0)
                throw std::runtime_error("Lossless float EXR verification failed");
        }
        fs::rename(partial, destination);
        result["export_and_verify_seconds"] = seconds(start);
        rawdev::write_preview(output / (algorithm + ".preview.ppm"), image);
        if (ref) result["reference_comparison"] = compare_reference(image, *ref);
        if (baseline) result["difference_from_" + algorithms.front()] = rawdev::difference(*baseline, image);
        else if (algorithms.size() > 1) baseline.emplace(std::move(image));
        write_json(output / "report.json", report);
    }
    report["complete"] = true;
    write_json(output / "report.json", report);
    std::cout << report.dump(2) << '\n';
    return 0;
}
}
#ifdef _WIN32
int wmain(int argc, wchar_t** argv) {
    std::vector<std::string> args;
    for (int i = 0; i < argc; ++i) { auto s = fs::path(argv[i]).u8string(); args.emplace_back(s.begin(),s.end()); }
#else
int main(int argc, char** argv) {
    std::vector<std::string> args(argv,argv+argc);
#endif
    try { return run(args); }
    catch (const std::exception& error) { std::cerr << "rawdev: " << error.what() << '\n'; return 1; }
}
