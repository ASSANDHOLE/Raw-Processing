// SPDX-License-Identifier: MIT OR GPL-3.0-or-later
// Copyright (c) 2026 Raw Processing contributors
#include "agent_control.hpp"
#include "window.hpp"
#include <QAction>
#include <QApplication>
#include <QBuffer>
#include <QDir>
#include <QLocalSocket>
#include <QStandardPaths>
#include <QTimer>
#include <QUuid>
#include <algorithm>
#include <cmath>

namespace rawdev::gui {
namespace {
using Json = nlohmann::json;
void require(bool ok, const char *why) {
    if (!ok)
        throw std::invalid_argument(why);
}
int integer(const Json &j) {
    require(j.is_number_integer() && j >= 0 && j <= 1000000, "Expected a nonnegative integer.");
    return j.get<int>();
}
float number(const Json &j) {
    require(j.is_number() && std::isfinite(j.get<float>()), "Expected a finite number.");
    return j.get<float>();
}
void mergeControls(Json &dst, const Json &patch) {
    if (dst.is_object()) {
        require(patch.is_object(), "Expected a control object.");
        for (auto &[k, v] : patch.items()) {
            require(dst.contains(k), "Unknown control. Check read_controls first.");
            mergeControls(dst.at(k), v);
        }
        return;
    }
    if (dst.is_number()) {
        if (dst.is_number_integer())
            require(patch.is_number_integer() && std::abs(number(patch)) < 1000000, "Expected an integer.");
        else
            number(patch);
    } else {
        require(!patch.is_null() && patch.type() == dst.type(), "Incorrect control type.");
    }
    dst = patch;
}
template <class T> T *byId(std::vector<T> &objects, int id) {
    for (auto &o : objects)
        if (o.id == id)
            return &o;
    throw std::invalid_argument("The requested layer, set or mask does not exist.");
}
template <class T> int newId(const std::vector<T> &objects) {
    int next = 1;
    for (auto &o : objects)
        next = std::max(next, o.id + 1);
    return next;
}
Json summary(const LayerAdjustments &stage) {
    Json groups = Json::array();
    for (const auto &g : stage.masks) {
        Json masks = Json::array();
        for (const auto &s : g.shapes)
            masks.push_back({{"id", s.id},
                             {"kind", s.kind},
                             {"within", s.within},
                             {"enabled", s.enabled},
                             {"operation", s.operation},
                             {"strength", s.opacity},
                             {"inverted", s.invert}});
        groups.push_back({{"id", g.id},
                          {"name", g.name},
                          {"enabled", g.enabled},
                          {"strength", g.opacity},
                          {"shapes", std::move(masks)}});
    }
    return groups;
}
Json controls(const Edits &edits, const LayerAdjustments &stage, const MaskGroup *g) {
    if (g)
        return {{"grade", g->grade},     {"white_balance", g->white_balance},
                {"range", g->range},     {"opacity", g->opacity},
                {"enabled", g->enabled}, {"invert", g->invert}};
    Json result = {{"grade", stage.grade},       {"white_balance", stage.white_balance},
                   {"noise", stage.noise},       {"sharpening", stage.sharpening},
                   {"vignette", stage.vignette}, {"defringe", stage.defringe}};
    if (&stage == &edits) {
        result["highlights"] = edits.highlights == HighlightMode::None           ? "none"
                               : edits.highlights == HighlightMode::WhiteCeiling ? "white"
                                                                                 : "inpaint";
        result["algorithm"] = edits.algorithm;
        result["raw_denoising"] = edits.raw_denoising;
        result["raw_detail"] = edits.raw_detail;
    }
    return result;
}
void patchControls(Edits &edits, LayerAdjustments &stage, MaskGroup *group, const Json &patch) {
    auto values = controls(edits, stage, group);
    require(patch.is_object() && !patch.empty(), "Provide a nonempty changes object.");
    mergeControls(values, patch);
    values.at("grade").get_to(group ? group->grade : stage.grade);
    values.at("white_balance").get_to(group ? group->white_balance : stage.white_balance);
    if (group) {
        values.at("range").get_to(group->range);
        values.at("opacity").get_to(group->opacity);
        values.at("enabled").get_to(group->enabled);
        values.at("invert").get_to(group->invert);
        return;
    }
    values.at("noise").get_to(stage.noise);
    values.at("sharpening").get_to(stage.sharpening);
    values.at("vignette").get_to(stage.vignette);
    values.at("defringe").get_to(stage.defringe);
    if (&stage == &edits) {
        values.at("algorithm").get_to(edits.algorithm);
        values.at("raw_detail").get_to(edits.raw_detail);
        values.at("raw_denoising").get_to(edits.raw_denoising);
        auto mode = values.at("highlights").get<std::string>();
        require(mode == "white" || mode == "none" || mode == "inpaint", "Use none, inpaint or white.");
        edits.highlights = mode == "white"     ? HighlightMode::WhiteCeiling
                           : mode == "inpaint" ? HighlightMode::Inpaint
                                               : HighlightMode::None;
    }
}
struct Sampling {};
}

AgentControl::AgentControl(MainWindow &w) : QObject(&w), window_(w) {
    connect(&server_, &QLocalServer::newConnection, this, &AgentControl::accept);
    server_.setMaxPendingConnections(3);
    server_.setSocketOptions(QLocalServer::UserAccessOption);
    connect(w.undoStack(), &QUndoStack::indexChanged, this, [this] { ++revision_; });
}
bool AgentControl::start() {
    if (active())
        return true;
    if (!window_.ready() || window_.opening_)
        return false;
    const auto base =
        QStandardPaths::writableLocation(QStandardPaths::GenericCacheLocation) + "/RawProcessing";
    if (!QDir().mkpath(base))
        return false;
    const auto endpoint = agentEndpoint();
    auto guard = std::make_unique<QLockFile>(base + "/" + QFileInfo(endpoint).fileName() + ".lock");
    if (!guard->tryLock(0))
        return false;
#ifndef Q_OS_WIN
    QLocalServer::removeServer(endpoint);
#endif
    if (!server_.listen(endpoint))
        return false;
    lock_ = std::move(guard);
    photo_ = QUuid::createUuid().toString(QUuid::WithoutBraces).toStdString();
    revision_ = 0;
    agentRevision_ = -1;
    return true;
}
void AgentControl::stop() {
    server_.close();
    photo_.clear();
    for (auto *s : findChildren<QLocalSocket *>()) {
        s->abort();
        s->deleteLater();
    }
    lock_.reset();
}
void AgentControl::accept() {
    while (auto *socket = server_.nextPendingConnection()) {
        if (findChildren<QLocalSocket *>().size() > 6) {
            socket->abort();
            socket->deleteLater();
            continue;
        }
        socket->setParent(this);
        socket->setReadBufferSize(262146);
        connect(socket, &QLocalSocket::disconnected, socket, &QObject::deleteLater);
        QTimer::singleShot(35000, socket, [socket] { socket->abort(); });
        connect(socket, &QLocalSocket::readyRead, this, [this, socket] {
            if (socket->property("received").toBool())
                return;
            if (socket->bytesAvailable() > 262145) {
                socket->abort();
                return;
            }
            if (!socket->canReadLine())
                return;
            socket->setProperty("received", true);
            serve(socket, socket->readLine());
        });
    }
}
void AgentControl::serve(QLocalSocket *socket, QByteArray message, int retries) {
    if (!active() || socket->state() != QLocalSocket::ConnectedState)
        return;
    Json response;
    try {
        const auto params = Json::parse(message.toStdString(), [](int depth, Json::parse_event_t, Json &) {
            require(depth <= 40, "Too deeply nested.");
            return true;
        });
        const auto name = params.at("name").get<std::string>();
        const bool read = name == "preview" || name == "sample_pixel" || name == "read_controls";
        if (read && window_.busy() && retries < 1000)
            throw Sampling{};
        response = call(name, params.value("arguments", Json::object()));
    } catch (const Sampling &) {
        if (retries < 1000) {
            QTimer::singleShot(25, socket,
                               [this, socket, message, retries] { serve(socket, message, retries + 1); });
            return;
        }
        response = {{"error", "Pixel or frame is not ready. Check photo_state."}};
    } catch (const Json::exception &) {
        response = {{"error", "Invalid tool arguments. Use tools/list to check the schema."}};
    } catch (const std::invalid_argument &e) {
        response = {{"error", e.what()}};
    } catch (const std::exception &) {
        response = {{"error", "The editor could not complete this operation."}};
    }
    auto bytes = QByteArray::fromStdString(response.dump(-1, ' ', false, Json::error_handler_t::replace));
    if (bytes.size() > 15000000)
        bytes = R"({"error":"Response too large."})";
    socket->write(bytes + '\n');
    socket->disconnectFromServer();
}

Json AgentControl::call(const std::string &name, const Json &args) {
    auto &w = window_;
    require(active() && w.ready() && !w.opening_, "No authorized photo.");
    require(args.is_object(), "Expected a tool argument object.");
    auto *canvas = w.viewport();
    const auto size = canvas->imageSize();
    const auto &original = w.edits();
    if (name == "photo_state") {
        Json layers = Json::array();
        for (const auto &layer : original.layers)
            layers.push_back({{"id", layer.id},
                              {"name", layer.name},
                              {"enabled", layer.enabled},
                              {"locked", layer.locked},
                              {"sets", summary(layer.adjustments)}});
        return {{"photo", photo_},
                {"revision", revision_},
                {"width", size.width},
                {"height", size.height},
                {"busy", w.busy()},
                {"base_sets", summary(original)},
                {"layers", std::move(layers)},
                {"active_layer", w.active_layer_},
                {"pixel_edits", original.pixels.size()},
                {"can_undo_agent", revision_ == agentRevision_},
                {"camera", w.last_.metadata.value("camera_model", "")},
                {"iso", w.last_.metadata.value("iso", 0.)}};
    }
    require(args.at("photo") == photo_, "The photo changed. Request photo_state again.");
    require(!w.busy() && !w.exporting_ && !w.crop_active_ && !w.bypass_action_->isChecked() &&
                !QApplication::activeModalWidget() && !w.segmentation_dialog_ && !w.validation_pending_,
            "Finish rendering, dialogs, selection or compare mode first.");
    const auto point = [&] {
        const int x = integer(args.at("x")), y = integer(args.at("y"));
        require(x < size.width && y < size.height, "Point is outside the displayed image.");
        return QPoint(x, y);
    };
    if (name == "preview") {
        const int maxSize = integer(args.value("max_size", Json(1024)));
        require(maxSize >= 128 && maxSize <= 1600, "Preview size must be 128 to 1600.");
        auto image = canvas->sdrSnapshot();
        require(!image.isNull(), "Preview unavailable.");
        const auto view = canvas->view();
        image = image.scaled(maxSize, maxSize, Qt::KeepAspectRatio, Qt::SmoothTransformation);
        QBuffer data;
        data.open(QIODevice::WriteOnly);
        require(image.save(&data, "PNG"), "Cannot encode preview.");
        return {{"png", data.data().toBase64().toStdString()},
                {"view",
                 {{"revision", revision_},
                  {"center", Json::array({view.center_x, view.center_y})},
                  {"zoom", view.zoom},
                  {"image_units_per_preview_pixel", double(view.width) / image.width() / view.zoom}}}};
    }
    if (name == "sample_pixel") {
        const auto p = point();
        const auto rgb = canvas->sampleForAgent(p, w.last_.processed, w.last_.orientation);
        if (!rgb)
            throw Sampling{};
        Json result = {{"x", p.x()}, {"y", p.y()}, {"linear_rec2020", *rgb}, {"revision", revision_}};
        if (auto strength = canvas->maskStrengthAt(canvas->widgetAt(p + QPointF(.5, .5))))
            result["mask_strength"] = *strength;
        return result;
    }
    if (name == "set_view") {
        if (!args.contains("zoom"))
            canvas->fit();
        else {
            const auto p = point();
            const float z = number(args.at("zoom"));
            require(z >= .01f && z <= max_pixel_zoom, "Use a zoom between 0.01 and 64.");
            canvas->setZoom(z);
            canvas->centerOn(p.x() + .5, p.y() + .5);
        }
        return {{"revision", revision_}, {"message", "View changed. Use preview to inspect."}};
    }
    const auto id = [&](const char *key) { return args.contains(key) ? integer(args.at(key)) : 0; };
    Edits edits = original;
    const int layer = id("layer");
    auto *target = layer ? byId(edits.layers, layer) : nullptr;
    auto &stage = target ? target->adjustments : static_cast<LayerAdjustments &>(edits);
    auto *group = id("group") ? byId(stage.masks, id("group")) : nullptr;
    if (name == "read_controls") {
        Json result = controls(edits, stage, group);
        if (group) {
            result["shapes"] = Json::array();
            for (auto s : group->shapes) {
                s.raster = {};
                s.source = {};
                auto value = Json(s);
                for (auto field : {"space", "raster", "source"})
                    value.erase(field);
                result["shapes"].push_back(std::move(value));
            }
        }
        return {{"revision", revision_}, {"controls", std::move(result)}};
    }
    require(integer(args.at("revision")) == revision_,
            "Stale edit. Read photo_state before making another change.");
    require(!target || (!target->locked && target->enabled), "Layer is disabled or locked.");
    if (name == "undo_edit") {
        require(agentRevision_ == revision_ && w.undoStack()->canUndo(),
                "No uninterrupted agent edit to undo.");
        w.undoStack()->undo();
        agentRevision_ = -1;
        return {{"revision", revision_}, {"busy", w.busy()}};
    }
    Json result = Json::object();
    if (name == "adjust") {
        patchControls(edits, stage, group, args.at("changes"));
        if (edits.highlights != original.highlights || edits.algorithm != original.algorithm ||
            edits.raw_denoising != original.raw_denoising || edits.raw_detail != original.raw_detail)
            require(w.last_.single_raw && w.last_.layout != RawLayout::Linear,
                    "RAW controls require a single mosaic image.");
    } else if (name == "add_layer") {
        EditLayer next;
        next.id = newId(edits.layers);
        next.name = args.at("name").get<std::string>();
        require(!next.name.empty() && next.name.size() <= 128, "Use a short layer name.");
        result["layer"] = next.id;
        edits.layers.push_back(std::move(next));
    } else if (name == "set_pixel") {
        const auto p = point();
        const auto &rgb = args.at("rgb");
        require(rgb.is_array() && rgb.size() == 3, "Expected three RGB values.");
        require(w.mask_geometry_ != nullptr, "Geometry unavailable.");
        PixelEdit pixel{
            p.x(), p.y(), w.mask_geometry_->space(), {number(rgb[0]), number(rgb[1]), number(rgb[2])}};
        auto it = std::find_if(edits.pixels.begin(), edits.pixels.end(), [&](const auto &old) {
            return old.x == pixel.x && old.y == pixel.y && old.space == pixel.space;
        });
        if (it == edits.pixels.end())
            edits.pixels.push_back(pixel);
        else
            *it = pixel;
    } else if (name == "gradient") {
        const auto xy = [&](const Json &p) {
            require(p.is_array() && p.size() == 2, "Expected a pair.");
            return MaskPoint{number(p[0]), number(p[1])};
        };
        require(w.mask_geometry_ != nullptr, "Geometry unavailable.");
        if (!group) {
            require(!id("shape"), "Specify the existing set.");
            const int next = newId(stage.masks);
            group = &stage.masks.emplace_back();
            group->id = next;
            group->name = "Agent gradient";
        }
        require(!group->whole_image && !group->exclusive, "Choose a nonexclusive shape set.");
        MaskShape *shape = nullptr;
        if (id("shape"))
            shape = byId(group->shapes, id("shape"));
        else {
            const int next = newId(group->shapes);
            shape = &group->shapes.emplace_back();
            shape->id = next;
            shape->kind = "linear";
        }
        require(shape->kind == "linear", "Selected mask is not a gradient.");
        shape->anchored = true;
        shape->space = w.mask_geometry_->space();
        shape->points = {xy(args.at("start")), xy(args.at("end"))};
        for (auto p : shape->points)
            require(p.x >= 0 && p.x <= size.width && p.y >= 0 && p.y <= size.height,
                    "Gradient endpoints must be on the photo.");
        const auto &stops = args.at("stops");
        require(stops.is_array() && stops.size() >= 2 && stops.size() <= 16, "Expected 2 to 16 stops.");
        shape->gradient_stops.clear();
        for (auto &p : stops)
            shape->gradient_stops.push_back(xy(p));
        if (args.contains("within"))
            shape->within = id("within");
        if (args.contains("linear"))
            shape->gradient_linear = args.at("linear").get<bool>();
        if (args.contains("strength"))
            shape->opacity = number(args.at("strength"));
        result["group"] = group->id;
        result["shape"] = shape->id;
    } else
        throw std::invalid_argument("Unknown editing tool.");
    validate_edits(edits, w.last_.metadata.at("width"), w.last_.metadata.at("height"));
    const bool changed = edits != original;
    if (changed) {
        const auto before = revision_;
        w.changeEdits(edits, QStringLiteral("Agent · ") + QString::fromStdString(name));
        require(before != revision_, "The change was not applied. Inspect the editor and retry.");
        agentRevision_ = revision_;
    }
    result["changed"] = changed;
    result["revision"] = revision_;
    result["busy"] = w.busy();
    return result;
}
}
