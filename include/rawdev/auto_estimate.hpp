// SPDX-License-Identifier: MIT OR GPL-3.0-or-later
// Copyright (c) 2026 Raw Processing contributors
#pragma once
#include "rawdev/editor.hpp"

namespace rawdev {
enum class EstimatePreference { Texture, Balanced, Clean };
struct EstimateOptions {
    EstimatePreference preference{EstimatePreference::Balanced};
    bool reconstruction{true}, allow_dual{true}, bayer_cleanup{true}, denoise{true}, white_balance{true},
        exposure{true};
    bool punchier{}, hdr{true};
    double headroom{}; // Peak / reference white. Zero means no known display peak.
};
struct EstimateCrop {
    std::string role;
    int sensor_x{}, sensor_y{};
    Image before, after;
};
struct EstimateResult {
    Edits edits;
    std::vector<EstimateCrop> crops;
    std::string noise_source, wb_reason, exposure_reason, detail_reason;
    double measured_sigma{}, used_sigma{}, profile_ratio{}, percentile{}, exposure_anchor{};
    double shared_ev{}, sdr_trim{}, p97_after_shared{};
    double before_chroma{}, after_chroma{}, before_grain{}, after_grain{};
    std::array<double, 3> above_white{};
    double above_peak{};
    int iso{}, recipes{}, dual_trials{}, rawnind_trials{};
    std::string rawnind_error;
};
EstimateResult estimate_raw(const RawFrame &frame, const Edits &initial, const EstimateOptions &options,
                            const CancelCheck &cancel = {},
                            const std::function<void(std::string)> &progress = {});
}
