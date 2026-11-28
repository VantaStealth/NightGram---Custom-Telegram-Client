#include "nightgram/ui/nightgram_context_menu.h"

#include "data/data_document.h"
#include "data/data_media_types.h"
#include "data/data_peer.h"
#include "data/data_user.h"
#include "history/history.h"
#include "history/history_item.h"
#include "nightgram/automator/automator_engine.h"
#include "nightgram/features/contact_cleanup.h"
#include "nightgram/nightgram_settings.h"
#include "nightgram/transfer/bundle_protocol.h"
#include "nightgram/transfer/transfer_manager.h"
#include "styles/style_menu_icons.h"
#include "ui/widgets/popup_menu.h"
#include "window/window_session_controller.h"

namespace NightGram::Ui {

void AddMessageActions(
		not_null<::Ui::PopupMenu*> menu,
		HistoryItem *item,
		Window::SessionController *controller) {
	if (!item) {
		return;
	}

	if (item->isContactSignUp()
		&& Settings::Instance().contactSignupDeleteAction()) {
		if (const auto user = item->history()->peer->asUser()) {
			menu->addAction(
				u"Delete Chat & Contact"_q,
				[user] {
					DeleteChatAndContact(user);
				},
				&st::menuIconDelete);
		}
	}

	for (const auto &extAction : Automator::Engine::Instance().messageMenuActions()) {
		const auto id = extAction.id;
		menu->addAction(
			extAction.label,
			[id, item] {
				Automator::Engine::Instance().triggerMessageMenuAction(id, item);
			},
			&st::menuIconPremium);
	}

	const auto media = item->media();
	const auto doc = media ? media->document() : nullptr;
	if (!doc) {
		return;
	}

	auto &mgr = Transfer::TransferManager::Instance();
	if (const auto manifest = Transfer::ParseBundleManifestItem(item)) {
		const auto isFolder = (manifest->kind == Transfer::BundleKind::Folder);
		const auto bundleId = manifest->bundleId;
		const auto history = item->history();

		if (mgr.isBundleTransferActive(bundleId)) {
			menu->addAction(
				u"Pause Transfer (Save Checkpoint)"_q,
				[=, &mgr] {
					mgr.pauseTransfer(bundleId);
				},
				&st::menuIconCancel);
		} else if (mgr.isBundleTransferPaused(bundleId)) {
			menu->addAction(
				u"Resume Transfer from Checkpoint"_q,
				[=, &mgr] {
					mgr.resumeTransfer(bundleId);
				},
				&st::menuIconDownload);
			menu->addAction(
				u"Discard Saved Checkpoint"_q,
				[=, &mgr] {
					mgr.discardTransfer(bundleId);
				},
				&st::menuIconDelete);
		} else {
			menu->addAction(
				isFolder
					? u"Download & Extract Folder"_q
					: u"Download & Reassemble"_q,
				[=, &mgr] {
					mgr.downloadAndReassembleBundle(controller, item, false);
				},
				&st::menuIconDownload);

			menu->addAction(
				isFolder
					? u"Extract Folder As..."_q
					: u"Download & Reassemble As..."_q,
				[=, &mgr] {
					mgr.downloadAndReassembleBundle(controller, item, true);
				},
				&st::menuIconShowInFolder);
		}

		const auto expanded = mgr.isBundleExpanded(bundleId);
		menu->addAction(
			expanded ? u"Collapse Bundle Parts"_q : u"Show All Bundle Parts"_q,
			[=, &mgr] {
				mgr.setBundleExpanded(history, bundleId, !expanded);
			},
			&st::menuIconShowAll);

		if (controller) {
			menu->addAction(
				u"Bundle Details"_q,
				[=, &mgr] {
					mgr.showBundleInfo(controller, item);
				},
				&st::menuIconInfo);
		}

		menu->addAction(
			u"Delete Entire Bundle"_q,
			[=, &mgr] {
				mgr.deleteEntireBundle(item, true);
			},
			&st::menuIconDelete);
		return;
	}

	const auto fileName = doc->filename();
	if (Transfer::IsNightGramFolderFilename(fileName)
		|| fileName.endsWith(u".zip"_q, Qt::CaseInsensitive)) {
		menu->addAction(
			u"Download & Extract as Folder"_q,
			[=, &mgr] {
				mgr.extractZipAsFolder(controller, doc, item, false);
			},
			&st::menuIconShowInFolder);

		if (controller) {
			menu->addAction(
				u"Extract Folder As..."_q,
				[=, &mgr] {
					mgr.extractZipAsFolder(controller, doc, item, true);
				},
				&st::menuIconDownload);
		}
	}
}

void AddPeerActions(
		not_null<PeerData*> peer,
		const ::Ui::Menu::MenuCallback &addAction) {
	auto &settings = Settings::Instance();

	if (settings.contactSignupDeleteAction() && IsContactSignUpChat(peer)) {
		if (const auto user = peer->asUser()) {
			addAction({
				.text = u"Delete Chat & Contact"_q,
				.handler = [user] {
					DeleteChatAndContact(user);
				},
				.icon = &st::menuIconDelete,
				.isAttention = true,
			});
		}
	}

	if (settings.autoCollapseInactiveChats() && !peer->isSelf()) {
		const auto peerIdVal = peer->id.value;
		const auto exempt = settings.isInactiveChatExempt(peerIdVal);
		addAction({
			.text = exempt
				? u"Allow Auto-Collapse When Inactive"_q
				: u"Never Auto-Collapse (Keep in Chat Bar)"_q,
			.handler = [peerIdVal, exempt] {
				Settings::Instance().setInactiveChatExempt(peerIdVal, !exempt);
			},
			.icon = exempt ? &st::menuIconArchive : &st::menuIconPin,
		});
	}

	for (const auto &extAction : Automator::Engine::Instance().chatMenuActions()) {
		const auto id = extAction.id;
		addAction({
			.text = extAction.label,
			.handler = [id, peer] {
				Automator::Engine::Instance().triggerChatMenuAction(id, peer);
			},
			.icon = &st::menuIconPremium,
		});
	}
}

} // namespace NightGram::Ui
