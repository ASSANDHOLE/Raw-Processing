// SPDX-License-Identifier: MIT OR GPL-3.0-or-later
// Copyright (c) 2026 Raw Processing contributors
#pragma once
#include "backend.hpp"
#include "rawdev/auto_estimate.hpp"
#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QFutureWatcher>
#include <QGridLayout>
#include <QLabel>
#include <QProgressBar>
#include <QPromise>
#include <QPushButton>
#include <QScrollArea>
#include <QTimer>
#include <QToolButton>
#include <QVBoxLayout>
#include <QtConcurrentRun>

namespace rawdev::gui {
class EstimateDialog final : public QDialog {
    struct Outcome {
        std::shared_ptr<EstimateResult> result;
        QString error;
    };

  public:
    EstimateDialog(std::shared_ptr<const RawFrame> frame, Edits initial, bool hdr, double headroom,
                   QWidget *parent)
        : QDialog(parent), frame_(std::move(frame)), initial_(std::move(initial)), headroom_(headroom) {
        setObjectName("autoEstimateDialog");
        setWindowTitle("Auto Estimate");
        resize(780, 740);
        auto *outer = new QVBoxLayout(this);
        settings_ = new QWidget;
        auto *form = new QFormLayout(settings_);
        form->setContentsMargins(0, 0, 0, 0);
        const auto combo = [&](const char *id, QString label, QStringList items) {
            auto *b = new QComboBox;
            b->setObjectName(id);
            b->addItems(items);
            form->addRow(label, b);
            connect(b, &QComboBox::currentIndexChanged, this, [this] { invalidate(); });
            return b;
        };
        preference_ =
            combo("estimatePreference", "Detail preference", {"Keep texture", "Balanced", "Cleaner color"});
        preference_->setCurrentIndex(1);
        target_ = combo("estimateTarget", "Exposure target", {"SDR", "HDR"});
        target_->setCurrentIndex(hdr);
        look_ = combo("estimateLook", "Color and contrast", {"Natural (keep current)", "Punchier"});
        auto *groups = new QGridLayout;
        const auto group = [&](const char *id, const QString &name) {
            auto *b = new QCheckBox(name);
            b->setObjectName(id);
            b->setChecked(true);
            const int n = groups->count();
            groups->addWidget(b, n / 3, n % 3);
            connect(b, &QCheckBox::toggled, this, [this] { invalidate(); });
            return b;
        };
        raw_ = group("estimateRaw", "Demosaicing");
        bayer_ = group("estimateBayer", "RAW denoising");
        nr_ = group("estimateNoise", "Noise reduction");
        wb_ = group("estimateWb", "White balance");
        ev_ = group("estimateExposure", "Exposure");
        form->addRow("Allow changes to", groups);
        dual_ = new QCheckBox("Consider dual demosaicing");
        dual_->setChecked(true);
        dual_->setObjectName("estimateDual");
        form->addRow(QString(), dual_);
        connect(dual_, &QCheckBox::toggled, this, [this] { invalidate(); });
        connect(raw_, &QCheckBox::toggled, dual_, &QWidget::setEnabled);
        outer->addWidget(settings_);
        progress_ = new QProgressBar;
        progress_->setRange(0, 0);
        progress_->hide();
        outer->addWidget(progress_);
        auto *scroll = new QScrollArea;
        scroll->setWidgetResizable(true);
        scroll->setFrameShape(QFrame::NoFrame);
        auto *body = new QWidget;
        report_ = new QVBoxLayout(body);
        report_->setAlignment(Qt::AlignTop);
        scroll->setWidget(body);
        outer->addWidget(scroll, 1);
        auto *buttons = new QDialogButtonBox(QDialogButtonBox::Cancel);
        run_ = buttons->addButton("Estimate", QDialogButtonBox::ActionRole);
        run_->setObjectName("estimateRun");
        apply_ = buttons->addButton("Apply", QDialogButtonBox::AcceptRole);
        apply_->setObjectName("estimateApply");
        apply_->setEnabled(false);
        outer->addWidget(buttons);
        connect(run_, &QPushButton::clicked, this, [this] { start(); });
        connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
        connect(apply_, &QPushButton::clicked, this, [this] {
            if (result_)
                accept();
        });
        connect(&watcher_, &QFutureWatcher<Outcome>::finished, this, [this] {
            auto value = watcher_.result();
            progress_->hide();
            settings_->setEnabled(true);
            run_->setEnabled(true);
            clearReport();
            result_ = std::move(value.result);
            apply_->setEnabled(bool(result_));
            if (result_)
                showResult();
            else
                label(value.error);
        });
        QTimer::singleShot(0, this, [this] { start(); });
    }
    ~EstimateDialog() override {
        cancel_->store(true);
    }
    const EstimateResult *recommendation() const {
        return result_.get();
    }

  private:
    std::shared_ptr<const RawFrame> frame_;
    Edits initial_;
    double headroom_{};
    std::shared_ptr<std::atomic_bool> cancel_ = std::make_shared<std::atomic_bool>(false);
    std::shared_ptr<EstimateResult> result_;
    QFutureWatcher<Outcome> watcher_;
    QWidget *settings_{};
    QComboBox *preference_{}, *target_{}, *look_{};
    QCheckBox *raw_{}, *bayer_{}, *nr_{}, *wb_{}, *ev_{}, *dual_{};
    QProgressBar *progress_{};
    QVBoxLayout *report_{};
    QPushButton *run_{}, *apply_{};
    void clearReport() {
        while (auto *item = report_->takeAt(0)) {
            delete item->widget();
            delete item;
        }
    }
    QLabel *label(const QString &s) {
        auto *l = new QLabel(s);
        l->setTextFormat(Qt::PlainText);
        l->setWordWrap(true);
        report_->addWidget(l);
        return l;
    }
    void invalidate() {
        if (!result_)
            return;
        result_.reset();
        apply_->setEnabled(false);
        clearReport();
        label("Run Estimate to review the new settings.");
    }
    void start() {
        if (watcher_.isRunning())
            return;
        EstimateOptions o;
        o.preference = EstimatePreference(preference_->currentIndex());
        o.reconstruction = raw_->isChecked();
        o.bayer_cleanup = bayer_->isChecked();
        o.denoise = nr_->isChecked();
        o.allow_dual = dual_->isChecked();
        o.white_balance = wb_->isChecked();
        o.exposure = ev_->isChecked();
        o.hdr = target_->currentIndex() == 1;
        o.headroom = headroom_;
        o.punchier = look_->currentIndex() == 1;
        result_.reset();
        apply_->setEnabled(false);
        settings_->setEnabled(false);
        run_->setEnabled(false);
        clearReport();
        auto *status = label("Measuring the sensor and testing native-resolution crops…");
        connect(&watcher_, &QFutureWatcher<Outcome>::progressTextChanged, status, &QLabel::setText);
        progress_->show();
        watcher_.setFuture(
            QtConcurrent::run([f = frame_, e = initial_, o, c = cancel_](QPromise<Outcome> &job) {
                try {
                    int stage = 0;
                    job.setProgressRange(0, 1000);
                    const auto progress = [&](const std::string &text) {
                        job.setProgressValueAndText(++stage, QString::fromStdString(text));
                    };
                    auto result = std::make_shared<EstimateResult>(
                        estimate_raw(*f, e, o, [&] { return c->load(); }, progress));
                    job.addResult(Outcome{std::move(result), {}});
                } catch (const std::exception &x) {
                    job.addResult(Outcome{{}, QString::fromUtf8(x.what())});
                }
            }));
    }
    void showResult() {
        const auto &r = *result_;
        const auto &e = r.edits;
        if (!r.recipes) {
            label(QString::fromStdString(r.detail_reason));
            apply_->setEnabled(false);
            return;
        }
        const auto reconstruction = [](const Edits &v) {
            QString text = v.raw_denoising.enabled && v.raw_denoising.model ? QString("RawNIND Bayer")
                : QString::fromStdString(v.algorithm).toUpper();
            if (v.dual.enabled)
                text += " + " + QString::fromStdString(v.dual.smooth_algorithm).toUpper();
            return text;
        };
        const auto rawDenoise = [](const Edits &v) {
            if (!v.raw_denoising.enabled)
                return QString("Off");
            const auto cleanup = qRound(100 * v.raw_detail.mosaic_strength);
            if (!v.raw_denoising.model)
                return QString("Sensor cleanup %1%").arg(cleanup);
            QString text = QString("RawNIND Bayer · strength %1% / color %2%")
                               .arg(qRound(100 * v.raw_detail.rawnind_strength))
                               .arg(qRound(100 * v.raw_detail.rawnind_color));
            if (cleanup)
                text += QString(" · sensor cleanup %1%").arg(cleanup);
            return text;
        };
        const auto noise = [](const NoiseReduction &n) {
            if (!n.active())
                return QString("Off");
            return QString("%1 · Y %2% / color %3% / blotches %4%")
                .arg(n.method == NoiseMethod::Patch ? "High quality" : n.method == NoiseMethod::Wavelet ? "Wavelet" : "Bilateral")
                .arg(qRound(100 * n.luminance))
                .arg(qRound(100 * n.chroma))
                .arg(qRound(100 * n.blotches));
        };
        const auto wb = [](const WhiteBalance &v) {
            if (!v.enabled)
                return QString("Off");
            if (v.kelvin > 0)
                return QString("%1 K · tint %2").arg(qRound(v.kelvin)).arg(v.tint_shift, 0, 'f', 1);
            if (v.neutral_gains != Rgb{1, 1, 1})
                return QString("R ×%1 / G ×1 / B ×%2")
                    .arg(v.neutral_gains[0], 0, 'f', 3)
                    .arg(v.neutral_gains[2], 0, 'f', 3);
            return v.temperature != 0 || v.tint != 0 ? QString("Custom relative WB") : QString("As-shot");
        };
        auto *table = new QWidget;
        auto *rows = new QGridLayout(table);
        rows->setContentsMargins(0, 0, 0, 0);
        rows->addWidget(new QLabel("Current"), 0, 1);
        rows->addWidget(new QLabel("Proposed"), 0, 2);
        const auto row = [&](QString name, QString old, QString next) {
            const int i = rows->rowCount();
            rows->addWidget(new QLabel(name), i, 0);
            for (const auto &[col, s] : {std::pair{1, old}, std::pair{2, next}}) {
                auto *l = new QLabel(s);
                l->setWordWrap(true);
                rows->addWidget(l, i, col);
            }
        };
        row("Reconstruction", reconstruction(initial_), reconstruction(e));
        row("RAW denoising", rawDenoise(initial_), rawDenoise(e));
        row("Noise reduction", noise(initial_.noise), noise(e.noise));
        row("White balance", wb(initial_.white_balance), wb(e.white_balance));
        const auto exposure = [](const Edits &v) {
            return v.grade.exposure_enabled ? QString("%1 EV").arg(v.grade.exposure, 0, 'f', 2)
                                            : QString("Off");
        };
        row("Exposure", exposure(initial_), exposure(e));
        if (initial_.output_rolloff != e.output_rolloff || initial_.output_peak_nits != e.output_peak_nits)
            row("Highlight roll-off", initial_.output_rolloff ? "On" : "Off",
                QString("On · HDR export peak %1 nits").arg(qRound(e.output_peak_nits)));
        if (look_->currentIndex() == 1) {
            const auto look = [](const Edits &v) {
                return QString("Contrast %1% / vibrance %2% / saturation %3%")
                    .arg(qRound(100 * v.grade.contrast))
                    .arg(qRound(100 * v.grade.vibrance))
                    .arg(qRound(100 * v.grade.saturation));
            };
            row("Look", look(initial_), look(e));
        }
        report_->addWidget(table);
        if (r.rawnind_trials)
            label(
                QString("Compared %1 RawNIND Bayer recipes on the same sensor crops.").arg(r.rawnind_trials));
        if (!r.rawnind_error.empty())
            label("RawNIND unavailable for this comparison: " + QString::fromStdString(r.rawnind_error));
        if (e == initial_)
            label("Current settings already match this estimate.");
        label("Native detail crops · matched SDR display, before optics, grade and manual patches");
        auto *panel = new QWidget;
        auto *grid = new QGridLayout(panel);
        grid->setContentsMargins(0, 0, 0, 0);
        grid->addWidget(new QLabel("Current"), 1, 0);
        grid->addWidget(new QLabel("Proposed"), 2, 0);
        int col = 1;
        for (const auto &c : r.crops) {
            auto *title = new QLabel(QString::fromStdString(c.role));
            title->setToolTip(QString("Sensor center (%1, %2)").arg(c.sensor_x).arg(c.sensor_y));
            grid->addWidget(title, 0, col);
            const auto show = [&](const Image &im, int row) {
                auto pix = QPixmap::fromImage(to_srgb(im));
                pix.setDevicePixelRatio(devicePixelRatioF());
                auto *l = new QLabel;
                l->setPixmap(pix);
                grid->addWidget(l, row, col);
            };
            show(c.before, 1);
            show(c.after, 2);
            ++col;
        }
        report_->addWidget(panel);
        auto *why = new QToolButton;
        why->setText("Measurements and reasoning");
        why->setObjectName("estimateWhy");
        why->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
        why->setArrowType(Qt::RightArrow);
        why->setCheckable(true);
        report_->addWidget(why, 0, Qt::AlignLeft);
        QStringList notes{QString("%1 · ISO %2 · %3 recipes (%4 dual trials).")
                              .arg(QString::fromStdString(r.noise_source))
                              .arg(r.iso)
                              .arg(r.recipes)
                              .arg(r.dual_trials),
                          QString("Noise at 4% signal: measured %1% of sensor white, used %2%.")
                              .arg(100 * r.measured_sigma, 0, 'f', 3)
                              .arg(100 * r.used_sigma, 0, 'f', 3)};
        if (r.profile_ratio > 0)
            notes << QString("Measured / profiled noise amplitude: %1×.").arg(r.profile_ratio, 0, 'f', 2);
        notes << QString::fromStdString(r.detail_reason) << QString::fromStdString(r.wb_reason);
        if (r.before_grain > 1e-7 && r.before_chroma > 1e-7)
            notes << QString("Proposed smooth/shadow crops retain %1% of current brightness grain and %2% of "
                             "current color variation.")
                         .arg(qRound(100 * r.after_grain / r.before_grain))
                         .arg(qRound(100 * r.after_chroma / r.before_chroma));
        notes << QString("Whole RAW meter: P%1 = %2 before exposure. %3.")
                     .arg(100 * r.percentile, 0, 'g', 3)
                     .arg(r.exposure_anchor, 0, 'g', 3)
                     .arg(QString::fromStdString(r.exposure_reason));
        notes << QString("Shared gain %1 EV · P97 after gain %2 · SDR trim %3 EV (maximum 0.35 EV).")
                     .arg(r.shared_ev,0,'f',2).arg(r.p97_after_shared,0,'f',3).arg(r.sdr_trim,0,'f',2);
        notes << QString("Before output roll-off, after the proposed global grade: R %1%, G %2%, B %3% above reference white.")
                     .arg(r.above_white[0], 0, 'f', 2)
                     .arg(r.above_white[1], 0, 'f', 2)
                     .arg(r.above_white[2], 0, 'f', 2);
        if (target_->currentIndex() == 1 && headroom_ > 0)
            notes << QString("Above the reported display peak: %1%.").arg(r.above_peak, 0, 'f', 2);
        auto *details = new QLabel(notes.join("\n"));
        details->setWordWrap(true);
        report_->addWidget(details);
        details->hide();
        connect(why, &QToolButton::toggled, details, [why, details](bool shown) {
            why->setArrowType(shown ? Qt::DownArrow : Qt::RightArrow);
            details->setVisible(shown);
        });
    }
};
}
