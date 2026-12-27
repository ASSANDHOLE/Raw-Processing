// Local research harness: never writes the source photo or a project sidecar.
#include "rawdev/raw.hpp"
#include <chrono>
#include <fstream>
#include <iostream>
namespace fs = std::filesystem;
using namespace rawdev;
template <class T> void binary(const fs::path &path, const std::vector<T> &data) {
    std::ofstream file(path, std::ios::binary);
    file.write(reinterpret_cast<const char *>(data.data()), std::streamsize(data.size() * sizeof(T)));
    if (!file)
        throw std::runtime_error("Cannot write research buffer");
}
int main(int argc, char **argv) {
    try {
        if (argc != 7)
            throw std::runtime_error("reconstruction_probe INPUT NEW_DIRECTORY X Y WIDTH HEIGHT");
        const fs::path output = argv[2];
        if (fs::exists(output))
            throw std::runtime_error("Research output directory must be new");
        auto frame = decode(argv[1]);
        const int x0 = std::stoi(argv[3]), y0 = std::stoi(argv[4]), w = std::stoi(argv[5]),
                  h = std::stoi(argv[6]);
        if (x0 < 0 || y0 < 0 || w < 64 || h < 64 || x0 + w > frame.width || y0 + h > frame.height)
            throw std::runtime_error("Invalid sensor crop");
        fs::create_directories(output);
        std::vector<float> mosaic(size_t(w) * h);
        for (int y = 0; y < h; ++y)
            for (int x = 0; x < w; ++x)
                mosaic[size_t(y) * w + x] = frame.mosaic[size_t(y0 + y) * frame.width + x0 + x] / 65535.f;
        binary(output / "mosaic.f32", mosaic);
        nlohmann::json report = {
            {"source", frame.metadata},
            {"rect", {x0, y0, w, h}},
            {"context_note", "All native algorithms reconstruct the full mosaic. Research algorithms receive "
                             "this context crop; evaluate only its interior."},
            {"scale", frame.reconstruction_scale},
            {"camera_to_srgb", frame.camera_to_srgb},
            {"cfa",
             {{frame.cfa[y0 & 1][x0 & 1], frame.cfa[y0 & 1][(x0 + 1) & 1]},
              {frame.cfa[(y0 + 1) & 1][x0 & 1], frame.cfa[(y0 + 1) & 1][(x0 + 1) & 1]}}}};
        for (const auto &algorithm : demosaicers()) {
            const auto start = std::chrono::steady_clock::now();
            const auto image = reconstruct(frame, algorithm.id);
            const double seconds =
                std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
            std::vector<Rgb> crop(size_t(w) * h);
            for (int y = 0; y < h; ++y)
                for (int x = 0; x < w; ++x)
                    crop[size_t(y) * w + x] = image.pixels[size_t(y0 + y) * frame.width + x0 + x];
            binary(output / (std::string(algorithm.id) + ".rgb32"), crop);
            report["algorithms"][algorithm.id] = {{"full_image_seconds", seconds},
                                                  {"statistics", statistics(image)}};
            std::cout << algorithm.id << " " << seconds << " seconds\n" << std::flush;
        }
        std::ofstream(output / "report.json") << report.dump(2) << '\n';
        return 0;
    } catch (const std::exception &e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
