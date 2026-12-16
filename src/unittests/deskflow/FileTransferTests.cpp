/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2026 Deskflow Developers
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#include "base/Log.h"
#include "deskflow/filetransfer/FileTransferService.h"
#include "deskflow/filetransfer/FileTransferTypes.h"

#include <QDir>
#include <QFile>
#include <QTemporaryDir>
#include <QtTest>

#include <condition_variable>
#include <mutex>

using namespace deskflow::filetransfer;

class FileTransferTests : public QObject
{
  Q_OBJECT

private Q_SLOTS:
  void initTestCase();
  void sanitizeRelativePathAcceptsSafePaths();
  void sanitizeRelativePathRejectsUnsafePaths();
  void fileOfferJsonRoundTripLargeSizes();
  void progressIpcPayloadHasNoDelimiters();
  void endToEndDirectoryTransfer();

private:
  Log m_log;
};

void FileTransferTests::initTestCase()
{
  m_log.setFilter(LogLevel::Level::Info);
}

void FileTransferTests::sanitizeRelativePathAcceptsSafePaths()
{
  QCOMPARE(sanitizeRelativePath(QStringLiteral("report.pdf")).value_or(QString()), QStringLiteral("report.pdf"));
  QCOMPARE(
      sanitizeRelativePath(QStringLiteral("folder\\sub/file.txt")).value_or(QString()),
      QStringLiteral("folder/sub/file.txt")
  );
  QCOMPARE(
      sanitizeRelativePath(QStringLiteral("中文目录/测试文件 (1).zip")).value_or(QString()),
      QStringLiteral("中文目录/测试文件 (1).zip")
  );
}

void FileTransferTests::sanitizeRelativePathRejectsUnsafePaths()
{
  QVERIFY(!sanitizeRelativePath(QString()).has_value());
  QVERIFY(!sanitizeRelativePath(QStringLiteral("../secret.txt")).has_value());
  QVERIFY(!sanitizeRelativePath(QStringLiteral("a/../../etc/passwd")).has_value());
  QVERIFY(!sanitizeRelativePath(QStringLiteral("/etc/passwd")).has_value());
  QVERIFY(!sanitizeRelativePath(QStringLiteral("C:\\Windows\\System32\\cmd.exe")).has_value());
  QVERIFY(!sanitizeRelativePath(QStringLiteral("C:/foo/bar")).has_value());
  QVERIFY(!sanitizeRelativePath(QStringLiteral("folder/CON.txt")).has_value());
  QVERIFY(!sanitizeRelativePath(QStringLiteral("NUL")).has_value());
}

void FileTransferTests::fileOfferJsonRoundTripLargeSizes()
{
  FileOffer orig;
  orig.transferId = QStringLiteral("0123456789abcdef0123456789abcdef");
  orig.mode = QStringLiteral("clipboard");
  orig.hostHint = QStringLiteral("192.168.1.50");
  orig.port = 45123;
  orig.token = QStringLiteral("abcdef0123456789");
  orig.totalFiles = 42;
  // Exceeds 32-bit unsigned max to verify unlimited 64-bit file sizes
  orig.totalBytes = 12ULL * 1024ULL * 1024ULL * 1024ULL;
  orig.displayName = QStringLiteral("big_archive.tar");

  const QByteArray json = orig.toJson();
  const auto parsed = FileOffer::fromJson(json);
  QVERIFY(parsed.has_value());
  QCOMPARE(parsed->transferId, orig.transferId);
  QCOMPARE(parsed->mode, orig.mode);
  QCOMPARE(parsed->hostHint, orig.hostHint);
  QCOMPARE(parsed->port, orig.port);
  QCOMPARE(parsed->token, orig.token);
  QCOMPARE(parsed->totalFiles, orig.totalFiles);
  QCOMPARE(parsed->totalBytes, orig.totalBytes);
  QCOMPARE(parsed->displayName, orig.displayName);
}

void FileTransferTests::progressIpcPayloadHasNoDelimiters()
{
  FileTransferProgress p;
  p.transferId = QStringLiteral("abc123");
  p.direction = QStringLiteral("receive");
  p.mode = QStringLiteral("dragdrop");
  p.state = QStringLiteral("running");
  p.displayName = QStringLiteral("a=b\nc.bin");
  p.currentFile = QStringLiteral("dir/a=b.bin");
  p.completedFiles = 2;
  p.totalFiles = 5;
  p.bytesTransferred = 5ULL * 1024ULL * 1024ULL * 1024ULL;
  p.totalBytes = 10ULL * 1024ULL * 1024ULL * 1024ULL;
  p.speedBps = 95.5 * 1024.0 * 1024.0;
  p.etaSeconds = 53;
  p.targetDir = QStringLiteral("C:/Users/Test/Desktop");

  const QString payload = p.toIpcPayload();
  QVERIFY(!payload.contains(QLatin1Char('=')));
  QVERIFY(!payload.contains(QLatin1Char('\n')));

  const auto decoded = FileTransferProgress::fromIpcPayload(payload);
  QVERIFY(decoded.has_value());
  QCOMPARE(decoded->transferId, p.transferId);
  QCOMPARE(decoded->displayName, p.displayName);
  QCOMPARE(decoded->bytesTransferred, p.bytesTransferred);
  QCOMPARE(decoded->totalBytes, p.totalBytes);
  QCOMPARE(decoded->etaSeconds, p.etaSeconds);
  QCOMPARE(decoded->targetDir, p.targetDir);
}

void FileTransferTests::endToEndDirectoryTransfer()
{
  QTemporaryDir srcTmp;
  QTemporaryDir dstTmp;
  QVERIFY(srcTmp.isValid());
  QVERIFY(dstTmp.isValid());

  // Build nested source tree with a binary file + empty directory
  const QString rootFolder = QDir(srcTmp.path()).filePath(QStringLiteral("Project"));
  QVERIFY(QDir().mkpath(QDir(rootFolder).filePath(QStringLiteral("sub/empty_dir"))));

  const QString srcFilePath = QDir(rootFolder).filePath(QStringLiteral("sub/data.bin"));
  QByteArray expectedData(600 * 1024, '\0');
  for (qsizetype i = 0; i < expectedData.size(); ++i) {
    expectedData[i] = static_cast<char>((i * 31) & 0xFF);
  }
  {
    QFile f(srcFilePath);
    QVERIFY(f.open(QIODevice::WriteOnly));
    QCOMPARE(f.write(expectedData), expectedData.size());
  }

  FileTransferService svc;
  auto offer = svc.createOffer({rootFolder}, QStringLiteral("dragdrop"), QStringLiteral("127.0.0.1"));
  QVERIFY(offer.has_value());
  QCOMPARE(offer->totalFiles, 1ULL);
  QCOMPARE(offer->totalBytes, static_cast<uint64_t>(expectedData.size()));

  std::mutex mtx;
  std::condition_variable cv;
  bool finished = false;
  bool success = false;
  QStringList savedTop;

  QVERIFY(svc.startReceive(
      *offer, QStringLiteral("127.0.0.1"), dstTmp.path(), true,
      [&](bool ok, const QString &, const QStringList &paths, const QString &, const QString &) {
        std::scoped_lock lock(mtx);
        success = ok;
        savedTop = paths;
        finished = true;
        cv.notify_all();
      }
  ));

  {
    std::unique_lock lock(mtx);
    QVERIFY(cv.wait_for(lock, std::chrono::seconds(15), [&]() { return finished; }));
  }

  QVERIFY(success);
  QCOMPARE(savedTop.size(), 1);
  QVERIFY(QDir(QDir(dstTmp.path()).filePath(QStringLiteral("Project/sub/empty_dir"))).exists());

  QFile dstFile(QDir(dstTmp.path()).filePath(QStringLiteral("Project/sub/data.bin")));
  QVERIFY(dstFile.open(QIODevice::ReadOnly));
  QCOMPARE(dstFile.readAll(), expectedData);
}

QTEST_MAIN(FileTransferTests)
#include "FileTransferTests.moc"
