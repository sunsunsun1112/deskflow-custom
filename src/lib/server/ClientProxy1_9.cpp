/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2026 Deskflow Developers
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#include "server/ClientProxy1_9.h"

#include "base/Log.h"
#include "deskflow/ProtocolTypes.h"
#include "deskflow/ProtocolUtil.h"
#include "server/Server.h"

#include <cstring>

ClientProxy1_9::ClientProxy1_9(
    const std::string &name, deskflow::IStream *adoptedStream, Server *server, IEventQueue *events
)
    : ClientProxy1_8(name, adoptedStream, server, events)
{
}

void ClientProxy1_9::sendFileOffer(const std::string &offerJson)
{
  LOG_DEBUG("send file offer to \"%s\" (%zu bytes)", getName().c_str(), offerJson.size());
  ProtocolUtil::writef(getStream(), kMsgDFileOffer, &offerJson);
}

void ClientProxy1_9::sendDragControl(const std::string &dragJson)
{
  LOG_VERBOSE("send drag control to \"%s\" (%zu bytes)", getName().c_str(), dragJson.size());
  ProtocolUtil::writef(getStream(), kMsgDDragControl, &dragJson);
}

bool ClientProxy1_9::parseMessage(const uint8_t *code)
{
  if (memcmp(code, kMsgDFileOffer, 4) == 0) {
    std::string offerJson;
    if (ProtocolUtil::readf(getStream(), kMsgDFileOffer + 4, &offerJson)) {
      getServer()->onFileOfferReceived(this, offerJson);
    }
    return true;
  }
  if (memcmp(code, kMsgDDragControl, 4) == 0) {
    std::string dragJson;
    if (ProtocolUtil::readf(getStream(), kMsgDDragControl + 4, &dragJson)) {
      getServer()->onDragControlReceived(this, dragJson);
    }
    return true;
  }
  return ClientProxy1_8::parseMessage(code);
}
