// SPDX-License-Identifier: MIT OR GPL-3.0-or-later
// Copyright (c) 2026 Raw Processing contributors
#pragma once
#include "export.hpp"
#include "gpu_processor.hpp"
#include "rawdev/editor.hpp"
#include <QFutureWatcher>
#include <QImage>
#include <QObject>
#include <QStringList>
#include <QThreadPool>
#include <atomic>

namespace rawdev::gui {
enum class PhotoPickTarget { Curve, MaskBrightness, Pixel };
struct PixelNeighborhood {
    QPoint target;
    std::array<std::optional<Rgb>, 25> values;
    int editIndex{-1};
};
PixelNeighborhood hostPixelNeighborhood(const GpuFrame &displayed, const Edits &edits,
                                        const RawFrame &frame, Point position);
struct PhotoPickRequest {
    Point position;
    int group{}, channel{};
    quint64 token{};
    PhotoPickTarget target{PhotoPickTarget::Curve};
};
struct Request {
    using Kind = ExportKind;
    Kind kind{Kind::Preview};
    ExportSettings export_settings;
    QString path, destination, expected_hash;
    QStringList sources, expected_hashes;
    quint64 source_token{}, generation{}, cancel_epoch{};
    Edits edits;
    View view;
    bool fit{true}, bypass{}, direct_gpu{}, selection_source{};
    bool crop_preview{};
    bool pixel_shift{};
    int mask_scope_id{}, edit_layer{};
    int preview_channel{-1}, preview_group{};
    std::optional<PhotoPickRequest> photo_pick;
};
struct Result {
    Request request;
    QImage image, linear_image;
    View view;
    nlohmann::json metadata;
    QString source_hash, error;
    QStringList source_hashes;
    std::shared_ptr<const Image> composed;
    std::shared_ptr<const RawFrame> single_raw;
    RawLayout layout{RawLayout::Bayer};
    std::shared_ptr<const Image> processed, white_balance_source, selection_image;
    QStringList timings;
    std::optional<float> pick_value;
    std::optional<PixelNeighborhood> pixel_neighborhood;
    QString pick_error;
    std::shared_ptr<const CurvePreview> curve_preview;
    QString curve_preview_error;
    std::shared_ptr<const Scopes> scopes;
    std::shared_ptr<const Scopes> local_scopes;
    LensStatus lens;
    Size storage_size;
    bool gpu{};
    QString processing_device;
    GpuCounters gpu_counters;
    std::shared_ptr<const GpuFrame> gpu_frame;
    int orientation{};
    Counters counters;
    qint64 elapsed_ms{};
    bool cancelled{};
};
QImage to_srgb(const Image &image, const std::vector<unsigned char> *alpha = nullptr, bool rolloff = false);
QImage to_linear_surface(const Image &image, const std::vector<unsigned char> *alpha = nullptr);
QString file_sha256(const QString &path, const CancelCheck &cancel = {});
std::filesystem::path native_path(const QString &path);
void require_distinct_destination(const QString &source, const QString &destination);

class Controller : public QObject {
    Q_OBJECT
  public:
    explicit Controller(QObject *parent = nullptr, std::function<void()> gpu_attempt = {});
    ~Controller() override;
    quint64 submit(Request request);
    void cancel();
    bool busy() const;
  signals:
    void completed(const Result &result);
    void failed(const QString &error);
    void busyChanged(bool busy, bool exporting);
    void progressChanged(const QString &stage);

  private:
    struct State {
        State();
        Session session;
        quint64 source_token{};
        QString hash;
        QStringList hashes;
        QStringList source_paths;
        std::unique_ptr<GpuProcessor> gpu;
        std::function<void()> gpu_attempt;
        std::atomic<quint64> generation{0}, cancel_epoch{0};
        std::atomic<quint64> requested_source{0};
    };
    std::shared_ptr<State> state_;
    QThreadPool pool_;
    QFutureWatcher<Result> watcher_;
    std::optional<Request> pending_preview_, pending_export_;
    bool running_{};
    void start_next();
    static Result process(const std::shared_ptr<State> &state, Request request,
                          const std::function<void(const QString &)> &progress);
};
}
