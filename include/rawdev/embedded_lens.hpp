#pragma once
#include "rawdev/image.hpp"
#include <cstdint>
#include <string>

namespace rawdev {
// Sony's capture-specific radial tables, adapted from Lens Correction OFX.
// Radius is normalized to the recorded sensor half-diagonal, not TIFF tile padding.
struct EmbeddedCurve {
    std::vector<float> x, y;
    float at(float radius) const;
    bool valid() const;
};
struct EmbeddedLens {
    std::string make, camera, lens, error;
    float focal{}, aperture{}, focus{};
    int width{}, height{}, raw_width{}, raw_height{}, orientation{1};
    float crop_left{}, crop_top{};
    EmbeddedCurve distortion, red, blue, transmission;
    std::uint64_t bytes_read{};
};
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE(EmbeddedCurve, x, y)
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE(EmbeddedLens, make, camera, lens, error, focal, aperture, focus, width,
                                   height, raw_width, raw_height, orientation, crop_left, crop_top,
                                   distortion, red, blue, transmission, bytes_read)
EmbeddedLens read_embedded_lens(const std::filesystem::path &path);

struct EmbeddedGeometry {
    // Pixel-center coordinates in the LibRaw active image, before camera orientation.
    float center_x{}, center_y{}, half_diagonal{};
    bool valid{};
    std::string reason;
};
EmbeddedGeometry embedded_geometry(const EmbeddedLens &lens, int width, int height, int left, int top);
std::array<float, 2> embedded_map(const EmbeddedLens &lens, const EmbeddedGeometry &geometry, float x,
                                  float y, int channel, bool distortion, bool ca, float scale = 1);
}
