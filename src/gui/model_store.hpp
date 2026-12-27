// SPDX-License-Identifier: MIT OR GPL-3.0-or-later
// Copyright (c) 2026 Raw Processing contributors
#pragma once
#include <QCryptographicHash>
#include <QDialog>
#include <QDateTime>
#include <QFutureWatcher>
#include <QNetworkAccessManager>
#include <QPointer>
#include <QUrl>
#include <atomic>
#include <memory>
class QNetworkReply;
class QSaveFile;
class QLockFile;
class QLabel;
class QPushButton;
class QProgressBar;
namespace rawdev::gui {
struct ModelDownload {
    QString name, id, filename;
    QUrl url;
    QByteArray sha256;
    qint64 bytes{};
};
ModelDownload sam_model_download();
ModelDownload vitmatte_model_download();
QString vitmatte_directory();
class ModelStore : public QObject {
    Q_OBJECT
  public:
    enum class State { Missing, Downloading, Verifying, Converting, Ready, Error, Cancelled };
    explicit ModelStore(QString directory = {}, ModelDownload package = sam_model_download(),
                        QObject *parent = nullptr);
    ~ModelStore() override;
    static QString defaultDirectory(const QString &id = sam_model_download().id);
    QString directory() const {
        return directory_;
    }
    QString weightsPath() const;
    const ModelDownload &package() const {
        return package_;
    }
    State state() const {
        return state_;
    }
    QString message() const {
        return message_;
    }
    qint64 received() const {
        return received_;
    }
    bool busy() const {
        return state_ == State::Downloading || state_ == State::Verifying || state_ == State::Converting;
    }
    bool setDirectory(const QString &path);
    void verify();
    void verifyIfNeeded();
    bool verified() const;
    bool supportsHalfPrecision() const;
    bool halfPrecision() const;
    void convertToHalf();
    void download(bool replace = false);
    void cancel();
  signals:
    void changed();

  private:
    struct Stamp {
        QString path;
        qint64 size{};
        QDateTime modified, changed, created;
        bool operator==(const Stamp &) const = default;
    };
    Stamp stamp() const;
    Stamp checked_;
    QString directory_, message_;
    ModelDownload package_;
    State state_{State::Missing};
    QNetworkAccessManager network_;
    QPointer<QNetworkReply> reply_;
    std::unique_ptr<QSaveFile> output_;
    std::unique_ptr<QLockFile> lock_;
    QCryptographicHash hash_{QCryptographicHash::Sha256};
    qint64 received_{};
    QFutureWatcher<QString> verification_;
    std::shared_ptr<std::atomic_bool> cancelled_;
    void status(State state, QString message);
    void consume();
    void finishDownload();
    void fail(const QString &message);
};
class ModelDialog : public QDialog {
    Q_OBJECT
  public:
    explicit ModelDialog(ModelStore *store, QWidget *parent = nullptr);
  signals:
    void useModel();

  private:
    ModelStore *store_;
    QLabel *status_, *location_;
    QProgressBar *progress_;
    QPushButton *download_, *cancel_, *use_;
    void refresh();
    QPushButton *precision_{};
};
}
