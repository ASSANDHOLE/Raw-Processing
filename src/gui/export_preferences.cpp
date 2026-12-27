// SPDX-License-Identifier: MIT OR GPL-3.0-or-later
// Copyright (c) 2026 Raw Processing contributors
#include "export_preferences.hpp"
#include <QSettings>
#include <array>

namespace rawdev::gui {
namespace {
constexpr std::array kinds{ExportKind::Avif, ExportKind::Heic, ExportKind::Jxl,
                           ExportKind::Jpeg, ExportKind::Png, ExportKind::Exr};
ExportKind parseKind(const std::string &extension) {
    for (auto kind : kinds)
        if (export_extension(kind).toStdString() == extension)
            return kind;
    throw std::invalid_argument("Invalid export format");
}
nlohmann::json encode(ExportKind kind, const ExportSettings &s) {
    nlohmann::json row = {{"quality", s.quality}, {"hdr", s.hdr}, {"reference_white", s.reference_white},
                          {"keep_original_metadata", s.keep_original_metadata}};
    if (kind == ExportKind::Avif || kind == ExportKind::Heic || kind == ExportKind::Jpeg)
        row["sampling"] = s.sampling;
    if (kind == ExportKind::Heic)
        row["heic_compression"] = s.heic_compression;
    return row;
}
ExportSettings decode(const nlohmann::json &row) {
    if (!row.at("quality").is_number_integer())
        throw std::invalid_argument("Invalid export quality");
    ExportSettings s{row.at("hdr"), row.at("quality"), row.at("reference_white"),
                     row.value("keep_original_metadata", row.value("metadata", true))};
    s.sampling = row.value("sampling", ChromaSampling::Auto);
    s.heic_compression = row.value("heic_compression", HeicCompression{});
    validate_export_settings(s);
    return s;
}
}
ExportPreferences::ExportPreferences() {
    for (auto kind : kinds)
        formats.emplace(kind, ExportSettings{});
}
nlohmann::json ExportPreferences::json() const {
    auto record = encode(format, current());
    record["format"] = export_extension(format).toStdString();
    // Older builds read the active values and the three codec sampling preferences here.
    record.erase("sampling");
    record["chroma"] = {{"avif", formats.at(ExportKind::Avif).sampling},
                        {"heic", formats.at(ExportKind::Heic).sampling},
                        {"jpeg", formats.at(ExportKind::Jpeg).sampling}};
    record["heic_compression"] = formats.at(ExportKind::Heic).heic_compression;
    for (const auto &[kind, settings] : formats)
        if (kind != format)
            record["by_format"][export_extension(kind).toStdString()] = encode(kind, settings);
    return record;
}
ExportPreferences ExportPreferences::fromJson(const nlohmann::json &record) {
    ExportPreferences result;
    result.format = parseKind(record.at("format").get<std::string>());
    auto shared = decode(record);
    const auto compression = shared.heic_compression;
    shared.heic_compression = {};
    const auto chroma = record.value("chroma", nlohmann::json::object());
    const auto others = record.value("by_format", nlohmann::json::object());
    if (!others.is_object() || !chroma.is_object())
        throw std::invalid_argument("Invalid per-format export settings");
    for (auto &[kind, s] : result.formats) {
        const auto key = export_extension(kind).toStdString();
        if (kind != result.format && others.contains(key)) {
            s = decode(others.at(key));
            continue;
        }
        // Before per-format memory these four controls were shared by all formats.
        s = shared;
        if (kind == ExportKind::Heic)
            s.heic_compression = compression;
        s.sampling = chroma.value(kind == ExportKind::Jpeg ? "jpeg" : key, ChromaSampling::Auto);
        validate_export_settings(s);
    }
    return result;
}
void ExportPreferences::migrateRemembered(QSettings &legacy, QSettings &current) {
    for (auto kind : kinds) {
        const auto key = "exportMemory/" + export_extension(kind);
        if (!legacy.contains(key) || current.contains(key))
            continue;
        const auto bytes = legacy.value(key).toByteArray();
        try {
            decode(nlohmann::json::parse(bytes.toStdString()));
            current.setValue(key, bytes);
        } catch (const std::exception &e) {
            qWarning("Skipping incompatible legacy %s settings: %s", qPrintable(export_extension(kind)), e.what());
        }
    }
    constexpr auto last = "exportMemory/lastFormat";
    if (legacy.contains(last) && !current.contains(last)) {
        const auto extension = legacy.value(last).toString();
        try {
            parseKind(extension.toStdString());
            current.setValue(last, extension);
        } catch (const std::exception &) {
            qWarning("Skipping unrecognized legacy export format");
        }
    }
}
void ExportPreferences::loadRemembered() {
    QSettings store;
    store.beginGroup("exportMemory");
    for (auto &[kind, s] : formats) {
        const auto bytes = store.value(export_extension(kind)).toByteArray();
        if (bytes.isEmpty())
            continue;
        try {
            s = decode(nlohmann::json::parse(bytes.toStdString()));
        } catch (const std::exception &e) {
            qWarning("Cannot read %s export settings: %s", qPrintable(export_extension(kind)), e.what());
        }
    }
    if (store.contains("lastFormat")) {
        try {
            format = parseKind(store.value("lastFormat").toString().toStdString());
        } catch (const std::exception &e) {
            qWarning("Cannot read last export format: %s", e.what());
        }
    }
}
bool ExportPreferences::rememberChanges(const ExportPreferences &before) const {
    QSettings store;
    store.beginGroup("exportMemory");
    for (const auto &[kind, s] : formats) {
        // Exporting an old project must leave unrelated global profiles alone.
        if (kind != format && s == before.formats.at(kind))
            continue;
        store.setValue(export_extension(kind), QByteArray::fromStdString(encode(kind, s).dump()));
    }
    store.setValue("lastFormat", export_extension(format));
    store.sync();
    return store.status() == QSettings::NoError;
}
}
