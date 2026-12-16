/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2026 Deskflow Developers
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#pragma once

#include "deskflow/filetransfer/FileTransferTypes.h"

#include <QString>
#include <QStringList>

#include <atomic>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

class QTcpServer;

namespace deskflow::filetransfer {

/**
 * @brief Cross-platform streaming TCP file transfer engine.
 *
 * Uses a dedicated data channel per transfer so large files and directory trees
 * never block mouse/keyboard input on the main Deskflow control stream.
 * All sizes are 64-bit (unlimited file size) and streamed disk-to-disk in 256 KB chunks.
 */
class FileTransferService
{
public:
  using ProgressCallback = std::function<void(const FileTransferProgress &)>;
  using ReceiveDoneCallback =
      std::function<void(bool success, const QString &transferId, const QStringList &savedTopLevelPaths, const QString &targetDir, const QString &error)>;

  static FileTransferService &instance();

  FileTransferService();
  ~FileTransferService();

  FileTransferService(const FileTransferService &) = delete;
  FileTransferService &operator=(const FileTransferService &) = delete;

  void setProgressCallback(ProgressCallback cb);

  //! Ensure the local TCP listener is running; returns listening port (0 on failure).
  uint16_t ensureListening();

  //! Register local files/folders for a remote peer to pull; returns the wire FileOffer metadata.
  std::optional<FileOffer> createOffer(
      const QStringList &localPaths, const QString &mode, const QString &hostHint = QString()
  );

  //! Start asynchronously downloading an offered transfer from `peerHost:offer.port` into `targetDir`.
  //! If `targetDir` is empty, a unique staging directory under the user's app data folder is created.
  //! If `avoidOverwrite` is true (e.g. Desktop/Explorer drops), colliding top-level names are renamed.
  bool startReceive(
      const FileOffer &offer, const QString &peerHost, const QString &targetDir, bool avoidOverwrite,
      ReceiveDoneCallback doneCallback = nullptr
  );

  //! Cancel an in-progress send or receive transfer by ID (or all active transfers if empty).
  void cancelTransfer(const QString &transferId = QString());

  //! Base directory for temporary staged file transfers.
  [[nodiscard]] static QString defaultStagingRoot();

  //! Prune stale temporary staging directories older than `maxAgeHours`.
  static void pruneOldStagingDirs(int maxAgeHours = 24);

private:
  struct ActiveOffer
  {
    FileOffer offer;
    int64_t createdEpochSecs = 0;
  };

  struct WorkerEntry
  {
    std::shared_ptr<std::atomic<bool>> finished = std::make_shared<std::atomic<bool>>(false);
    std::thread worker;
  };

  void acceptLoop();
  void handleIncomingSenderConnection(qintptr socketDescriptor);
  void runReceiveWorker(
      FileOffer offer, QString peerHost, QString targetDir, bool avoidOverwrite,
      std::shared_ptr<std::atomic<bool>> cancelFlag, ReceiveDoneCallback doneCallback
  );
  void emitProgress(const FileTransferProgress &progress);
  void pruneExpiredOffersLocked();
  void reapFinishedWorkersLocked();

  mutable std::mutex m_mutex;
  std::atomic<bool> m_shuttingDown{false};
  std::atomic<uint16_t> m_listenPort{0};
  std::thread m_acceptThread;
  std::atomic<bool> m_acceptRunning{false};

  ProgressCallback m_progressCallback;
  std::map<QString, ActiveOffer> m_offers;
  std::map<QString, std::shared_ptr<std::atomic<bool>>> m_cancelFlags;
  std::vector<WorkerEntry> m_workers;
};

} // namespace deskflow::filetransfer
