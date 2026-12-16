/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2026 Deskflow Developers
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#pragma once

#include "deskflow/filetransfer/FileTransferTypes.h"

#include <QDialog>
#include <QString>

class QLabel;
class QProgressBar;
class QPushButton;
class QTimer;

namespace deskflow::gui {

/**
 * @brief Floating, always-on-top, non-focus-stealing file transfer progress window.
 *
 * Displays live byte progress, file count, smoothed throughput (MB/s), estimated time
 * remaining (ETA), and Cancel / Receive / Open Folder actions.
 */
class FileTransferDialog : public QDialog
{
  Q_OBJECT

public:
  explicit FileTransferDialog(QWidget *parent = nullptr);
  ~FileTransferDialog() override = default;

  void updateProgress(const deskflow::filetransfer::FileTransferProgress &progress);

Q_SIGNALS:
  void cancelRequested(const QString &transferId);
  void acceptRequested(const QString &transferId);

private:
  void positionBottomRight();

  QString m_currentTransferId;
  QString m_targetDir;

  QLabel *m_lblTitle = nullptr;
  QLabel *m_lblFile = nullptr;
  QProgressBar *m_progressBar = nullptr;
  QLabel *m_lblStats = nullptr;
  QPushButton *m_btnAccept = nullptr;
  QPushButton *m_btnCancel = nullptr;
  QPushButton *m_btnOpenFolder = nullptr;
  QPushButton *m_btnClose = nullptr;
  QTimer *m_autoHideTimer = nullptr;
};

} // namespace deskflow::gui
