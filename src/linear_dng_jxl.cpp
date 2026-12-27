// SPDX-License-Identifier: MIT OR GPL-3.0-or-later
// Copyright (c) 2026 Raw Processing contributors
#include "rawdev/image.hpp"
#include <libraw/libraw.h>
#include <jxl/decode.h>
#include <algorithm>
#include <fstream>
#include <memory>
#include <stdexcept>

namespace rawdev {
namespace {
using Sample = std::array<uint16_t, 3>;
static_assert(sizeof(Sample) == 6);
void require(bool ok) {
    if (!ok)
        throw std::runtime_error("Invalid or unsupported JPEG XL LinearRaw tile");
}
std::vector<Sample> decode_tile(const std::vector<uint8_t> &bytes, unsigned w, unsigned h, unsigned bits) {
    std::unique_ptr<JxlDecoder, decltype(&JxlDecoderDestroy)> dec(JxlDecoderCreate(nullptr), JxlDecoderDestroy);
    auto *d = dec.get();
    require(d && JxlDecoderSubscribeEvents(d, JXL_DEC_BASIC_INFO | JXL_DEC_FULL_IMAGE) == JXL_DEC_SUCCESS);
    require(JxlDecoderSetKeepOrientation(d, JXL_TRUE) == JXL_DEC_SUCCESS);
    require(JxlDecoderSetInput(d, bytes.data(), bytes.size()) == JXL_DEC_SUCCESS);
    JxlDecoderCloseInput(d);
    require(JxlDecoderProcessInput(d) == JXL_DEC_BASIC_INFO);
    JxlBasicInfo info{};
    require(JxlDecoderGetBasicInfo(d, &info) == JXL_DEC_SUCCESS && info.xsize == w && info.ysize == h &&
            !info.have_animation && info.num_color_channels == 3 && !info.num_extra_channels &&
            !info.exponent_bits_per_sample && info.bits_per_sample == bits && info.orientation == JXL_ORIENT_IDENTITY);
    require(JxlDecoderProcessInput(d) == JXL_DEC_NEED_IMAGE_OUT_BUFFER);
    const JxlPixelFormat format{3, JXL_TYPE_UINT16, JXL_NATIVE_ENDIAN, 0};
    std::vector<Sample> data(size_t(w)*h);
    require(JxlDecoderSetImageOutBuffer(d, &format, data.data(), data.size()*sizeof(Sample)) == JXL_DEC_SUCCESS);
    // Preserve the camera code range before the DNG linearization lookup.
    const JxlBitDepth depth{JXL_BIT_DEPTH_FROM_CODESTREAM, 0, 0};
    require(JxlDecoderSetImageOutBitDepth(d, &depth) == JXL_DEC_SUCCESS);
    require(JxlDecoderProcessInput(d) == JXL_DEC_FULL_IMAGE && JxlDecoderProcessInput(d) == JXL_DEC_SUCCESS);
    return data;
}
}

// LibRaw 0.22 identifies the sensor IFD and linearization table but leaves
// compression 52546 to an external decoder. Only accept the RGB sensor plane.
std::vector<Sample> read_linear_jxl(const std::filesystem::path &path, const tiff_ifd_t &dir,
                                    const libraw_data_t &raw, bool little) {
    const auto &s = raw.sizes;
    const auto &color = raw.color;
    if (color.black || color.cblack[0] || color.cblack[1] || color.cblack[2] ||
        (color.cblack[4] && color.cblack[5]))
        throw std::runtime_error("JPEG XL LinearRaw with a nonzero or patterned black level is unsupported");
    const int w = dir.t_width, h = dir.t_height;
    const int tw = dir.t_tile_width ? dir.t_tile_width : w, th = dir.t_tile_length ? dir.t_tile_length : h;
    require(w > 0 && h > 0 && tw > 0 && th > 0 && tw <= 32768 && th <= 32768 &&
            int64_t(tw)*th <= 64*1024*1024 && dir.bps > 0 && dir.bps <= 16 &&
            s.left_margin+s.width <= w && s.top_margin+s.height <= h);
    const int cols = (w+tw-1)/tw, rows = (h+th-1)/th;
    require(int64_t(cols)*rows <= 65536 && int64_t(cols)*rows*tw*th <= 256*1024*1024);
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    const int64_t size = file.tellg();
    require(size > 0);
    const auto read = [&](int64_t offset, uint8_t *buf, int64_t n) {
        require(offset >= 0 && n > 0 && offset <= size-n);
        file.seekg(offset);
        require(bool(file.read(reinterpret_cast<char *>(buf), n)));
    };
    const auto entry = [&](int64_t start, int i) -> int64_t {
        if (cols*rows == 1)
            return start;
        uint8_t word[4];
        require(start >= 0 && start < size && start <= INT64_MAX-4LL*i);
        read(start+4LL*i, word, 4);
        uint32_t value = 0;
        for (int j=0; j<4; ++j)
            value = (value << 8) | word[little ? 3-j : j];
        return value;
    };
    std::vector<Sample> result(pixel_count(s.width, s.height));
    int64_t remaining = size;
    for (int i=0; i<rows*cols; ++i) {
        const auto offset = entry(dir.offset, i), bytes = entry(dir.bytes, i);
        require(bytes > 0 && bytes <= 256*1024*1024 && bytes <= remaining);
        remaining -= bytes;
        std::vector<uint8_t> payload(static_cast<size_t>(bytes));
        read(offset, payload.data(), bytes);
        auto tile = decode_tile(payload, tw, th, dir.bps);
        const int left = (i%cols)*tw-s.left_margin, top = (i/cols)*th-s.top_margin;
        for (int y=std::max(0,top); y<std::min<int>(s.height,top+th); ++y)
            for (int x=std::max(0,left); x<std::min<int>(s.width,left+tw); ++x) {
                const auto &code = tile[size_t(y-top)*tw+x-left];
                auto &pixel = result[size_t(y)*s.width+x];
                for (int k=0;k<3;++k)
                    pixel[k] = color.curve[code[k]];
            }
    }
    return result;
}
}
