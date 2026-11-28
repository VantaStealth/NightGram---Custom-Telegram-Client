#include "nightgram/features/contact_cleanup.h"

#include "apiwrap.h"
#include "core/application.h"
#include "data/data_histories.h"
#include "data/data_session.h"
#include "data/data_user.h"
#include "history/history.h"
#include "history/history_item.h"
#include "main/main_account.h"
#include "main/main_domain.h"
#include "main/main_session.h"
#include "ui/toast/toast.h"
#include "window/notifications_manager.h"
#include "window/window_controller.h"
#include "window/window_session_controller.h"

namespace NightGram {

bool IsContactSignUpChat(not_null<PeerData*> peer) {
	const auto user = peer->asUser();
	if (!user || user->isSelf() || user->isBot()) {
		return false;
	}
	const auto history = peer->owner().historyLoaded(peer);
	if (!history) {
		return false;
	}
	if (const auto last = history->lastMessage()) {
		if (last->isContactSignUp()) {
			return true;
		}
	}
	if (const auto chatLast = history->chatListMessage()) {
		if (chatLast->isContactSignUp()) {
			return true;
		}
	}
	return false;
}

void DeleteChatAndContact(not_null<UserData*> user) {
	const auto session = &user->session();
	const auto history = user->owner().history(user);
	const auto displayName = user->name();

	Core::App().notifications().clearFromHistory(history);

	session->api().request(MTPcontacts_DeleteContacts(
		MTP_vector<MTPInputUser>(1, user->inputUser())
	)).done([=](const MTPUpdates &result) {
		session->api().applyUpdates(result);
	}).send();

	session->api().deleteConversation(user, true);

	if (const auto window = Core::App().activeWindow()) {
		if (const auto sc = window->sessionController()) {
			if (sc->activeChatCurrent().history() == history) {
				sc->showBackFromStack();
			}
			sc->showToast(
				u"NightGram: Deleted chat & contact \"%1\" ✓"_q.arg(displayName));
			return;
		}
	}
	Ui::Toast::Show(
		u"NightGram: Deleted chat & contact \"%1\" ✓"_q.arg(displayName));
}

void DeleteChatAndContactByIds(uint64 sessionUniqueId, PeerId peerId) {
	if (!Core::IsAppLaunched() || !Core::App().domain().started()) {
		return;
	}
	for (const auto &[index, account] : Core::App().domain().accounts()) {
		if (const auto session = account->maybeSession()) {
			if (session->uniqueId() == sessionUniqueId) {
				if (const auto peer = session->data().peerLoaded(peerId)) {
					if (const auto user = peer->asUser()) {
						DeleteChatAndContact(user);
					}
				}
				return;
			}
		}
	}
}

} // namespace NightGram
