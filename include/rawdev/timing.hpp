// SPDX-License-Identifier: MIT OR GPL-3.0-or-later
// Copyright (c) 2026 Raw Processing contributors
#pragma once
#include <chrono>
#include <string>
#include <vector>
namespace rawdev {
struct StageTiming {
    std::string stage;
    double milliseconds{};
    bool cached{}, gpu{};
};
class StageClock {
    using Clock = std::chrono::steady_clock;
    Clock::time_point started_{Clock::now()};
    std::vector<StageTiming> &records_;

  public:
    explicit StageClock(std::vector<StageTiming> &records) : records_(records) {}
    void mark(std::string stage, bool cached = false, bool gpu = false) {
        const auto now = Clock::now();
        if (records_.size() == 64)
            records_.erase(records_.begin());
        records_.push_back(
            {std::move(stage), std::chrono::duration<double, std::milli>(now - started_).count(), cached, gpu});
        started_ = now;
    }
};
}
