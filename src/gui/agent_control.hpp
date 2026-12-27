// SPDX-License-Identifier: MIT OR GPL-3.0-or-later
// Copyright (c) 2026 Raw Processing contributors
#pragma once
#include <QLocalServer>
#include <QLockFile>
#include <memory>
#include <nlohmann/json.hpp>

class QAction;
class QLocalSocket;
namespace rawdev::gui {
class MainWindow;
int runAgentStdio();
QString agentEndpoint();
class AgentControl final : public QObject {
  public:
    explicit AgentControl(MainWindow &);
    bool start();
    void stop();
    bool active() const {
        return server_.isListening();
    }
    nlohmann::json call(const std::string &name, const nlohmann::json &args);

  private:
    void accept();
    void serve(QLocalSocket *socket, QByteArray message, int retries = 0);
    MainWindow &window_;
    QLocalServer server_;
    std::unique_ptr<QLockFile> lock_;
    std::string photo_;
    int revision_{}, agentRevision_{-1};
};
}
