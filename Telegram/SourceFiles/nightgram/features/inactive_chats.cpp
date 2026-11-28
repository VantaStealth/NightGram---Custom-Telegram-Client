#include "nightgram/features/inactive_chats.h"

#include "base/unixtime.h"
#include "data/data_peer.h"
#include "data/data_user.h"
#include "dialogs/dialogs_entry.h"
#include "dialogs/dialogs_row.h"
#include "history/history.h"
#include "history/history_item.h"
#include "nightgram/nightgram_settings.h"

namespace NightGram {

bool IsDialogRowInactive(not_null<Dialogs::Row*> row, FilterId filterId) {
	const auto &settings = Settings::Instance();
	if (!settings.autoCollapseInactiveChats()) {
		return false;
	}
	const auto entry = row->entry();
	if (entry->fixedOnTopIndex() != 0 || entry->isPinnedDialog(filterId)) {
		return false;
	}
	const auto history = row->history();
	if (!history) {
		return false;
	}
	const auto peer = history->peer;
	if (peer->isSelf() || settings.isInactiveChatExempt(peer->id.value)) {
		return false;
	}
	if (history->unreadCount() > 0 || history->unreadMark()) {
		return false;
	}
	const auto lastItem = history->chatListMessage()
		? history->chatListMessage()
		: history->lastMessage();
	if (!lastItem) {
		return false;
	}
	const auto lastDate = lastItem->date();
	if (lastDate <= 0) {
		return false;
	}
	const auto now = base::unixtime::now();
	if (now <= lastDate) {
		return false;
	}
	const auto isBot = peer->isUser() && peer->asUser()->isBot();
	const auto thresholdDays = isBot
		? settings.inactiveBotDays()
		: settings.inactiveChatDays();
	const auto thresholdSecs = int64(thresholdDays) * 24 * 60 * 60;
	return int64(now - lastDate) >= thresholdSecs;
}

} // namespace NightGram
