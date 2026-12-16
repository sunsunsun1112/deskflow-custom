/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2026 Deskflow Developers
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#pragma once

#include <QList>
#include <QString>
#include <QStringList>

#include <cstdint>
#include <optional>

namespace deskflow::filetransfer {

struct FileEntry
{
  QString relativePath; //!< POSIX '/' separated relative path (UTF-8 on wire)
  QString localPath;    //!< Sender-side absolute path (not transmitted)
  uint64_t size = 0;
  bool isDirectory = false;
  int64_t mtimeSecs = 0;
};

struct FileOffer
{
  QString transferId;
  QString mode; //!< "clipboard" or "dragdrop"
  QString hostHint;
  uint16_t port = 0;
  QString token;
  uint64_t totalFiles = 0;
  uint64_t totalBytes = 0;
  QString displayName;
  QList<FileEntry> entries;

  [[nodiscard]] QByteArray toJson() const;
  static std::optional<FileOffer> fromJson(const QByteArray &json);
};

struct DragControlMessage
{
  QString action; //!< "start", "move", "drop", "cancel"
  QString transferId;
  QString displayName;
  uint64_t totalFiles = 0;
  uint64_t totalBytes = 0;
  int32_t x = 0;
  int32_t y = 0;

  [[nodiscard]] QByteArray toJson() const;
  static std::optional<DragControlMessage> fromJson(const QByteArray &json);
};

struct FileTransferProgress
{
  QString transferId;
  QString direction; //!< "send" or "receive"
  QString mode;      //!< "clipboard" or "dragdrop"
  QString state;     //!< "offering", "running", "completed", "cancelled", "error"
  QString displayName;
  QString currentFile;
  uint64_t completedFiles = 0;
  uint64_t totalFiles = 0;
  uint64_t bytesTransferred = 0;
  uint64_t totalBytes = 0;
  double speedBps = 0.0;
  int64_t etaSeconds = -1;
  QString targetDir;
  QString errorMessage;

  [[nodiscard]] QString toIpcPayload() const;
  static std::optional<FileTransferProgress> fromIpcPayload(const QString &payload);
};

//! Validate and normalize a wire relative path (rejects traversal, absolute paths, drive letters, NUL bytes).
[[nodiscard]] std::optional<QString> sanitizeRelativePath(const QString &rawPath);

//! Collect file/folder entries recursively from a list of local file/directory paths.
[[nodiscard]] QList<FileEntry> scanLocalPaths(
    const QStringList &localPaths, uint64_t &totalFilesOut, uint64_t &totalBytesOut, QString &displayNameOut
);

//! Generate a cryptographically random lowercase hex string of `byteCount * 2` characters.
[[nodiscard]] QString generateRandomHexToken(int byteCount = 32);

//! Format a byte count into a human-readable string (e.g. "1.42 GB").
[[nodiscard]] QString formatByteSize(uint64_t bytes);

//! Format seconds into a human-readable ETA string.
[[nodiscard]] QString formatDurationSeconds(int64_t seconds);

} // namespace deskflow::filetransfer
