/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2026 Deskflow Developers
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#include "deskflow/filetransfer/FileTransferTypes.h"

#include <QDateTime>
#include <QDir>
#include <QDirIterator>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRandomGenerator>
#include <QSet>

namespace deskflow::filetransfer {

namespace {

bool isReservedWindowsName(const QString &component)
{
  const QString upper = component.toUpper();
  const int dotIdx = upper.indexOf(QLatin1Char('.'));
  const QString base = (dotIdx >= 0) ? upper.left(dotIdx) : upper;

  static const QSet<QString> reserved = {
      QStringLiteral("CON"),  QStringLiteral("PRN"),  QStringLiteral("AUX"),  QStringLiteral("NUL"),
      QStringLiteral("COM1"), QStringLiteral("COM2"), QStringLiteral("COM3"), QStringLiteral("COM4"),
      QStringLiteral("COM5"), QStringLiteral("COM6"), QStringLiteral("COM7"), QStringLiteral("COM8"),
      QStringLiteral("COM9"), QStringLiteral("LPT1"), QStringLiteral("LPT2"), QStringLiteral("LPT3"),
      QStringLiteral("LPT4"), QStringLiteral("LPT5"), QStringLiteral("LPT6"), QStringLiteral("LPT7"),
      QStringLiteral("LPT8"), QStringLiteral("LPT9"),
  };
  return reserved.contains(base);
}

QString deduplicateTopLevelName(const QString &baseName, QSet<QString> &usedNames)
{
  QString candidate = baseName;
  int suffix = 1;
  while (usedNames.contains(candidate.toLower())) {
    const QFileInfo fi(baseName);
    const QString stem = fi.completeBaseName();
    const QString ext = fi.suffix();
    if (ext.isEmpty()) {
      candidate = QStringLiteral("%1 (%2)").arg(baseName).arg(suffix++);
    } else {
      candidate = QStringLiteral("%1 (%2).%3").arg(stem).arg(suffix++).arg(ext);
    }
  }
  usedNames.insert(candidate.toLower());
  return candidate;
}

} // namespace

QByteArray FileOffer::toJson() const
{
  QJsonObject obj;
  obj.insert(QStringLiteral("id"), transferId);
  obj.insert(QStringLiteral("mode"), mode);
  obj.insert(QStringLiteral("host"), hostHint);
  obj.insert(QStringLiteral("port"), static_cast<int>(port));
  obj.insert(QStringLiteral("token"), token);
  obj.insert(QStringLiteral("totalFiles"), QString::number(totalFiles));
  obj.insert(QStringLiteral("totalBytes"), QString::number(totalBytes));
  obj.insert(QStringLiteral("displayName"), displayName);

  // Include a compact preview list (capped so control-plane metadata stays small even for huge folder trees).
  constexpr qsizetype kMaxPreviewEntries = 32;
  QJsonArray preview;
  const qsizetype count = qMin(entries.size(), kMaxPreviewEntries);
  for (qsizetype i = 0; i < count; ++i) {
    QJsonObject entryObj;
    entryObj.insert(QStringLiteral("p"), entries[i].relativePath);
    entryObj.insert(QStringLiteral("s"), QString::number(entries[i].size));
    entryObj.insert(QStringLiteral("d"), entries[i].isDirectory);
    preview.append(entryObj);
  }
  obj.insert(QStringLiteral("preview"), preview);

  return QJsonDocument(obj).toJson(QJsonDocument::Compact);
}

std::optional<FileOffer> FileOffer::fromJson(const QByteArray &json)
{
  QJsonParseError err{};
  const QJsonDocument doc = QJsonDocument::fromJson(json, &err);
  if (err.error != QJsonParseError::NoError || !doc.isObject()) {
    return std::nullopt;
  }

  const QJsonObject obj = doc.object();
  FileOffer offer;
  offer.transferId = obj.value(QStringLiteral("id")).toString();
  offer.mode = obj.value(QStringLiteral("mode")).toString();
  offer.hostHint = obj.value(QStringLiteral("host")).toString();
  const int portVal = obj.value(QStringLiteral("port")).toInt(-1);
  if (offer.transferId.isEmpty() || portVal <= 0 || portVal > 65535) {
    return std::nullopt;
  }
  offer.port = static_cast<uint16_t>(portVal);
  offer.token = obj.value(QStringLiteral("token")).toString();
  if (offer.token.isEmpty()) {
    return std::nullopt;
  }
  offer.totalFiles = obj.value(QStringLiteral("totalFiles")).toString().toULongLong();
  offer.totalBytes = obj.value(QStringLiteral("totalBytes")).toString().toULongLong();
  offer.displayName = obj.value(QStringLiteral("displayName")).toString();

  const QJsonArray preview = obj.value(QStringLiteral("preview")).toArray();
  for (const auto &val : preview) {
    const QJsonObject e = val.toObject();
    auto cleanPath = sanitizeRelativePath(e.value(QStringLiteral("p")).toString());
    if (!cleanPath.has_value()) {
      continue;
    }
    FileEntry entry;
    entry.relativePath = *cleanPath;
    entry.size = e.value(QStringLiteral("s")).toString().toULongLong();
    entry.isDirectory = e.value(QStringLiteral("d")).toBool();
    offer.entries.append(entry);
  }

  return offer;
}

QByteArray DragControlMessage::toJson() const
{
  QJsonObject obj;
  obj.insert(QStringLiteral("action"), action);
  obj.insert(QStringLiteral("id"), transferId);
  obj.insert(QStringLiteral("name"), displayName);
  obj.insert(QStringLiteral("files"), QString::number(totalFiles));
  obj.insert(QStringLiteral("bytes"), QString::number(totalBytes));
  obj.insert(QStringLiteral("x"), x);
  obj.insert(QStringLiteral("y"), y);
  return QJsonDocument(obj).toJson(QJsonDocument::Compact);
}

std::optional<DragControlMessage> DragControlMessage::fromJson(const QByteArray &json)
{
  QJsonParseError err{};
  const QJsonDocument doc = QJsonDocument::fromJson(json, &err);
  if (err.error != QJsonParseError::NoError || !doc.isObject()) {
    return std::nullopt;
  }
  const QJsonObject obj = doc.object();
  DragControlMessage msg;
  msg.action = obj.value(QStringLiteral("action")).toString();
  msg.transferId = obj.value(QStringLiteral("id")).toString();
  msg.displayName = obj.value(QStringLiteral("name")).toString();
  msg.totalFiles = obj.value(QStringLiteral("files")).toString().toULongLong();
  msg.totalBytes = obj.value(QStringLiteral("bytes")).toString().toULongLong();
  msg.x = obj.value(QStringLiteral("x")).toInt();
  msg.y = obj.value(QStringLiteral("y")).toInt();
  if (msg.action.isEmpty()) {
    return std::nullopt;
  }
  return msg;
}

QString FileTransferProgress::toIpcPayload() const
{
  QJsonObject obj;
  obj.insert(QStringLiteral("id"), transferId);
  obj.insert(QStringLiteral("dir"), direction);
  obj.insert(QStringLiteral("mode"), mode);
  obj.insert(QStringLiteral("state"), state);
  obj.insert(QStringLiteral("name"), displayName);
  obj.insert(QStringLiteral("file"), currentFile);
  obj.insert(QStringLiteral("doneFiles"), QString::number(completedFiles));
  obj.insert(QStringLiteral("totalFiles"), QString::number(totalFiles));
  obj.insert(QStringLiteral("doneBytes"), QString::number(bytesTransferred));
  obj.insert(QStringLiteral("totalBytes"), QString::number(totalBytes));
  obj.insert(QStringLiteral("speed"), speedBps);
  obj.insert(QStringLiteral("eta"), static_cast<qint64>(etaSeconds));
  obj.insert(QStringLiteral("targetDir"), targetDir);
  obj.insert(QStringLiteral("error"), errorMessage);

  const QByteArray compact = QJsonDocument(obj).toJson(QJsonDocument::Compact);
  // Base64Url without '=' avoids any collision with CoreIpc's '=' and '\n' delimiters.
  return QString::fromLatin1(compact.toBase64(QByteArray::Base64UrlEncoding | QByteArray::OmitTrailingEquals));
}

std::optional<FileTransferProgress> FileTransferProgress::fromIpcPayload(const QString &payload)
{
  if (payload.isEmpty()) {
    return std::nullopt;
  }
  const QByteArray raw = QByteArray::fromBase64(payload.toLatin1(), QByteArray::Base64UrlEncoding);
  QJsonParseError err{};
  const QJsonDocument doc = QJsonDocument::fromJson(raw, &err);
  if (err.error != QJsonParseError::NoError || !doc.isObject()) {
    return std::nullopt;
  }

  const QJsonObject obj = doc.object();
  FileTransferProgress p;
  p.transferId = obj.value(QStringLiteral("id")).toString();
  p.direction = obj.value(QStringLiteral("dir")).toString();
  p.mode = obj.value(QStringLiteral("mode")).toString();
  p.state = obj.value(QStringLiteral("state")).toString();
  p.displayName = obj.value(QStringLiteral("name")).toString();
  p.currentFile = obj.value(QStringLiteral("file")).toString();
  p.completedFiles = obj.value(QStringLiteral("doneFiles")).toString().toULongLong();
  p.totalFiles = obj.value(QStringLiteral("totalFiles")).toString().toULongLong();
  p.bytesTransferred = obj.value(QStringLiteral("doneBytes")).toString().toULongLong();
  p.totalBytes = obj.value(QStringLiteral("totalBytes")).toString().toULongLong();
  p.speedBps = obj.value(QStringLiteral("speed")).toDouble(0.0);
  p.etaSeconds = static_cast<int64_t>(obj.value(QStringLiteral("eta")).toInteger(-1));
  p.targetDir = obj.value(QStringLiteral("targetDir")).toString();
  p.errorMessage = obj.value(QStringLiteral("error")).toString();
  return p;
}

std::optional<QString> sanitizeRelativePath(const QString &rawPath)
{
  if (rawPath.isEmpty() || rawPath.contains(QChar(0))) {
    return std::nullopt;
  }

  QString normalized = rawPath;
  normalized.replace(QLatin1Char('\\'), QLatin1Char('/'));

  // Reject absolute paths or Windows drive prefixes (e.g. "C:/foo" or "//server/share").
  if (normalized.startsWith(QLatin1Char('/')) || (normalized.size() >= 2 && normalized[1] == QLatin1Char(':'))) {
    return std::nullopt;
  }

  const QStringList parts = normalized.split(QLatin1Char('/'), Qt::SkipEmptyParts);
  if (parts.isEmpty()) {
    return std::nullopt;
  }

  QStringList cleanParts;
  cleanParts.reserve(parts.size());
  for (const QString &part : parts) {
    if (part == QLatin1String(".") || part == QLatin1String("..")) {
      return std::nullopt;
    }
    if (part.contains(QLatin1Char(':')) || isReservedWindowsName(part)) {
      return std::nullopt;
    }
    cleanParts.append(part);
  }

  return cleanParts.join(QLatin1Char('/'));
}

QList<FileEntry> scanLocalPaths(
    const QStringList &localPaths, uint64_t &totalFilesOut, uint64_t &totalBytesOut, QString &displayNameOut
)
{
  QList<FileEntry> entries;
  totalFilesOut = 0;
  totalBytesOut = 0;
  displayNameOut.clear();

  QSet<QString> usedTopNames;
  QStringList topNames;

  for (const QString &rawPath : localPaths) {
    QFileInfo fi(rawPath);
    if (!fi.exists()) {
      continue;
    }

    QString topName = fi.fileName();
    if (topName.isEmpty()) {
      continue;
    }
    topName = deduplicateTopLevelName(topName, usedTopNames);
    topNames.append(topName);

    if (fi.isDir()) {
      FileEntry dirEntry;
      dirEntry.relativePath = topName;
      dirEntry.localPath = fi.absoluteFilePath();
      dirEntry.isDirectory = true;
      dirEntry.size = 0;
      dirEntry.mtimeSecs = fi.lastModified().toSecsSinceEpoch();
      entries.append(dirEntry);

      const QDir baseDir(fi.absoluteFilePath());
      QDirIterator it(
          fi.absoluteFilePath(), QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden | QDir::System,
          QDirIterator::Subdirectories
      );
      while (it.hasNext()) {
        it.next();
        const QFileInfo childInfo = it.fileInfo();
        if (childInfo.isSymLink()) {
          continue; // Avoid symlink cycles or escaping outside the copied tree
        }
        const QString relFromRoot = baseDir.relativeFilePath(childInfo.absoluteFilePath());
        auto cleanRel = sanitizeRelativePath(topName + QLatin1Char('/') + relFromRoot);
        if (!cleanRel.has_value()) {
          continue;
        }

        FileEntry child;
        child.relativePath = *cleanRel;
        child.localPath = childInfo.absoluteFilePath();
        child.mtimeSecs = childInfo.lastModified().toSecsSinceEpoch();
        if (childInfo.isDir()) {
          child.isDirectory = true;
          child.size = 0;
        } else if (childInfo.isFile()) {
          child.isDirectory = false;
          child.size = static_cast<uint64_t>(qMax<qint64>(0, childInfo.size()));
          totalFilesOut++;
          totalBytesOut += child.size;
        } else {
          continue;
        }
        entries.append(child);
      }
    } else if (fi.isFile()) {
      FileEntry fileEntry;
      fileEntry.relativePath = topName;
      fileEntry.localPath = fi.absoluteFilePath();
      fileEntry.isDirectory = false;
      fileEntry.size = static_cast<uint64_t>(qMax<qint64>(0, fi.size()));
      fileEntry.mtimeSecs = fi.lastModified().toSecsSinceEpoch();
      totalFilesOut++;
      totalBytesOut += fileEntry.size;
      entries.append(fileEntry);
    }
  }

  if (topNames.size() == 1) {
    displayNameOut = topNames.first();
  } else if (topNames.size() > 1) {
    displayNameOut = QStringLiteral("%1 (+%2)").arg(topNames.first()).arg(topNames.size() - 1);
  }

  return entries;
}

QString generateRandomHexToken(int byteCount)
{
  QByteArray raw(byteCount, Qt::Uninitialized);
  auto *rng = QRandomGenerator::system();
  for (int i = 0; i < byteCount; i += 4) {
    const quint32 val = rng->generate();
    const int remain = qMin(4, byteCount - i);
    for (int b = 0; b < remain; ++b) {
      raw[i + b] = static_cast<char>((val >> (b * 8)) & 0xFF);
    }
  }
  return QString::fromLatin1(raw.toHex());
}

QString formatByteSize(uint64_t bytes)
{
  static constexpr const char *kUnits[] = {"B", "KB", "MB", "GB", "TB"};
  double value = static_cast<double>(bytes);
  int unitIdx = 0;
  while (value >= 1024.0 && unitIdx < 4) {
    value /= 1024.0;
    ++unitIdx;
  }
  if (unitIdx == 0) {
    return QStringLiteral("%1 B").arg(bytes);
  }
  return QStringLiteral("%1 %2").arg(value, 0, 'f', value >= 100.0 ? 1 : 2).arg(QLatin1String(kUnits[unitIdx]));
}

QString formatDurationSeconds(int64_t seconds)
{
  if (seconds < 0) {
    return QStringLiteral("--");
  }
  if (seconds < 60) {
    return QStringLiteral("%1s").arg(seconds);
  }
  const int64_t mins = seconds / 60;
  const int64_t secs = seconds % 60;
  if (mins < 60) {
    return QStringLiteral("%1m %2s").arg(mins).arg(secs);
  }
  const int64_t hours = mins / 60;
  const int64_t remMins = mins % 60;
  return QStringLiteral("%1h %2m").arg(hours).arg(remMins);
}

} // namespace deskflow::filetransfer
