/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2026 Deskflow Developers
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#pragma once

#include "deskflow/filetransfer/IPlatformFileBridge.h"

#include <atomic>
#include <condition_variable>
#include <mutex>
#include <thread>

namespace deskflow::filetransfer {

class MSWindowsFileBridge final : public IPlatformFileBridge
{
public:
  MSWindowsFileBridge();
  ~MSWindowsFileBridge() override;

  QStringList getClipboardFiles() override;
  bool setClipboardFiles(const QStringList &localPaths) override;
  bool probeActiveFileDrag(int32_t cursorX, int32_t cursorY, QStringList &outPaths) override;
  void cancelLocalDrag() override;
  void showDragOverlay(const QString &label, int32_t x, int32_t y) override;
  void updateDragOverlay(int32_t x, int32_t y) override;
  void hideDragOverlay() override;
  DropTargetInfo resolveDropTarget(int32_t x, int32_t y) override;
  bool deliverDroppedFilesToApp(const QStringList &localPaths, int32_t dropX, int32_t dropY) override;
  void triggerSyntheticPaste() override;

private:
  void ensureUiThread();
  void uiThreadMain();

  std::mutex m_mutex;
  std::condition_variable m_cv;
  std::thread m_uiThread;
  std::atomic<bool> m_started{false};
  std::atomic<bool> m_ready{false};
  unsigned long m_uiThreadId = 0;

  // Shared state for drag probe
  bool m_probeInProgress = false;
  bool m_probeCaptured = false;
  QStringList m_probePaths;

  // Shared state for drag overlay
  QString m_overlayLabel;
  int32_t m_overlayX = 0;
  int32_t m_overlayY = 0;
};

} // namespace deskflow::filetransfer
