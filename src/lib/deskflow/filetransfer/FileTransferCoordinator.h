/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2026 Deskflow Developers
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#pragma once

#include "deskflow/filetransfer/FileTransferService.h"
#include "deskflow/filetransfer/FileTransferTypes.h"
#include "deskflow/filetransfer/IPlatformFileBridge.h"

#include <QString>
#include <QStringList>

#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>

namespace deskflow::filetransfer {

/**
 * @brief Coordinates clipboard file copy/paste, cross-screen drag-and-drop, and Core IPC progress reporting.
 *
 * Shared symmetrically by both Server (primary) and Client (secondary) so transfers work
 * in both directions and across operating systems.
 */
class FileTransferCoordinator
{
public:
  using SendMessageFn = std::function<void(const std::string &)>;

  static FileTransferCoordinator &instance();

  FileTransferCoordinator();
  ~FileTransferCoordinator();

  //! Connect progress callbacks and CoreIpcServer cancel/accept signals. Safe to call multiple times.
  void initializeIpcHooks();

  //! Check local OS file clipboard and, if files changed, create an offer and invoke `sendOfferFn`.
  bool advertiseLocalClipboardFiles(const SendMessageFn &sendOfferFn);

  //! Handle an incoming remote DFOF (FileOffer) JSON payload.
  void onRemoteFileOffer(const std::string &offerJson, const QString &fallbackPeerHost);

  //! Called when cursor enters this computer: auto-prefetches small/medium clipboard offers (<= 50 MB).
  void onLocalScreenEntered();

  //! Called when user presses Ctrl+V (or Cmd+V) on this computer.
  //! Returns true if a pending large remote file offer intercepted the paste and started downloading;
  //! once download completes, clipboard CF_HDROP is populated and paste is automatically replayed.
  bool interceptPasteShortcut();

  //! Called from GUI IPC when user explicitly clicks "Receive Now" on a large pending file offer.
  void acceptPendingOffer(const QString &transferId);

  //! Probe whether the user is dragging files at the screen edge on this computer; if so, creates a dragdrop
  //! offer, cancels the local drag cleanly, sends DFOF + DRGC(start), and returns true so screen switch proceeds.
  bool tryStartCrossScreenDrag(
      int32_t cursorX, int32_t cursorY, const SendMessageFn &sendOfferFn, const SendMessageFn &sendDragControlFn
  );

  //! Handle an incoming remote DRGC (DragControlMessage) JSON payload on the receiving computer.
  void onRemoteDragControl(const std::string &dragJson);

  //! Update overlay position on receiving computer while an incoming cross-screen drag is active.
  void onLocalCursorMovedDuringDrag(int32_t x, int32_t y);

  //! Complete or cancel an active incoming cross-screen drag when the left mouse button is released locally.
  //! Returns true if a cross-screen drag drop was handled (caller may suppress forwarding stray mouseUp).
  bool onLocalLeftButtonUpDuringDrag(int32_t x, int32_t y);

  //! Cancel any active incoming drag overlay (e.g. if cursor leaves or disconnects).
  void cancelActiveIncomingDrag();

  [[nodiscard]] bool hasActiveIncomingDrag() const;

private:
  void startClipboardReceiveLocked(bool replayPasteOnDone);

  static constexpr uint64_t kAutoPrefetchThresholdBytes = 50ULL * 1024ULL * 1024ULL; // 50 MB

  mutable std::mutex m_mutex;
  std::unique_ptr<IPlatformFileBridge> m_bridge;
  bool m_ipcWired = false;

  QStringList m_lastAdvertisedClipboardPaths;

  // Pending remote clipboard file offer
  std::optional<FileOffer> m_pendingClipboardOffer;
  QString m_pendingClipboardPeerHost;
  bool m_pendingClipboardDownloading = false;
  bool m_pendingClipboardReady = false;

  // Pending remote drag-and-drop file offer & active incoming drag state
  std::optional<FileOffer> m_pendingDragOffer;
  QString m_pendingDragPeerHost;
  bool m_incomingDragActive = false;
  QString m_incomingDragTransferId;
};

} // namespace deskflow::filetransfer
