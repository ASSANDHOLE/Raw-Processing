// SPDX-License-Identifier: MIT OR GPL-3.0-or-later
// Copyright (c) 2026 Raw Processing contributors
#include "scopes.hpp"
#include "viewport.hpp"
#include <QComboBox>
#include <QDialogButtonBox>
#include <QHBoxLayout>
#include <QHelpEvent>
#include <QLabel>
#include <QPainter>
#include <QPainterPath>
#include <QToolTip>
#include <QVBoxLayout>
#include <algorithm>
#include <cmath>

namespace rawdev::gui {
void addScopeDomains(QComboBox *box) {
    box->addItems({"HDR · EV", "HDR · nits", "SDR · %"});
}
ScopePlot::ScopePlot(QWidget *parent, Viewport *display) : QWidget(parent) {
    setObjectName("scopePlot");
    setMinimumSize(600, 380);
    setToolTip("0 EV is HDR photo white. In nits mode the luminance trace shows intended brightness; "
               "RGB traces show channel levels on the same white-relative scale. Hover for a reading.");
    if (display) {
        const auto refresh = [this, display] {
            const auto &info = display->displayInfo();
            setLuminanceContext(display->hdrReferenceWhiteNits(), info.hdr ? info.peak_nits : 0);
        };
        connect(display, &Viewport::displayChanged, this, refresh);
        refresh();
    }
}
QRectF ScopePlot::graph() const {
    return compact_ ? QRectF(rect()).adjusted(12, 24, -12, -fontMetrics().height() - 6)
                    : QRectF(rect()).adjusted(60, mode_ == 2 && domain_ == ScopeDomain::HdrNits ? 52 : 30,
                                              -25, -45);
}
void ScopePlot::setCompact(bool compact) {
    compact_ = compact;
    setMinimumSize(compact ? QSize(240, 110) : QSize(600, 380));
    update();
}
QLineF ScopePlot::levelLine(double fraction) const {
    const auto r = graph();
    return mode_ ? QLineF(r.left(), r.bottom() - fraction * r.height(), r.right(),
                          r.bottom() - fraction * r.height())
                 : QLineF(r.left() + fraction * r.width(), r.top(), r.left() + fraction * r.width(),
                          r.bottom());
}
QLineF ScopePlot::zeroEvLine() const {
    return levelLine(domain_ == ScopeDomain::SdrPercent ? 1. : 10. / 16.);
}
QLineF ScopePlot::displayPeakLine() const {
    if (domain_ != ScopeDomain::HdrNits || peak_nits_ <= 0 || reference_nits_ <= 0)
        return {};
    const double t = (std::log2(peak_nits_ / reference_nits_) + 10.) / 16.;
    return t >= 0 && t <= 1 ? levelLine(t) : QLineF();
}
void ScopePlot::setLuminanceContext(double referenceNits, double peakNits) {
    if (!std::isfinite(referenceNits) || referenceNits < 0)
        referenceNits = 0;
    const double peak = std::isfinite(peakNits) && peakNits > 0 ? peakNits : 0.;
    if (reference_nits_ == referenceNits && peak_nits_ == peak)
        return;
    reference_nits_ = referenceNits;
    peak_nits_ = peak;
    update();
}
bool ScopePlot::event(QEvent *event) {
    if (event->type() == QEvent::ToolTip && data_) {
        const auto *help = static_cast<QHelpEvent *>(event);
        const auto r = graph();
        if (r.contains(help->pos())) {
            const double f = mode_ ? (r.bottom() - help->pos().y()) / r.height()
                                   : (help->pos().x() - r.left()) / r.width();
            const double ev = f * 16 - 10;
            const auto value = domain_ == ScopeDomain::SdrPercent
                                   ? QString("%1%").arg(f * 100, 0, 'f', 1)
                                   : reference_nits_ == 0 ? QString("%1 EV").arg(ev, 0, 'f', 2)
                                   : QString("%1 EV · %2 nits")
                                         .arg(ev, 0, 'f', 2)
                                         .arg(reference_nits_ * std::exp2(ev), 0, 'f', 2);
            QToolTip::showText(help->globalPos(), value, this,
                               QRect(help->pos() - QPoint(3, 3), QSize(7, 7)));
            return true;
        }
    }
    return QWidget::event(event);
}
void ScopePlot::setData(std::shared_ptr<const Scopes> scopeData) {
    if (data_ == scopeData)
        return;
    data_ = std::move(scopeData);
    buildWaveform();
    update();
}
void ScopePlot::setMode(int mode, ScopeDomain domain) {
    mode_ = mode;
    domain_ = domain;
    buildWaveform();
    update();
}
void ScopePlot::buildWaveform() {
    waveform_ = {};
    if (!data_ || mode_ == 0)
        return;
    const auto &plane = domain_ == ScopeDomain::SdrPercent ? data_->sdr : data_->hdr;
    const int count = mode_ == 2 ? 3 : 1;
    waveform_ = QImage(256 * count, 256, QImage::Format_RGB32);
    waveform_.fill(QColor("#101216"));
    for (int panel = 0; panel < count; ++panel) {
        const int channel = mode_ == 2 ? panel : 3;
        const auto &values = plane.waveform[channel];
        const auto peak = *std::max_element(values.begin(), values.end());
        const float norm = std::log1p(float(std::max(1u, peak)));
        for (int y = 0; y < 256; ++y)
            for (int x = 0; x < 256; ++x) {
                const int intensity = int(std::log1p(float(values[y * 256 + x])) / norm * 255);
                if (!intensity)
                    continue;
                const int r = channel == 0 || channel == 3 ? intensity : intensity / 6,
                          g = channel == 1 || channel == 3 ? intensity : intensity / 6,
                          b = channel == 2 || channel == 3 ? intensity : intensity / 6;
                waveform_.setPixel(x + panel * 256, y, qRgb(r, g, b));
            }
    }
}
void ScopePlot::paintScale(QPainter &p, const QRectF &r) const {
    struct Tick {
        double position;
        QString label;
        int priority;
    };
    std::vector<Tick> ticks;
    if (domain_ == ScopeDomain::HdrNits) {
        for (int decade = -2; decade <= 6; ++decade)
            for (int multiplier : {1, 2, 5}) {
                const double nits = multiplier * std::pow(10., decade);
                const double t = (std::log2(nits / reference_nits_) + 10.) / 16.;
                if (t >= 0 && t <= 1)
                    ticks.push_back(
                        {t, nits >= 1000 ? QString::number(nits / 1000) + "k" : QString::number(nits),
                         multiplier == 1 ? 2 : 1});
            }
    } else if (domain_ == ScopeDomain::HdrEv) {
        for (int ev = -10; ev <= 6; ++ev)
            ticks.push_back({(ev + 10.) / 16., ev > 0 ? "+" + QString::number(ev) : QString::number(ev),
                             ev % 2   ? 0
                             : ev % 4 ? 1
                                      : 2});
    } else {
        for (int percent = 0; percent <= 100; percent += 5)
            ticks.push_back({percent / 100., QString::number(percent) + "%",
                             percent % 10   ? 0
                             : percent % 50 ? 1
                                            : 2});
    }
    // Histograms keep every gridline, with alternating labels on one baseline.
    if (mode_ == 0)
        for (size_t i = 1; i < ticks.size(); i += 2)
            ticks[i].label.clear();
    // Give round values first choice of label space when the panel is narrow.
    std::stable_sort(ticks.begin(), ticks.end(),
                     [](const auto &a, const auto &b) { return a.priority > b.priority; });
    std::vector<QRectF> used;
    for (const auto &tick : ticks) {
        const auto line = levelLine(tick.position);
        p.setPen(tick.priority ? QColor("#424c58") : QColor("#313942"));
        p.drawLine(line);
        if (tick.label.isEmpty())
            continue;
        const double w = p.fontMetrics().horizontalAdvance(tick.label) + 2.;
        const double h = p.fontMetrics().height();
        const QRectF label =
            mode_ ? QRectF(1, line.y1() - h / 2, r.left() - 7, h)
                  : QRectF(std::clamp(line.x1() - w / 2, 1., width() - w - 1.), r.bottom() + 3, w, h);
        if (std::any_of(used.begin(), used.end(), [&](const auto &box) { return box.intersects(label); }))
            continue;
        used.push_back(label.adjusted(-4, -1, 4, 1));
        p.setPen(QColor("#c7cfd7"));
        p.drawText(label, (mode_ ? Qt::AlignRight : Qt::AlignHCenter) | Qt::AlignVCenter, tick.label);
    }
}
void ScopePlot::paintEvent(QPaintEvent *) {
    QPainter p(this);
    p.fillRect(rect(), QColor("#17191d"));
    p.setRenderHint(QPainter::Antialiasing);
    const QRectF graph = this->graph();
    if (!data_) {
        p.setPen(Qt::lightGray);
        p.drawText(rect(), Qt::AlignCenter, "Open a photograph to see scopes");
        return;
    }
    if (domain_ == ScopeDomain::HdrNits && reference_nits_ == 0) {
        p.setPen(Qt::lightGray);
        p.drawText(rect(), Qt::AlignCenter, tr("System white is unknown. Use HDR · EV for relative levels."));
        return;
    }
    const auto &plane = domain_ == ScopeDomain::SdrPercent ? data_->sdr : data_->hdr;
    if (mode_) {
        p.drawImage(graph, waveform_);
        paintScale(p, graph);
        if (mode_ == 2) {
            p.setPen(Qt::lightGray);
            for (int i = 0; i < 3; ++i)
                p.drawText(
                    QRectF(graph.left() + i * graph.width() / 3, graph.top() - 25, graph.width() / 3, 20),
                    Qt::AlignCenter, QStringList{"Red", "Green", "Blue"}[i]);
        }
    } else {
        std::uint32_t peak = 1;
        for (const auto &channel : plane.histogram)
            peak = std::max(peak, *std::max_element(channel.begin(), channel.end()));
        const float scale = std::log1p(float(peak));
        const QColor colors[]{QColor(246, 98, 113), QColor(102, 211, 137), QColor(111, 170, 252),
                              QColor(224, 229, 235)};
        p.setPen(QColor("#35404b"));
        for (int i = 0; i <= 4; ++i)
            p.drawLine(QPointF(graph.left(), graph.top() + i * graph.height() / 4),
                       QPointF(graph.right(), graph.top() + i * graph.height() / 4));
        paintScale(p, graph);
        for (int c = 0; c < 4; ++c) {
            QPainterPath path;
            path.moveTo(graph.bottomLeft());
            for (int x = 0; x < 256; ++x)
                path.lineTo(graph.left() + x * graph.width() / 255,
                            graph.bottom() -
                                std::log1p(float(plane.histogram[c][x])) / scale * graph.height());
            path.lineTo(graph.bottomRight());
            auto color = colors[c];
            color.setAlpha(c == 3 ? 15 : 35);
            p.fillPath(path, color);
            p.setPen(QPen(colors[c], c == 3 ? 1 : 1.4));
            p.drawPath(path);
        }
        p.setPen(Qt::lightGray);
        if (!compact_ && domain_ != ScopeDomain::HdrNits)
            p.drawText(QRectF(graph.left(), 2, graph.width(), 20), Qt::AlignLeft,
                       QString("RGB + luminance · log counts · peak bin %1").arg(peak));
    }
    const auto zero = zeroEvLine();
    p.setPen(QPen(QColor("#e7bd70"), 1.3, Qt::DashLine));
    p.drawLine(zero);
    if (domain_ == ScopeDomain::HdrNits) {
        const QRectF header(graph.left(), 0, graph.width(), 22);
        p.drawText(header, Qt::AlignLeft | Qt::AlignVCenter,
                   QString("White %1 nits").arg(qRound(reference_nits_)));
        p.setPen(QPen(QColor("#70d7de"), 1.5, Qt::DotLine));
        const auto peak = displayPeakLine();
        if (!peak.isNull())
            p.drawLine(peak);
        p.drawText(header, Qt::AlignRight | Qt::AlignVCenter,
                   peak_nits_ > 0 ? QString("Display peak %1 nits").arg(qRound(peak_nits_))
                                  : QString("HDR peak unavailable"));
    } else {
        const QString reference = compact_ ? "0 EV" : "0 EV · reference white";
        const int labelWidth = compact_ ? 38 : 150;
        const double tx =
            mode_ ? graph.right() - labelWidth - 4 : std::min(zero.x1() + 4, graph.right() - labelWidth);
        const double ty = mode_ ? std::max(graph.top() + 3, zero.y1() - 21) : graph.top() + 3;
        p.fillRect(QRectF(tx - 2, ty, labelWidth + 4, 18), QColor(23, 25, 29, 210));
        p.drawText(QRectF(tx, ty, labelWidth, 18), Qt::AlignLeft | Qt::AlignVCenter, reference);
    }
    if (compact_)
        return;
    p.setPen(Qt::lightGray);
    p.drawText(QRectF(graph.left(), height() - 22, graph.width(), 20), Qt::AlignCenter,
               mode_                             ? "Image position →"
               : domain_ == ScopeDomain::HdrNits ? "Brightness (nits, logarithmic) →"
                                                 : "Brightness →");
}
ScopeDialog::ScopeDialog(QWidget *parent, Viewport *display) : QDialog(parent) {
    setObjectName("scopeDialog");
    setWindowTitle("Histogram and waveform");
    setModal(false);
    resize(1000, 650);
    auto *layout = new QVBoxLayout(this);
    auto *row = new QHBoxLayout();
    mode_ = new QComboBox(this);
    mode_->setObjectName("scopeMode");
    mode_->addItems({"RGB histogram", "Luminance waveform", "RGB parade"});
    row->addWidget(mode_);
    domain_ = new QComboBox(this);
    domain_->setObjectName("scopeDomain");
    addScopeDomains(domain_);
    row->addWidget(domain_);
    row->addStretch();
    layout->addLayout(row);
    plot_ = new ScopePlot(this, display);
    layout->addWidget(plot_, 1);
    summary_ = new QLabel(this);
    summary_->setWordWrap(true);
    layout->addWidget(summary_);
    const auto update = [this] {
        plot_->setMode(mode_->currentIndex(), ScopeDomain(domain_->currentIndex()));
    };
    connect(mode_, &QComboBox::currentIndexChanged, this, update);
    connect(domain_, &QComboBox::currentIndexChanged, this, update);
    connect(domain_, &QComboBox::currentIndexChanged, this,
            [this](int i) { emit domainChanged(ScopeDomain(i)); });
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Close, this);
    layout->addWidget(buttons);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::close);
}
void ScopeDialog::setDomain(ScopeDomain domain) {
    domain_->setCurrentIndex(int(domain));
}
void ScopeDialog::setData(std::shared_ptr<const Scopes> scopeData) {
    plot_->setData(scopeData);
    if (!scopeData) {
        summary_->setText("Open a photograph to see scopes.");
        return;
    }
    summary_->setText(QString("Whole edited photo, sampled independently of zoom · %1 pixels\nScene RGB "
                              "sample range %2…%3 · %4 channel samples below 0 · %5 above 1.0. SDR scopes "
                              "show SDR output levels; HDR scopes show scene levels before output roll-off.")
                          .arg(qulonglong(scopeData->samples))
                          .arg(scopeData->minimum, 0, 'g', 4)
                          .arg(scopeData->maximum, 0, 'g', 4)
                          .arg(qulonglong(scopeData->negative_samples))
                          .arg(qulonglong(scopeData->above_white_samples)));
}
}
