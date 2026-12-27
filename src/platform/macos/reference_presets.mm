// SPDX-License-Identifier: MIT OR GPL-3.0-or-later
// Copyright (c) 2026 Raw Processing contributors
#include "reference_presets.hpp"
#import <Foundation/Foundation.h>
#import <CoreGraphics/CoreGraphics.h>
#import <ColorSync/ColorSync.h>
#include <QObject>
#include <QThread>
#include <algorithm>
#include <cmath>
#include <dlfcn.h>

namespace rawdev::gui {
namespace {
// The private interface is optional. A missing setter must not affect the
// preset guide or the public System Settings shortcut.
struct CoreDisplay {
    void *handle = dlopen("/System/Library/Frameworks/CoreDisplay.framework/CoreDisplay", RTLD_LAZY | RTLD_LOCAL);
    template <typename T> T lookup(const char *name) const {
        return handle ? reinterpret_cast<T>(dlsym(handle, name)) : nullptr;
    }
    using Count = uint32_t (*)(CGDirectDisplayID);
    using Active = int32_t (*)(CGDirectDisplayID);
    using Copy = CFDictionaryRef (*)(CGDirectDisplayID, uint32_t);
    using Select = bool (*)(CGDirectDisplayID, uint32_t);
    Count count = lookup<Count>("CoreDisplay_Display_GetPresetCount");
    Active active = lookup<Active>("CoreDisplay_Display_GetActivePresetIndex");
    Copy copy = lookup<Copy>("CoreDisplay_Display_CopyPreset");
    Select select = lookup<Select>("CoreDisplay_Display_SetActivePresetIndex");
};
const CoreDisplay &core_display() {
    static const CoreDisplay api;
    return api;
}
QByteArray preset_id(NSDictionary *preset) {
    id value = preset[@"PresetUniqueID"];
    if ([value isKindOfClass:NSData.class] && [value length] == 16)
        return QByteArray::fromNSData(value);
    return {};
}
bool eligible(CGDirectDisplayID display, const QString &uuid) {
    return display && !uuid.isEmpty() && CGDisplayIsActive(display) && !CGDisplayIsInMirrorSet(display)
           && mac_display_uuid(display) == uuid;
}
}
QString mac_display_uuid(uint32_t display) {
    QString result;
    if (CFUUIDRef uuid = CGDisplayCreateUUIDFromDisplayID(display)) {
        if (CFStringRef text = CFUUIDCreateString(kCFAllocatorDefault, uuid)) {
            result = QString::fromCFString(text);
            CFRelease(text);
        }
        CFRelease(uuid);
    }
    return result;
}

void read_reference_presets(DisplayInfo &info) {
    const auto &api = core_display();
    if (!info.display_id || !api.count || !api.active || !api.copy)
        return;
    const auto size = api.count(info.display_id);
    if (!size || size > 4096)
        return;
    const auto number = [](id value) {
        const double n = [value isKindOfClass:NSNumber.class] ? [value doubleValue] : 0.;
        return std::isfinite(n) && n > 0. ? n : 0.;
    };
    for (std::uint32_t index = 0; index < size; ++index) {
        NSDictionary *preset = CFBridgingRelease(api.copy(info.display_id, index));
        if (![preset isKindOfClass:NSDictionary.class] || ![preset[@"PresetValid"] isEqual:@YES])
            continue;
        id name = preset[@"PresetName"];
        if (![name isKindOfClass:NSString.class] || ![name length])
            continue;
        ReferencePreset entry;
        entry.slot = int(index);
        entry.name = QString::fromNSString(name);
        entry.uid = preset_id(preset);
        entry.custom = [preset[@"PresetOrigin"] isEqual:@1];
        id description = preset[@"PresetDescription"];
        if ([description isKindOfClass:NSString.class])
            entry.description = QString::fromNSString(description);
        // Custom modes can inherit a description that names the factory
        // white point. Show their configured coordinates instead.
        if (entry.custom && [preset[@"PresetWhitePoint"] isEqual:@0]) {
            const auto x = number(preset[@"PresetCustomWhitePointX"]);
            const auto y = number(preset[@"PresetCustomWhitePointY"]);
            entry.description = x > 0. && y > 0. && x+y <= 1.
                ? QObject::tr("Custom white point · x %1  y %2").arg(x, 0, 'f', 4).arg(y, 0, 'f', 4)
                : QObject::tr("Custom white point");
        }
        const auto sdr = number(preset[@"PresetMaxSDRLuminance"]);
        const auto hdr = number(preset[@"PresetMaxHDRLuminance"]);
        const auto minimum = number(preset[@"PresetHostMinSliderBrightness"]);
        const auto maximum = number(preset[@"PresetHostMaxSliderBrightness"]);
        if (minimum == maximum && minimum > 0.)
            entry.fixed_white_nits = minimum;
        entry.adjustable_white = minimum > 0. && maximum > minimum;
        if (sdr > 0. && hdr > sdr)
            entry.hdr_peak_nits = hdr;
        entry.ambient_lux = number(preset[@"PresetHostTargetAmbientBrightness"]);
        info.reference_presets.push_back(std::move(entry));
    }
    // Put fixed-white HDR modes next to each other ahead of the remaining catalog.
    std::stable_partition(info.reference_presets.begin(), info.reference_presets.end(), [](const auto &preset) {
        return preset.fixed_white_nits > 0. && preset.hdr_peak_nits > 0.;
    });
    info.active_preset_slot = api.active(info.display_id);
    info.preset_help |= !info.reference_presets.isEmpty();
    info.preset_switching = api.select && info.activePreset() && !info.activePreset()->uid.isEmpty() &&
                            eligible(info.display_id, info.display_uuid);
}

// Look up the physical screen again on every request, including when quitting
// after the editor moved. Slot numbers may change when presets are edited.
DisplayInfo current_mac_presets(const QString &uuid) {
    @autoreleasepool {
        CGDirectDisplayID displays[64];
        uint32_t count = 0;
        if (uuid.isEmpty() || CGGetActiveDisplayList(64, displays, &count) != kCGErrorSuccess)
            return {};
        DisplayInfo info;
        for (uint32_t i = 0; i < count; ++i) {
            if (mac_display_uuid(displays[i]) != uuid)
                continue;
            if (info.display_id)
                return {};
            info.display_id = displays[i];
        }
        info.display_uuid = uuid;
        read_reference_presets(info);
        return info;
    }
}

bool select_mac_preset(const DisplayInfo &screen, const ReferencePreset &target) {
    @autoreleasepool {
        const auto &api = core_display();
        const auto display = screen.display_id;
        if (!api.select || !screen.preset_switching || !screen.activePreset() ||
            target.slot < 0 || target.uid.isEmpty() || !eligible(display, screen.display_uuid))
            return false;
        const auto matches = [&](const ReferencePreset &p) {
            NSDictionary *info = CFBridgingRelease(api.copy(display, uint32_t(p.slot)));
            return [info isKindOfClass:NSDictionary.class] && [info[@"PresetValid"] isEqual:@YES] &&
                   preset_id(info) == p.uid;
        };
        return matches(target) && matches(*screen.activePreset()) &&
               api.active(display) == screen.active_preset_slot && api.select(display, uint32_t(target.slot));
    }
}

namespace {
// DisplayServices reads the user's normalized brightness slider. Reference
// mode luminance and EDR headroom are not slider values.
struct DisplayServices {
    void *handle = dlopen("/System/Library/PrivateFrameworks/DisplayServices.framework/DisplayServices",
                          RTLD_LAZY | RTLD_LOCAL);
    using Get = int32_t (*)(CGDirectDisplayID, float *);
    using Set = int32_t (*)(CGDirectDisplayID, float);
    Get get = handle ? reinterpret_cast<Get>(dlsym(handle, "DisplayServicesGetBrightness")) : nullptr;
    Set set = handle ? reinterpret_cast<Set>(dlsym(handle, "DisplayServicesSetBrightness")) : nullptr;
};
const DisplayServices &brightness_api() {
    static const DisplayServices api;
    return api;
}
bool slider_is_current(const DisplayInfo &screen) {
    const auto *p = screen.activePreset();
    if (!screen.preset_switching || !p || !p->adjustable_white || p->uid.isEmpty() ||
        !eligible(screen.display_id, screen.display_uuid))
        return false;
    const auto &api = core_display();
    if (!api.active || !api.copy || api.active(screen.display_id) != p->slot)
        return false;
    NSDictionary *info = CFBridgingRelease(api.copy(screen.display_id, uint32_t(p->slot)));
    return [info isKindOfClass:NSDictionary.class] && preset_id(info) == p->uid;
}
}
std::optional<float> mac_preset_brightness(const DisplayInfo &screen) {
    @autoreleasepool {
        const auto &api = brightness_api();
        float slider = -1;
        if (api.get && api.set && slider_is_current(screen) &&
            api.get(screen.display_id, &slider) == 0 && std::isfinite(slider) && slider >= 0 && slider <= 1)
            return slider;
        return std::nullopt;
    }
}
bool restore_mac_brightness(const DisplayInfo &screen, float brightness) {
    @autoreleasepool {
        const auto &api = brightness_api();
        if (!api.set || !api.get || !std::isfinite(brightness) || brightness < 0 || brightness > 1)
            return false;
        // The slider may be temporarily locked, or reset to maximum shortly
        // after macOS first reports the new preset. Verify after the transition.
        for (unsigned delay : {120u, 220u, 360u}) {
            if (!slider_is_current(screen))
                return false;
            api.set(screen.display_id, brightness);
            QThread::msleep(delay);
            auto value = mac_preset_brightness(screen);
            if (value && std::abs(*value - brightness) <= .006f) {
                QThread::msleep(180);
                value = mac_preset_brightness(screen);
                if (value && std::abs(*value - brightness) <= .006f)
                    return true;
            }
            // Respect a different non-maximum slider value set during the transition.
            if (value && *value < .995f)
                break;
        }
        return false;
    }
}
}
