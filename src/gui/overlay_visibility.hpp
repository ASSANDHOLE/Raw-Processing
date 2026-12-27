// SPDX-License-Identifier: MIT OR GPL-3.0-or-later
// Copyright (c) 2026 Raw Processing contributors
#pragma once
#include "rawdev/editor.hpp"
#include <algorithm>
#include <set>
#include <string_view>

namespace rawdev::gui {
// Presentation only: never part of Edits, processing cache keys, or exports.
struct OverlayVisibility {
    std::set<int> hidden_sets, hidden_regions;
    std::set<std::pair<int, int>> hidden_masks;
    bool mask(int group, int id) const {
        return !hidden_sets.contains(group) && !hidden_masks.contains({group, id});
    }
    bool region(int id) const {
        return !hidden_regions.contains(id);
    }
    void setMask(int group, int id, bool shown) {
        if (!id) {
            if (shown)
                hidden_sets.erase(group);
            else
                hidden_sets.insert(group);
        } else {
            if (shown)
                hidden_masks.erase({group, id});
            else
                hidden_masks.insert({group, id});
        }
    }
    void setRegion(int id, bool shown) {
        if (shown)
            hidden_regions.erase(id);
        else
            hidden_regions.insert(id);
    }
    void prune(const Edits &e) {
        const auto groupExists = [&](int id) {
            return std::any_of(e.masks.begin(), e.masks.end(), [&](const auto &g) { return g.id == id; });
        };
        std::erase_if(hidden_sets, [&](int id) { return !groupExists(id); });
        std::erase_if(hidden_masks, [&](const auto &id) {
            for (const auto &g : e.masks)
                if (g.id == id.first)
                    for (const auto &s : g.shapes)
                        if (s.id == id.second)
                            return false;
            return true;
        });
        std::erase_if(hidden_regions, [&](int id) {
            return std::none_of(e.regions.begin(), e.regions.end(),
                                [&](const auto &r) { return r.id == id; });
        });
    }
    nlohmann::json json() const {
        return {
            {"hidden_sets", hidden_sets}, {"hidden_masks", hidden_masks}, {"hidden_regions", hidden_regions}};
    }
    static OverlayVisibility parse(const nlohmann::json &j) {
        OverlayVisibility value;
        if (!j.is_object())
            throw std::invalid_argument("Invalid overlay visibility settings");
        const auto id = [](const nlohmann::json &v) {
            return v.is_number_integer() && v.get<double>() >= 1 && v.get<double>() <= 1000000;
        };
        for (const auto *key : {"hidden_sets", "hidden_regions", "hidden_masks"}) {
            if (!j.contains(key))
                continue;
            const auto &list = j.at(key);
            if (!list.is_array() || list.size() > 4096)
                throw std::invalid_argument("Invalid hidden overlay list");
            for (const auto &entry : list) {
                if (std::string_view(key) == "hidden_masks") {
                    if (!entry.is_array() || entry.size() != 2 || !id(entry[0]) || !id(entry[1]))
                        throw std::invalid_argument("Invalid mask overlay ID");
                    value.hidden_masks.insert({entry[0].get<int>(), entry[1].get<int>()});
                } else {
                    if (!id(entry))
                        throw std::invalid_argument("Invalid overlay ID");
                    (std::string_view(key) == "hidden_sets" ? value.hidden_sets : value.hidden_regions)
                        .insert(entry.get<int>());
                }
            }
        }
        return value;
    }
};
}
