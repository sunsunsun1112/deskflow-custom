/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2026 Deskflow Developers
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#include "deskflow/filetransfer/IPlatformFileBridge.h"

#if defined(Q_OS_WIN)
#include "deskflow/filetransfer/MSWindowsFileBridge.h"
#endif

#include <QAbstractSocket>
#include <QNetworkInterface>
#include <QRegularExpression>

namespace deskflow::filetransfer {

namespace {

bool isVirtualOrProxyInterface(const QString &interfaceName)
{
  static const auto virtualRegEx = QRegularExpression(
      QStringLiteral(
          "(^vboxnet|^vmnet|^docker|^virbr|^veth|^br\\-|^tun|^utun|^awdl|^p2p|^llw|^anpi|^tap|^vEth|"
          "clash|mihomo|wintun|sing-?box|wireguard|^wg\\d|cokecloud|^nano([\\s\\-_]|$)|nano.?tun|"
          "v2ray|xray|flclash|nekoray|tailscale|zerotier|openvpn|nordlynx|mullvad|cloudflarewarp)"
      ),
      QRegularExpression::CaseInsensitiveOption
  );
  return virtualRegEx.match(interfaceName).hasMatch();
}

#if !defined(Q_OS_WIN)
class NullPlatformFileBridge final : public IPlatformFileBridge
{
public:
  QStringList getClipboardFiles() override
  {
    return {};
  }
  bool setClipboardFiles(const QStringList &) override
  {
    return false;
  }
  bool probeActiveFileDrag(int32_t, int32_t, QStringList &) override
  {
    return false;
  }
  void cancelLocalDrag() override
  {
  }
  void showDragOverlay(const QString &, int32_t, int32_t) override
  {
  }
  void updateDragOverlay(int32_t, int32_t) override
  {
  }
  void hideDragOverlay() override
  {
  }
  DropTargetInfo resolveDropTarget(int32_t x, int32_t y) override
  {
    DropTargetInfo info;
    info.kind = DropTargetInfo::Kind::Application;
    info.dropX = x;
    info.dropY = y;
    return info;
  }
  bool deliverDroppedFilesToApp(const QStringList &, int32_t, int32_t) override
  {
    return false;
  }
  void triggerSyntheticPaste() override
  {
  }
};
#endif

} // namespace

std::unique_ptr<IPlatformFileBridge> createPlatformFileBridge()
{
#if defined(Q_OS_WIN)
  return std::make_unique<MSWindowsFileBridge>();
#else
  return std::make_unique<NullPlatformFileBridge>();
#endif
}

QString detectPreferredLanAddress()
{
  QString fallback;
  const auto interfaces = QNetworkInterface::allInterfaces();
  for (const auto &iface : interfaces) {
    if (!(iface.flags() & QNetworkInterface::IsUp) || !(iface.flags() & QNetworkInterface::IsRunning) ||
        (iface.flags() & QNetworkInterface::IsLoopBack)) {
      continue;
    }

    const bool isVirtual = (iface.flags() & QNetworkInterface::IsPointToPoint) ||
                           (iface.type() == QNetworkInterface::Virtual) ||
                           isVirtualOrProxyInterface(iface.humanReadableName()) ||
                           isVirtualOrProxyInterface(iface.name());

    for (const auto &entry : iface.addressEntries()) {
      const QHostAddress ip = entry.ip();
      if (ip.protocol() != QAbstractSocket::IPv4Protocol || ip.isLoopback() || ip.isLinkLocal()) {
        continue;
      }
      // Avoid Clash/Mihomo Fake-IP range 198.18.0.0/15
      const quint32 ipv4 = ip.toIPv4Address();
      if ((ipv4 & 0xFFFE0000u) == 0xC6120000u) {
        continue;
      }
      if (!isVirtual) {
        return ip.toString();
      }
      if (fallback.isEmpty()) {
        fallback = ip.toString();
      }
    }
  }
  return fallback;
}

} // namespace deskflow::filetransfer
