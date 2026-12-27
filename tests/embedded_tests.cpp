#include "rawdev/editor.hpp"
#include "rawdev/coordinates.hpp"
#include <algorithm>
#include <cmath>
#include <fstream>
#include <iostream>

using namespace rawdev;
namespace {
void require(bool value, const char *message) {
    if (!value)
        throw std::runtime_error(message);
}
struct Tiff {
    bool little;
    std::vector<unsigned char> bytes = std::vector<unsigned char>(8);
    void u16(std::size_t at, unsigned v) {
        bytes[at + (little ? 0 : 1)] = v & 255;
        bytes[at + (little ? 1 : 0)] = (v >> 8) & 255;
    }
    void u32(std::size_t at, unsigned v) {
        for (int i = 0; i < 4; ++i)
            bytes[at + (little ? i : 3 - i)] = (v >> (8 * i)) & 255;
    }
    unsigned words(const std::vector<int> &values, int size) {
        const auto start = unsigned(bytes.size());
        bytes.resize(start + values.size() * size);
        for (std::size_t i = 0; i < values.size(); ++i)
            if (size == 2)
                u16(start + i * size, unsigned(values[i]));
            else
                u32(start + i * size, unsigned(values[i]));
        return start;
    }
    unsigned text(const std::string &value) {
        const auto start = unsigned(bytes.size());
        bytes.insert(bytes.end(), value.begin(), value.end());
        bytes.push_back(0);
        return start;
    }
    unsigned ifd(const std::vector<std::array<unsigned, 4>> &entries) {
        const auto start = unsigned(bytes.size());
        bytes.resize(start + 2 + entries.size() * 12 + 4);
        u16(start, unsigned(entries.size()));
        for (std::size_t i = 0; i < entries.size(); ++i) {
            const auto at = start + 2 + i * 12;
            const auto &e = entries[i];
            u16(at, e[0]);
            u16(at + 2, e[1]);
            u32(at + 4, e[2]);
            u32(at + 8, e[3]);
        }
        return start;
    }
    explicit Tiff(bool endian, bool known = true, bool reverse = false) : little(endian) {
        const auto make = text("SONY"), lens = text(known ? "Test zoom" : "----");
        const auto full = words({128, 96}, 4), crop = words({2, 2}, 4), size = words({124, 92}, 4),
                   focal = words({known ? 35 : 0, 1}, 4);
        std::vector<int> d(17), v(17), ca(33);
        d[0] = v[0] = 16;
        ca[0] = 32;
        for (int i = 0; i < 16; ++i) {
            d[i + 1] = i * 128;
            v[i + 1] = i * 256;
            ca[i + 1] = 256;
            ca[i + 17] = -256;
        }
        const auto ds = words(d, 2), vs = words(v, 2), cs = words(ca, 2);
        const auto sub = ifd({{0x7038, 4, 2, full},
                              {0x74c7, 4, 2, crop},
                              {0x74c8, 4, 2, size},
                              {0x7037, 8, 17, ds},
                              {0x7032, 8, 17, vs},
                              {0x7035, 8, 33, cs}});
        const auto exif = ifd({{0xa002, 4, 1, 128},
                               {0xa003, 4, 1, 96},
                               {0xa434, 2, known ? 10u : 5u, lens},
                               {0x920a, 5, 1, focal}});
        const auto root = reverse ? ifd({{0x8769, 4, 1, exif}, {0x14a, 13, 1, sub}, {0x10f, 2, 5, make}})
                                  : ifd({{0x10f, 2, 5, make}, {0x14a, 13, 1, sub}, {0x8769, 4, 1, exif}});
        bytes[0] = bytes[1] = little ? 'I' : 'M';
        u16(2, 42);
        u32(4, root);
    }
    void write(const std::filesystem::path &path) const {
        std::ofstream file(path, std::ios::binary);
        file.write(reinterpret_cast<const char *>(bytes.data()), bytes.size());
        require(bool(file), "Cannot write synthetic metadata fixture");
    }
};
void synthetic(const std::filesystem::path &folder) {
    const auto path = folder / "synthetic-metadata.ARW";
    EmbeddedLens metadata;
    for (bool little : {false, true})
        for (bool reverse : {false, true}) {
            Tiff data(little, true, reverse);
            data.write(path);
            metadata = read_embedded_lens(path);
            require(metadata.error.empty() && metadata.distortion.valid() && metadata.transmission.valid() &&
                        metadata.red.valid(),
                    "Endian-aware Sony embedded metadata parsing failed");
            require(metadata.raw_width == 128 && metadata.width == 124 && metadata.crop_left == 2,
                    "Sony sensor/crop dimensions lost");
            require(metadata.bytes_read < 4096 && metadata.focal == 35,
                    "Reader read pixels or lost focal length");
            require(metadata.distortion.y.back() == 1 + 1920.0f / 16384,
                    "Sony distortion coefficients were decoded incorrectly");
            require(metadata.red.y.front() == 1 + 256.0f / 2097152,
                    "Sony CA coefficients were decoded incorrectly");
        }
    RawFrame f;
    f.width = 128;
    f.height = 96;
    f.embedded_lens = metadata;
    f.camera_to_srgb = {{{1, 0, 0}, {0, 1, 0}, {0, 0, 1}}};
    f.metadata = {{"camera_make", "Sony"},
                  {"camera_model", "ILCE-7M2"},
                  {"lens_model", "FE 24-105mm f/4 G OSS"},
                  {"focal_length_mm", 24.0},
                  {"aperture", 4.0}};
    LensCorrection lens;
    lens.enabled = true;
    auto status = lens_status(lens, {}, f);
    require(status.distortion_source == "Embedded RAW" && status.vignetting_source == "Embedded RAW" &&
                status.ca_source == "Embedded RAW" && status.profile_id.empty(),
            "Complete RAW data did not take precedence");
    lens.profile = "a missing profile must not be looked up";
    require(lens_status(lens, {}, f).distortion_source == "Embedded RAW",
            "Unneeded profile lookup was not bypassed");
    lens.profile = "auto";
    f.embedded_lens.transmission = {};
    status = lens_status(lens, {}, f);
    require(status.distortion_source == "Embedded RAW" && status.vignetting_source == "Lensfun profile" &&
                status.ca_source == "Embedded RAW",
            "Independent per-component fallback failed");
    Image grid(128, 96);
    for (int y = 0; y < 96; ++y)
        for (int x = 0; x < 128; ++x)
            grid.pixels[y * 128 + x] = {float(x) / 128, float(y) / 96, .3f};
    const auto automatic = correct_optics(grid, lens, {}, f);
    lens.source = "embedded";
    require(correct_optics(grid, lens, {}, f).pixels == automatic.pixels,
            "Fallback distortion was added on top of embedded distortion");
    lens.source = "profiles";
    require(lens_status(lens, {}, f).distortion_source == "Lensfun profile",
            "Profiles-only override ignored");
    lens.source = "manual";
    require(correct_optics(grid, lens, {}, f).pixels == grid.pixels,
            "Manual-only mode still applied calibration");
    f.embedded_lens = metadata;
    lens.source = "embedded";
    lens.distortion = false;
    lens.vignetting = true;
    Image field(128, 96);
    std::fill(field.pixels.begin(), field.pixels.end(), Rgb{-.2f, 1, 4});
    const auto corrected = correct_optics(field, lens, {}, f);
    require(corrected.pixels.front()[0] < -.2f && corrected.pixels.front()[2] > 4,
            "Embedded vignette clipped signed/HDR values");
    require(std::abs(corrected.pixels.front()[2] / corrected.pixels.front()[0] + 20) < 1e-4,
            "Embedded vignette changed channel ratios");
    lens.vignetting_strength = .5f;
    const auto partial = correct_optics(field, lens, {}, f);
    require(std::abs(partial.pixels.front()[1] - std::sqrt(corrected.pixels.front()[1])) < 1e-5,
            "Half embedded correction must apply half the measured EV");
    lens.vignetting_strength = 0;
    require(correct_optics(field, lens, {}, f).pixels == field.pixels, "Zero shading must be identity");
    lens.distortion = true;
    lens.vignetting = false;
    ChromaticAberration ca;
    ca.enabled = true;
    std::fill(field.pixels.begin(), field.pixels.end(), Rgb{1, 1, 1});
    const auto filled = correct_optics(field, lens, ca, f);
    for (const auto &pixel : filled.pixels)
        for (float c : pixel)
            require(std::abs(c - 1) < 2e-5, "Embedded automatic crop left black edges");
    lens.vignetting = true;
    lens.vignetting_strength = 1;
    lens.auto_scale = false;
    OpticalMap prepared(lens, ca, f);
    for (float strength : {1.f, .7f, 0.f, .5f}) {
        lens.vignetting_strength = strength;
        const auto reference = correct_optics(grid, lens, ca, f);
        const auto from_cache = prepared.correct(grid, f, strength, true);
        require(from_cache.pixels == reference.pixels, "Cached embedded shading changed remapped pixels");
    }
    require(!embedded_geometry(metadata, 256, 96, 0, 0).valid,
            "Padded/raw mismatch accepted as optical geometry");
    f.width = 256;
    require(!lens_status(lens, ca, f).distortion,
            "Invalid sensor alignment still enabled embedded calibration");
    Tiff unknown(true, false);
    unknown.write(path);
    require(!read_embedded_lens(path).distortion.valid(),
            "Unidentified manual lens placeholder data was accepted");
    Tiff truncated(true);
    truncated.bytes.resize(truncated.bytes.size() - 3);
    truncated.write(path);
    const auto bad = read_embedded_lens(path);
    require(!bad.error.empty() && !bad.distortion.valid() && !bad.red.valid(),
            "Truncated metadata retained partial calibration");
    Tiff oversized(true);
    oversized.u32(4, 0xfffffff0);
    oversized.write(path);
    require(!read_embedded_lens(path).error.empty(), "Out-of-file IFD offset accepted");
    std::filesystem::remove(path);
    Edits edits;
    auto json = edits_to_json(edits);
    json["lens"].erase("source");
    require(edits_from_json(json).lens.source == "profiles",
            "Older projects silently changed lens correction source");
    edits.lens.source = "embedded";
    require(edits_from_json(edits_to_json(edits)) == edits, "Embedded source mode did not roundtrip");
}
void references(const std::filesystem::path &root, const std::filesystem::path &folder) {
    const auto reference_file = root / "TestImages/sony-embedded-ofx.json";
    if (!std::filesystem::is_regular_file(reference_file)) {
        std::cout << "Optional Sony capture calibration references absent.\n";
        return;
    }
    std::ifstream source(reference_file);
    nlohmann::json golden;
    source >> golden;
    nlohmann::json evidence = nlohmann::json::array();
    std::vector<float> zoom146, zoom200;
    for (const auto &[name, reference] : golden.items()) {
        const auto path = root / "TestImages" / name;
        if (!std::filesystem::exists(path)) {
            std::cout << "Optional local ARW missing: " << name << '\n';
            continue;
        }
        const auto m = read_embedded_lens(path);
        require(m.error.empty(), "Real Sony RAW metadata extraction failed");
        for (const auto &[key, curve] :
             std::array<std::pair<const char *, EmbeddedCurve>, 4>{{{"distortion", m.distortion},
                                                                    {"transmission", m.transmission},
                                                                    {"red", m.red},
                                                                    {"blue", m.blue}}}) {
            const auto expected = reference.at(key).get<EmbeddedCurve>();
            require(curve.x == expected.x && curve.y == expected.y,
                    "Extracted curves differ from the original OFX reader");
        }
        require(m.focal == reference["focal"].get<float>() &&
                    m.aperture == reference["aperture"].get<float>(),
                "Capture values differ from OFX");
        const auto g = embedded_geometry(m, 7028, 4688, 0, 0);
        require(g.valid, "LibRaw active area did not align with Sony sensor geometry");
        float coordinateError = 0, gainError = 0;
        for (const auto &sample : reference["samples"]) {
            const float x = sample["x"], y = sample["y"], scale = sample["scale"];
            for (int c = 0; c < 3; ++c) {
                const auto mapped = embedded_map(m, g, x, y, c, true, true, scale);
                for (int axis = 0; axis < 2; ++axis)
                    coordinateError = std::max(
                        coordinateError, std::abs(mapped[axis] - sample["mapped"][c][axis].get<float>()));
            }
            const float gain =
                1 / m.transmission.at(std::hypot(x - g.center_x, y - g.center_y) / g.half_diagonal);
            gainError = std::max(gainError, std::abs(gain - sample["gain"].get<float>()));
        }
        std::cout << name << ": " << m.focal << " mm, map error " << coordinateError << " px, gain error "
                  << gainError << '\n';
        require(coordinateError < .003f && gainError < 2e-6f,
                "Sensor-space correction differs from OFX reference");
        if (m.focal == 146)
            zoom146 = m.distortion.y;
        if (m.focal == 200)
            zoom200 = m.distortion.y;
        evidence.push_back({{"photo", name},
                            {"lens", m.lens},
                            {"focal_mm", m.focal},
                            {"aperture", m.aperture},
                            {"sony_native_size", {m.raw_width, m.raw_height}},
                            {"libraw_active_size", {7028, 4688}},
                            {"metadata_bytes", m.bytes_read},
                            {"curve_arrays_exact", true},
                            {"maximum_coordinate_error_px", coordinateError},
                            {"maximum_gain_error", gainError}});
    }
    if (!zoom146.empty() && !zoom200.empty())
        require(zoom146 != zoom200, "Zoom captures unexpectedly share one distortion table");
    std::ofstream report(folder / "reference-results.json");
    report << evidence.dump(2) << '\n';
}
}
int main(int argc, char **argv) {
    try {
        if (argc != 2)
            throw std::runtime_error("Pass the source directory");
        const auto root = std::filesystem::path(argv[1]), folder = root / "output/embedded-optics";
        std::filesystem::create_directories(folder);
        synthetic(folder);
        references(root, folder);
        std::cout << "Embedded metadata, OFX parity, component fallback, HDR, crop and legacy project checks "
                     "passed\n";
        return 0;
    } catch (const std::exception &error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
