/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2026 Deskflow Developers
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#include "deskflow/filetransfer/FileTransferCoordinator.h"

#include "base/Log.h"
#include "deskflow/ipc/CoreIpc.h"
#include "deskflow/ipc/CoreIpcServer.h"

#include <QObject>

namespace deskflow::filetransfer {

FileTransferCoordinator &FileTransferCoordinator::instance()
{
  static FileTransferCoordinator s_instance;
  return s_instance;
}

FileTransferCoordinator::FileTransferCoordinator() : m_bridge(createPlatformFileBridge())
{
  FileTransferService::pruneOldStagingDirs(24);
}

FileTransferCoordinator::~FileTransferCoordinator() = default;

void FileTransferCoordinator::initializeIpcHooks()
{
  std::scoped_lock lock(m_mutex);
  if (m_ipcWired) {
    return;
  }
  m_ipcWired = true;

  FileTransferService::instance().setProgressCallback([](const FileTransferProgress &progress) {
    ipcSendToClient(QStringLiteral("fileTransferProgress"), progress.toIpcPayload());
  });

  if (deskflow::core::ipc::CoreIpcServer::hasInstance()) {
    auto &ipc = deskflow::core::ipc::CoreIpcServer::instance();
    QObject::connect(
        &ipc, &deskflow::core::ipc::CoreIpcServer::cancelFileTransferRequested, &ipc,
        [](const QString &transferId) { FileTransferService::instance().cancelTransfer(transferId); },
        Qt::QueuedConnection
    );
    QObject::connect(
        &ipc, &deskflow::core::ipc::CoreIpcServer::acceptFileOfferRequested, &ipc,
        [this](const QString &transferId) { acceptPendingOffer(transferId); }, Qt::QueuedConnection
    );
  }
}

bool FileTransferCoordinator::advertiseLocalClipboardFiles(const SendMessageFn &sendOfferFn)
{
  if (!m_bridge || !sendOfferFn) {
    return false;
  }

  const QStringList paths = m_bridge->getClipboardFiles();
  if (paths.isEmpty()) {
    std::scoped_lock lock(m_mutex);
    m_lastAdvertisedClipboardPaths.clear();
    return false;
  }

  {
    std::scoped_lock lock(m_mutex);
    if (paths == m_lastAdvertisedClipboardPaths) {
      return false;
    }
    m_lastAdvertisedClipboardPaths = paths;
    // Clear any stale remote offer since the local user copied new files.
    m_pendingClipboardOffer.reset();
    m_pendingClipboardDownloading = false;
    m_pendingClipboardReady = false;
  }

  const QString hostHint = detectPreferredLanAddress();
  auto offer = FileTransferService::instance().createOffer(paths, QStringLiteral("clipboard"), hostHint);
  if (!offer.has_value()) {
    return false;
  }

  const QByteArray json = offer->toJson();
  sendOfferFn(std::string(json.constData(), static_cast<size_t>(json.size())));
  return true;
}

void FileTransferCoordinator::onRemoteFileOffer(const std::string &offerJson, const QString &fallbackPeerHost)
{
  auto parsed = FileOffer::fromJson(QByteArray(offerJson.data(), static_cast<qsizetype>(offerJson.size())));
  if (!parsed.has_value()) {
    LOG_WARN("ignored malformed remote file offer");
    return;
  }

  // Prefer the offer's detected physical LAN IPv4 when present; fall back to the Deskflow peer address.
  QString peerHost = !parsed->hostHint.isEmpty() ? parsed->hostHint : fallbackPeerHost;
  if (peerHost.isEmpty()) {
    LOG_WARN("cannot store file offer %s: unknown peer host", qPrintable(parsed->transferId));
    return;
  }

  std::scoped_lock lock(m_mutex);
  if (parsed->mode == QLatin1String("dragdrop")) {
    m_pendingDragOffer = *parsed;
    m_pendingDragPeerHost = peerHost;
    LOG_INFO(
        "received remote drag-drop file offer id=%s name=%s (%llu files, %llu bytes)", qPrintable(parsed->transferId),
        qPrintable(parsed->displayName), static_cast<unsigned long long>(parsed->totalFiles),
        static_cast<unsigned long long>(parsed->totalBytes)
    );
  } else {
    m_pendingClipboardOffer = *parsed;
    m_pendingClipboardPeerHost = peerHost;
    m_pendingClipboardDownloading = false;
    m_pendingClipboardReady = false;
    LOG_INFO(
        "received remote clipboard file offer id=%s name=%s (%llu files, %llu bytes)", qPrintable(parsed->transferId),
        qPrintable(parsed->displayName), static_cast<unsigned long long>(parsed->totalFiles),
        static_cast<unsigned long long>(parsed->totalBytes)
    );

    if (parsed->totalBytes > kAutoPrefetchThresholdBytes) {
      // Notify GUI that a large file offer is ready on-demand (press Ctrl+V or click Receive).
      FileTransferProgress p;
      p.transferId = parsed->transferId;
      p.direction = QStringLiteral("receive");
      p.mode = QStringLiteral("clipboard");
      p.state = QStringLiteral("offering");
      p.displayName = parsed->displayName;
      p.totalFiles = parsed->totalFiles;
      p.totalBytes = parsed->totalBytes;
      ipcSendToClient(QStringLiteral("fileTransferProgress"), p.toIpcPayload());
    }
  }
}

void FileTransferCoordinator::onLocalScreenEntered()
{
  std::scoped_lock lock(m_mutex);
  if (!m_pendingClipboardOffer.has_value() || m_pendingClipboardDownloading || m_pendingClipboardReady) {
    return;
  }
  if (m_pendingClipboardOffer->totalBytes <= kAutoPrefetchThresholdBytes) {
    startClipboardReceiveLocked(false);
  }
}

bool FileTransferCoordinator::interceptPasteShortcut()
{
  std::scoped_lock lock(m_mutex);
  if (!m_pendingClipboardOffer.has_value() || m_pendingClipboardReady) {
    return false;
  }
  if (m_pendingClipboardDownloading) {
    // Download already in progress; suppress duplicate Ctrl+V until it finishes and replays paste.
    return true;
  }
  startClipboardReceiveLocked(true);
  return true;
}

void FileTransferCoordinator::acceptPendingOffer(const QString &transferId)
{
  std::scoped_lock lock(m_mutex);
  if (!m_pendingClipboardOffer.has_value()) {
    return;
  }
  if (!transferId.isEmpty() && m_pendingClipboardOffer->transferId != transferId) {
    return;
  }
  if (m_pendingClipboardDownloading || m_pendingClipboardReady) {
    return;
  }
  startClipboardReceiveLocked(false);
}

void FileTransferCoordinator::startClipboardReceiveLocked(bool replayPasteOnDone)
{
  if (!m_pendingClipboardOffer.has_value()) {
    return;
  }
  const FileOffer offer = *m_pendingClipboardOffer;
  const QString peerHost = m_pendingClipboardPeerHost;
  m_pendingClipboardDownloading = true;

  FileTransferService::instance().startReceive(
      offer, peerHost, QString(), false,
      [this, replayPasteOnDone](
          bool success, const QString &transferId, const QStringList &savedPaths, const QString &, const QString &
      ) {
        bool shouldReplay = false;
        {
          std::scoped_lock cbLock(m_mutex);
          if (m_pendingClipboardOffer.has_value() && m_pendingClipboardOffer->transferId == transferId) {
            m_pendingClipboardDownloading = false;
            m_pendingClipboardReady = success && !savedPaths.isEmpty();
          }
          shouldReplay = success && !savedPaths.isEmpty() && replayPasteOnDone;
        }
        if (success && !savedPaths.isEmpty() && m_bridge) {
          if (m_bridge->setClipboardFiles(savedPaths) && shouldReplay) {
            m_bridge->triggerSyntheticPaste();
          }
        }
      }
  );
}

bool FileTransferCoordinator::tryStartCrossScreenDrag(
    int32_t cursorX, int32_t cursorY, const SendMessageFn &sendOfferFn, const SendMessageFn &sendDragControlFn
)
{
  if (!m_bridge || !sendOfferFn || !sendDragControlFn) {
    return false;
  }

  QStringList paths;
  if (!m_bridge->probeActiveFileDrag(cursorX, cursorY, paths) || paths.isEmpty()) {
    return false;
  }

  const QString hostHint = detectPreferredLanAddress();
  auto offer = FileTransferService::instance().createOffer(paths, QStringLiteral("dragdrop"), hostHint);
  if (!offer.has_value()) {
    return false;
  }

  // Cancel local Explorer drag cleanly so source files are untouched and cursor can leave the screen.
  m_bridge->cancelLocalDrag();

  const QByteArray offerJson = offer->toJson();
  sendOfferFn(std::string(offerJson.constData(), static_cast<size_t>(offerJson.size())));

  DragControlMessage startMsg;
  startMsg.action = QStringLiteral("start");
  startMsg.transferId = offer->transferId;
  startMsg.displayName = offer->displayName;
  startMsg.totalFiles = offer->totalFiles;
  startMsg.totalBytes = offer->totalBytes;
  startMsg.x = cursorX;
  startMsg.y = cursorY;
  const QByteArray dragJson = startMsg.toJson();
  sendDragControlFn(std::string(dragJson.constData(), static_cast<size_t>(dragJson.size())));

  LOG_INFO(
      "started cross-screen file drag id=%s name=%s (%llu files, %llu bytes)", qPrintable(offer->transferId),
      qPrintable(offer->displayName), static_cast<unsigned long long>(offer->totalFiles),
      static_cast<unsigned long long>(offer->totalBytes)
  );
  return true;
}

void FileTransferCoordinator::onRemoteDragControl(const std::string &dragJson)
{
  auto parsed = DragControlMessage::fromJson(QByteArray(dragJson.data(), static_cast<qsizetype>(dragJson.size())));
  if (!parsed.has_value()) {
    return;
  }

  if (parsed->action == QLatin1String("start")) {
    QString label = parsed->displayName;
    if (parsed->totalBytes > 0) {
      label += QStringLiteral(" (%1)").arg(formatByteSize(parsed->totalBytes));
    }
    {
      std::scoped_lock lock(m_mutex);
      m_incomingDragActive = true;
      m_incomingDragTransferId = parsed->transferId;
    }
    if (m_bridge) {
      m_bridge->showDragOverlay(label, parsed->x, parsed->y);
    }
  } else if (parsed->action == QLatin1String("move")) {
    onLocalCursorMovedDuringDrag(parsed->x, parsed->y);
  } else if (parsed->action == QLatin1String("drop")) {
    onLocalLeftButtonUpDuringDrag(parsed->x, parsed->y);
  } else if (parsed->action == QLatin1String("cancel")) {
    cancelActiveIncomingDrag();
  }
}

void FileTransferCoordinator::onLocalCursorMovedDuringDrag(int32_t x, int32_t y)
{
  bool active = false;
  {
    std::scoped_lock lock(m_mutex);
    active = m_incomingDragActive;
  }
  if (active && m_bridge) {
    m_bridge->updateDragOverlay(x, y);
  }
}

bool FileTransferCoordinator::onLocalLeftButtonUpDuringDrag(int32_t x, int32_t y)
{
  std::optional<FileOffer> offer;
  QString peerHost;
  {
    std::scoped_lock lock(m_mutex);
    if (!m_incomingDragActive) {
      return false;
    }
    m_incomingDragActive = false;
    if (m_pendingDragOffer.has_value() &&
        (m_incomingDragTransferId.isEmpty() || m_pendingDragOffer->transferId == m_incomingDragTransferId)) {
      offer = m_pendingDragOffer;
      peerHost = m_pendingDragPeerHost;
    }
    m_incomingDragTransferId.clear();
  }

  if (m_bridge) {
    m_bridge->hideDragOverlay();
  }

  if (!offer.has_value() || peerHost.isEmpty()) {
    return true;
  }

  const DropTargetInfo dropTarget = m_bridge ? m_bridge->resolveDropTarget(x, y) : DropTargetInfo{};
  const bool directFolderDrop =
      (dropTarget.kind == DropTargetInfo::Kind::Desktop || dropTarget.kind == DropTargetInfo::Kind::Folder) &&
      !dropTarget.folderPath.isEmpty();

  LOG_INFO(
      "dropping cross-screen files id=%s at (%d,%d) target=%s", qPrintable(offer->transferId), x, y,
      directFolderDrop ? qPrintable(dropTarget.folderPath) : "<application/staging>"
  );

  FileTransferService::instance().startReceive(
      *offer, peerHost, directFolderDrop ? dropTarget.folderPath : QString(), directFolderDrop,
      [this, directFolderDrop, x, y](
          bool success, const QString &, const QStringList &savedPaths, const QString &, const QString &
      ) {
        if (success && !directFolderDrop && !savedPaths.isEmpty() && m_bridge) {
          m_bridge->deliverDroppedFilesToApp(savedPaths, x, y);
        }
      }
  );
  return true;
}

void FileTransferCoordinator::cancelActiveIncomingDrag()
{
  bool wasActive = false;
  {
    std::scoped_lock lock(m_mutex);
    wasActive = m_incomingDragActive;
    m_incomingDragActive = false;
    m_incomingDragTransferId.clear();
  }
  if (wasActive && m_bridge) {
    m_bridge->hideDragOverlay();
  }
}

bool FileTransferCoordinator::hasActiveIncomingDrag() const
{
  std::scoped_lock lock(m_mutex);
  return m_incomingDragActive;
}

} // namespace deskflow::filetransfer
