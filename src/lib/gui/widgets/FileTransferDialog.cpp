/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2026 Deskflow Developers
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#include "gui/widgets/FileTransferDialog.h"

#include <QDesktopServices>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QLabel>
#include <QProgressBar>
#include <QPushButton>
#include <QScreen>
#include <QTimer>
#include <QUrl>
#include <QVBoxLayout>

namespace deskflow::gui {

using deskflow::filetransfer::FileTransferProgress;
using deskflow::filetransfer::formatByteSize;
using deskflow::filetransfer::formatDurationSeconds;

FileTransferDialog::FileTransferDialog(QWidget *parent)
    : QDialog(parent, Qt::Tool | Qt::WindowStaysOnTopHint | Qt::WindowCloseButtonHint),
      m_lblTitle(new QLabel(this)),
      m_lblFile(new QLabel(this)),
      m_progressBar(new QProgressBar(this)),
      m_lblStats(new QLabel(this)),
      m_btnAccept(new QPushButton(tr("Receive Now"), this)),
      m_btnCancel(new QPushButton(tr("Cancel"), this)),
      m_btnOpenFolder(new QPushButton(tr("Open Folder"), this)),
      m_btnClose(new QPushButton(tr("Close"), this)),
      m_autoHideTimer(new QTimer(this))
{
  setAttribute(Qt::WA_ShowWithoutActivating, true);
  setWindowTitle(tr("Deskflow File Transfer"));
  setMinimumWidth(380);
  setMaximumWidth(460);

  auto titleFont = m_lblTitle->font();
  titleFont.setBold(true);
  m_lblTitle->setFont(titleFont);
  m_lblTitle->setWordWrap(false);

  m_lblFile->setWordWrap(false);
  m_progressBar->setRange(0, 1000);
  m_progressBar->setTextVisible(true);

  m_autoHideTimer->setSingleShot(true);
  connect(m_autoHideTimer, &QTimer::timeout, this, &QDialog::hide);

  connect(m_btnCancel, &QPushButton::clicked, this, [this]() {
    if (!m_currentTransferId.isEmpty()) {
      Q_EMIT cancelRequested(m_currentTransferId);
    }
  });
  connect(m_btnAccept, &QPushButton::clicked, this, [this]() {
    if (!m_currentTransferId.isEmpty()) {
      Q_EMIT acceptRequested(m_currentTransferId);
    }
  });
  connect(m_btnOpenFolder, &QPushButton::clicked, this, [this]() {
    if (!m_targetDir.isEmpty()) {
      QDesktopServices::openUrl(QUrl::fromLocalFile(m_targetDir));
    }
  });
  connect(m_btnClose, &QPushButton::clicked, this, &QDialog::hide);

  auto *btnRow = new QHBoxLayout();
  btnRow->addStretch();
  btnRow->addWidget(m_btnAccept);
  btnRow->addWidget(m_btnOpenFolder);
  btnRow->addWidget(m_btnCancel);
  btnRow->addWidget(m_btnClose);

  auto *layout = new QVBoxLayout(this);
  layout->setContentsMargins(14, 12, 14, 12);
  layout->setSpacing(8);
  layout->addWidget(m_lblTitle);
  layout->addWidget(m_lblFile);
  layout->addWidget(m_progressBar);
  layout->addWidget(m_lblStats);
  layout->addLayout(btnRow);
}

void FileTransferDialog::positionBottomRight()
{
  const QScreen *screen = QGuiApplication::primaryScreen();
  if (screen == nullptr) {
    return;
  }
  adjustSize();
  const QRect avail = screen->availableGeometry();
  const int x = avail.right() - width() - 18;
  const int y = avail.bottom() - height() - 18;
  move(x, y);
}

void FileTransferDialog::updateProgress(const FileTransferProgress &p)
{
  m_autoHideTimer->stop();
  m_currentTransferId = p.transferId;
  m_targetDir = p.targetDir;

  const bool isSend = (p.direction == QLatin1String("send"));
  const QString name = p.displayName.isEmpty() ? p.currentFile : p.displayName;

  if (p.state == QLatin1String("offering")) {
    m_lblTitle->setText(tr("Remote files ready: %1").arg(name));
    m_lblFile->setText(
        tr("%1 file(s), %2 — Press Ctrl+V or click Receive Now")
            .arg(p.totalFiles)
            .arg(formatByteSize(p.totalBytes))
    );
    m_progressBar->setRange(0, 1000);
    m_progressBar->setValue(0);
    m_progressBar->setFormat(tr("Waiting to start"));
    m_lblStats->setText(tr("Large file transfer starts on demand to save bandwidth."));
    m_btnAccept->setVisible(true);
    m_btnCancel->setVisible(false);
    m_btnOpenFolder->setVisible(false);
    m_btnClose->setVisible(true);
  } else if (p.state == QLatin1String("running")) {
    m_lblTitle->setText(isSend ? tr("Sending: %1").arg(name) : tr("Receiving: %1").arg(name));
    const QString fileText = p.totalFiles > 1
        ? tr("File %1 / %2: %3").arg(p.completedFiles + 1).arg(p.totalFiles).arg(p.currentFile)
        : p.currentFile;
    m_lblFile->setText(fileText);

    if (p.totalBytes > 0) {
      const double ratio =
          qBound(0.0, static_cast<double>(p.bytesTransferred) / static_cast<double>(p.totalBytes), 1.0);
      const int permille = static_cast<int>(ratio * 1000.0);
      m_progressBar->setRange(0, 1000);
      m_progressBar->setValue(permille);
      m_progressBar->setFormat(QStringLiteral("%1%").arg(ratio * 100.0, 0, 'f', 1));
    } else {
      m_progressBar->setRange(0, 0);
      m_progressBar->setFormat(tr("Transferring..."));
    }

    const QString speedStr = p.speedBps > 0.0
        ? QStringLiteral("%1/s").arg(formatByteSize(static_cast<uint64_t>(p.speedBps)))
        : QStringLiteral("--");
    const QString etaStr = formatDurationSeconds(p.etaSeconds);
    m_lblStats->setText(
        tr("%1 / %2  •  %3  •  ETA: %4")
            .arg(formatByteSize(p.bytesTransferred), formatByteSize(p.totalBytes), speedStr, etaStr)
    );

    m_btnAccept->setVisible(false);
    m_btnCancel->setVisible(true);
    m_btnOpenFolder->setVisible(false);
    m_btnClose->setVisible(false);
  } else if (p.state == QLatin1String("completed")) {
    m_lblTitle->setText(isSend ? tr("Sent: %1").arg(name) : tr("Received: %1").arg(name));
    m_lblFile->setText(tr("%1 file(s), %2").arg(p.totalFiles).arg(formatByteSize(p.totalBytes)));
    m_progressBar->setRange(0, 1000);
    m_progressBar->setValue(1000);
    m_progressBar->setFormat(QStringLiteral("100%"));
    m_lblStats->setText(tr("Transfer complete."));

    m_btnAccept->setVisible(false);
    m_btnCancel->setVisible(false);
    m_btnOpenFolder->setVisible(!isSend && !m_targetDir.isEmpty());
    m_btnClose->setVisible(true);
    m_autoHideTimer->start(6000);
  } else if (p.state == QLatin1String("cancelled")) {
    m_lblTitle->setText(tr("Transfer cancelled: %1").arg(name));
    m_lblFile->setText(QString());
    m_progressBar->setRange(0, 1000);
    m_progressBar->setFormat(tr("Cancelled"));
    m_lblStats->setText(tr("Cancelled by user."));

    m_btnAccept->setVisible(false);
    m_btnCancel->setVisible(false);
    m_btnOpenFolder->setVisible(false);
    m_btnClose->setVisible(true);
    m_autoHideTimer->start(3000);
  } else {
    m_lblTitle->setText(tr("Transfer failed: %1").arg(name));
    m_lblFile->setText(p.errorMessage);
    m_progressBar->setRange(0, 1000);
    m_progressBar->setFormat(tr("Error"));
    m_lblStats->setText(tr("Check network/firewall connection between computers."));

    m_btnAccept->setVisible(false);
    m_btnCancel->setVisible(false);
    m_btnOpenFolder->setVisible(false);
    m_btnClose->setVisible(true);
  }

  if (!isVisible()) {
    positionBottomRight();
    show();
  }
}

} // namespace deskflow::gui
