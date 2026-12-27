#include "model_store.hpp"
#ifdef Q_OS_MACOS
#include "arw_handler.hpp"
#endif
#include "vitmatte_precision.hpp"
#include <QMessageBox>
#include "theme.hpp"
#include <QApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QLabel>
#include <QPushButton>
#include <QSignalSpy>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QTest>
#include <QTimer>
using namespace rawdev::gui;
class ModelTests : public QObject {
    Q_OBJECT
  public:
    static void initMain() { configure_ui_font_backend(); }

  private slots:
    void initTestCase() {
        apply_theme(*qobject_cast<QApplication *>(QCoreApplication::instance()));
        QVERIFY(QDir().mkpath(QString::fromUtf8(RAWDEV_SOURCE_DIR) + "/output/segmentation-validation"));
    }
    void installer_data() {
        QTest::addColumn<bool>("matte");
        QTest::newRow("SAM") << false;
        QTest::newRow("ViTMatte") << true;
    }
    void installer() {
        QFETCH(bool, matte);
        QTemporaryDir directory(QString::fromUtf8(RAWDEV_SOURCE_DIR) +
                                "/output/segmentation-validation/mock-XXXXXX");
        QVERIFY(directory.isValid());
        QTcpServer server;
        QVERIFY(server.listen(QHostAddress::LocalHost));
        const QByteArray correct(1024 * 1024, 'a');
        QByteArray response = correct;
        bool slow = false;
        int requests = 0;
        connect(&server, &QTcpServer::newConnection, this, [&] {
            auto *socket = server.nextPendingConnection();
            connect(socket, &QTcpSocket::disconnected, socket, &QObject::deleteLater);
            connect(socket, &QTcpSocket::readyRead, socket, [&, socket] {
                if (socket->property("sent").toBool())
                    return;
                if (!socket->readAll().contains("GET"))
                    return;
                socket->setProperty("sent", true);
                ++requests;
                socket->write("HTTP/1.1 200 OK\r\nContent-Length: " + QByteArray::number(response.size()) +
                              "\r\nConnection: close\r\n\r\n");
                if (slow) {
                    socket->write(response.first(100));
                    socket->flush();
                } else {
                    socket->write(response);
                    socket->disconnectFromHost();
                }
            });
        });
        ModelDownload package{"Test SAM",
                              "test-v1",
                              "model.safetensors",
                              QUrl(QString("http://127.0.0.1:%1/weights").arg(server.serverPort())),
                              QCryptographicHash::hash(correct, QCryptographicHash::Sha256).toHex(),
                              correct.size()};
        if (matte) {
            const auto expected = vitmatte_model_download();
            package.id = expected.id;
            package.name = expected.name;
            package.filename = expected.filename;
            QVERIFY(ModelStore::defaultDirectory(expected.id) != ModelStore::defaultDirectory());
        }
        ModelStore store(directory.path(), package);
        ModelDialog dialog(&store);
        dialog.setAttribute(Qt::WA_DontShowOnScreen);
        dialog.show();
        auto *download = dialog.findChild<QPushButton *>("modelDownload");
        auto *cancel = dialog.findChild<QPushButton *>("modelCancel");
        QVERIFY(download && cancel);
        QTest::qWait(50);
        QCOMPARE(requests, 0); // Opening the dialog is not download consent.
        if (matte) {
            QVERIFY(dialog.findChild<QLabel *>("modelSource")->text().contains("huggingface.co/hustvl/"));
            QVERIFY(dialog.findChild<QLabel *>("modelLocation")->text().contains("pytorch_model.bin"));
            QVERIFY(!download->isDefault());
        }
        QCOMPARE(store.state(), ModelStore::State::Missing);
        slow = true;
        download->click();
        QTRY_VERIFY2(store.received() > 0, qPrintable(store.message()));
        QVERIFY(!store.setDirectory(directory.path() + "/other"));
        cancel->click();
        QCOMPARE(store.state(), ModelStore::State::Cancelled);
        QVERIFY(!QFile::exists(store.weightsPath()));
        slow = false;
        response = correct.left(1024);
        download->click();
        QTRY_COMPARE(store.state(), ModelStore::State::Error);
        QVERIFY(!QFile::exists(store.weightsPath()));
        response = QByteArray(correct.size(), 'b');
        download->click();
        QTRY_COMPARE(store.state(), ModelStore::State::Error);
        QVERIFY(!QFile::exists(store.weightsPath()));
        response = correct;
        download->click();
        QTRY_COMPARE(store.state(), ModelStore::State::Ready);
        QFile installed(store.weightsPath());
        QVERIFY(installed.open(QIODevice::ReadOnly));
        QCOMPARE(installed.readAll(), correct);
        installed.close();
        const int downloaded = requests;
        store.verify();
        QTRY_COMPARE(store.state(), ModelStore::State::Ready);
        QCOMPARE(requests, downloaded);
        store.download();
        QCOMPARE(store.state(), ModelStore::State::Error);
        QCOMPARE(requests, downloaded);
        QVERIFY(installed.open(QIODevice::ReadOnly));
        QCOMPARE(installed.readAll(), correct);
        installed.close();
        server.close();
        ModelStore reopened(directory.path(), package);
        reopened.verify();
        QTRY_COMPARE(reopened.state(), ModelStore::State::Ready);
        QVERIFY(reopened.setDirectory(directory.path() + "/missing"));
        QCOMPARE(reopened.state(), ModelStore::State::Missing);
        QVERIFY(reopened.setDirectory(directory.path()));
        QTRY_COMPARE(reopened.state(), ModelStore::State::Ready);
    }
    void layout() {
        ModelStore store(QString::fromUtf8(RAWDEV_SOURCE_DIR) +
                         "/output/segmentation-validation/layout-only");
        ModelDialog dialog(&store);
        dialog.setAttribute(Qt::WA_DontShowOnScreen);
        dialog.show();
        QTest::qWait(30);
        for (const auto &name : {"modelDownload", "modelMore", "modelSource", "modelLocation"}) {
            auto *widget = dialog.findChild<QWidget *>(name);
            QVERIFY(widget);
            QVERIFY(dialog.rect().contains(QRect(widget->mapTo(&dialog, QPoint()), widget->size())));
        }
        const auto output = QString::fromUtf8(RAWDEV_SOURCE_DIR) +
                            "/output/segmentation-validation/model-layout-" +
                            QString::number(dialog.devicePixelRatioF()) + ".png";
        QVERIFY(dialog.grab().save(output));
        QCOMPARE(store.state(), ModelStore::State::Missing);
    }
#ifdef Q_OS_MACOS
    void arw_install_scope() {
        const QString app = "/Applications/Raw Processing.app", id = "org.rawprocessing.editor";
        const QString home = "/Users/test";
        QVERIFY(canSetArwDefault(id, app, home));
        QVERIFY(canSetArwDefault(id, home + app, home));
        QVERIFY(!canSetArwDefault(id + ".Lab", app, home));
        QVERIFY(!canSetArwDefault(id, "/Volumes/Raw Processing 1.3.4/Raw Processing.app", home));
        QVERIFY(!canSetArwDefault(id, "/tmp/Raw Processing.app", home));
        QVERIFY(!canSetArwDefault(id, "/Applications/Raw Processing Lab.app", home));
    }
#endif
    void background_verification() {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QByteArray good = "test weights";
        ModelDownload model{"Fixture", "test", "weights.bin", {},
            QCryptographicHash::hash(good, QCryptographicHash::Sha256).toHex(), good.size()};
        ModelStore store(tmp.path(), model);
        store.verifyIfNeeded();
        QCOMPARE(store.state(), ModelStore::State::Missing);
        QFile file(store.weightsPath());
        QVERIFY(file.open(QIODevice::WriteOnly));
        QCOMPARE(file.write(good), good.size());
        file.close();
        QSignalSpy changes(&store, &ModelStore::changed);
        store.verifyIfNeeded();
        store.verifyIfNeeded();
        QTRY_VERIFY_WITH_TIMEOUT(store.verified(), 5000);
        QCOMPARE(changes.count(), 2);
        ModelDialog d(&store);
        store.verifyIfNeeded();
        QCOMPARE(changes.count(), 2);
        QVERIFY(file.open(QIODevice::Append));
        QCOMPARE(file.write("!"), 1);
        file.close();
        QVERIFY(!store.verified());
        store.verifyIfNeeded();
        QTRY_COMPARE_WITH_TIMEOUT(store.state(), ModelStore::State::Error, 5000);
        QVERIFY(file.remove());
        store.verifyIfNeeded();
        QCOMPARE(store.state(), ModelStore::State::Missing);
    }
    void vitmatte_precision() {
        const auto test = qEnvironmentVariable("RAWDEV_TEST_FP32_FILE");
        if (test.isEmpty())
            QSKIP("Opt in with an original checkpoint to exercise conversion and restore.");
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        auto full = vitmatte_model_download();
        // Feed the same verified bytes through the downloader without network traffic.
        full.url = QUrl::fromLocalFile(test);
        const auto half = vitmatte_fp16();
        const auto fp32 = tmp.filePath(full.filename), fp16 = tmp.filePath(half.filename);
        ModelStore store(tmp.path(), full);
        ModelDialog dialog(&store);
        dialog.setAttribute(Qt::WA_DontShowOnScreen);
        dialog.show();
        auto *precision = dialog.findChild<QPushButton *>("vitMattePrecision");
        auto *use = dialog.findChild<QPushButton *>("modelUse");
        QVERIFY(precision && use && !precision->isVisible());
        QCOMPARE(store.state(), ModelStore::State::Missing);
        dialog.findChild<QPushButton *>("modelDownload")->click();
        QTRY_VERIFY_WITH_TIMEOUT(!store.busy(), 30000);
        QVERIFY2(store.state() == ModelStore::State::Ready, qPrintable(store.message()));
        QVERIFY(precision->isVisible() && precision->text().contains("FP16"));
        QCOMPARE(use->text(), QString("Use FP32"));
        QCOMPARE(store.weightsPath(), fp32);

        // A cancelled conversion must leave the verified original in place.
        store.convertToHalf();
        QCOMPARE(store.state(), ModelStore::State::Converting);
        store.cancel();
        QTRY_COMPARE_WITH_TIMEOUT(store.state(), ModelStore::State::Cancelled, 10000);
        QVERIFY(QFileInfo::exists(fp32) && !QFileInfo::exists(fp16));
        auto *verifyLocal = dialog.findChild<QPushButton *>("verifyLocalVitMatte");
        QVERIFY(verifyLocal && verifyLocal->isVisible());
        verifyLocal->click();
        QTRY_COMPARE_WITH_TIMEOUT(store.state(), ModelStore::State::Ready, 10000);
        // Never overwrite unrelated files in a custom model folder.
        QFile collision(fp16);
        QVERIFY(collision.open(QIODevice::WriteOnly));
        QCOMPARE(collision.write("other"), 5);
        collision.close();
        store.convertToHalf();
        QTRY_COMPARE_WITH_TIMEOUT(store.state(), ModelStore::State::Error, 10000);
        QCOMPARE(QFileInfo(fp16).size(), 5);
        QCOMPARE(QFileInfo(fp32).size(), full.bytes);
        QVERIFY(collision.remove());
        store.verify();
        QTRY_COMPARE_WITH_TIMEOUT(store.state(), ModelStore::State::Ready, 10000);

        auto choose = [&dialog, precision](bool consent) {
            QTimer::singleShot(0, &dialog, [&dialog, consent] {
                auto *alert = dialog.findChild<QMessageBox *>();
                if (!alert)
                    return;
                for (auto *button : alert->buttons())
                    if (alert->buttonRole(button) == (consent ? QMessageBox::AcceptRole : QMessageBox::RejectRole)) {
                        button->click();
                        return;
                    }
                alert->reject();
            });
            precision->click();
        };
        choose(false);
        QCOMPARE(store.state(), ModelStore::State::Ready);
        QVERIFY(!store.halfPrecision());
        choose(true);
        QTRY_VERIFY_WITH_TIMEOUT(!store.busy(), 30000);
        QVERIFY2(store.state() == ModelStore::State::Ready, qPrintable(store.message()));
        QVERIFY(store.halfPrecision() && !QFileInfo::exists(fp32));
        QCOMPARE(store.weightsPath(), fp16);
        QCOMPARE(use->text(), QString("Use FP16"));
        QCOMPARE(QFileInfo(fp16).size(), half.bytes);
        auto offline = full;
        offline.url = QUrl::fromLocalFile(tmp.filePath("missing"));
        ModelStore reopened(tmp.path(), offline);
        reopened.verify();
        QTRY_COMPARE_WITH_TIMEOUT(reopened.state(), ModelStore::State::Ready, 10000);
        QCOMPARE(reopened.weightsPath(), fp16);
        reopened.download(true);
        QTRY_COMPARE_WITH_TIMEOUT(reopened.state(), ModelStore::State::Error, 10000);
        QVERIFY(!QFileInfo::exists(fp32) && reopened.halfPrecision());
        reopened.verify();
        QTRY_COMPARE_WITH_TIMEOUT(reopened.state(), ModelStore::State::Ready, 10000);
        store.download(true);
        store.cancel();
        QVERIFY(store.halfPrecision() && !QFileInfo::exists(fp32));
        store.verify();
        QTRY_COMPARE_WITH_TIMEOUT(store.state(), ModelStore::State::Ready, 10000);
        choose(true);
        QTRY_VERIFY_WITH_TIMEOUT(!store.busy(), 30000);
        QVERIFY2(store.state() == ModelStore::State::Ready, qPrintable(store.message()));
        QCOMPARE(store.weightsPath(), fp32);
        QVERIFY(!QFileInfo::exists(fp16));
        store.verify();
        QTRY_COMPARE_WITH_TIMEOUT(store.state(), ModelStore::State::Ready, 10000);
    }
    void vitmatte_first_install() {
        if (!qEnvironmentVariableIsSet("RAWDEV_TEST_VITMATTE_DOWNLOAD"))
            QSKIP("Opt-in official ViTMatte download to temporary test storage");
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const auto package = vitmatte_model_download();
        ModelStore store(tmp.path(), package);
        ModelDialog dialog(&store);
        dialog.setAttribute(Qt::WA_DontShowOnScreen);
        dialog.show();
        QTest::qWait(150);
        QCOMPARE(store.state(), ModelStore::State::Missing);
        QCOMPARE(store.received(), 0);
        QVERIFY(dialog.findChild<QLabel *>("modelDescription")->text().contains("386.8"));
        bool progressed = false;
        connect(&store, &ModelStore::changed, this, [&] {
            progressed |= store.received() > 0 && store.received() < package.bytes;
        });
        dialog.findChild<QPushButton *>("modelDownload")->click();
        QTRY_VERIFY_WITH_TIMEOUT(!store.busy(), 420000);
        QVERIFY2(store.state() == ModelStore::State::Ready, qPrintable(store.message()));
        QVERIFY(progressed);
        QCOMPARE(QFileInfo(store.weightsPath()).size(), package.bytes);
        ModelStore offline(tmp.path(), package);
        offline.verify();
        QTRY_COMPARE_WITH_TIMEOUT(offline.state(), ModelStore::State::Ready, 15000);
        QFile corrupt(store.weightsPath());
        QVERIFY(corrupt.open(QIODevice::WriteOnly | QIODevice::Truncate));
        corrupt.write("incomplete");
        corrupt.close();
        offline.verify();
        QTRY_COMPARE(offline.state(), ModelStore::State::Error);
    }
    void first_install() {
        if (!qEnvironmentVariableIsSet("RAWDEV_TEST_MODEL_DOWNLOAD"))
            QSKIP("Opt-in real 323 MB first-install test");
        const QString path = qEnvironmentVariable("RAWDEV_TEST_MODEL_DIRECTORY");
        QVERIFY(!path.isEmpty());
        QVERIFY2(!QFile::exists(QDir(path).filePath("model.safetensors")),
                 "Use an empty test installation location");
        ModelStore store(path);
        ModelDialog dialog(&store);
        dialog.setAttribute(Qt::WA_DontShowOnScreen);
        dialog.show();
        QTest::qWait(100);
        QCOMPARE(store.state(), ModelStore::State::Missing);
        const auto output = QString::fromUtf8(RAWDEV_SOURCE_DIR) + "/output/segmentation-validation/";
        QVERIFY(dialog.grab().save(output + "first-install.png"));
        int heartbeat = 0;
        QTimer timer;
        timer.setInterval(20);
        connect(&timer, &QTimer::timeout, this, [&] { ++heartbeat; });
        timer.start();
        dialog.findChild<QPushButton *>("modelDownload")->click();
        QTRY_VERIFY_WITH_TIMEOUT(!store.busy(), 240000);
        QVERIFY2(store.state() == ModelStore::State::Ready, qPrintable(store.message()));
        QVERIFY(heartbeat > 10);
        QVERIFY(dialog.grab().save(output + "installed-model.png"));
        ModelStore reopened(path);
        reopened.verify();
        QTRY_VERIFY_WITH_TIMEOUT(!reopened.busy(), 15000);
        QVERIFY2(reopened.state() == ModelStore::State::Ready, qPrintable(reopened.message()));
    }
};
QTEST_MAIN(ModelTests)
#include "model_tests.moc"
