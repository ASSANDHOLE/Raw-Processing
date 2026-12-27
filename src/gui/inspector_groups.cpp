// SPDX-License-Identifier: MIT OR GPL-3.0-or-later
// Copyright (c) 2026 Raw Processing contributors
#include "adjustment_panel.hpp"
#include "control_help.hpp"
#include <QCheckBox>
#include <QFormLayout>
#include <QKeyEvent>
#include <QLabel>
#include <QListWidget>
#include <QMenu>
#include <QMouseEvent>
#include <QPushButton>
#include <QScrollArea>
#include <QSignalBlocker>
#include <QSplitter>
#include <QStackedWidget>
#include <QStyle>
#include <QStyleOptionButton>
#include <QTabBar>
#include <QTimer>
#include <QToolButton>
#include <QVBoxLayout>

namespace rawdev::gui {
namespace {
// A normal checkbox also toggles on its caption. Keep the two targets
// independent so opening a tool never sends a temporary edit to the renderer.
class ComparisonToggle final : public QCheckBox {
  public:
    ComparisonToggle(QWidget *parent, std::function<void()> open)
        : QCheckBox(parent), open_(std::move(open)) {
        setProperty("comparisonToggle", true);
        setFocusPolicy(Qt::StrongFocus);
        // Allow the checklist to use some of its row padding on short windows.
#ifndef Q_OS_WIN
        setMinimumHeight(std::max(21, fontMetrics().height() + 4));
#endif
        setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
        setToolTip(tr("Click the checkbox to compare. Double-click the name to open the controls."));
    }

#ifdef Q_OS_WIN
    QSize minimumSizeHint() const override {
        return QSize(0, std::max(fontMetrics().height(), style()->pixelMetric(QStyle::PM_IndicatorHeight, nullptr, this)));
    }

#endif
    QSize sizeHint() const override {
        return QCheckBox::sizeHint().expandedTo(QSize(0, 26));
    }

  protected:
    bool hitButton(const QPoint &point) const override {
        QStyleOptionButton option;
        initStyleOption(&option);
        const auto indicator = style()->subElementRect(QStyle::SE_CheckBoxIndicator, &option, this);
        return indicator.adjusted(-4, -5, 4, 5).contains(point);
    }
    void mouseDoubleClickEvent(QMouseEvent *event) override {
        if (event->button() == Qt::LeftButton && !hitButton(event->pos())) {
            event->accept();
            open_();
            return;
        }
        QCheckBox::mouseDoubleClickEvent(event);
    }
    void keyPressEvent(QKeyEvent *event) override {
        if (event->key() == Qt::Key_Return || event->key() == Qt::Key_Enter) {
            event->accept();
            open_();
            return;
        }
        QCheckBox::keyPressEvent(event);
    }

  private:
    std::function<void()> open_;
};

QVBoxLayout *pageLayout(QWidget *page) {
    return qobject_cast<QVBoxLayout *>(qobject_cast<QScrollArea *>(page)->widget()->layout());
}
}

void AdjustmentPanel::buildComparison() {
#ifdef Q_OS_WIN
    comparison_layout_->setContentsMargins(0, 0, 4, 0);
    comparison_layout_->setSpacing(0);
#else
    comparison_layout_->setSpacing(1);
#endif
    for (int i = 0; i < Count; ++i) {
        const auto module = Module(i);
        auto *toggle = new ComparisonToggle(comparison_layout_->parentWidget(), [this, module] {
            sections_[module].jump->trigger();
            if (module == Local)
                emit rawRefinementRequested();
        });
        sections_[i].comparison = toggle;
        toggle->setObjectName(QString("compareAdjustment%1").arg(i));
        toggle->setText(module == Local ? tr("RAW refinement") : list_->item(i)->text());
        comparison_layout_->addWidget(toggle);
        connect(toggle, &QCheckBox::toggled, this, [this, module](bool on) {
            auto next = edits_;
            enable(next, module, on);
            const auto name = sections_[module].comparison->text();
            emit edited(next, tr("Toggle %1").arg(name));
        });
    }
}

// Mask sets have independent switches. local_enabled only controls the
// photograph's RAW refinement regions, never a layer's adjustment masks.
void AdjustmentPanel::syncMaskComparisons() {
    while (mask_comparisons_.size() > edits_.masks.size()) {
        delete mask_comparisons_.back();
        mask_comparisons_.pop_back();
    }
    for (size_t i = 0; i < edits_.masks.size(); ++i) {
        if (i == mask_comparisons_.size()) {
            auto *toggle = new ComparisonToggle(comparison_layout_->parentWidget(), [this, i] {
                const int id = edits_.masks[i].id;
                sections_[Local].jump->trigger();
                emit maskSetRequested(id);
            });
            mask_comparisons_.push_back(toggle);
            comparison_layout_->insertWidget(Count + int(i), toggle);
            connect(toggle, &QCheckBox::toggled, this, [this, i](bool on) {
                auto next = edits_;
                auto &mask = next.masks[i];
                mask.enabled = on;
                const auto name = QString::fromStdString(mask.name);
                emit edited(next, tr("Toggle mask set %1 · %2").arg(mask.id).arg(name));
            });
        }
        auto *toggle = mask_comparisons_[i];
        const QSignalBlocker block(toggle);
        const auto &mask = edits_.masks[i];
        toggle->setObjectName(QString("compareMask%1").arg(mask.id));
        const auto name = tr("Mask · %1").arg(QString::fromStdString(mask.name));
        toggle->setAccessibleName(name);
        toggle->setText(toggle->fontMetrics().elidedText(name, Qt::ElideRight, std::max(225, width() - 60))
                            .replace("&", "&&"));
        toggle->setChecked(mask.enabled);
        toggle->show();
    }
}

void AdjustmentPanel::buildGroups() {
    // Keep the original flat index available without reserving space for a list.
    jump_ = new QToolButton(this);
    jump_->setObjectName("jumpToAdjustment");
    jump_->setText(tr("All tools"));
    jump_->setToolTip(tr("Jump to an adjustment"));
    jump_->setAutoRaise(true);
    jump_->setPopupMode(QToolButton::InstantPopup);
    jump_->setMinimumHeight(26);
    auto *index = new QMenu(jump_);
    jump_->setMenu(index);
    header_->addWidget(jump_);
    for (int i = 0; i < Count; ++i) {
        sections_[i].jump = index->addAction(list_->item(i)->text(), this, [this, i] {
            list_->setCurrentRow(i);
            selectModule(i);
            if (auto *target = sections_[i].enabled)
                target->setFocus(Qt::OtherFocusReason);
            // Wait for a folded section's controls to have their final geometry.
            QTimer::singleShot(0, this, [this, i] {
                const auto &section = sections_[i];
                if (!grouped_ || group_tabs_->currentIndex() != section.group)
                    return;
                auto *area = qobject_cast<QScrollArea *>(group_pages_->currentWidget());
                area->ensureVisible(0, section.container->y(), 0, 4);
                area->ensureWidgetVisible(section.container, 0, 4);
            });
        });
    }
    grouped_panel_ = new QWidget(this);
    auto *stack = new QVBoxLayout(grouped_panel_);
    stack->setContentsMargins(0, 0, 0, 0);
    stack->setSpacing(5);
    group_tabs_ = new QTabBar(grouped_panel_);
    group_tabs_->setObjectName("inspectorGroups");
    group_tabs_->setAccessibleName(tr("Adjustment categories"));
    group_tabs_->setDrawBase(false);
    group_tabs_->setExpanding(true);
    group_tabs_->setUsesScrollButtons(true);
    group_tabs_->setElideMode(Qt::ElideNone);
    stack->addWidget(group_tabs_);
    group_pages_ = new QStackedWidget(grouped_panel_);
    group_pages_->setObjectName("groupedPages");
    stack->addWidget(group_pages_, 1);
    qobject_cast<QVBoxLayout *>(layout())->insertWidget(1, grouped_panel_, 1);

    const auto addGroup = [this](Group group, const QString &title, std::initializer_list<Module> modules) {
        group_tabs_->addTab(title);
        auto *scroll = new QScrollArea(group_pages_);
        scroll->setAccessibleName(title);
        scroll->setFrameShape(QFrame::NoFrame);
        scroll->setWidgetResizable(true);
        scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        auto *body = new QWidget;
        auto *column = new QVBoxLayout(body);
        column->setContentsMargins(0, 2, 4, 6);
        column->setSpacing(6);
        scroll->setWidget(body);
        group_pages_->addWidget(scroll);
        if (group == Raw)
            raw_layout_ = column;
        if (group == All) {
            comparison_layout_ = column;
            buildComparison();
        }
        for (const auto module : modules) {
            auto &section = sections_[module];
            section.group = group;
            section.content = pageLayout(pages_->widget(module))->itemAt(0)->widget();
            section.container = new QWidget(body);
            column->addWidget(section.container);
            auto *box = new QVBoxLayout(section.container);
            box->setContentsMargins(0, 0, 0, 0);
            box->setSpacing(0);
            auto *row = new QHBoxLayout;
            row->setSpacing(4);
            box->addLayout(row);
            const auto name = list_->item(module)->text();
            const bool single = module == Exposure || module == Contrast;
            if (module != Local) {
                section.enabled = new QCheckBox(single ? name : QString(), section.container);
                section.enabled->setObjectName(QString("groupEnable%1").arg(module));
                section.enabled->setProperty("sectionSwitch", true);
                section.enabled->setAccessibleName(tr("Enable %1").arg(name));
                section.enabled->setToolTip(tr("Toggle %1 while keeping its values").arg(name));
                row->addWidget(section.enabled);
                connect(section.enabled, &QCheckBox::toggled, this, [this, module](bool on) {
                    list_->item(module)->setCheckState(on ? Qt::Checked : Qt::Unchecked);
                });
            }
            if (single) {
                section.enabled->setMinimumWidth(92);
            } else if (module != Local && module != CurveModule) {
                auto *fold = new QToolButton(section.container);
                section.disclosure = fold;
                fold->setObjectName(QString("groupFold%1").arg(module));
                fold->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
                fold->setText(name);
                fold->setProperty("sectionFold", true);
                fold->setCheckable(true);
                fold->setChecked(module != VignetteModule && module != Fringe && module != CA && module != Crop);
                fold->setArrowType(fold->isChecked() ? Qt::DownArrow : Qt::RightArrow);
                fold->setAutoRaise(true);
                fold->setMinimumHeight(26);
                row->addWidget(fold);
                row->addStretch();
                connect(fold, &QToolButton::toggled, this, [this, module, fold](bool open) {
                    fold->setArrowType(open ? Qt::DownArrow : Qt::RightArrow);
                    if (grouped_)
                        sections_[module].content->setVisible(open);
                });
            }
            auto *options = new QToolButton(section.container);
            options->setObjectName(QString("groupOptions%1").arg(module));
            options->setAccessibleName(tr("%1 options").arg(name));
            options->setToolTip(tr("%1 help, detailed controls and reset").arg(name));
            options->setAutoRaise(true);
            options->setProperty("sectionMenu", true);
            options->setMinimumSize(28, 26);
            options->setText("…");
            auto *menu = new QMenu(options);
            menu->addAction(tr("Help and detailed controls…"), this, [this, module] {
                help_[module]->show();
                help_[module]->raise();
                help_[module]->activateWindow();
            });
            menu->addAction(tr("Reset %1").arg(name), this, [this, module] { resetModule(module); });
            options->setPopupMode(QToolButton::InstantPopup);
            options->setMenu(menu);
            if (module == Local) {
                // The mask workspace already has a heading and its own toolbar.
                header_->insertWidget(1, options);
                mask_options_ = options;
                options->hide();
                connect(group_tabs_, &QTabBar::currentChanged, options, [this](int index) {
                    mask_options_->setVisible(grouped_ && index == Masks);
                });
            } else {
                row->addWidget(options);
            }
        }
        column->addStretch();
    };
    addGroup(All, tr("All"), {});
    addGroup(Light, tr("Light"), {Exposure, Contrast, Tone, CurveModule, VignetteModule});
    addGroup(Colour, tr("Color"), {White, Color, Fringe});
    addGroup(Detail, tr("Detail"), {Noise, Sharpen});
    addGroup(Optics, tr("Lens"), {Lens, CA, Crop});
    addGroup(Raw, tr("RAW"), {RawNoise});
    addGroup(Masks, tr("Masks"), {Local});
    connect(group_tabs_, &QTabBar::currentChanged, group_pages_, &QStackedWidget::setCurrentIndex);
    group_pages_->setCurrentIndex(group_tabs_->currentIndex());
}

void AdjustmentPanel::setGrouped(bool grouped, QWidget *rawBox) {
    if (grouped_ == grouped)
        return;
    const bool firstOpen = !grouped_panel_;
    if (firstOpen)
        buildGroups();
    grouped_ = grouped;
    // Move the existing controls as a unit. Both layouts use the same editor
    // values, connections, help dialogs and history.
    for (int i = 0; i < Count; ++i) {
        auto &section = sections_[i];
        auto *content = section.content;
        const bool single = i == Exposure || i == Contrast || i == CurveModule;
        if (single) {
            auto *form = qobject_cast<QFormLayout *>(content->layout());
            if (i != CurveModule)
                form->itemAt(0, QFormLayout::LabelRole)->widget()->setVisible(!grouped);
            form->setContentsMargins(0, grouped ? 0 : 8, 0, grouped ? 0 : 8);
        }
        if (!grouped) {
            pageLayout(pages_->widget(i))->insertWidget(0, content);
        } else if (single) {
            auto *row = qobject_cast<QHBoxLayout *>(section.container->layout()->itemAt(0)->layout());
            row->insertWidget(1, content, 1);
        } else {
            section.container->layout()->addWidget(content);
        }
        content->setVisible(!grouped || !section.disclosure || section.disclosure->isChecked());
    }
    if (grouped) {
        raw_layout_->insertWidget(0, rawBox);
    } else {
        auto *parentLayout = qobject_cast<QVBoxLayout *>(parentWidget()->layout());
        parentLayout->insertWidget(parentLayout->indexOf(this), rawBox);
    }
    auto *curveNote = findChild<QLabel *>("curveNote");
    curveNote->setVisible(!grouped);
    findChild<QPushButton *>("openCurves")->setToolTip(curveNote->text());
    QStringList tips;
    for (auto *label : sections_[Noise].content->findChildren<QLabel *>())
        if (label->property("adjustmentHint").toBool()) {
            label->setVisible(!grouped);
            tips.append(label->text());
        }
    sections_[Noise].disclosure->setToolTip(tips.join("\n"));
    jump_->setVisible(grouped);
    mask_options_->setVisible(grouped && group_tabs_->currentIndex() == Masks);
    split_->setVisible(!grouped);
    findChild<QPushButton *>("resetAdjustment")->setVisible(!grouped);
    findChild<QPushButton *>("openScopes")->setVisible(!grouped);
    grouped_panel_->setVisible(grouped);
    if (grouped) {
        syncGroups();
        if (!firstOpen)
            selectModule(list_->currentRow());
    } else if (group_tabs_->currentIndex() == All) {
        if (!list_->currentItem() || list_->currentItem()->isHidden())
            list_->setCurrentRow(Exposure);
    } else if (!list_->currentItem() || list_->currentItem()->isHidden() ||
               sections_[list_->currentRow()].group != group_tabs_->currentIndex()) {
        for (int i = 0; i < Count; ++i)
            if (sections_[i].group == group_tabs_->currentIndex() && !list_->item(i)->isHidden()) {
                list_->setCurrentRow(i);
                break;
            }
    }
}
void AdjustmentPanel::syncGroups() {
    const bool base = !list_->item(RawNoise)->isHidden();
    const bool bayer = list_->item(RawNoise)->flags().testFlag(Qt::ItemIsEnabled);
    for (int i = 0; i < Count; ++i) {
        auto &section = sections_[i];
        section.jump->setVisible(!list_->item(i)->isHidden());
        section.jump->setEnabled(list_->item(i)->flags().testFlag(Qt::ItemIsEnabled));
        const QSignalBlocker blockComparison(section.comparison);
        section.comparison->setVisible(section.jump->isVisible() && (i != Local || (base && bayer)));
        section.comparison->setEnabled(section.jump->isEnabled());
        section.comparison->setChecked(enabled(Module(i)));
        if (!section.enabled)
            continue;
        const QSignalBlocker blocker(section.enabled);
        section.enabled->setChecked(enabled(Module(i)));
        section.enabled->setEnabled(list_->item(i)->flags().testFlag(Qt::ItemIsEnabled));
    }
    // RAW availability belongs to the controls even while outside the classic pages.
    sections_[RawNoise].container->setEnabled(bayer);
    syncMaskComparisons();
    if (!base && (group_tabs_->currentIndex() == Raw || group_tabs_->currentIndex() == Optics))
        group_tabs_->setCurrentIndex(Light);
    if (group_tabs_->isTabVisible(Raw) != base) {
        // Invalidate the cached tab widths even when the current tab stays selected.
        group_tabs_->setExpanding(false);
        group_tabs_->setTabVisible(Raw, base);
        group_tabs_->setTabVisible(Optics, base);
        group_tabs_->setExpanding(true);
    }
}
void AdjustmentPanel::selectModule(int index) {
    if (index < 0 || index >= Count)
        return;
    auto &section = sections_[index];
    if (group_tabs_->isTabVisible(section.group))
        group_tabs_->setCurrentIndex(section.group);
    if (section.disclosure)
        section.disclosure->setChecked(true);
}
}
