/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2025-2026 Synergy App Ltd
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#include "CoreIpcServer.h"

#include "base/Log.h"
#include "common/Constants.h"

#include <QLocalSocket>

namespace deskflow::core::ipc {

static CoreIpcServer *s_instance = nullptr;

CoreIpcServer::CoreIpcServer(QObject *parent) : IpcServer(parent, kCoreIpcName, QStringLiteral("core"))
{
  assert(s_instance == nullptr);
  s_instance = this;
}

CoreIpcServer::~CoreIpcServer()
{
  if (s_instance == this) {
    s_instance = nullptr;
  }
}

CoreIpcServer &CoreIpcServer::instance()
{
  assert(s_instance != nullptr);
  return *s_instance;
}

bool CoreIpcServer::hasInstance()
{
  return s_instance != nullptr;
}

void CoreIpcServer::processCommand(QLocalSocket *clientSocket, const QString &command, const QStringList &parts)
{
  if (command == QStringLiteral("stop")) {
    LOG_DEBUG("core ipc server got stop message");
    writeToClientSocket(clientSocket, QStringLiteral("ok"));
    broadcastCommand(QStringLiteral("bye"));
    Q_EMIT stopProcessRequested();
    return;
  }
  if (command == QStringLiteral("cancelFileTransfer")) {
    const auto transferId = parts.size() >= 2 ? parts.at(1) : QString();
    LOG_DEBUG("core ipc server got cancelFileTransfer: %s", qPrintable(transferId));
    writeToClientSocket(clientSocket, QStringLiteral("ok"));
    Q_EMIT cancelFileTransferRequested(transferId);
    return;
  }
  if (command == QStringLiteral("acceptFileOffer")) {
    const auto transferId = parts.size() >= 2 ? parts.at(1) : QString();
    LOG_DEBUG("core ipc server got acceptFileOffer: %s", qPrintable(transferId));
    writeToClientSocket(clientSocket, QStringLiteral("ok"));
    Q_EMIT acceptFileOfferRequested(transferId);
    return;
  }
  LOG_WARN("core ipc server got unknown command: %s", command.toUtf8().constData());
}

} // namespace deskflow::core::ipc
