// SPDX-License-Identifier: MIT OR GPL-3.0-or-later
// Copyright (c) 2026 Raw Processing contributors
#pragma once
#include "rawdev/embedded_lens.hpp"
#include "rawdev/image.hpp"
#include <functional>
#include <memory>
#include <span>
#include <string_view>

namespace rawdev {
enum class RawLayout { Bayer, XTrans, Linear };
struct RawFrame {
    int width{};
    int height{};
    unsigned cfa[2][2]{};
    std::vector<float> mosaic;     // WB balanced, globally scaled into librtprocess's 0..65535 range.
    float reconstruction_scale{1}; // Restores the linear green-referenced WB scale after demosaic.
    std::array<float, 3> sensor_clip{65535, 65535, 65535}; // In prepared-mosaic units, after WB.
    Matrix3 camera_to_srgb{};
    EmbeddedLens embedded_lens;
    nlohmann::json metadata;
    RawLayout layout{RawLayout::Bayer};
    unsigned xtrans[6][6]{};
    // Decoders producing full RGB share their immutable working image with the editor.
    std::shared_ptr<const Image> linear;
    unsigned channel(int y, int x) const {
        return layout == RawLayout::XTrans ? xtrans[y % 6][x % 6] : cfa[y & 1][x & 1];
    }
};

RawFrame decode(const std::filesystem::path &path, bool preserve_signed_black = false);
// Header-only identity/group inspection; no sensor decode or camera/device access.
nlohmann::json inspect_pixel_shift_source(const std::filesystem::path &path);
struct Demosaicer {
    const char *id, *label, *description;
};
std::span<const Demosaicer> demosaicers(RawLayout layout = RawLayout::Bayer);
bool algorithm_valid(std::string_view algorithm, RawLayout layout = RawLayout::Bayer);
enum class HighlightMode { None, Inpaint, WhiteCeiling };
struct RawDetail {
    float mosaic_strength{};
    int dcb_iterations{2}, lmmse_iterations{2};
    bool dcb_enhance{};
    float rawnind_strength{.70f}, rawnind_color{.70f};
    bool rawnind_texture{true};
    bool operator==(const RawDetail &) const = default;
};
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(RawDetail, mosaic_strength, dcb_iterations, lmmse_iterations,
                                                dcb_enhance, rawnind_strength, rawnind_color, rawnind_texture)
struct DualDemosaic {
    bool enabled{};
    std::string smooth_algorithm{"vng4"};
    float threshold{.018f}; // Contrast in 2*sqrt(Y+.004), above the flat-field noise floor.
    bool operator==(const DualDemosaic &) const = default;
};
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(DualDemosaic, enabled, smooth_algorithm, threshold)
void validate_raw_detail(const RawDetail &settings);
// Row-major Bayer phases. Dividing the prepared mosaic by these white levels removes
// WB and reconstruction scaling, leaving black-subtracted sensor / sensor-white units.
std::array<float, 4> prepared_phase_whites(const RawFrame &frame);
using CfaVariance = std::array<std::array<float,2>,2>;
CfaVariance estimate_cfa_variance(const RawFrame &frame,const std::function<bool()> &cancel = {});
struct RawNindBasis {
    Image native, learned;
    HighlightMode highlights;
};
Image reconstruct(const RawFrame &frame, std::string_view algorithm,
                  HighlightMode highlights = HighlightMode::None, const RawDetail &detail = {},
                  const std::function<bool()> &cancel = {}, const CfaVariance *full_frame_variance = nullptr,
                  std::shared_ptr<const RawNindBasis> *rawnind_cache = nullptr);
// Independent, explicitly clipped 16-bit LibRaw AHD reference used for comparisons only.
Image reference_libraw(const std::filesystem::path &path);
void extract_thumbnail(const std::filesystem::path &input, const std::filesystem::path &output);
}
