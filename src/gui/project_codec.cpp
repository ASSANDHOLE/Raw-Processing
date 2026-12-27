// SPDX-License-Identifier: MIT OR GPL-3.0-or-later
// Copyright (c) 2026 Raw Processing contributors
#include "project_codec.hpp"
#include <QThread>
#include <jxl/decode.h>
#include <jxl/encode.h>
#include <jxl/thread_parallel_runner.h>
#include <algorithm>
#include <array>
#include <limits>
#include <cstring>
#include <memory>
#include <stdexcept>

namespace rawdev::gui {
namespace {
constexpr char digits[] =
    "0123456789abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ.-:+=^!/*?&<>()[]{}@%$#";
static_assert(sizeof(digits) == 86);
constexpr auto inverse = [] {
    std::array<unsigned char,256> table{};
    table.fill(255);
    for (int i = 0; i < 85; ++i)
        table[static_cast<unsigned char>(digits[i])] = static_cast<unsigned char>(i);
    return table;
}();

auto runner() {
    return std::unique_ptr<void, decltype(&JxlThreadParallelRunnerDestroy)>(
        JxlThreadParallelRunnerCreate(nullptr, std::clamp(QThread::idealThreadCount(), 1, 6)),
        JxlThreadParallelRunnerDestroy);
}
constexpr JxlPixelFormat format{1, JXL_TYPE_UINT8, JXL_NATIVE_ENDIAN, 0};
void check(bool ok) {
    if (!ok)
        throw std::runtime_error("Unable to encode or read the lossless JPEG XL mask");
}
}

// Zero-pad the final group. The original compressed byte count is kept
// separately, so legitimate trailing zero bytes survive a round trip.
QByteArray encodeZ85(QByteArrayView input) {
    QByteArray text(((input.size()+3)/4)*5, Qt::Uninitialized);
    for (qsizetype i = 0, out = 0; i < input.size(); i += 4, out += 5) {
        quint32 value = 0;
        for (int j = 0; j < 4; ++j)
            value = (value << 8) | (i+j < input.size() ? static_cast<unsigned char>(input[i+j]) : 0);
        for (int j = 4; j >= 0; --j) {
            text[out+j] = digits[value % 85];
            value /= 85;
        }
    }
    return text;
}
QByteArray decodeZ85(QByteArrayView text, qsizetype bytes) {
    if (bytes < 0 || text.size() % 5 || text.size()/5 != bytes/4 + (bytes%4 != 0))
        throw std::invalid_argument("Invalid Z85 length");
    QByteArray data(bytes, Qt::Uninitialized);
    for (qsizetype i = 0, out = 0; i < text.size(); i += 5, out += 4) {
        quint64 value = 0;
        for (int j = 0; j < 5; ++j) {
            const auto code = inverse[static_cast<unsigned char>(text[i+j])];
            if (code == 255)
                throw std::invalid_argument("Invalid Z85 character");
            value = value*85 + code;
        }
        if (value > std::numeric_limits<quint32>::max())
            throw std::invalid_argument("Invalid Z85 block");
        for (int j = 0; j < 4; ++j) {
            const auto byte = static_cast<unsigned char>(value >> (24 - 8*j));
            if (out+j < bytes)
                data[out+j] = char(byte);
            else if (byte)
                throw std::invalid_argument("Invalid Z85 padding");
        }
    }
    return data;
}

QByteArray encodeMaskPlane(const RasterMask &mask, const RasterMask *reference) {
    const auto count = mask.pixels->size();
    const auto *input = mask.pixels->data();
    std::vector<unsigned char> difference;
    if (reference) {
        difference.resize(count);
        for (size_t i = 0; i < count; ++i)
            difference[i] = static_cast<unsigned char>(input[i] - (*reference->pixels)[i]);
        input = difference.data();
    }
    auto pool = runner();
    std::unique_ptr<JxlEncoder, decltype(&JxlEncoderDestroy)> enc(JxlEncoderCreate(nullptr), JxlEncoderDestroy);
    check(pool && enc);
    check(JxlEncoderSetParallelRunner(enc.get(), JxlThreadParallelRunner, pool.get()) == JXL_ENC_SUCCESS);
    JxlBasicInfo info;
    JxlEncoderInitBasicInfo(&info);
    info.num_color_channels = 1;
    info.xsize = mask.width;
    info.ysize = mask.height;
    info.bits_per_sample = 8;
    info.uses_original_profile = JXL_TRUE;
    check(JxlEncoderSetBasicInfo(enc.get(), &info) == JXL_ENC_SUCCESS);
    JxlColorEncoding color;
    JxlColorEncodingSetToSRGB(&color, JXL_TRUE);
    check(JxlEncoderSetColorEncoding(enc.get(), &color) == JXL_ENC_SUCCESS);
    auto *frame = JxlEncoderFrameSettingsCreate(enc.get(), nullptr);
    check(frame && JxlEncoderFrameSettingsSetOption(frame, JXL_ENC_FRAME_SETTING_EFFORT, 3) == JXL_ENC_SUCCESS);
    check(JxlEncoderSetFrameLossless(frame, JXL_TRUE) == JXL_ENC_SUCCESS);
    check(JxlEncoderAddImageFrame(frame, &format, input, count) == JXL_ENC_SUCCESS);
    JxlEncoderCloseInput(enc.get());
    // One byte identifies the plane encoding. Incompressible reference
    // images and very small masks can be smaller as exact sample bytes.
    QByteArray bytes(1, char(1));
    for (;;) {
        const auto start = bytes.size();
        const qsizetype step = 256*1024;
        bytes.resize(start + step);
        auto *out = reinterpret_cast<uint8_t *>(bytes.data()+start);
        size_t remaining = step;
        auto status = JxlEncoderProcessOutput(enc.get(), &out, &remaining);
        bytes.chop(qsizetype(remaining));
        if (size_t(bytes.size()) >= count+1) {
            bytes.resize(qsizetype(count)+1);
            bytes[0] = char(0);
            std::memcpy(bytes.data()+1, input, count);
            return bytes;
        }
        if (status == JXL_ENC_SUCCESS)
            return bytes;
        check(status == JXL_ENC_NEED_MORE_OUTPUT && bytes.size() > start);
    }
}

static void decodeJxl(QByteArrayView data, int w, int h, std::vector<unsigned char> &pixels) {
    auto pool = runner();
    std::unique_ptr<JxlDecoder, decltype(&JxlDecoderDestroy)> dec(JxlDecoderCreate(nullptr), JxlDecoderDestroy);
    check(pool && dec);
    check(JxlDecoderSetParallelRunner(dec.get(), JxlThreadParallelRunner, pool.get()) == JXL_DEC_SUCCESS);
    check(JxlDecoderSetKeepOrientation(dec.get(), JXL_TRUE) == JXL_DEC_SUCCESS);
    check(JxlDecoderSubscribeEvents(dec.get(), JXL_DEC_BASIC_INFO | JXL_DEC_FULL_IMAGE) == JXL_DEC_SUCCESS);
    check(JxlDecoderSetInput(dec.get(), reinterpret_cast<const uint8_t *>(data.data()), data.size()) == JXL_DEC_SUCCESS);
    JxlDecoderCloseInput(dec.get());
    check(JxlDecoderProcessInput(dec.get()) == JXL_DEC_BASIC_INFO);
    JxlBasicInfo info{};
    check(JxlDecoderGetBasicInfo(dec.get(), &info) == JXL_DEC_SUCCESS);
    check(info.xsize == uint32_t(w) && info.ysize == uint32_t(h) && info.bits_per_sample == 8 &&
          !info.exponent_bits_per_sample && info.num_color_channels == 1 && !info.num_extra_channels &&
          info.orientation == JXL_ORIENT_IDENTITY && !info.have_animation && info.uses_original_profile);
    check(JxlDecoderProcessInput(dec.get()) == JXL_DEC_NEED_IMAGE_OUT_BUFFER);
    check(JxlDecoderSetImageOutBuffer(dec.get(), &format, pixels.data(), pixels.size()) == JXL_DEC_SUCCESS);
    check(JxlDecoderProcessInput(dec.get()) == JXL_DEC_FULL_IMAGE);
    check(JxlDecoderProcessInput(dec.get()) == JXL_DEC_SUCCESS && JxlDecoderReleaseInput(dec.get()) == 0);
}

RasterMask decodeMaskPlane(QByteArrayView data, int w, int h, const RasterMask *reference) {
    check(!data.empty());
    auto pixels = std::make_shared<std::vector<unsigned char>>(size_t(w)*h);
    if (data[0] == 0) {
        check(size_t(data.size()) == pixels->size()+1);
        std::memcpy(pixels->data(), data.data()+1, pixels->size());
    } else {
        check(data[0] == 1);
        decodeJxl(data.sliced(1), w, h, *pixels);
    }
    if (reference) {
        for (size_t i = 0; i < pixels->size(); ++i)
            (*pixels)[i] = static_cast<unsigned char>((*pixels)[i] + (*reference->pixels)[i]);
    }
    return {w,h,std::move(pixels)};
}
}
