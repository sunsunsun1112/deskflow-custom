/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2026 Deskflow Developers
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#pragma once

#include "server/ClientProxy1_8.h"

#include <string>

//! Proxy for client implementing protocol version 1.9 (cross-platform file transfer & drag-and-drop)
class ClientProxy1_9 : public ClientProxy1_8
{
public:
  ClientProxy1_9(const std::string &name, deskflow::IStream *adoptedStream, Server *server, IEventQueue *events);
  ~ClientProxy1_9() override = default;

  void sendFileOffer(const std::string &offerJson) override;
  void sendDragControl(const std::string &dragJson) override;
  bool parseMessage(const uint8_t *code) override;
};
