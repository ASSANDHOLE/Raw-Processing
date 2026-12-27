// SPDX-License-Identifier: MIT OR GPL-3.0-or-later
// Copyright (c) 2026 Raw Processing contributors
#include "control_help.hpp"
#include <QDialogButtonBox>
#include <QKeyEvent>
#include <QLabel>
#include <QScrollArea>
#include <QTabWidget>
#include <QTextBrowser>
#include <QVBoxLayout>

namespace rawdev::gui {
void ControlHelp::keyPressEvent(QKeyEvent *event) {
    if (event->matches(QKeySequence::Undo)) {
        emit undoRequested();
        event->accept();
    } else if (event->matches(QKeySequence::Redo)) {
        emit redoRequested();
        event->accept();
    } else
        QDialog::keyPressEvent(event);
}
ControlHelp::ControlHelp(const QString &title, const QString &quick, const QString &detail, QWidget *parent)
    : QDialog(parent) {
    setWindowTitle(title + " — help and detailed controls");
    setModal(false);
    resize(660, 650);
    setMinimumSize(500, 400);
    auto *layout = new QVBoxLayout(this);
    auto *tabs = new QTabWidget(this);
    tabs->setObjectName("helpTabs");
    auto *start = new QTextBrowser(this);
    start->setObjectName("helpStartHere");
    start->setOpenExternalLinks(false);
    start->document()->setDefaultStyleSheet(
        "h2 {font-size:18px;} p,li {line-height:145%;} td {padding:7px;} th {padding:7px;text-align:left;}");
    start->setHtml("<h2>" + title.toHtmlEscaped() + "</h2>" + quick);
    tabs->addTab(start, "Start here");
    auto *scroll = new QScrollArea(this);
    scroll->setWidgetResizable(true);
    auto *body = new QWidget;
    auto *detailLayout = new QVBoxLayout(body);
    auto *explanation = new QLabel(detail, body);
    explanation->setObjectName("helpConsequences");
    explanation->setWordWrap(true);
    explanation->setTextFormat(Qt::RichText);
    explanation->setTextInteractionFlags(Qt::TextSelectableByMouse);
    detailLayout->addWidget(explanation);
    controls_ = new QFormLayout;
    controls_->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
    controls_->setRowWrapPolicy(QFormLayout::WrapLongRows);
    detailLayout->addLayout(controls_);
    detailLayout->addStretch();
    scroll->setWidget(body);
    tabs->addTab(scroll, "Detailed controls");
    layout->addWidget(tabs, 1);
    auto *note = new QLabel("Enable the adjustment to see its effect. Detailed controls edit the same "
                            "settings. Closing keeps changes; use Undo in the editor to revert.",
                            this);
    note->setWordWrap(true);
    layout->addWidget(note);
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Close, this);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::close);
    layout->addWidget(buttons);
}
}
