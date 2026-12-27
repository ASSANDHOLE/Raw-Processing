#include "rawdev/pixelshift.hpp"
#include <fstream>
#include <iostream>
using namespace rawdev;
namespace fs = std::filesystem;
int main(int argc, char **argv) {
    try {
        if (argc != 4 && argc != 8)
            throw std::invalid_argument(
                "Usage: rawdev_pixelshift_probe CAPTURE_DIRECTORY GROUP OUTPUT [X Y W H]");
        const fs::path handoff = fs::u8path(argv[1]), output = fs::u8path(argv[3]);
        fs::create_directories(output);
        nlohmann::json datasets;
        std::ifstream(handoff / "datasets.json") >> datasets;
        nlohmann::json group;
        for (const auto &g : datasets.at("groups"))
            if (g.at("id") == argv[2])
                group = g;
        if (group.is_null() || group.at("kind") != "pixelshift")
            throw std::invalid_argument("Unknown pixel-shift group");
        std::vector<fs::path> paths;
        for (const auto &p : group.at("raw_paths"))
            paths.push_back(handoff / fs::u8path(p.get<std::string>()));
        const auto order = order_pixel_shift_sources(paths);
        const auto notify = [](const std::string &s) { std::cout << s << '\n' << std::flush; };
        auto data = PixelShiftData::load(order.paths, output / "cache", {}, notify);
        const auto measured = data->align({}, notify);
        std::array<int, 4> roi{};
        if (argc == 8)
            for (int i = 0; i < 4; ++i)
                roi[i] = std::stoi(argv[i + 4]);
        nlohmann::json report = {
            {"group", group.at("id")}, {"group_metadata", order.group}, {"results", nlohmann::json::array()}};
        if (argc == 8) {
            const auto raw = decode(order.paths.front(), true);
            const int x = roi[0] + roi[2] / 2, y = roi[1] + roi[3] / 2;
            if (x < 0 || y < 0 || x >= raw.width || y >= raw.height)
                throw std::invalid_argument("Probe centre is outside the RAW");
            report["reference_cfa_centre"] = {
                {"xy", {x, y}},
                {"channel", raw.cfa[y & 1][x & 1]},
                {"signed_wb_balanced_value",
                 raw.mosaic[std::size_t(y) * raw.width + x] * raw.reconstruction_scale / 65535}};
            report["camera_to_srgb"] = raw.camera_to_srgb;
        }
        for (int scale : {1, 2}) {
            if (scale == 2 && data->size() != 16)
                continue;
            for (const std::string method : {"cubic", "adaptive", "detail", "reference"}) {
                PixelShiftSettings settings;
                settings.scale = scale;
                settings.enabled = method != "reference";
                settings.method = method == "reference" ? "cubic" : method;
                auto result = data->reconstruct(settings, {}, notify, &measured, nullptr, roi);
                const auto name = method + "-" + std::to_string(scale) + "x";
                write_exr(output / (name + ".exr"), *result.image, result.report);
                std::ofstream buffer(output / (name + ".rgb32"), std::ios::binary);
                buffer.write(reinterpret_cast<const char *>(result.image->pixels.data()),
                             result.image->pixels.size() * sizeof(Rgb));
                result.report["name"] = name;
                report["results"].push_back(result.report);
                std::ofstream(output / "report.json") << report.dump(2);
            }
        }
        std::cout << "Native pixel-shift probe complete\n";
        return 0;
    } catch (const std::exception &e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
