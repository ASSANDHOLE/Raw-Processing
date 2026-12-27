// SPDX-License-Identifier: MIT OR GPL-3.0-or-later
// Copyright (c) 2026 Raw Processing contributors
#pragma once
#include <QList>
#include <QString>
#include <functional>
#include <optional>

class QWidget;
namespace rawdev::gui {
struct SdrScreen {
    QString identity, name, source;
    unsigned low{}, high{}, target{}, raw{};
    bool operator==(const SdrScreen &) const = default;
};

struct SdrChange {
    SdrScreen last;
    unsigned original{};
};

class SdrSession {
  public:
    using Read = std::function<QList<SdrScreen>()>;
    using Write = std::function<bool(const SdrScreen &, unsigned)>;
    SdrSession();
    SdrSession(Read read, Write write) : read_(std::move(read)), write_(std::move(write)) {}
    std::optional<SdrScreen> screen(const QString &source) const;
    QString apply(SdrScreen seen, unsigned value);
    QList<SdrChange> pending();
    QString restore(const QList<SdrChange> &confirmed);
    void showSettings(QWidget *owner);
    bool confirmExit(QWidget *owner);
    void checkChanges() { if (!changes_.isEmpty()) pending(); }
  private:
    Read read_;
    Write write_;
    QList<SdrChange> changes_;
};
}
