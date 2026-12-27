// SPDX-License-Identifier: MIT OR GPL-3.0-or-later
// Copyright (c) 2026 Raw Processing contributors
#include "model_store.hpp"
#include "vitmatte_precision.hpp"
#include <QCoreApplication>
#include <QDesktopServices>
#include <QSettings>
#include <QThreadPool>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QLabel>
#include <QLockFile>
#include <QMenu>
#include <QMessageBox>
#include <QNetworkReply>
#include <QProgressBar>
#include <QPushButton>
#include <QSaveFile>
#include <QStandardPaths>
#include <QStorageInfo>
#include <QToolButton>
#include <QVBoxLayout>
#include <QtConcurrent>
namespace rawdev::gui {
ModelDownload sam_model_download() {
    return {"SAM 2.1 Base+",
            "sam2.1-base-plus-v1",
            "model.safetensors",
            QUrl("https://huggingface.co/facebook/sam2.1-hiera-base-plus/resolve/"
                 "b7320756a13354e7530a63935656d35b2f91a290/model.safetensors"),
            "2012733a0de5d03efd1bba550a2847c4551be9ef2e0d497c83074df66189f780",
            323476296};
}
ModelDownload vitmatte_model_download() {
    return {"ViTMatte-B", "vitmatte-base", "pytorch_model.bin",
            QUrl("https://huggingface.co/hustvl/vitmatte-base-composition-1k/resolve/"
                 "bf486d01a7d9e3dbcc8400f7942835caf0eaf76e/pytorch_model.bin"),
            "b2521bcc4b719fb24611c39605b6642162fd7502e69b3cc846506ca921757b41", 386836309};
}
QString vitmatte_directory() {
    auto path = qEnvironmentVariable("RAWDEV_VITMATTE_DIRECTORY");
    if (path.isEmpty())
        path = QSettings().value("segmentation/vitmatteDirectory").toString();
    if (!path.isEmpty())
        return path;
    const auto package = vitmatte_model_download();
    const QDir portable(QCoreApplication::applicationDirPath() + "/models/" + package.id);
    if (portable.exists(package.filename) || portable.exists(vitmatte_fp16().filename))
        return portable.path();
    return ModelStore::defaultDirectory(package.id);
}

namespace {
// Avoid competing with full-resolution renders or hashing two large files simultaneously.
class VerificationPool final : public QThreadPool {
  public:
    VerificationPool() {
        setMaxThreadCount(1);
        setThreadPriority(QThread::LowPriority);
    }
};
}

ModelStore::Stamp ModelStore::stamp() const {
    const QFileInfo f(weightsPath());
    return {f.absoluteFilePath(), f.size(), f.lastModified(), f.metadataChangeTime(), f.birthTime()};
}
bool ModelStore::verified() const {
    return state_ == State::Ready && checked_.size > 0 && checked_ == stamp();
}
void ModelStore::verifyIfNeeded() {
    if (!busy() && !verified())
        verify();
}
QString ModelStore::defaultDirectory(const QString &id) {
    return QDir(QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation))
        .filePath("RawProcessing/models/" + id);
}
ModelStore::ModelStore(QString directory, ModelDownload package, QObject *parent)
    : QObject(parent), directory_(directory.isEmpty() ? defaultDirectory(package.id) : QDir::cleanPath(directory)),
      package_(std::move(package)) {
    connect(&verification_, &QFutureWatcher<QString>::finished, this, [this] {
        const auto error = verification_.result();
        const bool converting = state_ == State::Converting;
        if (*cancelled_ && (!converting || !error.isEmpty())) {
            status(State::Cancelled, converting ? "Conversion cancelled. FP32 is still available." : "Verification cancelled.");
            return;
        }
        if (error.isEmpty()) {
            if (converting)
                checked_ = stamp();
            else if (checked_ != stamp()) {
                status(State::Error, tr("Model changed during verification. Verify the file again."));
                return;
            }
        }
        status(error.isEmpty() ? State::Ready : State::Error,
               error.isEmpty() ? "Installed and verified. Ready for offline use." : error);
    });
}
ModelStore::~ModelStore() {
    cancel();
    verification_.waitForFinished();
}
bool ModelStore::supportsHalfPrecision() const {
    const auto model = vitmatte_model_download();
    return package_.id == model.id && package_.sha256 == model.sha256 && package_.filename == model.filename;
}
bool ModelStore::halfPrecision() const {
    const QDir dir(directory_);
    return supportsHalfPrecision() && !QFileInfo::exists(dir.filePath(package_.filename)) &&
           QFileInfo::exists(dir.filePath(vitmatte_fp16().filename));
}
void ModelStore::convertToHalf() {
    if (state_ != State::Ready || !supportsHalfPrecision() || halfPrecision())
        return;
    cancelled_ = std::make_shared<std::atomic_bool>(false);
    const auto stop = cancelled_;
    const auto directory = directory_;
    status(State::Converting, "Converting and verifying ViTMatte-B locally…");
    verification_.setFuture(QtConcurrent::run([stop, directory] {
        return convert_vitmatte(directory, *stop);
    }));
}
QString ModelStore::weightsPath() const {
    if (halfPrecision())
        return QDir(directory_).filePath(vitmatte_fp16().filename);
    return QDir(directory_).filePath(package_.filename);
}
void ModelStore::status(State state, QString message) {
    state_ = state;
    message_ = std::move(message);
    emit changed();
}
bool ModelStore::setDirectory(const QString &path) {
    if (busy() || path.isEmpty())
        return false;
    directory_ = QDir::cleanPath(QFileInfo(path).absoluteFilePath());
    status(State::Missing, "Checking model location…");
    verify();
    return true;
}
void ModelStore::verify() {
    if (busy())
        return;
    received_ = 0;
    if (!QFileInfo::exists(weightsPath())) {
        status(State::Missing, "Model is not installed.");
        return;
    }
    cancelled_ = std::make_shared<std::atomic_bool>(false);
    const auto stop = cancelled_;
    checked_ = stamp();
    const auto path = checked_.path;
    auto package = package_;
    if (supportsHalfPrecision() && QFileInfo(path).fileName() == vitmatte_fp16().filename)
        package = vitmatte_fp16();
    status(State::Verifying, "Verifying local model…");
    static VerificationPool pool;
    verification_.setFuture(QtConcurrent::run(static_cast<QThreadPool *>(&pool), [stop, path, package] {
        QFile file(path);
        if (!file.open(QIODevice::ReadOnly))
            return "Cannot read model: " + file.errorString();
        if (file.size() != package.bytes)
            return QString("The file is incomplete or is not the supported model. Choose its folder or "
                           "download it again.");
        QCryptographicHash hash(QCryptographicHash::Sha256);
        while (!file.atEnd() && !*stop) {
            const auto data = file.read(1024 * 1024);
            if (data.isEmpty() && file.error() != QFileDevice::NoError)
                return file.errorString();
            hash.addData(data);
        }
        return hash.result().toHex() == package.sha256 ? QString()
                                                       : QString("Model verification failed. The local file "
                                                       "does not match the published weights.");
    }));
}
void ModelStore::download(bool replace) {
    if (busy())
        return;
    if (QFileInfo::exists(weightsPath()) && !replace) {
        fail("A model file already exists in this folder. Verify it, choose another folder, or explicitly "
             "replace it.");
        return;
    }
    if (!QDir().mkpath(directory_)) {
        fail("Cannot create the model folder. Choose another location from the ⋯ menu.");
        return;
    }
    const QStorageInfo storage(directory_);
    if (storage.isValid() && storage.bytesAvailable() >= 0 &&
        storage.bytesAvailable() < package_.bytes + 16 * 1024 * 1024) {
        fail("There is not enough free space in the model folder.");
        return;
    }
    lock_ = std::make_unique<QLockFile>(QDir(directory_).filePath("model-install.lock"));
    if (!lock_->tryLock(0)) {
        fail("Another editor is installing this model. Wait for it to finish, then check again.");
        return;
    }
    const auto destination = QDir(directory_).filePath(package_.filename);
    if (QFileInfo(destination).isSymLink()) {
        fail("Choose a model folder without a symbolic link at the download destination.");
        return;
    }
    output_ = std::make_unique<QSaveFile>(destination);
    output_->setDirectWriteFallback(false);
    if (!output_->open(QIODevice::WriteOnly)) {
        fail(output_->errorString());
        return;
    }
    received_ = 0;
    hash_.reset();
    QNetworkRequest request(package_.url);
    request.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::NoLessSafeRedirectPolicy);
    request.setTransferTimeout(30000);
    request.setRawHeader("User-Agent", "RawProcessing-model-installer/0.12");
    reply_ = network_.get(request);
    reply_->setReadBufferSize(1024 * 1024);
    connect(reply_, &QNetworkReply::readyRead, this, &ModelStore::consume);
    connect(reply_, &QNetworkReply::finished, this, &ModelStore::finishDownload);
    status(State::Downloading, "Downloading " + package_.name + " from Hugging Face…");
}
void ModelStore::consume() {
    if (!reply_ || !output_ || state_ != State::Downloading)
        return;
    const auto data = reply_->readAll();
    if (received_ + data.size() > package_.bytes) {
        fail("The server returned an unexpected file size. Nothing was installed.");
        return;
    }
    if (output_->write(data) != data.size()) {
        fail("Cannot save the model: " + output_->errorString());
        return;
    }
    hash_.addData(data);
    received_ += data.size();
    emit changed();
}
void ModelStore::finishDownload() {
    if (!reply_ || state_ != State::Downloading)
        return;
    consume();
    if (!reply_ || state_ != State::Downloading)
        return;
    const auto error = reply_->error();
    const auto networkError = reply_->errorString();
    reply_->deleteLater();
    reply_ = nullptr;
    if (error != QNetworkReply::NoError) {
        fail("Download failed: " + networkError + ". Retry starts a new download.");
        return;
    }
    if (received_ != package_.bytes || hash_.result().toHex() != package_.sha256) {
        fail("Downloaded model did not pass verification. Nothing was installed. Please retry.");
        return;
    }
    const bool restoring = halfPrecision();
    if (!output_->commit()) {
        fail("Cannot finish installation: " + output_->errorString());
        return;
    }
    output_.reset();
    QString message = "Installed and verified. Ready for offline use.";
    if (restoring && !remove_verified_fp16(directory_))
        message = "FP32 is ready. The previous file could not be verified or removed and was left in place.";
    lock_.reset();
    checked_ = stamp();
    status(State::Ready, message);
}
void ModelStore::fail(const QString &message) {
    if (reply_) {
        reply_->disconnect(this);
        reply_->abort();
        reply_->deleteLater();
        reply_ = nullptr;
    }
    if (output_)
        output_->cancelWriting();
    output_.reset();
    lock_.reset();
    status(State::Error, message);
}
void ModelStore::cancel() {
    if (state_ == State::Verifying || state_ == State::Converting) {
        *cancelled_ = true;
        return;
    }
    if (state_ != State::Downloading)
        return;
    if (reply_) {
        reply_->disconnect(this);
        reply_->abort();
        reply_->deleteLater();
        reply_ = nullptr;
    }
    if (output_)
        output_->cancelWriting();
    output_.reset();
    lock_.reset();
    status(State::Cancelled,
           "Download cancelled. No partial model was installed. Retry starts a new download.");
}
ModelDialog::ModelDialog(ModelStore *store, QWidget *parent) : QDialog(parent), store_(store) {
    setObjectName("modelDialog");
    const bool matte = store->package().id == vitmatte_model_download().id;
    setWindowTitle(matte ? "Refine selection · local model" : "Select object · local model");
    resize(560, 300);
    auto *layout = new QVBoxLayout(this);
    auto *heading = new QLabel("<h2>Install " + store->package().name + "</h2>", this);
    heading->setObjectName("modelHeading");
    layout->addWidget(heading);
    auto *description = new QLabel(this);
    description->setWordWrap(true);
    description->setObjectName("modelDescription");
    layout->addWidget(description);
    auto *source = new QLabel(matte
        ? "Source: <a href=\"https://huggingface.co/hustvl/vitmatte-base-composition-1k\">HUST Vision Lab · "
          "ViTMatte-B (Composition-1k)</a><br>License: Apache 2.0"
        : "Source: <a href=\"https://huggingface.co/facebook/sam2.1-hiera-base-plus\">Meta · "
          "official SAM 2.1 Base+</a><br>License: Apache 2.0", this);
    source->setOpenExternalLinks(true);
    source->setObjectName("modelSource");
    layout->addWidget(source);
    location_ = new QLabel(this);
    location_->setObjectName("modelLocation");
    location_->setWordWrap(true);
    location_->setTextFormat(Qt::PlainText);
    location_->setTextInteractionFlags(Qt::TextSelectableByMouse);
    layout->addWidget(location_);
    status_ = new QLabel(this);
    status_->setObjectName("modelStatus");
    status_->setWordWrap(true);
    status_->setTextFormat(Qt::PlainText);
    layout->addWidget(status_);
    progress_ = new QProgressBar(this);
    progress_->setObjectName("modelProgress");
    layout->addWidget(progress_);
    layout->addStretch();
    auto *row = new QHBoxLayout;
    layout->addLayout(row);
    auto *more = new QToolButton(this);
    more->setText("⋯");
    more->setObjectName("modelMore");
    more->setToolTip("Model files and location");
    auto *menu = new QMenu(more);
    auto *show = menu->addAction("Show model files");
    show->setObjectName("modelShowFiles");
    connect(show, &QAction::triggered, this,
            [this] { QDesktopServices::openUrl(QUrl::fromLocalFile(store_->directory())); });
    auto *choose = menu->addAction("Choose model folder…");
    choose->setObjectName("modelChooseFolder");
    connect(choose, &QAction::triggered, this, [this] {
        const auto path = QFileDialog::getExistingDirectory(
            this, "Model location / existing " + store_->package().name + " files", store_->directory());
        if (!path.isEmpty())
            store_->setDirectory(path);
    });
    auto *reset = menu->addAction("Use default model location");
    connect(reset, &QAction::triggered, this,
            [this] { store_->setDirectory(ModelStore::defaultDirectory(store_->package().id)); });
    auto *check = menu->addAction("Verify installed files");
    connect(check, &QAction::triggered, store_, &ModelStore::verify);
    connect(menu, &QMenu::aboutToShow, this, [this, choose, reset, check, show] {
        show->setEnabled(QDir(store_->directory()).exists());
        choose->setEnabled(!store_->busy());
        reset->setEnabled(!store_->busy());
        check->setEnabled(!store_->busy());
    });
    more->setMenu(menu);
    more->setPopupMode(QToolButton::InstantPopup);
    row->addWidget(more);
    row->addStretch();
    if (store_->supportsHalfPrecision()) {
        auto *retryLocal = new QPushButton(tr("Verify local model"), this);
        retryLocal->setObjectName("verifyLocalVitMatte");
        retryLocal->setAutoDefault(false);
        row->addWidget(retryLocal);
        connect(retryLocal, &QPushButton::clicked, store_, &ModelStore::verify);
    }
    cancel_ = new QPushButton("Cancel download", this);
    cancel_->setObjectName("modelCancel");
    row->addWidget(cancel_);
    connect(cancel_, &QPushButton::clicked, store_, &ModelStore::cancel);
    auto *close = new QPushButton("Close", this);
    row->addWidget(close);
    close->setDefault(true);
    if (matte)
        connect(this, &QDialog::rejected, store_, &ModelStore::cancel);
    connect(close, &QPushButton::clicked, this, &QDialog::reject);
    download_ = new QPushButton("Download and install", this);
    download_->setObjectName("modelDownload");
    download_->setAutoDefault(false);
    row->addWidget(download_);
    connect(download_, &QPushButton::clicked, this, [this] {
        const bool exists = QFileInfo::exists(store_->weightsPath());
        if (exists && QMessageBox::question(this, "Replace model file?",
                                            "Downloading will replace this existing file:\n\n" +
                                                QDir::toNativeSeparators(store_->weightsPath()),
                                            QMessageBox::Yes | QMessageBox::Cancel,
                                            QMessageBox::Cancel) != QMessageBox::Yes)
            return;
        store_->download(exists);
    });
    if (store_->supportsHalfPrecision()) {
        precision_ = new QPushButton(this);
        precision_->setObjectName("vitMattePrecision");
        precision_->setAutoDefault(false);
        row->addWidget(precision_);
        connect(precision_, &QPushButton::clicked, this, [this] {
            const bool half = store_->halfPrecision();
            QMessageBox confirm(QMessageBox::Question,
                half ? tr("Download FP32?") : tr("Convert to FP16?"),
                half ? tr("Download and verify the original 386.8 MB model, then remove the FP16 copy?")
                     : tr("Create a 193.4 MB FP16 model on this computer and remove the original after verification?"),
                QMessageBox::Cancel, this);
            confirm.setTextFormat(Qt::PlainText);
            const auto note = half ? tr("If the download fails, FP16 will stay available.")
                : tr("Switching back requires a 386.8 MB download. Older versions of Raw Processing need FP32.");
            confirm.setInformativeText(note + tr("\n\nFile to remove after verification\n%1")
                                                  .arg(QDir::toNativeSeparators(store_->weightsPath())));
            auto *proceed = confirm.addButton(half ? tr("Download FP32") : tr("Convert to FP16"), QMessageBox::AcceptRole);
            confirm.setDefaultButton(QMessageBox::Cancel);
            confirm.exec();
            if (confirm.clickedButton() != proceed || half != store_->halfPrecision())
                return;
            if (half)
                store_->download(true);
            else
                store_->convertToHalf();
        });
    }
    use_ = new QPushButton("Use model", this);
    use_->setObjectName("modelUse");
    row->addWidget(use_);
    connect(use_, &QPushButton::clicked, this, [this] {
        emit useModel();
        accept();
    });
    connect(store_, &ModelStore::changed, this, &ModelDialog::refresh);
    refresh();
    store_->verifyIfNeeded();
}
void ModelDialog::refresh() {
    const auto state = store_->state();
    const bool busy = store_->busy(), ready = state == ModelStore::State::Ready;
    findChild<QLabel *>("modelHeading")
        ->setText("<h2>" + (ready ? QString() : QString("Install ")) + store_->package().name + "</h2>");
    const auto purpose = store_->package().id == vitmatte_model_download().id
                             ? tr("AI edge refinement") : tr("object selection");
    findChild<QLabel *>("modelDescription")->setText(ready
        ? tr("The model runs offline. Your photographs stay on this device.")
        : tr("Download %1 MB for %2. Your photographs stay on this device. The model works offline.")
              .arg(store_->package().bytes / 1e6, 0, 'f', 1).arg(purpose));
    if (precision_) {
        const bool local = QFileInfo::exists(store_->weightsPath());
        findChild<QPushButton *>("verifyLocalVitMatte")->setVisible(local && !ready && !busy);
        precision_->setVisible(ready);
        const bool half = store_->halfPrecision();
        precision_->setText(half ? tr("Restore FP32…") : tr("Convert to FP16…"));
        use_->setText(half ? tr("Use FP16") : tr("Use FP32"));
        if (ready) {
            findChild<QLabel *>("modelHeading")->setText(half ? tr("<h2>ViTMatte-B · FP16</h2>") :
                                                                   tr("<h2>ViTMatte-B · FP32</h2>"));
            findChild<QLabel *>("modelDescription")->setText(half
                ? tr("FP16 runs offline. Restoring FP32 requires a 386.8 MB download. Saved masks stay unchanged.")
                : tr("Keep FP32 or convert to FP16? FP16 can refine faster and saves 193 MB. "
                     "Fine edges may differ slightly. Switching back requires a new download."));
        } else if (!busy && local) {
            findChild<QLabel *>("modelDescription")->setText(
                tr("Verify the local file to keep using it offline, or download a new FP32 copy."));
        } else if (state == ModelStore::State::Converting) {
            findChild<QLabel *>("modelDescription")->setText(tr("Converting locally. Your photos and saved masks stay unchanged."));
        }
    }
#ifdef Q_OS_MACOS
    if (state == ModelStore::State::Missing && store_->package().id == vitmatte_model_download().id) {
        auto *description = findChild<QLabel *>("modelDescription");
        description->setText(description->text() +
            tr(" Core ML may also use about 1.7 GB of local cache for faster reuse."));
    }
#endif
    location_->setText(tr("Model file\n%1").arg(QDir::toNativeSeparators(store_->weightsPath())));
    status_->setText(store_->message());
    download_->setVisible(!ready && state != ModelStore::State::Converting);
    download_->setEnabled(!busy);
    download_->setText(state == ModelStore::State::Error || state == ModelStore::State::Cancelled
                           ? "Retry download"
                           : "Download and install");
    use_->setVisible(ready);
    cancel_->setVisible(busy);
    cancel_->setText(state == ModelStore::State::Verifying ? "Cancel verification" :
                     state == ModelStore::State::Converting ? "Cancel conversion" : "Cancel download");
    progress_->setVisible(busy);
    if (state == ModelStore::State::Verifying || state == ModelStore::State::Converting)
        progress_->setRange(0, 0);
    else {
        progress_->setRange(0, 1000);
        progress_->setValue(int(1000. * store_->received() / store_->package().bytes));
        progress_->setFormat(QString("%1 / %2 MB")
                                 .arg(store_->received() / 1e6, 0, 'f', 1)
                                 .arg(store_->package().bytes / 1e6, 0, 'f', 1));
    }
}
}
