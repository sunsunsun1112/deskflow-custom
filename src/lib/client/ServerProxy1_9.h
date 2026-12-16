/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2026 Deskflow Developers
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#pragma once

#include "client/ServerProxy1_8.h"

#include <string>

//! Proxy for server implementing protocol version 1.9 (cross-platform file transfer & drag-and-drop)
class ServerProxy1_9 : public ServerProxy1_8
{
public:
  ServerProxy1_9(Client *client, deskflow::IStream *stream, IEventQueue *events);
  ~ServerProxy1_9() override = default;

  void sendFileOffer(const std::string &offerJson) override;
  void sendDragControl(const std::string &dragJson) override;

protected:
  ConnectionResult parseMessage(const uint8_t *code) override;
};
