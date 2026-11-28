#pragma once

#include "base/basic_types.h"
#include "data/data_peer_id.h"

class HistoryItem;
class PeerData;
class UserData;

namespace Main {
class Session;
} // namespace Main

namespace NightGram {

[[nodiscard]] bool IsContactSignUpChat(not_null<PeerData*> peer);
void DeleteChatAndContact(not_null<UserData*> user);
void DeleteChatAndContactByIds(uint64 sessionUniqueId, PeerId peerId);

} // namespace NightGram
