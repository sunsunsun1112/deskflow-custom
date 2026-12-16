/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2026 Deskflow Developers
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#pragma once

#include <QString>
#include <QStringList>

#include <cstdint>
#include <memory>

namespace deskflow::filetransfer {

struct DropTargetInfo
{
  enum class Kind
  {
    Desktop,
    Folder,
    Application
  };

  Kind kind = Kind::Application;
  QString folderPath;
  int32_t dropX = 0;
  int32_t dropY = 0;
};

/**
 * @brief Platform abstraction for OS file clipboard and cross-screen drag-and-drop.
 *
 * Windows implements full CF_HDROP clipboard, OLE IDropTarget edge detection,
 * Explorer/Desktop drop-target resolution, and translucent drag overlay.
 * macOS and Linux implementations can plug into this same interface to enable
 * seamless cross-OS file copy/paste and drag-and-drop over the shared FileTransferService.
 */
class IPlatformFileBridge
{
public:
  virtual ~IPlatformFileBridge() = default;

  //! Return local file/directory paths currently stored in the OS file clipboard (empty if none or owned by Deskflow).
  [[nodiscard]] virtual QStringList getClipboardFiles() = 0;

  //! Write local file/directory paths into the OS file clipboard, marked as Deskflow-owned.
  virtual bool setClipboardFiles(const QStringList &localPaths) = 0;

  //! Probe whether a native OS file drag is currently in progress at (cursorX, cursorY).
  virtual bool probeActiveFileDrag(int32_t cursorX, int32_t cursorY, QStringList &outPaths) = 0;

  //! Cleanly cancel an active local OS drag without modifying/deleting the source files.
  virtual void cancelLocalDrag() = 0;

  //! Show/update/hide a translucent cursor-following badge during an incoming cross-screen file drag.
  virtual void showDragOverlay(const QString &label, int32_t x, int32_t y) = 0;
  virtual void updateDragOverlay(int32_t x, int32_t y) = 0;
  virtual void hideDragOverlay() = 0;

  //! Inspect the window under (x, y) to determine whether files can stream directly to Desktop/Folder or to an app.
  [[nodiscard]] virtual DropTargetInfo resolveDropTarget(int32_t x, int32_t y) = 0;

  //! Deliver staged files to an application window at (dropX, dropY) and/or populate clipboard fallback.
  virtual bool deliverDroppedFilesToApp(const QStringList &localPaths, int32_t dropX, int32_t dropY) = 0;

  //! Synthesize a paste shortcut (Ctrl+V / Cmd+V) after an on-demand large clipboard download completes.
  virtual void triggerSyntheticPaste() = 0;
};

//! Create the platform-specific file bridge instance.
[[nodiscard]] std::unique_ptr<IPlatformFileBridge> createPlatformFileBridge();

//! Pick the best local physical LAN IPv4 address (filtering virtual/VPN/proxy TUN interfaces).
[[nodiscard]] QString detectPreferredLanAddress();

} // namespace deskflow::filetransfer
