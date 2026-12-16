/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2026 Deskflow Developers
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#include "client/ServerProxy1_9.h"

#include "base/Log.h"
#include "client/Client.h"
#include "deskflow/ProtocolTypes.h"
#include "deskflow/ProtocolUtil.h"

#include <cstring>

ServerProxy1_9::ServerProxy1_9(Client *client, deskflow::IStream *stream, IEventQueue *events)
    : ServerProxy1_8(client, stream, events)
{
}

void ServerProxy1_9::sendFileOffer(const std::string &offerJson)
{
  LOG_DEBUG("send file offer to server (%zu bytes)", offerJson.size());
  ProtocolUtil::writef(getStream(), kMsgDFileOffer, &offerJson);
}

void ServerProxy1_9::sendDragControl(const std::string &dragJson)
{
  LOG_VERBOSE("send drag control to server (%zu bytes)", dragJson.size());
  ProtocolUtil::writef(getStream(), kMsgDDragControl, &dragJson);
}

ServerProxy::ConnectionResult ServerProxy1_9::parseMessage(const uint8_t *code)
{
  if (memcmp(code, kMsgDFileOffer, 4) == 0) {
    std::string offerJson;
    if (ProtocolUtil::readf(getStream(), kMsgDFileOffer + 4, &offerJson)) {
      getClient()->onFileOfferReceived(offerJson);
    }
    return ConnectionResult::Okay;
  }
  if (memcmp(code, kMsgDDragControl, 4) == 0) {
    std::string dragJson;
    if (ProtocolUtil::readf(getStream(), kMsgDDragControl + 4, &dragJson)) {
      getClient()->onDragControlReceived(dragJson);
    }
    return ConnectionResult::Okay;
  }
  return ServerProxy1_8::parseMessage(code);
}
