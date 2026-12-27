// Adapted from lens-correction-ofx/src/Metadata.cpp.
// Original project: lens-correction-ofx (local DaVinci Resolve plugin).
#include "rawdev/embedded_lens.hpp"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <fstream>
#include <limits>
#include <set>

namespace rawdev {
// Bounded, random-access classic TIFF/EXIF reader. Pixel strips/tiles and JPEG
// image payloads are never read. Unknown IFD entries are preserved in the source.
class Reader {
    std::ifstream file;
    uint64_t length = 0, base = 0, limit = 0;
    bool little = true;
    int crop_width{}, crop_height{};
    std::set<uint32_t> visited;
    std::vector<uint8_t> read(uint64_t offset, size_t count) {
        if (offset > limit || count > limit - offset || count > 262144 ||
            meta.bytes_read + count > 4 * 1024 * 1024)
            throw std::runtime_error("EXIF offset/count outside metadata bounds");
        file.clear();
        file.seekg((std::streamoff)(base + offset));
        std::vector<uint8_t> data(count);
        if (count && !file.read((char *)data.data(), (std::streamsize)count))
            throw std::runtime_error("Truncated EXIF data");
        meta.bytes_read += count;
        return data;
    }
    uint16_t u16(const uint8_t *p) const {
        return little ? (uint16_t)(p[0] | p[1] << 8) : (uint16_t)(p[0] << 8 | p[1]);
    }
    uint32_t u32(const uint8_t *p) const {
        return little ? uint32_t(p[0]) | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16 | uint32_t(p[3]) << 24
                      : uint32_t(p[0]) << 24 | uint32_t(p[1]) << 16 | uint32_t(p[2]) << 8 | uint32_t(p[3]);
    }
    std::vector<double> values(const std::vector<uint8_t> &d, int type, size_t count) const {
        std::vector<double> v;
        v.reserve(count);
        for (size_t i = 0; i < count; i++) {
            double x = 0;
            switch (type) {
            case 1:
            case 7:
                x = d[i];
                break;
            case 3:
                x = u16(&d[i * 2]);
                break;
            case 8:
                x = (int16_t)u16(&d[i * 2]);
                break;
            case 4:
            case 13:
                x = u32(&d[i * 4]);
                break;
            case 9:
                x = (int32_t)u32(&d[i * 4]);
                break;
            case 5:
            case 10: {
                double num = type == 5 ? double(u32(&d[i * 8])) : double((int32_t)u32(&d[i * 8]));
                double den = type == 5 ? double(u32(&d[i * 8 + 4])) : double((int32_t)u32(&d[i * 8 + 4]));
                x = den ? num / den : 0;
                break;
            }
            default:
                throw std::runtime_error("Unsupported EXIF numeric type");
            }
            if (!std::isfinite(x))
                throw std::runtime_error("Non-finite EXIF value");
            v.push_back(x);
        }
        return v;
    }
    EmbeddedCurve sony(const std::vector<double> &v, int kind, int start = 1) {
        EmbeddedCurve c;
        int expected = kind == 1 ? 32 : 16;
        if (v.size() != size_t(expected + 1) || v[0] != expected)
            return c;
        for (int i = 0; i < 16; i++) {
            double z = v[start + i];
            if (z < -32768 || z > 32767 || std::floor(z) != z || (kind == 2 && z < 0))
                return {};
            c.x.push_back(float(i + .5) / 15);
            c.y.push_back(kind == 0   ? float(1 + z / 16384)
                          : kind == 1 ? float(1 + z / 2097152)
                                      : float(std::exp2(.5 - std::exp2(z / 8192 - 1))));
        }
        return c;
    }
    void ifd(uint32_t offset, int role, int depth) {
        if (!offset)
            return;
        if (depth > 12 || visited.size() >= 64)
            throw std::runtime_error("Excessive EXIF directory nesting");
        if (!visited.insert(offset).second)
            return;
        auto head = read(offset, 2);
        uint16_t count = u16(head.data());
        if (count > 4096)
            throw std::runtime_error("Excessive EXIF entry count");
        auto entries = read(uint64_t(offset) + 2, size_t(count) * 12 + 4);
        std::vector<std::pair<uint32_t, int>> children;
        for (unsigned i = 0; i < count; i++) {
            const auto *p = &entries[i * 12];
            int tag = u16(p), type = u16(p + 2);
            uint32_t n = u32(p + 4);
            bool needed = tag == 0x14a || tag == 0x8769 || tag == 0x10f || tag == 0x110 || tag == 0x112 ||
                          tag == 0xa434 || tag == 0x920a || tag == 0x829d || tag == 0x9206 || tag == 0xa002 ||
                          tag == 0xa003 || tag == 0x100 || tag == 0x101 || tag == 0xc61f || tag == 0xc620 ||
                          tag == 0x7038 || tag == 0x74c7 || tag == 0x74c8 || tag == 0x7037 || tag == 0x7035 ||
                          tag == 0x7032;
            if (!needed)
                continue;
            static const int sizes[] = {0, 1, 1, 2, 4, 8, 1, 1, 2, 4, 8, 4, 8, 4};
            if (type < 1 || type > 13 || !n || n > 4096)
                continue;
            size_t bytes = size_t(n) * sizes[type];
            std::vector<uint8_t> d =
                bytes <= 4 ? std::vector<uint8_t>(p + 8, p + 8 + bytes) : read(u32(p + 8), bytes);
            if (type == 2) {
                auto end = std::find(d.begin(), d.end(), 0);
                std::string s(d.begin(), end);
                if (tag == 0x10f && role == 0 && meta.make.empty())
                    meta.make = s;
                if (tag == 0x110 && role == 0 && meta.camera.empty())
                    meta.camera = s;
                if (tag == 0xa434 && role == 2)
                    meta.lens = s;
                continue;
            }
            if (type == 6 || type == 11 || type == 12)
                continue;
            auto v = values(d, type, n);
            if (tag == 0x14a)
                for (double x : v)
                    children.emplace_back((uint32_t)x, 1);
            if (tag == 0x8769)
                children.emplace_back((uint32_t)v[0], 2);
            if (tag == 0x112 && role == 0 && v[0] >= 1 && v[0] <= 8)
                meta.orientation = (int)v[0];
            if (tag == 0xa002)
                meta.width = (int)v[0];
            if (tag == 0xa003)
                meta.height = (int)v[0];
            if (tag == 0x100 && role == 0 && meta.width == 0)
                meta.width = (int)v[0];
            if (tag == 0x101 && role == 0 && meta.height == 0)
                meta.height = (int)v[0];
            if (tag == 0x920a && role == 2)
                meta.focal = (float)v[0];
            if (tag == 0x829d && role == 2)
                meta.aperture = (float)v[0];
            if (tag == 0x9206 && role == 2 && v[0] > 0 && v[0] < 1e6)
                meta.focus = (float)v[0];
            if (role == 1) {
                if ((tag == 0xc620 || tag == 0x74c8) && n == 2) {
                    crop_width = (int)v[0];
                    crop_height = (int)v[1];
                }
                if ((tag == 0xc61f || tag == 0x74c7) && n == 2) {
                    meta.crop_left = (float)v[0];
                    meta.crop_top = (float)v[1];
                }
                if (tag == 0x7038 && n == 2) {
                    meta.raw_width = (int)v[0];
                    meta.raw_height = (int)v[1];
                }
                if (tag == 0x7037 && type == 8)
                    meta.distortion = sony(v, 0);
                if (tag == 0x7035 && type == 8) {
                    meta.red = sony(v, 1, 1);
                    meta.blue = sony(v, 1, 17);
                }
                if (tag == 0x7032 && type == 8)
                    meta.transmission = sony(v, 2);
            }
        }
        for (auto child : children)
            ifd(child.first, child.second, depth + 1);
        // Following thumbnails must not overwrite EXIF/crop geometry.
        // Only SubIFD and ExifIFD links are relevant for this reader.
    }

  public:
    EmbeddedLens meta;
    EmbeddedLens run(const std::filesystem::path &path) {
        file.open(path, std::ios::binary);
        if (!file)
            throw std::runtime_error("Cannot open source file");
        file.seekg(0, std::ios::end);
        length = (uint64_t)file.tellg();
        limit = length;
        auto h = read(0, 8);
        if (h[0] == 0xff && h[1] == 0xd8) {
            uint64_t p = 2;
            bool found = false;
            while (p + 4 <= length && p < 16777216) {
                auto marker = read(p, 4);
                if (marker[0] != 0xff || marker[1] == 0xda || marker[1] == 0xd9)
                    break;
                unsigned len = (unsigned(marker[2]) << 8) | marker[3];
                if (len < 2 || len > length - p - 2)
                    break;
                if (marker[1] == 0xe1 && len >= 16) {
                    auto sig = read(p + 4, 6);
                    if (std::memcmp(sig.data(), "Exif\0\0", 6) == 0) {
                        base = p + 10;
                        limit = len - 8;
                        found = true;
                        break;
                    }
                }
                p += 2 + len;
            }
            if (!found)
                throw std::runtime_error("No JPEG EXIF block");
            h = read(0, 8);
        }
        if (h[0] == 'I' && h[1] == 'I')
            little = true;
        else if (h[0] == 'M' && h[1] == 'M')
            little = false;
        else
            throw std::runtime_error("Source metadata reader supports TIFF, Sony ARW and JPEG EXIF");
        if (u16(h.data() + 2) != 42)
            throw std::runtime_error("Unsupported TIFF variant (classic TIFF required)");
        ifd(u32(h.data() + 4), 0, 0);
        // Raw active-area dimensions take precedence over EXIF preview dimensions,
        // independent of the IFD traversal order.
        if (crop_width > 0 && crop_height > 0) {
            meta.width = crop_width;
            meta.height = crop_height;
        }
        if (meta.width <= 0 || meta.height <= 0 || meta.width > 65536 || meta.height > 65536)
            throw std::runtime_error("Missing or invalid image geometry");
        if (meta.raw_width < meta.width || meta.raw_height < meta.height || meta.crop_left < 0 ||
            meta.crop_top < 0 || meta.crop_left + meta.width > meta.raw_width ||
            meta.crop_top + meta.height > meta.raw_height) {
            // Generic TIFF/JPEG has no Sony raw geometry. Preserve lens identity
            // for fallback, but never apply Sony curves with guessed coordinates.
            meta.raw_width = meta.width;
            meta.raw_height = meta.height;
            meta.crop_left = meta.crop_top = 0;
            meta.distortion = {};
            meta.red = {};
            meta.blue = {};
            meta.transmission = {};
        }
        if (meta.make != "SONY") {
            meta.distortion = {};
            meta.red = {};
            meta.blue = {};
            meta.transmission = {};
        }
        if ((meta.lens.empty() || meta.lens == "----") && meta.focal <= 0) {
            // Sony writes zero placeholder CA arrays for an unidentified manual
            // lens. These are not a measured lens calibration.
            meta.distortion = {};
            meta.red = {};
            meta.blue = {};
            meta.transmission = {};
        }
        return meta;
    }
};
EmbeddedLens read_embedded_lens(const std::filesystem::path &path) {
    Reader r;
    try {
        return r.run(path);
    } catch (const std::exception &e) {
        r.meta.error = e.what();
        r.meta.distortion = {};
        r.meta.red = {};
        r.meta.blue = {};
        r.meta.transmission = {};
        return r.meta;
    }
}
float EmbeddedCurve::at(float r) const {
    // Validated once when loading or deserializing the calibration.
    if (x.size() < 2 || x.size() != y.size())
        return 1;
    if (r <= x.front())
        return y.front();
    if (r >= x.back())
        return y.back();
    auto it = std::upper_bound(x.begin(), x.end(), r);
    size_t i = size_t(it - x.begin()) - 1;
    float f = (r - x[i]) / (x[i + 1] - x[i]);
    return y[i] + f * (y[i + 1] - y[i]);
}
bool EmbeddedCurve::valid() const {
    if (x.size() < 2 || x.size() != y.size() || x.size() > 1024)
        return false;
    for (size_t i = 0; i < x.size(); i++)
        if (!std::isfinite(x[i]) || !std::isfinite(y[i]) || y[i] <= 0 || (i && x[i] <= x[i - 1]))
            return false;
    return true;
}
EmbeddedGeometry embedded_geometry(const EmbeddedLens &lens, int width, int height, int left, int top) {
    EmbeddedGeometry result;
    if (!lens.error.empty()) {
        result.reason = "Embedded metadata could not be read: " + lens.error;
        return result;
    }
    if (lens.raw_width <= 0 || lens.raw_height <= 0 || lens.make != "SONY") {
        result.reason = "No supported embedded lens tables in this RAW.";
        return result;
    }
    if (width <= 0 || height <= 0 || left < 0 || top < 0 || left + width > lens.raw_width ||
        top + height > lens.raw_height || lens.crop_left < left || lens.crop_top < top ||
        lens.crop_left + lens.width > left + width || lens.crop_top + lens.height > top + height) {
        result.reason = "Embedded sensor geometry does not match the decoded active image.";
        return result;
    }
    result.center_x = lens.raw_width * .5f - left - .5f;
    result.center_y = lens.raw_height * .5f - top - .5f;
    result.half_diagonal = std::hypot(float(lens.raw_width), float(lens.raw_height)) * .5f;
    result.valid = true;
    return result;
}
std::array<float, 2> embedded_map(const EmbeddedLens &lens, const EmbeddedGeometry &g, float x, float y,
                                  int channel, bool distortion, bool ca, float scale) {
    if (!g.valid || !std::isfinite(scale) || scale <= 0)
        return {x, y};
    const float dx = (x - g.center_x) / scale, dy = (y - g.center_y) / scale;
    const float radius = std::hypot(dx, dy) / g.half_diagonal;
    float factor = distortion ? lens.distortion.at(radius) : 1;
    if (ca && channel != 1)
        factor *= (channel == 0 ? lens.red : lens.blue).at(radius);
    return {g.center_x + dx * factor, g.center_y + dy * factor};
}
}
