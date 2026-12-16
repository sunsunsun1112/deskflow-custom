/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2026 Deskflow Developers
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#include "deskflow/filetransfer/FileTransferService.h"

#include "base/Log.h"

#include <QDateTime>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QHostAddress>
#include <QStandardPaths>
#include <QTcpServer>
#include <QTcpSocket>
#include <QtEndian>

#include <algorithm>
#include <cstring>

namespace deskflow::filetransfer {

namespace {

constexpr char kWireMagic[4] = {'D', 'F', 'T', 'X'};
constexpr uint8_t kWireVersion = 1;
constexpr uint8_t kStatusOk = 0x00;
constexpr uint8_t kStatusDenied = 0x01;
constexpr uint8_t kEntryDir = 0x01;
constexpr uint8_t kEntryFile = 0x02;
constexpr uint8_t kStreamEnd = 0xFF;
constexpr uint8_t kFinalAck = 0xAC;

constexpr qint64 kChunkBytes = 256 * 1024; // 256 KB streaming buffer
constexpr int kSocketTimeoutMs = 30000;
constexpr int64_t kOfferTtlSeconds = 1800; // 30 minutes
constexpr qint64 kProgressIntervalMs = 100;

bool constantTimeEquals(const QByteArray &a, const QByteArray &b)
{
  if (a.size() != b.size()) {
    return false;
  }
  unsigned char diff = 0;
  for (qsizetype i = 0; i < a.size(); ++i) {
    diff |= static_cast<unsigned char>(a[i] ^ b[i]);
  }
  return diff == 0;
}

bool writeAll(QTcpSocket &sock, const char *data, qint64 len, const std::atomic<bool> &cancelFlag)
{
  qint64 written = 0;
  while (written < len) {
    if (cancelFlag.load()) {
      return false;
    }
    const qint64 n = sock.write(data + written, len - written);
    if (n < 0) {
      return false;
    }
    written += n;
    while (sock.bytesToWrite() > kChunkBytes * 2) {
      if (cancelFlag.load()) {
        return false;
      }
      if (!sock.waitForBytesWritten(kSocketTimeoutMs)) {
        return false;
      }
    }
  }
  return true;
}

bool flushSocket(QTcpSocket &sock, const std::atomic<bool> &cancelFlag)
{
  while (sock.bytesToWrite() > 0) {
    if (cancelFlag.load()) {
      return false;
    }
    if (!sock.waitForBytesWritten(kSocketTimeoutMs)) {
      return false;
    }
  }
  return true;
}

bool readExact(QTcpSocket &sock, char *buf, qint64 len, const std::atomic<bool> &cancelFlag)
{
  qint64 got = 0;
  while (got < len) {
    if (cancelFlag.load()) {
      return false;
    }
    if (sock.bytesAvailable() == 0) {
      if (!sock.waitForReadyRead(kSocketTimeoutMs)) {
        return false;
      }
    }
    const qint64 n = sock.read(buf + got, len - got);
    if (n <= 0) {
      if (sock.state() != QAbstractSocket::ConnectedState && sock.bytesAvailable() == 0) {
        return false;
      }
      continue;
    }
    got += n;
  }
  return true;
}

bool writeU8(QTcpSocket &sock, uint8_t v, const std::atomic<bool> &cancel)
{
  const char c = static_cast<char>(v);
  return writeAll(sock, &c, 1, cancel);
}

bool readU8(QTcpSocket &sock, uint8_t &v, const std::atomic<bool> &cancel)
{
  char c = 0;
  if (!readExact(sock, &c, 1, cancel)) {
    return false;
  }
  v = static_cast<uint8_t>(c);
  return true;
}

bool writeU32(QTcpSocket &sock, uint32_t v, const std::atomic<bool> &cancel)
{
  const uint32_t be = qToBigEndian(v);
  return writeAll(sock, reinterpret_cast<const char *>(&be), sizeof(be), cancel);
}

bool readU32(QTcpSocket &sock, uint32_t &v, const std::atomic<bool> &cancel)
{
  uint32_t be = 0;
  if (!readExact(sock, reinterpret_cast<char *>(&be), sizeof(be), cancel)) {
    return false;
  }
  v = qFromBigEndian(be);
  return true;
}

bool writeU64(QTcpSocket &sock, uint64_t v, const std::atomic<bool> &cancel)
{
  const uint64_t be = qToBigEndian(v);
  return writeAll(sock, reinterpret_cast<const char *>(&be), sizeof(be), cancel);
}

bool readU64(QTcpSocket &sock, uint64_t &v, const std::atomic<bool> &cancel)
{
  uint64_t be = 0;
  if (!readExact(sock, reinterpret_cast<char *>(&be), sizeof(be), cancel)) {
    return false;
  }
  v = qFromBigEndian(be);
  return true;
}

bool writeString(QTcpSocket &sock, const QString &s, const std::atomic<bool> &cancel)
{
  const QByteArray utf8 = s.toUtf8();
  if (utf8.size() > 1024 * 1024) {
    return false;
  }
  return writeU32(sock, static_cast<uint32_t>(utf8.size()), cancel) &&
         writeAll(sock, utf8.constData(), utf8.size(), cancel);
}

bool readString(QTcpSocket &sock, QString &s, uint32_t maxLen, const std::atomic<bool> &cancel)
{
  uint32_t len = 0;
  if (!readU32(sock, len, cancel) || len > maxLen) {
    return false;
  }
  QByteArray buf(static_cast<qsizetype>(len), Qt::Uninitialized);
  if (len > 0 && !readExact(sock, buf.data(), len, cancel)) {
    return false;
  }
  s = QString::fromUtf8(buf);
  return true;
}

QString resolveNonCollidingTopName(const QDir &targetDir, const QString &topName)
{
  if (!QFileInfo::exists(targetDir.filePath(topName))) {
    return topName;
  }
  const QFileInfo fi(topName);
  const QString stem = fi.completeBaseName();
  const QString ext = fi.suffix();
  for (int i = 1; i < 10000; ++i) {
    const QString candidate = ext.isEmpty()
        ? QStringLiteral("%1 (%2)").arg(topName).arg(i)
        : QStringLiteral("%1 (%2).%3").arg(stem).arg(i).arg(ext);
    if (!QFileInfo::exists(targetDir.filePath(candidate))) {
      return candidate;
    }
  }
  return QStringLiteral("%1_%2").arg(topName, generateRandomHexToken(4));
}

struct SpeedEstimator
{
  QElapsedTimer timer;
  qint64 lastUpdateMs = 0;
  uint64_t lastBytes = 0;
  double smoothedBps = 0.0;

  void start()
  {
    timer.start();
    lastUpdateMs = 0;
    lastBytes = 0;
    smoothedBps = 0.0;
  }

  bool shouldReport(bool force = false) const
  {
    return force || (timer.elapsed() - lastUpdateMs >= kProgressIntervalMs);
  }

  void sample(uint64_t totalTransferred, uint64_t totalBytes, double &speedOut, int64_t &etaOut)
  {
    const qint64 nowMs = timer.elapsed();
    const qint64 dtMs = nowMs - lastUpdateMs;
    if (dtMs > 0) {
      const uint64_t deltaBytes = (totalTransferred >= lastBytes) ? (totalTransferred - lastBytes) : 0;
      const double instBps = (static_cast<double>(deltaBytes) * 1000.0) / static_cast<double>(dtMs);
      if (smoothedBps <= 0.0) {
        smoothedBps = instBps;
      } else {
        constexpr double kAlpha = 0.25;
        smoothedBps = kAlpha * instBps + (1.0 - kAlpha) * smoothedBps;
      }
      lastUpdateMs = nowMs;
      lastBytes = totalTransferred;
    }

    speedOut = smoothedBps;
    if (smoothedBps > 1.0 && totalBytes >= totalTransferred) {
      const double remaining = static_cast<double>(totalBytes - totalTransferred);
      etaOut = static_cast<int64_t>(remaining / smoothedBps);
    } else if (totalBytes == totalTransferred) {
      etaOut = 0;
    } else {
      etaOut = -1;
    }
  }
};

class DescriptorTcpServer : public QTcpServer
{
public:
  qintptr takePendingDescriptor()
  {
    if (m_pending.isEmpty()) {
      return -1;
    }
    return m_pending.takeFirst();
  }

protected:
  void incomingConnection(qintptr socketDescriptor) override
  {
    m_pending.append(socketDescriptor);
  }

private:
  QList<qintptr> m_pending;
};

} // namespace

FileTransferService &FileTransferService::instance()
{
  static FileTransferService s_instance;
  return s_instance;
}

FileTransferService::FileTransferService() = default;

FileTransferService::~FileTransferService()
{
  m_shuttingDown.store(true);
  cancelTransfer();
  if (m_acceptThread.joinable()) {
    m_acceptThread.join();
  }
  std::vector<WorkerEntry> workersToJoin;
  {
    std::scoped_lock lock(m_mutex);
    workersToJoin.swap(m_workers);
  }
  for (auto &entry : workersToJoin) {
    if (entry.worker.joinable()) {
      entry.worker.join();
    }
  }
}

void FileTransferService::setProgressCallback(ProgressCallback cb)
{
  std::scoped_lock lock(m_mutex);
  m_progressCallback = std::move(cb);
}

QString FileTransferService::defaultStagingRoot()
{
  QString base = QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation);
  if (base.isEmpty()) {
    base = QDir::tempPath() + QStringLiteral("/Deskflow");
  }
  const QString root = QDir(base).filePath(QStringLiteral("FileTransfers"));
  QDir().mkpath(root);
  return root;
}

void FileTransferService::pruneOldStagingDirs(int maxAgeHours)
{
  const QDir root(defaultStagingRoot());
  const QDateTime cutoff = QDateTime::currentDateTimeUtc().addSecs(-static_cast<qint64>(maxAgeHours) * 3600);
  const auto entries = root.entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot);
  for (const auto &info : entries) {
    if (info.lastModified().toUTC() < cutoff) {
      QDir(info.absoluteFilePath()).removeRecursively();
    }
  }
}

uint16_t FileTransferService::ensureListening()
{
  if (const uint16_t existing = m_listenPort.load(); existing != 0) {
    return existing;
  }

  std::unique_lock lock(m_mutex);
  if (const uint16_t existing = m_listenPort.load(); existing != 0) {
    return existing;
  }

  if (!m_acceptRunning.load()) {
    m_acceptRunning.store(true);
    m_acceptThread = std::thread([this]() { acceptLoop(); });
  }
  lock.unlock();

  // Wait briefly for the accept thread to bind the TCP socket.
  QElapsedTimer waitTimer;
  waitTimer.start();
  while (m_listenPort.load() == 0 && waitTimer.elapsed() < 3000 && !m_shuttingDown.load()) {
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  return m_listenPort.load();
}

void FileTransferService::acceptLoop()
{
  DescriptorTcpServer server;
  if (!server.listen(QHostAddress::Any, 0)) {
    LOG_ERR("file transfer server failed to listen: %s", qPrintable(server.errorString()));
    m_acceptRunning.store(false);
    return;
  }

  const uint16_t port = server.serverPort();
  m_listenPort.store(port);
  LOG_INFO("file transfer server listening on port %u", port);

  while (!m_shuttingDown.load()) {
    bool timedOut = false;
    if (server.waitForNewConnection(250, &timedOut)) {
      while (true) {
        const qintptr desc = server.takePendingDescriptor();
        if (desc < 0) {
          break;
        }
        std::scoped_lock lock(m_mutex);
        reapFinishedWorkersLocked();
        WorkerEntry entry;
        auto done = entry.finished;
        entry.worker = std::thread([this, desc, done]() {
          handleIncomingSenderConnection(desc);
          done->store(true);
        });
        m_workers.push_back(std::move(entry));
      }
    }
  }

  server.close();
  m_listenPort.store(0);
  m_acceptRunning.store(false);
}

std::optional<FileOffer> FileTransferService::createOffer(
    const QStringList &localPaths, const QString &mode, const QString &hostHint
)
{
  uint64_t totalFiles = 0;
  uint64_t totalBytes = 0;
  QString displayName;
  QList<FileEntry> entries = scanLocalPaths(localPaths, totalFiles, totalBytes, displayName);
  if (entries.isEmpty()) {
    return std::nullopt;
  }

  const uint16_t port = ensureListening();
  if (port == 0) {
    LOG_ERR("cannot create file offer: file transfer listener not started");
    return std::nullopt;
  }

  FileOffer offer;
  offer.transferId = generateRandomHexToken(16);
  offer.mode = mode;
  offer.hostHint = hostHint;
  offer.port = port;
  offer.token = generateRandomHexToken(32);
  offer.totalFiles = totalFiles;
  offer.totalBytes = totalBytes;
  offer.displayName = displayName;
  offer.entries = std::move(entries);

  {
    std::scoped_lock lock(m_mutex);
    pruneExpiredOffersLocked();
    m_offers[offer.transferId] = ActiveOffer{offer, QDateTime::currentSecsSinceEpoch()};
  }

  LOG_INFO(
      "created file offer id=%s mode=%s files=%llu bytes=%llu port=%u", qPrintable(offer.transferId),
      qPrintable(offer.mode), static_cast<unsigned long long>(offer.totalFiles),
      static_cast<unsigned long long>(offer.totalBytes), offer.port
  );
  return offer;
}

void FileTransferService::pruneExpiredOffersLocked()
{
  const int64_t now = QDateTime::currentSecsSinceEpoch();
  for (auto it = m_offers.begin(); it != m_offers.end();) {
    if (now - it->second.createdEpochSecs > kOfferTtlSeconds) {
      it = m_offers.erase(it);
    } else {
      ++it;
    }
  }
}

void FileTransferService::handleIncomingSenderConnection(qintptr socketDescriptor)
{
  QTcpSocket sock;
  if (!sock.setSocketDescriptor(socketDescriptor)) {
    LOG_WARN("file transfer sender failed to adopt socket descriptor");
    return;
  }
  sock.setSocketOption(QAbstractSocket::LowDelayOption, 1);

  std::atomic<bool> handshakeCancel{false};

  char magic[4] = {};
  uint8_t version = 0;
  QString transferId;
  QString token;

  if (!readExact(sock, magic, 4, handshakeCancel) || std::memcmp(magic, kWireMagic, 4) != 0 ||
      !readU8(sock, version, handshakeCancel) || version != kWireVersion ||
      !readString(sock, transferId, 128, handshakeCancel) || !readString(sock, token, 256, handshakeCancel)) {
    LOG_WARN("file transfer sender received malformed handshake");
    sock.disconnectFromHost();
    return;
  }

  FileOffer offer;
  std::shared_ptr<std::atomic<bool>> cancelFlag;
  {
    std::scoped_lock lock(m_mutex);
    pruneExpiredOffersLocked();
    const auto it = m_offers.find(transferId);
    if (it == m_offers.end() || !constantTimeEquals(it->second.offer.token.toUtf8(), token.toUtf8())) {
      LOG_WARN("file transfer sender rejected unauthorized transfer id=%s", qPrintable(transferId));
      writeU8(sock, kStatusDenied, handshakeCancel);
      flushSocket(sock, handshakeCancel);
      sock.disconnectFromHost();
      return;
    }
    offer = it->second.offer;
    cancelFlag = std::make_shared<std::atomic<bool>>(false);
    m_cancelFlags[transferId] = cancelFlag;
  }

  auto cleanupCancel = [this, &transferId]() {
    std::scoped_lock lock(m_mutex);
    m_cancelFlags.erase(transferId);
  };

  if (!writeU8(sock, kStatusOk, *cancelFlag) ||
      !writeU64(sock, static_cast<uint64_t>(offer.entries.size()), *cancelFlag) ||
      !writeU64(sock, offer.totalBytes, *cancelFlag)) {
    cleanupCancel();
    return;
  }

  FileTransferProgress progress;
  progress.transferId = offer.transferId;
  progress.direction = QStringLiteral("send");
  progress.mode = offer.mode;
  progress.state = QStringLiteral("running");
  progress.displayName = offer.displayName;
  progress.totalFiles = offer.totalFiles;
  progress.totalBytes = offer.totalBytes;

  SpeedEstimator speed;
  speed.start();
  emitProgress(progress);

  QByteArray buffer(static_cast<qsizetype>(kChunkBytes), Qt::Uninitialized);
  bool ok = true;
  QString errorMsg;

  for (const auto &entry : offer.entries) {
    if (cancelFlag->load() || m_shuttingDown.load()) {
      ok = false;
      break;
    }

    progress.currentFile = entry.relativePath;

    if (entry.isDirectory) {
      if (!writeU8(sock, kEntryDir, *cancelFlag) || !writeString(sock, entry.relativePath, *cancelFlag) ||
          !writeU64(sock, static_cast<uint64_t>(entry.mtimeSecs), *cancelFlag) || !writeU64(sock, 0, *cancelFlag)) {
        ok = false;
        errorMsg = QStringLiteral("Network write failed while sending directory metadata");
        break;
      }
      continue;
    }

    QFile file(entry.localPath);
    if (!file.open(QIODevice::ReadOnly)) {
      ok = false;
      errorMsg = QStringLiteral("Cannot open source file: %1").arg(entry.relativePath);
      break;
    }

    const uint64_t actualSize = static_cast<uint64_t>(qMax<qint64>(0, file.size()));
    if (!writeU8(sock, kEntryFile, *cancelFlag) || !writeString(sock, entry.relativePath, *cancelFlag) ||
        !writeU64(sock, static_cast<uint64_t>(entry.mtimeSecs), *cancelFlag) ||
        !writeU64(sock, actualSize, *cancelFlag)) {
      ok = false;
      errorMsg = QStringLiteral("Network write failed while sending file header");
      break;
    }

    uint64_t remaining = actualSize;
    while (remaining > 0) {
      if (cancelFlag->load() || m_shuttingDown.load()) {
        ok = false;
        break;
      }
      const qint64 toRead = static_cast<qint64>(std::min<uint64_t>(remaining, static_cast<uint64_t>(kChunkBytes)));
      const qint64 got = file.read(buffer.data(), toRead);
      if (got <= 0) {
        ok = false;
        errorMsg = QStringLiteral("Read error on file: %1").arg(entry.relativePath);
        break;
      }
      if (!writeAll(sock, buffer.constData(), got, *cancelFlag)) {
        ok = false;
        errorMsg = QStringLiteral("Connection lost while sending: %1").arg(entry.relativePath);
        break;
      }
      remaining -= static_cast<uint64_t>(got);
      progress.bytesTransferred += static_cast<uint64_t>(got);

      if (speed.shouldReport()) {
        speed.sample(progress.bytesTransferred, progress.totalBytes, progress.speedBps, progress.etaSeconds);
        emitProgress(progress);
      }
    }

    if (!ok) {
      break;
    }
    progress.completedFiles++;
    if (speed.shouldReport()) {
      speed.sample(progress.bytesTransferred, progress.totalBytes, progress.speedBps, progress.etaSeconds);
      emitProgress(progress);
    }
  }

  if (ok) {
    ok = writeU8(sock, kStreamEnd, *cancelFlag) && flushSocket(sock, *cancelFlag);
    uint8_t ack = 0;
    if (ok && (!readU8(sock, ack, *cancelFlag) || ack != kFinalAck)) {
      LOG_DEBUG("file transfer sender did not receive final ACK (receiver may have closed early)");
    }
  }

  speed.sample(progress.bytesTransferred, progress.totalBytes, progress.speedBps, progress.etaSeconds);
  if (cancelFlag->load() || m_shuttingDown.load()) {
    progress.state = QStringLiteral("cancelled");
  } else if (ok) {
    progress.state = QStringLiteral("completed");
    progress.etaSeconds = 0;
  } else {
    progress.state = QStringLiteral("error");
    progress.errorMessage = errorMsg.isEmpty() ? QStringLiteral("Transfer failed") : errorMsg;
  }
  emitProgress(progress);

  sock.disconnectFromHost();
  cleanupCancel();
}

bool FileTransferService::startReceive(
    const FileOffer &offer, const QString &peerHost, const QString &targetDir, bool avoidOverwrite,
    ReceiveDoneCallback doneCallback
)
{
  if (peerHost.isEmpty() || offer.port == 0 || offer.transferId.isEmpty() || offer.token.isEmpty()) {
    LOG_WARN("invalid file receive parameters (host=%s, port=%u)", qPrintable(peerHost), offer.port);
    return false;
  }

  QString resolvedDir = targetDir;
  if (resolvedDir.isEmpty()) {
    resolvedDir = QDir(defaultStagingRoot()).filePath(offer.transferId);
  }
  QDir().mkpath(resolvedDir);

  auto cancelFlag = std::make_shared<std::atomic<bool>>(false);
  {
    std::scoped_lock lock(m_mutex);
    reapFinishedWorkersLocked();
    m_cancelFlags[offer.transferId] = cancelFlag;
    WorkerEntry entry;
    auto done = entry.finished;
    entry.worker = std::thread(
        [this, offer, peerHost, resolvedDir, avoidOverwrite, cancelFlag, cb = std::move(doneCallback), done]() mutable {
          runReceiveWorker(
              std::move(offer), std::move(peerHost), std::move(resolvedDir), avoidOverwrite, std::move(cancelFlag),
              std::move(cb)
          );
          done->store(true);
        }
    );
    m_workers.push_back(std::move(entry));
  }
  return true;
}

void FileTransferService::runReceiveWorker(
    FileOffer offer, QString peerHost, QString targetDir, bool avoidOverwrite,
    std::shared_ptr<std::atomic<bool>> cancelFlag, ReceiveDoneCallback doneCallback
)
{
  auto cleanupCancel = [this, &offer]() {
    std::scoped_lock lock(m_mutex);
    m_cancelFlags.erase(offer.transferId);
  };

  FileTransferProgress progress;
  progress.transferId = offer.transferId;
  progress.direction = QStringLiteral("receive");
  progress.mode = offer.mode;
  progress.state = QStringLiteral("running");
  progress.displayName = offer.displayName;
  progress.totalFiles = offer.totalFiles;
  progress.totalBytes = offer.totalBytes;
  progress.targetDir = targetDir;

  SpeedEstimator speed;
  speed.start();
  emitProgress(progress);

  QTcpSocket sock;
  sock.connectToHost(peerHost, offer.port);
  if (!sock.waitForConnected(10000)) {
    const QString err = QStringLiteral("Failed to connect to %1:%2 (%3)")
                            .arg(peerHost)
                            .arg(offer.port)
                            .arg(sock.errorString());
    LOG_ERR("file transfer receive connect error: %s", qPrintable(err));
    progress.state = QStringLiteral("error");
    progress.errorMessage = err;
    emitProgress(progress);
    cleanupCancel();
    if (doneCallback) {
      doneCallback(false, offer.transferId, {}, targetDir, err);
    }
    return;
  }
  sock.setSocketOption(QAbstractSocket::LowDelayOption, 1);

  // Send handshake
  uint8_t status = kStatusDenied;
  uint64_t entryCount = 0;
  uint64_t declaredTotalBytes = 0;
  const bool handshakeOk = writeAll(sock, kWireMagic, 4, *cancelFlag) && writeU8(sock, kWireVersion, *cancelFlag) &&
                           writeString(sock, offer.transferId, *cancelFlag) &&
                           writeString(sock, offer.token, *cancelFlag) && flushSocket(sock, *cancelFlag) &&
                           readU8(sock, status, *cancelFlag) && status == kStatusOk &&
                           readU64(sock, entryCount, *cancelFlag) && readU64(sock, declaredTotalBytes, *cancelFlag);

  if (!handshakeOk) {
    const QString err = QStringLiteral("Transfer authentication failed or offer expired");
    LOG_WARN("file transfer handshake failed for id=%s", qPrintable(offer.transferId));
    progress.state = QStringLiteral("error");
    progress.errorMessage = err;
    emitProgress(progress);
    sock.disconnectFromHost();
    cleanupCancel();
    if (doneCallback) {
      doneCallback(false, offer.transferId, {}, targetDir, err);
    }
    return;
  }

  progress.totalBytes = declaredTotalBytes;

  const QDir baseDir(targetDir);
  const QString canonicalBase = QFileInfo(targetDir).canonicalFilePath();
  std::map<QString, QString> topLevelRemap;
  QStringList savedTopLevelPaths;

  QByteArray buffer(static_cast<qsizetype>(kChunkBytes), Qt::Uninitialized);
  bool ok = true;
  QString errorMsg;
  QString currentPartFile;

  for (uint64_t idx = 0; idx < entryCount; ++idx) {
    if (cancelFlag->load() || m_shuttingDown.load()) {
      ok = false;
      break;
    }

    uint8_t entryType = 0;
    QString rawRelPath;
    uint64_t mtimeRaw = 0;
    uint64_t entrySize = 0;
    if (!readU8(sock, entryType, *cancelFlag) || !readString(sock, rawRelPath, 4096, *cancelFlag) ||
        !readU64(sock, mtimeRaw, *cancelFlag) || !readU64(sock, entrySize, *cancelFlag)) {
      ok = false;
      errorMsg = QStringLiteral("Connection lost while reading file metadata");
      break;
    }

    auto cleanRel = sanitizeRelativePath(rawRelPath);
    if (!cleanRel.has_value()) {
      ok = false;
      errorMsg = QStringLiteral("Rejected unsafe path: %1").arg(rawRelPath);
      break;
    }

    // Apply collision-avoidance remapping on top-level item names if requested.
    QStringList segments = cleanRel->split(QLatin1Char('/'));
    const QString origTop = segments.first();
    auto remapIt = topLevelRemap.find(origTop);
    if (remapIt == topLevelRemap.end()) {
      const QString finalTop = avoidOverwrite ? resolveNonCollidingTopName(baseDir, origTop) : origTop;
      remapIt = topLevelRemap.emplace(origTop, finalTop).first;
      savedTopLevelPaths.append(QDir::toNativeSeparators(baseDir.filePath(finalTop)));
    }
    segments[0] = remapIt->second;
    const QString finalRelPath = segments.join(QLatin1Char('/'));
    const QString finalAbsPath = baseDir.filePath(finalRelPath);

    // Extra defense-in-depth check that destination remains within targetDir.
    if (!canonicalBase.isEmpty()) {
      const QString cleanedAbs = QDir::cleanPath(finalAbsPath);
      const QString cleanedBase = QDir::cleanPath(canonicalBase);
      if (!cleanedAbs.startsWith(cleanedBase + QLatin1Char('/')) && cleanedAbs != cleanedBase) {
        ok = false;
        errorMsg = QStringLiteral("Path escapes target directory");
        break;
      }
    }

    progress.currentFile = finalRelPath;

    if (entryType == kEntryDir) {
      if (!QDir().mkpath(finalAbsPath)) {
        ok = false;
        errorMsg = QStringLiteral("Cannot create directory: %1").arg(finalRelPath);
        break;
      }
      continue;
    }

    if (entryType != kEntryFile) {
      ok = false;
      errorMsg = QStringLiteral("Invalid file entry type");
      break;
    }

    QDir().mkpath(QFileInfo(finalAbsPath).absolutePath());
    currentPartFile = finalAbsPath + QStringLiteral(".deskflow.part");
    QFile outFile(currentPartFile);
    if (!outFile.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
      ok = false;
      errorMsg = QStringLiteral("Cannot write destination file: %1").arg(finalRelPath);
      break;
    }

    uint64_t remaining = entrySize;
    while (remaining > 0) {
      if (cancelFlag->load() || m_shuttingDown.load()) {
        ok = false;
        break;
      }
      const qint64 toRead = static_cast<qint64>(std::min<uint64_t>(remaining, static_cast<uint64_t>(kChunkBytes)));
      if (!readExact(sock, buffer.data(), toRead, *cancelFlag)) {
        ok = false;
        errorMsg = QStringLiteral("Connection lost while receiving: %1").arg(finalRelPath);
        break;
      }
      if (outFile.write(buffer.constData(), toRead) != toRead) {
        ok = false;
        errorMsg = QStringLiteral("Disk write failed (out of space?): %1").arg(finalRelPath);
        break;
      }
      remaining -= static_cast<uint64_t>(toRead);
      progress.bytesTransferred += static_cast<uint64_t>(toRead);

      if (speed.shouldReport()) {
        speed.sample(progress.bytesTransferred, progress.totalBytes, progress.speedBps, progress.etaSeconds);
        emitProgress(progress);
      }
    }

    outFile.flush();
    outFile.close();

    if (!ok) {
      QFile::remove(currentPartFile);
      currentPartFile.clear();
      break;
    }

    if (QFile::exists(finalAbsPath)) {
      QFile::remove(finalAbsPath);
    }
    if (!QFile::rename(currentPartFile, finalAbsPath)) {
      QFile::remove(currentPartFile);
      ok = false;
      errorMsg = QStringLiteral("Failed to finalize file: %1").arg(finalRelPath);
      break;
    }
    currentPartFile.clear();

    if (mtimeRaw > 0) {
      QFile timeSetter(finalAbsPath);
      if (timeSetter.open(QIODevice::ReadWrite)) {
        timeSetter.setFileTime(QDateTime::fromSecsSinceEpoch(static_cast<qint64>(mtimeRaw)), QFileDevice::FileModificationTime);
        timeSetter.close();
      }
    }

    progress.completedFiles++;
    if (speed.shouldReport()) {
      speed.sample(progress.bytesTransferred, progress.totalBytes, progress.speedBps, progress.etaSeconds);
      emitProgress(progress);
    }
  }

  if (ok) {
    uint8_t trailer = 0;
    if (!readU8(sock, trailer, *cancelFlag) || trailer != kStreamEnd) {
      ok = false;
      errorMsg = QStringLiteral("Incomplete file stream");
    } else {
      writeU8(sock, kFinalAck, *cancelFlag);
      flushSocket(sock, *cancelFlag);
    }
  }

  if (!currentPartFile.isEmpty()) {
    QFile::remove(currentPartFile);
  }

  speed.sample(progress.bytesTransferred, progress.totalBytes, progress.speedBps, progress.etaSeconds);
  if (cancelFlag->load() || m_shuttingDown.load()) {
    progress.state = QStringLiteral("cancelled");
  } else if (ok) {
    progress.state = QStringLiteral("completed");
    progress.etaSeconds = 0;
  } else {
    progress.state = QStringLiteral("error");
    progress.errorMessage = errorMsg.isEmpty() ? QStringLiteral("Transfer failed") : errorMsg;
  }
  emitProgress(progress);

  sock.disconnectFromHost();
  cleanupCancel();

  if (doneCallback) {
    doneCallback(
        ok && !cancelFlag->load() && !m_shuttingDown.load(), offer.transferId, savedTopLevelPaths, targetDir,
        progress.errorMessage
    );
  }
}

void FileTransferService::cancelTransfer(const QString &transferId)
{
  std::scoped_lock lock(m_mutex);
  if (transferId.isEmpty()) {
    for (auto &entry : m_cancelFlags) {
      if (entry.second) {
        entry.second->store(true);
      }
    }
  } else if (auto it = m_cancelFlags.find(transferId); it != m_cancelFlags.end() && it->second) {
    it->second->store(true);
  }
}

void FileTransferService::reapFinishedWorkersLocked()
{
  for (auto it = m_workers.begin(); it != m_workers.end();) {
    if (it->finished->load()) {
      if (it->worker.joinable()) {
        it->worker.join();
      }
      it = m_workers.erase(it);
    } else {
      ++it;
    }
  }
}

void FileTransferService::emitProgress(const FileTransferProgress &progress)
{
  ProgressCallback cb;
  {
    std::scoped_lock lock(m_mutex);
    cb = m_progressCallback;
  }
  if (cb) {
    cb(progress);
  }
}

} // namespace deskflow::filetransfer
