// SPDX-License-Identifier: MIT OR GPL-3.0-or-later
// Copyright (c) 2026 Raw Processing contributors
#include "agent_control.hpp"
#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QLocalSocket>
#include <QStandardPaths>
#include <algorithm>
#ifdef Q_OS_WIN
#include <qt_windows.h>
#else
#include <unistd.h>
#endif

namespace rawdev::gui {
namespace {
using Json = nlohmann::json;
Json schema(const char *type, const char *description) {
    Json spec = {{"type", type}, {"description", description}};
    if (std::string_view(type) == "array")
        spec["items"] = {{"type", "number"}};
    return spec;
}
Json availableTools() {
    Json result = Json::array();
    const auto tool = [&](const char *name, const char *description, Json fields, Json required,
                          bool writes = false) {
        if (!fields.is_object())
            fields = Json::object();
        if (!required.is_array())
            required = Json::array();
        if (std::string_view(name) != "photo_state") {
            fields["photo"] = schema("string", "Current photo token returned by photo_state.");
            required.push_back("photo");
        }
        if (writes) {
            fields["revision"] = schema("integer", "Revision from the latest photo_state or edit result.");
            required.push_back("revision");
        }
        if (fields.contains("stops"))
            fields["stops"]["items"] = {
                {"type", "array"}, {"minItems", 2}, {"maxItems", 2}, {"items", {{"type", "number"}}}};
        result.push_back({{"name", name},
                          {"description", description},
                          {"inputSchema",
                           {{"type", "object"},
                            {"properties", fields},
                            {"required", required},
                            {"additionalProperties", false}}}});
    };
    const auto layer = schema("integer", "Layer ID. Omit or use 0 for the base.");
    const auto group = schema("integer", "Local set ID in the layer. Omit for the entire layer.");
    const auto xy = Json{{"x", schema("integer", "Displayed pixel column, from 0 at left.")},
                         {"y", schema("integer", "Displayed pixel row, from 0 at top.")}};
    tool("photo_state",
         "Get the authorized image size, token, revision, layers, masks and render status. Start here.", {},
         {});
    tool("read_controls", "Read native settings before making a patch. No file paths or mask payloads.",
         {{"layer", layer}, {"group", group}}, {});
    tool("preview",
         "Return the visible photo viewport as an SDR PNG with current overlays. Use sample_pixel for HDR "
         "values.",
         {{"max_size", schema("integer", "Longest edge in pixels, 128 to 1600. Default 1024.")}}, {});
    tool("sample_pixel",
         "Read one developed pixel in linear Rec.2020. RGB may exceed 1.0. Coordinates are in the full "
         "displayed photo.",
         xy, {"x", "y"});
    auto view = xy;
    view["zoom"] = schema("number", "Zoom factor, 1 for 100%, through 64. Omit all fields to fit.");
    tool("set_view", "Center a zoomed view at x,y or fit the image. Does not edit pixels.", view, {});
    tool("adjust",
         "Change native controls in one undoable step. Read controls first. Grade exposure is EV, saturation "
         "is a multiplier, hue is degrees. Base highlights supports none, inpaint, white. Only provided "
         "fields change.",
         {{"layer", layer},
          {"group", group},
          {"changes", schema("object", "Partial control object matching read_controls. No null values.")}},
         {"changes"}, true);
    tool("add_layer", "Add an empty editable adjustment layer and return its ID.",
         {{"name", schema("string", "Short layer name.")}}, {"name"}, true);
    tool("gradient",
         "Create a gradient in a new set or an existing set. Supply shape to replace an existing gradient. "
         "Coordinates are display pixel positions. Within references a boundary shape ID in the same set.",
         {{"layer", layer},
          {"group", group},
          {"shape", schema("integer", "Existing gradient ID, requires group.")},
          {"start", schema("array", "[x,y] start in photo pixels.")},
          {"end", schema("array", "[x,y] end in photo pixels.")},
          {"stops",
           schema("array",
                  "Two to sixteen [position,strength] pairs in [0,1]. Ordered from position 0 to 1.")},
          {"within", schema("integer", "Boundary shape ID or 0 for none.")},
          {"linear", schema("boolean", "Piecewise linear if true, smooth if false.")},
          {"strength", schema("number", "Shape opacity, 0 to 1.")}},
         {"start", "end", "stops"}, true);
    auto pixel = xy;
    pixel["rgb"] = schema("array", "Three linear Rec.2020 values. 1.0 is reference white.");
    tool("set_pixel", "Set a single developed pixel as an undoable override.", pixel, {"x", "y", "rgb"},
         true);
    tool("undo_edit", "Undo the last agent edit only if no other edit has intervened.", {}, {}, true);
    return result;
}
Json textResult(std::string text, bool error = false) {
    return {{"content", Json::array({{{"type", "text"}, {"text", std::move(text)}}})}, {"isError", error}};
}
Json callEditor(const Json &params) {
    const auto tools = availableTools();
    const auto tool = std::find_if(tools.begin(), tools.end(),
                                   [&](const auto &t) { return t["name"] == params.at("name"); });
    if (tool == tools.end())
        return textResult("Unknown editing tool.", true);
    const auto args = params.value("arguments", Json::object());
    if (!args.is_object())
        return textResult("Supply an argument object.", true);
    const auto &fields = tool->at("inputSchema");
    for (const auto &k : fields.at("required"))
        if (!args.contains(k.get<std::string>()))
            return textResult("Missing argument " + k.get<std::string>(), true);
    for (const auto &[k, v] : args.items())
        if (!fields.at("properties").contains(k))
            return textResult("Unknown argument " + k, true);
    QLocalSocket socket;
    socket.connectToServer(agentEndpoint());
    if (!socket.waitForConnected(1000))
        return textResult("Open a photo in Raw Processing and enable Edit > Allow agent for this photo.",
                          true);
    const auto request = QByteArray::fromStdString(params.dump()) + '\n';
    if (socket.write(request) != request.size() ||
        (socket.bytesToWrite() && !socket.waitForBytesWritten(3000)))
        return textResult("The editor did not receive the request.", true);
    socket.setReadBufferSize(16 * 1024 * 1024);
    while (!socket.canReadLine()) {
        if (socket.bytesAvailable() >= 16 * 1024 * 1024 || !socket.waitForReadyRead(35000))
            return textResult("Editor unavailable or still rendering. Check photo_state before another edit.",
                              true);
    }
    const auto reply = Json::parse(socket.readLine().toStdString());
    if (reply.contains("error"))
        return textResult(reply.at("error").get<std::string>(), true);
    if (reply.contains("png"))
        return {{"content",
                 Json::array({{{"type", "text"}, {"text", reply.at("view").dump()}},
                              {{"type", "image"}, {"mimeType", "image/png"}, {"data", reply.at("png")}}})}};
    return textResult(reply.dump());
}
Json respond(const Json &message) {
    const auto id = message.at("id");
    const auto method = message.at("method").get<std::string>();
    const auto params = message.value("params", Json::object());
    Json response = {{"jsonrpc", "2.0"}, {"id", id}};
    if (method == "initialize") {
        auto v = params.value("protocolVersion", std::string{});
        if (v != "2024-11-05" && v != "2025-03-26" && v != "2025-06-18")
            v = "2025-11-25";
        response["result"] = {
            {"protocolVersion", v},
            {"capabilities", {{"tools", Json::object()}}},
            {"serverInfo",
             {{"name", "raw-processing"}, {"version", QCoreApplication::applicationVersion().toStdString()}}},
            {"instructions", "Start with photo_state. Work only on the current authorized photo. Inspect "
                             "preview after edits. Saving and export stay in the editor."}};
    } else if (method == "ping")
        response["result"] = Json::object();
    else if (method == "tools/list")
        response["result"] = {{"tools", availableTools()}};
    else if (method == "tools/call")
        response["result"] = callEditor(params);
    else
        response["error"] = {{"code", -32601}, {"message", "Unknown method"}};
    return response;
}
}
QString agentEndpoint() {
    // Private local IPC only. A per-process override keeps tests separate from real editing.
    const auto scope = QDir::homePath() + "|" + qEnvironmentVariable("RAWDEV_AGENT_NAMESPACE");
    const auto suffix = QString::fromLatin1(
        QCryptographicHash::hash(scope.toUtf8(), QCryptographicHash::Sha256).toHex().left(20));
#ifdef Q_OS_WIN
    return "RawProcessing-" + suffix;
#else
    return QStandardPaths::writableLocation(QStandardPaths::GenericCacheLocation) + "/RawProcessing/" +
           suffix + ".sock";
#endif
}

int runAgentStdio() {
    // A GUI-subsystem Windows executable may have no CRT standard descriptors.
    // Use the inherited anonymous pipes directly there. Never write logs to stdout.
    QByteArray line;
    bool tooLong = false;
    for (;;) {
        char buffer[8192];
#ifdef Q_OS_WIN
        DWORD count = 0;
        if (!ReadFile(GetStdHandle(STD_INPUT_HANDLE), buffer, sizeof buffer, &count, nullptr) || !count)
            break;
#else
        const auto count = ::read(STDIN_FILENO, buffer, sizeof buffer);
        if (count <= 0)
            break;
#endif
        for (qsizetype i = 0; i < qsizetype(count); ++i) {
            if (buffer[i] != '\n') {
                if (line.size() < 262144)
                    line.append(buffer[i]);
                else
                    tooLong = true;
                continue;
            }
            Json message, answer;
            try {
                if (tooLong)
                    throw std::invalid_argument("Request too large");
                message = Json::parse(line.toStdString(), [](int depth, Json::parse_event_t, Json &) {
                    if (depth > 40)
                        throw std::invalid_argument("Too deeply nested");
                    return true;
                });
                if (message.is_object() && !message.contains("id")) {
                    line.clear();
                    continue;
                }
                answer = respond(message);
            } catch (const std::exception &) {
                const bool parsed = message.is_object();
                answer = {
                    {"jsonrpc", "2.0"},
                    {"id", parsed && message.contains("id") ? message["id"] : Json(nullptr)},
                    {"error",
                     {{"code", parsed ? -32602 : -32700}, {"message", "Invalid or oversized MCP request"}}}};
            }
            line.clear();
            tooLong = false;
            const auto bytes = answer.dump() + "\n";
            size_t sent = 0;
            while (sent < bytes.size()) {
#ifdef Q_OS_WIN
                DWORD n = 0;
                if (!WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), bytes.data() + sent,
                               DWORD(bytes.size() - sent), &n, nullptr) ||
                    !n)
                    return 1;
#else
                auto n = ::write(STDOUT_FILENO, bytes.data() + sent, bytes.size() - sent);
                if (n <= 0)
                    return 1;
#endif
                sent += n;
            }
        }
    }
    return 0;
}
}
