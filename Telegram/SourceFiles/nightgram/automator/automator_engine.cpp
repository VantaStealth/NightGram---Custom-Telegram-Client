#include "nightgram/automator/automator_engine.h"

#include "api/api_editing.h"
#include "api/api_sending.h"
#include "apiwrap.h"
#include "ayu/ayu_settings.h"
#include "ayu/libs/json.hpp"
#include "ayu/utils/telegram_helpers.h"
#include "base/random.h"
#include "base/unixtime.h"
#include "core/application.h"
#include "data/data_channel.h"
#include "data/data_chat.h"
#include "data/data_document.h"
#include "data/data_drafts.h"
#include "data/data_histories.h"
#include "data/data_media_types.h"
#include "data/data_message_reaction_id.h"
#include "data/data_peer.h"
#include "data/data_session.h"
#include "data/data_user.h"
#include "data/notify/data_notify_settings.h"
#include "data/stickers/data_stickers.h"
#include "history/history.h"
#include "history/history_item.h"
#include "history/view/history_view_element.h"
#include "main/main_account.h"
#include "main/main_app_config.h"
#include "main/main_domain.h"
#include "main/main_session.h"
#include "mainwindow.h"
#include "nightgram/automator/script_templates.h"
#include "nightgram/libs/quickjs/quickjs.h"
#include "nightgram/nightgram_settings.h"
#include "nightgram/transfer/transfer_manager.h"
#include "storage/localimageloader.h"
#include "storage/storage_media_prepare.h"
#include "styles/style_boxes.h"
#include "ui/chat/attach/attach_prepare.h"
#include "ui/style/style_core_palette.h"
#include "ui/toast/toast.h"
#include "window/themes/window_theme.h"
#include "window/window_controller.h"
#include "window/window_session_controller.h"

#include <QtCore/QDateTime>
#include <QtCore/QDir>
#include <QtCore/QFile>
#include <QtCore/QFileInfo>
#include <QtCore/QRegularExpression>
#include <QtGui/QColor>
#include <QtWidgets/QApplication>
#include <QtWidgets/QWidget>
#include <algorithm>
#include <cstdlib>
#include <cstring>

namespace NightGram::Automator {

struct Engine::CommandEntry {
	JSValue fn = JS_UNDEFINED;
};

struct Engine::MessageHandlerEntry {
	JSValue fn = JS_UNDEFINED;
};

struct Engine::MenuActionEntry {
	int id = 0;
	QString label;
	JSValue fn = JS_UNDEFINED;
};

struct Engine::HookEntry {
	JSValue fn = JS_UNDEFINED;
};

struct Engine::TimerEntry {
	QTimer timer;
	JSValue fn = JS_UNDEFINED;
	bool repeating = false;
};

namespace {

constexpr auto kMaxScriptExecMs = crl::time(3000);

[[nodiscard]] QString JsToQString(JSContext *ctx, JSValueConst val) {
	if (JS_IsUndefined(val) || JS_IsNull(val)) {
		return QString();
	}
	const auto str = JS_ToCString(ctx, val);
	if (!str) {
		return QString();
	}
	auto result = QString::fromUtf8(str);
	JS_FreeCString(ctx, str);
	return result;
}

[[nodiscard]] JSValue QStringToJs(JSContext *ctx, const QString &s) {
	const auto utf8 = s.toUtf8();
	return JS_NewStringLen(ctx, utf8.constData(), size_t(utf8.size()));
}

[[nodiscard]] QString ExtractJsException(JSContext *ctx) {
	const auto ex = JS_GetException(ctx);
	auto msg = JsToQString(ctx, ex);
	if (JS_IsError(ex)) {
		const auto stack = JS_GetPropertyStr(ctx, ex, "stack");
		const auto stackStr = JsToQString(ctx, stack);
		JS_FreeValue(ctx, stack);
		if (!stackStr.isEmpty()) {
			msg += u"\n"_q + stackStr;
		}
	}
	JS_FreeValue(ctx, ex);
	return msg;
}

[[nodiscard]] Main::Session *ActiveSession() {
	if (!Core::IsAppLaunched() || !Core::App().domain().started()) {
		return nullptr;
	}
	if (const auto window = Core::App().activeWindow()) {
		if (const auto controller = window->sessionController()) {
			return &controller->session();
		}
	}
	return Core::App().domain().active().maybeSession();
}

[[nodiscard]] QString PeerToExternalId(not_null<PeerData*> peer) {
	if (peer->isChannel()) {
		return u"-100%1"_q.arg(peerToChannel(peer->id).bare);
	} else if (peer->isChat()) {
		return u"-%1"_q.arg(peerToChat(peer->id).bare);
	}
	return QString::number(peerToUser(peer->id).bare);
}

[[nodiscard]] QString PeerTypeString(not_null<PeerData*> peer) {
	if (peer->isUser()) {
		return u"user"_q;
	} else if (peer->isChat() || peer->isMegagroup()) {
		return u"group"_q;
	} else if (peer->isChannel()) {
		return u"channel"_q;
	}
	return u"unknown"_q;
}

[[nodiscard]] PeerData *ResolvePeerFromJsArg(
		Main::Session *session,
		const QString &idOrUsername) {
	if (!session) {
		return nullptr;
	}
	auto key = idOrUsername.trimmed();
	if (key.isEmpty()) {
		return nullptr;
	}
	if (key.startsWith('@')) {
		key.remove(0, 1);
	}
	auto ok = false;
	const auto num = key.toLongLong(&ok);
	if (ok) {
		if (key.startsWith(u"-100"_q) && key.size() > 4) {
			const auto bare = key.mid(4).toULongLong(&ok);
			if (ok) {
				if (const auto ch = session->data().channelLoaded(ChannelId(bare))) {
					return ch;
				}
			}
		} else if (num < 0) {
			const auto absId = uint64(-num);
			if (const auto chat = session->data().chatLoaded(ChatId(absId))) {
				return chat;
			}
			if (const auto ch = session->data().channelLoaded(ChannelId(absId))) {
				return ch;
			}
		} else if (num > 0) {
			if (const auto user = session->data().userLoaded(UserId(uint64(num)))) {
				return user;
			}
			if (const auto ch = session->data().channelLoaded(ChannelId(uint64(num)))) {
				return ch;
			}
			if (const auto chat = session->data().chatLoaded(ChatId(uint64(num)))) {
				return chat;
			}
		}
		if (const auto peer = session->data().peerLoaded(PeerId(uint64(std::abs(num))))) {
			return peer;
		}
		return getPeerFromDialogId(ID(std::abs(num)));
	}
	return session->data().peerByUsername(key);
}

[[nodiscard]] JSValue BuildChatJsObject(JSContext *ctx, not_null<PeerData*> peer) {
	const auto obj = JS_NewObject(ctx);
	const auto history = peer->owner().history(peer);
	JS_SetPropertyStr(ctx, obj, "id", QStringToJs(ctx, PeerToExternalId(peer)));
	JS_SetPropertyStr(ctx, obj, "title", QStringToJs(ctx, peer->name()));
	JS_SetPropertyStr(ctx, obj, "username", QStringToJs(ctx, peer->username()));
	JS_SetPropertyStr(ctx, obj, "type", QStringToJs(ctx, PeerTypeString(peer)));
	JS_SetPropertyStr(ctx, obj, "isArchived", JS_NewBool(ctx, history->folder() != nullptr));
	JS_SetPropertyStr(ctx, obj, "isMuted", JS_NewBool(ctx, peer->owner().notifySettings().isMuted(peer)));
	JS_SetPropertyStr(ctx, obj, "unreadCount", JS_NewInt32(ctx, history->unreadCount()));
	return obj;
}

[[nodiscard]] JSValue BuildMessageJsObject(JSContext *ctx, not_null<HistoryItem*> item) {
	const auto obj = JS_NewObject(ctx);
	const auto peer = item->history()->peer;
	const auto sender = item->from();
	auto fileName = QString();
	auto fileSize = int64(0);
	const auto media = item->media();
	if (media) {
		if (const auto doc = media->document()) {
			fileName = doc->filename();
			fileSize = doc->size;
		}
	}
	const auto replyId = item->replyToId();

	JS_SetPropertyStr(ctx, obj, "chatId", QStringToJs(ctx, PeerToExternalId(peer)));
	JS_SetPropertyStr(ctx, obj, "chatTitle", QStringToJs(ctx, peer->name()));
	JS_SetPropertyStr(ctx, obj, "chatType", QStringToJs(ctx, PeerTypeString(peer)));
	JS_SetPropertyStr(ctx, obj, "msgId", JS_NewInt64(ctx, item->id.bare));
	JS_SetPropertyStr(ctx, obj, "senderId", QStringToJs(ctx, PeerToExternalId(sender)));
	JS_SetPropertyStr(ctx, obj, "senderName", QStringToJs(ctx, sender->name()));
	JS_SetPropertyStr(ctx, obj, "senderUsername", QStringToJs(ctx, sender->username()));
	JS_SetPropertyStr(ctx, obj, "text", QStringToJs(ctx, item->originalText().text));
	JS_SetPropertyStr(ctx, obj, "isOutgoing", JS_NewBool(ctx, item->out()));
	JS_SetPropertyStr(ctx, obj, "isReply", JS_NewBool(ctx, replyId.bare != 0));
	JS_SetPropertyStr(ctx, obj, "replyToMsgId", JS_NewInt64(ctx, replyId.bare));
	JS_SetPropertyStr(ctx, obj, "hasMedia", JS_NewBool(ctx, media != nullptr));
	JS_SetPropertyStr(ctx, obj, "fileName", QStringToJs(ctx, fileName));
	JS_SetPropertyStr(ctx, obj, "fileSize", JS_NewInt64(ctx, fileSize));
	JS_SetPropertyStr(ctx, obj, "timestamp", JS_NewInt64(ctx, item->date()));
	return obj;
}

[[nodiscard]] QString StorageFilePath() {
	return Settings::StorageDir() + u"/kv_store.json"_q;
}

[[nodiscard]] nlohmann::json LoadStorageJson() {
	auto file = QFile(StorageFilePath());
	if (!file.exists() || !file.open(QIODevice::ReadOnly)) {
		return nlohmann::json::object();
	}
	const auto raw = file.readAll();
	try {
		auto j = nlohmann::json::parse(raw.constData(), raw.constData() + raw.size());
		return j.is_object() ? j : nlohmann::json::object();
	} catch (...) {
		return nlohmann::json::object();
	}
}

void SaveStorageJson(const nlohmann::json &j) {
	auto file = QFile(StorageFilePath());
	if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
		return;
	}
	const auto dump = j.dump(2);
	file.write(dump.data(), qint64(dump.size()));
}

[[nodiscard]] QStringList SplitCommandArgs(const QString &raw) {
	auto result = QStringList();
	auto current = QString();
	auto inQuotes = false;
	auto quoteChar = QChar();
	for (auto i = 0; i < raw.size(); ++i) {
		const auto c = raw.at(i);
		if (inQuotes) {
			if (c == quoteChar) {
				inQuotes = false;
			} else {
				current.append(c);
			}
		} else if (c == '"' || c == '\'') {
			inQuotes = true;
			quoteChar = c;
		} else if (c.isSpace()) {
			if (!current.isEmpty()) {
				result.push_back(current);
				current.clear();
			}
		} else {
			current.append(c);
		}
	}
	if (!current.isEmpty()) {
		result.push_back(current);
	}
	return result;
}

void PerformSendMessage(
		not_null<PeerData*> peer,
		const QString &text,
		MsgId replyToMsgId,
		bool silent,
		int scheduleSeconds) {
	const auto session = &peer->session();
	const auto history = peer->owner().history(peer);
	auto options = Api::SendOptions();
	options.silent = silent;
	if (scheduleSeconds > 0) {
		options.scheduled = base::unixtime::now() + scheduleSeconds;
	}
	auto action = Api::SendAction(history, options);
	action.clearDraft = false;
	if (replyToMsgId.bare > 0) {
		action.replyTo = FullReplyTo{
			.messageId = FullMsgId(peer->id, replyToMsgId),
		};
	}
	auto msg = Api::MessageToSend(action);
	msg.textWithTags = TextWithTags{ text };
	session->api().sendMessage(std::move(msg));
}

void PerformPin(
		not_null<PeerData*> peer,
		MsgId msgId,
		bool unpin,
		bool silent,
		bool pmOneside) {
	if (msgId.bare <= 0) {
		return;
	}
	auto flags = MTPmessages_UpdatePinnedMessage::Flags(0);
	if (silent) {
		flags |= MTPmessages_UpdatePinnedMessage::Flag::f_silent;
	}
	if (unpin) {
		flags |= MTPmessages_UpdatePinnedMessage::Flag::f_unpin;
	}
	if (pmOneside) {
		flags |= MTPmessages_UpdatePinnedMessage::Flag::f_pm_oneside;
	}
	const auto session = &peer->session();
	session->api().request(MTPmessages_UpdatePinnedMessage(
		MTP_flags(flags),
		peer->input(),
		MTP_int(msgId)
	)).done([=](const MTPUpdates &result) {
		session->api().applyUpdates(result);
	}).send();
}

void PerformForward(
		not_null<PeerData*> fromPeer,
		not_null<PeerData*> toPeer,
		const std::vector<MsgId> &msgIds) {
	if (msgIds.empty()) {
		return;
	}
	auto mtpIds = QVector<MTPint>();
	auto randomIds = QVector<MTPlong>();
	mtpIds.reserve(int(msgIds.size()));
	randomIds.reserve(int(msgIds.size()));
	for (const auto id : msgIds) {
		if (id.bare > 0) {
			mtpIds.push_back(MTP_int(id));
			randomIds.push_back(MTP_long(base::RandomValue<uint64>()));
		}
	}
	if (mtpIds.isEmpty()) {
		return;
	}
	const auto session = &toPeer->session();
	session->api().request(MTPmessages_ForwardMessages(
		MTP_flags(0),
		fromPeer->input(),
		MTP_vector<MTPint>(mtpIds),
		MTP_vector<MTPlong>(randomIds),
		toPeer->input(),
		MTP_int(0),
		MTPInputReplyTo(),
		MTP_int(0),
		MTP_int(0),
		MTPInputPeer(),
		MTPInputQuickReplyShortcut(),
		MTP_long(0),
		MTP_int(0),
		MTP_long(0),
		MTPSuggestedPost()
	)).done([=](const MTPUpdates &result) {
		session->api().applyUpdates(result);
	}).send();
}

} // namespace

struct JsBridge {
	static int InterruptHandler(JSContext *ctx, void *opaque) {
		const auto engine = static_cast<Engine*>(opaque);
		return (engine->_execDeadline > 0 && crl::now() > engine->_execDeadline)
			? 1
			: 0;
	}

	static JSValue RegisterScript(
			JSContext *ctx, JSValueConst, int argc, JSValueConst *argv) {
		auto &eng = Engine::Instance();
		if (argc < 1 || !JS_IsObject(argv[0]) || eng._loadingScriptIndex < 0
			|| eng._loadingScriptIndex >= int(eng._scripts.size())) {
			return JS_UNDEFINED;
		}
		auto &info = eng._scripts[eng._loadingScriptIndex];
		const auto readStr = [&](const char *key) {
			const auto v = JS_GetPropertyStr(ctx, argv[0], key);
			auto s = JsToQString(ctx, v);
			JS_FreeValue(ctx, v);
			return s;
		};
		if (const auto name = readStr("name"); !name.isEmpty()) {
			info.name = name;
		}
		info.version = readStr("version");
		info.description = readStr("description");
		info.author = readStr("author");
		return JS_UNDEFINED;
	}

	static JSValue OnCommand(
			JSContext *ctx, JSValueConst, int argc, JSValueConst *argv) {
		if (argc < 2 || !JS_IsFunction(ctx, argv[1])) {
			return JS_UNDEFINED;
		}
		const auto cmdName = JsToQString(ctx, argv[0]).trimmed().toLower();
		if (cmdName.isEmpty()) {
			return JS_UNDEFINED;
		}
		auto &eng = Engine::Instance();
		if (const auto it = eng._commands.find(cmdName); it != eng._commands.end()) {
			JS_FreeValue(ctx, it->second->fn);
			eng._commands.erase(it);
		}
		auto entry = std::make_shared<Engine::CommandEntry>();
		entry->fn = JS_DupValue(ctx, argv[1]);
		eng._commands.emplace(cmdName, std::move(entry));
		return JS_UNDEFINED;
	}

	static JSValue OnMessage(
			JSContext *ctx, JSValueConst, int argc, JSValueConst *argv) {
		if (argc < 1 || !JS_IsFunction(ctx, argv[0])) {
			return JS_UNDEFINED;
		}
		auto entry = std::make_shared<Engine::MessageHandlerEntry>();
		entry->fn = JS_DupValue(ctx, argv[0]);
		Engine::Instance()._messageHandlers.push_back(std::move(entry));
		return JS_UNDEFINED;
	}

	static JSValue Send(
			JSContext *ctx, JSValueConst, int argc, JSValueConst *argv) {
		if (argc < 2) {
			return JS_UNDEFINED;
		}
		const auto session = ActiveSession();
		const auto peer = ResolvePeerFromJsArg(session, JsToQString(ctx, argv[0]));
		const auto text = JsToQString(ctx, argv[1]);
		if (!peer || text.isEmpty()) {
			return JS_UNDEFINED;
		}
		auto replyTo = MsgId(0);
		auto silent = false;
		auto scheduleSecs = 0;
		if (argc >= 3 && JS_IsObject(argv[2])) {
			const auto vReply = JS_GetPropertyStr(ctx, argv[2], "replyTo");
			int64 r = 0;
			if (!JS_IsUndefined(vReply) && JS_ToInt64(ctx, &r, vReply) == 0 && r > 0) {
				replyTo = MsgId(r);
			}
			JS_FreeValue(ctx, vReply);

			const auto vSilent = JS_GetPropertyStr(ctx, argv[2], "silent");
			silent = JS_ToBool(ctx, vSilent) > 0;
			JS_FreeValue(ctx, vSilent);

			const auto vSched = JS_GetPropertyStr(ctx, argv[2], "scheduleSeconds");
			int32 sc = 0;
			if (!JS_IsUndefined(vSched) && JS_ToInt32(ctx, &sc, vSched) == 0 && sc > 0) {
				scheduleSecs = sc;
			}
			JS_FreeValue(ctx, vSched);
		}
		PerformSendMessage(peer, text, replyTo, silent, scheduleSecs);
		return JS_UNDEFINED;
	}

	static JSValue Reply(
			JSContext *ctx, JSValueConst, int argc, JSValueConst *argv) {
		if (argc < 3) {
			return JS_UNDEFINED;
		}
		const auto session = ActiveSession();
		const auto peer = ResolvePeerFromJsArg(session, JsToQString(ctx, argv[0]));
		int64 msgId = 0;
		JS_ToInt64(ctx, &msgId, argv[1]);
		const auto text = JsToQString(ctx, argv[2]);
		if (!peer || text.isEmpty()) {
			return JS_UNDEFINED;
		}
		auto silent = false;
		auto scheduleSecs = 0;
		if (argc >= 4 && JS_IsObject(argv[3])) {
			const auto vSilent = JS_GetPropertyStr(ctx, argv[3], "silent");
			silent = JS_ToBool(ctx, vSilent) > 0;
			JS_FreeValue(ctx, vSilent);

			const auto vSched = JS_GetPropertyStr(ctx, argv[3], "scheduleSeconds");
			int32 sc = 0;
			if (!JS_IsUndefined(vSched) && JS_ToInt32(ctx, &sc, vSched) == 0 && sc > 0) {
				scheduleSecs = sc;
			}
			JS_FreeValue(ctx, vSched);
		}
		PerformSendMessage(peer, text, MsgId(msgId), silent, scheduleSecs);
		return JS_UNDEFINED;
	}

	static JSValue Edit(
			JSContext *ctx, JSValueConst, int argc, JSValueConst *argv) {
		if (argc < 3) {
			return JS_UNDEFINED;
		}
		const auto session = ActiveSession();
		const auto peer = ResolvePeerFromJsArg(session, JsToQString(ctx, argv[0]));
		int64 msgId = 0;
		JS_ToInt64(ctx, &msgId, argv[1]);
		const auto newText = JsToQString(ctx, argv[2]);
		if (!peer || msgId <= 0 || newText.isEmpty()) {
			return JS_UNDEFINED;
		}
		if (const auto item = peer->owner().message(peer->id, MsgId(msgId))) {
			Api::EditTextMessage(
				item,
				TextWithEntities{ newText },
				Data::WebPageDraft(),
				Api::SendOptions(),
				nullptr,
				nullptr,
				false);
		}
		return JS_UNDEFINED;
	}

	static JSValue DeleteMessages(
			JSContext *ctx, JSValueConst, int argc, JSValueConst *argv) {
		if (argc < 2) {
			return JS_UNDEFINED;
		}
		const auto session = ActiveSession();
		const auto peer = ResolvePeerFromJsArg(session, JsToQString(ctx, argv[0]));
		if (!peer) {
			return JS_UNDEFINED;
		}
		const auto revoke = (argc >= 3) ? (JS_ToBool(ctx, argv[2]) > 0) : true;
		auto mtpIds = QVector<MTPint>();
		if (JS_IsArray(argv[1])) {
			const auto lenVal = JS_GetPropertyStr(ctx, argv[1], "length");
			uint32 len = 0;
			JS_ToUint32(ctx, &len, lenVal);
			JS_FreeValue(ctx, lenVal);
			for (uint32 i = 0; i < len; ++i) {
				const auto el = JS_GetPropertyUint32(ctx, argv[1], i);
				int64 id = 0;
				if (JS_ToInt64(ctx, &id, el) == 0 && id > 0) {
					mtpIds.push_back(MTP_int(id));
				}
				JS_FreeValue(ctx, el);
			}
		} else {
			int64 id = 0;
			if (JS_ToInt64(ctx, &id, argv[1]) == 0 && id > 0) {
				mtpIds.push_back(MTP_int(id));
			}
		}
		if (!mtpIds.isEmpty()) {
			const auto history = peer->owner().history(peer);
			session->data().histories().deleteMessages(history, mtpIds, revoke);
		}
		return JS_UNDEFINED;
	}

	static JSValue Forward(
			JSContext *ctx, JSValueConst, int argc, JSValueConst *argv) {
		if (argc < 3) {
			return JS_UNDEFINED;
		}
		const auto session = ActiveSession();
		const auto fromPeer = ResolvePeerFromJsArg(session, JsToQString(ctx, argv[0]));
		const auto toPeer = ResolvePeerFromJsArg(session, JsToQString(ctx, argv[1]));
		if (!fromPeer || !toPeer) {
			return JS_UNDEFINED;
		}
		auto ids = std::vector<MsgId>();
		if (JS_IsArray(argv[2])) {
			const auto lenVal = JS_GetPropertyStr(ctx, argv[2], "length");
			uint32 len = 0;
			JS_ToUint32(ctx, &len, lenVal);
			JS_FreeValue(ctx, lenVal);
			for (uint32 i = 0; i < len; ++i) {
				const auto el = JS_GetPropertyUint32(ctx, argv[2], i);
				int64 id = 0;
				if (JS_ToInt64(ctx, &id, el) == 0 && id > 0) {
					ids.push_back(MsgId(id));
				}
				JS_FreeValue(ctx, el);
			}
		} else {
			int64 id = 0;
			if (JS_ToInt64(ctx, &id, argv[2]) == 0 && id > 0) {
				ids.push_back(MsgId(id));
			}
		}
		PerformForward(fromPeer, toPeer, ids);
		return JS_UNDEFINED;
	}

	static JSValue SendFile(
			JSContext *ctx, JSValueConst, int argc, JSValueConst *argv) {
		if (argc < 2) {
			return JS_UNDEFINED;
		}
		const auto session = ActiveSession();
		const auto peer = ResolvePeerFromJsArg(session, JsToQString(ctx, argv[0]));
		const auto path = JsToQString(ctx, argv[1]);
		const auto caption = (argc >= 3) ? JsToQString(ctx, argv[2]) : QString();
		if (!peer || path.isEmpty() || !QFileInfo::exists(path)) {
			return JS_UNDEFINED;
		}
		const auto history = peer->owner().history(peer);
		if (QFileInfo(path).isDir()) {
			Transfer::TransferManager::Instance().sendFolder(
				history,
				path,
				TextWithTags{ caption });
			return JS_UNDEFINED;
		}
		const auto ok = Transfer::TransferManager::Instance().sendFileAutoSplit(
			history,
			path,
			TextWithTags{ caption });
		return JS_NewBool(ctx, ok);
	}

	static JSValue SendFolder(
			JSContext *ctx, JSValueConst, int argc, JSValueConst *argv) {
		if (argc < 2) {
			return JS_UNDEFINED;
		}
		const auto session = ActiveSession();
		const auto peer = ResolvePeerFromJsArg(session, JsToQString(ctx, argv[0]));
		const auto folderPath = JsToQString(ctx, argv[1]);
		const auto caption = (argc >= 3) ? JsToQString(ctx, argv[2]) : QString();
		if (!peer || folderPath.isEmpty() || !QFileInfo(folderPath).isDir()) {
			return JS_UNDEFINED;
		}
		Transfer::TransferManager::Instance().sendFolder(
			peer->owner().history(peer),
			folderPath,
			TextWithTags{ caption });
		return JS_UNDEFINED;
	}

	static JSValue SendGif(
			JSContext *ctx, JSValueConst, int argc, JSValueConst *argv) {
		if (argc < 2) {
			return JS_UNDEFINED;
		}
		const auto session = ActiveSession();
		const auto peer = ResolvePeerFromJsArg(session, JsToQString(ctx, argv[0]));
		if (!peer) {
			return JS_UNDEFINED;
		}
		auto replyId = MsgId(0);
		if (argc >= 3) {
			int64 r = 0;
			if (JS_ToInt64(ctx, &r, argv[2]) == 0 && r > 0) {
				replyId = MsgId(r);
			}
		}
		if (JS_IsNumber(argv[1])) {
			int32 idx = 0;
			JS_ToInt32(ctx, &idx, argv[1]);
			Engine::Instance().sendGifImpl(peer, QString(), idx, replyId);
		} else {
			Engine::Instance().sendGifImpl(
				peer,
				JsToQString(ctx, argv[1]),
				-1,
				replyId);
		}
		return JS_UNDEFINED;
	}

	static JSValue Pin(
			JSContext *ctx, JSValueConst, int argc, JSValueConst *argv) {
		if (argc < 2) {
			return JS_UNDEFINED;
		}
		const auto session = ActiveSession();
		const auto peer = ResolvePeerFromJsArg(session, JsToQString(ctx, argv[0]));
		int64 msgId = 0;
		JS_ToInt64(ctx, &msgId, argv[1]);
		const auto silent = (argc >= 3) ? (JS_ToBool(ctx, argv[2]) > 0) : false;
		const auto oneside = (argc >= 4) ? (JS_ToBool(ctx, argv[3]) > 0) : false;
		if (peer && msgId > 0) {
			PerformPin(peer, MsgId(msgId), false, silent, oneside);
		}
		return JS_UNDEFINED;
	}

	static JSValue Unpin(
			JSContext *ctx, JSValueConst, int argc, JSValueConst *argv) {
		if (argc < 2) {
			return JS_UNDEFINED;
		}
		const auto session = ActiveSession();
		const auto peer = ResolvePeerFromJsArg(session, JsToQString(ctx, argv[0]));
		int64 msgId = 0;
		JS_ToInt64(ctx, &msgId, argv[1]);
		if (peer && msgId > 0) {
			PerformPin(peer, MsgId(msgId), true, false, false);
		}
		return JS_UNDEFINED;
	}

	static JSValue Archive(
			JSContext *ctx, JSValueConst, int argc, JSValueConst *argv) {
		if (argc < 1) {
			return JS_UNDEFINED;
		}
		const auto session = ActiveSession();
		const auto peer = ResolvePeerFromJsArg(session, JsToQString(ctx, argv[0]));
		if (peer) {
			session->api().toggleHistoryArchived(
				peer->owner().history(peer),
				true,
				[] {});
		}
		return JS_UNDEFINED;
	}

	static JSValue Unarchive(
			JSContext *ctx, JSValueConst, int argc, JSValueConst *argv) {
		if (argc < 1) {
			return JS_UNDEFINED;
		}
		const auto session = ActiveSession();
		const auto peer = ResolvePeerFromJsArg(session, JsToQString(ctx, argv[0]));
		if (peer) {
			session->api().toggleHistoryArchived(
				peer->owner().history(peer),
				false,
				[] {});
		}
		return JS_UNDEFINED;
	}

	static JSValue Mute(
			JSContext *ctx, JSValueConst, int argc, JSValueConst *argv) {
		if (argc < 1) {
			return JS_UNDEFINED;
		}
		const auto session = ActiveSession();
		const auto peer = ResolvePeerFromJsArg(session, JsToQString(ctx, argv[0]));
		if (!peer) {
			return JS_UNDEFINED;
		}
		int32 seconds = 0;
		if (argc >= 2 && !JS_IsUndefined(argv[1])) {
			JS_ToInt32(ctx, &seconds, argv[1]);
		}
		peer->owner().notifySettings().update(peer, Data::MuteValue{
			.unmute = false,
			.forever = (seconds <= 0),
			.period = (seconds > 0) ? seconds : 0,
		});
		return JS_UNDEFINED;
	}

	static JSValue Unmute(
			JSContext *ctx, JSValueConst, int argc, JSValueConst *argv) {
		if (argc < 1) {
			return JS_UNDEFINED;
		}
		const auto session = ActiveSession();
		const auto peer = ResolvePeerFromJsArg(session, JsToQString(ctx, argv[0]));
		if (peer) {
			peer->owner().notifySettings().update(peer, Data::MuteValue{
				.unmute = true,
			});
		}
		return JS_UNDEFINED;
	}

	static JSValue MarkRead(
			JSContext *ctx, JSValueConst, int argc, JSValueConst *argv) {
		if (argc < 1) {
			return JS_UNDEFINED;
		}
		const auto session = ActiveSession();
		const auto peer = ResolvePeerFromJsArg(session, JsToQString(ctx, argv[0]));
		if (peer) {
			MarkAsReadThread(peer->owner().history(peer));
		}
		return JS_UNDEFINED;
	}

	static JSValue React(
			JSContext *ctx, JSValueConst, int argc, JSValueConst *argv) {
		if (argc < 3) {
			return JS_UNDEFINED;
		}
		const auto session = ActiveSession();
		const auto peer = ResolvePeerFromJsArg(session, JsToQString(ctx, argv[0]));
		int64 msgId = 0;
		JS_ToInt64(ctx, &msgId, argv[1]);
		const auto emoji = JsToQString(ctx, argv[2]).trimmed();
		if (!peer || msgId <= 0 || emoji.isEmpty()) {
			return JS_UNDEFINED;
		}
		if (const auto item = peer->owner().message(peer->id, MsgId(msgId))) {
			item->toggleReaction(
				Data::ReactionId{ emoji },
				HistoryReactionSource::Selector);
		}
		return JS_UNDEFINED;
	}

	static JSValue Typing(
			JSContext *ctx, JSValueConst, int argc, JSValueConst *argv) {
		if (argc < 1) {
			return JS_UNDEFINED;
		}
		const auto session = ActiveSession();
		const auto peer = ResolvePeerFromJsArg(session, JsToQString(ctx, argv[0]));
		if (peer) {
			session->api().request(MTPmessages_SetTyping(
				MTP_flags(0),
				peer->input(),
				MTP_int(0),
				MTP_sendMessageTypingAction()
			)).send();
		}
		return JS_UNDEFINED;
	}

	static JSValue GetCurrentChat(
			JSContext *ctx, JSValueConst, int, JSValueConst*) {
		if (!Core::IsAppLaunched()) {
			return JS_NULL;
		}
		if (const auto window = Core::App().activeWindow()) {
			if (const auto controller = window->sessionController()) {
				const auto key = controller->activeChatCurrent();
				if (const auto history = key.history()) {
					return BuildChatJsObject(ctx, history->peer);
				}
			}
		}
		return JS_NULL;
	}

	static JSValue GetChat(
			JSContext *ctx, JSValueConst, int argc, JSValueConst *argv) {
		if (argc < 1) {
			return JS_NULL;
		}
		const auto session = ActiveSession();
		const auto peer = ResolvePeerFromJsArg(session, JsToQString(ctx, argv[0]));
		return peer ? BuildChatJsObject(ctx, peer) : JS_NULL;
	}

	static JSValue GetMe(
			JSContext *ctx, JSValueConst, int, JSValueConst*) {
		const auto session = ActiveSession();
		if (!session) {
			return JS_NULL;
		}
		const auto me = session->user();
		const auto obj = JS_NewObject(ctx);
		JS_SetPropertyStr(ctx, obj, "id", QStringToJs(ctx, QString::number(peerToUser(me->id).bare)));
		JS_SetPropertyStr(ctx, obj, "firstName", QStringToJs(ctx, me->firstName));
		JS_SetPropertyStr(ctx, obj, "lastName", QStringToJs(ctx, me->lastName));
		JS_SetPropertyStr(ctx, obj, "username", QStringToJs(ctx, me->username()));
		JS_SetPropertyStr(ctx, obj, "isPremium", JS_NewBool(ctx, session->premium()));
		return obj;
	}

	static JSValue GetRecentMessages(
			JSContext *ctx, JSValueConst, int argc, JSValueConst *argv) {
		const auto arr = JS_NewArray(ctx);
		if (argc < 1) {
			return arr;
		}
		const auto session = ActiveSession();
		const auto peer = ResolvePeerFromJsArg(session, JsToQString(ctx, argv[0]));
		if (!peer) {
			return arr;
		}
		int32 limit = 20;
		if (argc >= 2) {
			JS_ToInt32(ctx, &limit, argv[1]);
			limit = std::clamp(limit, 1, 200);
		}
		const auto history = peer->owner().history(peer);
		auto collected = std::vector<not_null<HistoryItem*>>();
		for (auto bi = history->blocks.rbegin(); bi != history->blocks.rend(); ++bi) {
			const auto &msgs = (*bi)->messages;
			for (auto mi = msgs.rbegin(); mi != msgs.rend(); ++mi) {
				collected.push_back((*mi)->data());
				if (int(collected.size()) >= limit) {
					break;
				}
			}
			if (int(collected.size()) >= limit) {
				break;
			}
		}
		uint32 idx = 0;
		for (const auto item : collected) {
			JS_SetPropertyUint32(ctx, arr, idx++, BuildMessageJsObject(ctx, item));
		}
		return arr;
	}

	static JSValue ScheduleTimer(
			JSContext *ctx, int argc, JSValueConst *argv, bool repeating) {
		if (argc < 2 || !JS_IsFunction(ctx, argv[0])) {
			return JS_NewInt32(ctx, 0);
		}
		int32 ms = 0;
		JS_ToInt32(ctx, &ms, argv[1]);
		ms = std::clamp(ms, 10, 24 * 60 * 60 * 1000);

		auto &eng = Engine::Instance();
		const auto id = eng._nextTimerId++;
		auto entry = std::make_unique<Engine::TimerEntry>();
		entry->fn = JS_DupValue(ctx, argv[0]);
		entry->repeating = repeating;
		entry->timer.setSingleShot(!repeating);
		entry->timer.setInterval(ms);
		QObject::connect(&entry->timer, &QTimer::timeout, [id] {
			auto &e = Engine::Instance();
			const auto it = e._timers.find(id);
			if (it == e._timers.end() || !e._ctx) {
				return;
			}
			const auto fn = JS_DupValue(e._ctx, it->second->fn);
			const auto isRepeat = it->second->repeating;
			if (!isRepeat) {
				JS_FreeValue(e._ctx, it->second->fn);
				e._timers.erase(it);
			}
			e._execDeadline = crl::now() + kMaxScriptExecMs;
			const auto res = JS_Call(e._ctx, fn, JS_UNDEFINED, 0, nullptr);
			e._execDeadline = 0;
			if (JS_IsException(res)) {
				e.appendLog(u"[Timer Error] %1"_q.arg(ExtractJsException(e._ctx)));
			}
			JS_FreeValue(e._ctx, res);
			JS_FreeValue(e._ctx, fn);
		});
		entry->timer.start();
		eng._timers.emplace(id, std::move(entry));
		return JS_NewInt32(ctx, id);
	}

	static JSValue SetTimeout(
			JSContext *ctx, JSValueConst, int argc, JSValueConst *argv) {
		return ScheduleTimer(ctx, argc, argv, false);
	}

	static JSValue SetInterval(
			JSContext *ctx, JSValueConst, int argc, JSValueConst *argv) {
		return ScheduleTimer(ctx, argc, argv, true);
	}

	static JSValue ClearTimer(
			JSContext *ctx, JSValueConst, int argc, JSValueConst *argv) {
		if (argc < 1) {
			return JS_UNDEFINED;
		}
		int32 id = 0;
		JS_ToInt32(ctx, &id, argv[0]);
		auto &eng = Engine::Instance();
		if (const auto it = eng._timers.find(id); it != eng._timers.end()) {
			it->second->timer.stop();
			if (eng._ctx) {
				JS_FreeValue(eng._ctx, it->second->fn);
			}
			eng._timers.erase(it);
		}
		return JS_UNDEFINED;
	}

	static JSValue StorageGet(
			JSContext *ctx, JSValueConst, int argc, JSValueConst *argv) {
		if (argc < 1) {
			return JS_NULL;
		}
		const auto key = JsToQString(ctx, argv[0]).toStdString();
		const auto j = LoadStorageJson();
		if (!j.contains(key) || !j[key].is_string()) {
			return JS_NULL;
		}
		return QStringToJs(ctx, QString::fromStdString(j[key].get<std::string>()));
	}

	static JSValue StorageSet(
			JSContext *ctx, JSValueConst, int argc, JSValueConst *argv) {
		if (argc < 2) {
			return JS_UNDEFINED;
		}
		const auto key = JsToQString(ctx, argv[0]).toStdString();
		const auto val = JsToQString(ctx, argv[1]).toStdString();
		auto j = LoadStorageJson();
		j[key] = val;
		SaveStorageJson(j);
		return JS_UNDEFINED;
	}

	static JSValue StorageRemove(
			JSContext *ctx, JSValueConst, int argc, JSValueConst *argv) {
		if (argc < 1) {
			return JS_UNDEFINED;
		}
		const auto key = JsToQString(ctx, argv[0]).toStdString();
		auto j = LoadStorageJson();
		j.erase(key);
		SaveStorageJson(j);
		return JS_UNDEFINED;
	}

	static JSValue Toast(
			JSContext *ctx, JSValueConst, int argc, JSValueConst *argv) {
		if (argc < 1) {
			return JS_UNDEFINED;
		}
		Engine::Instance().showFeedbackToast(JsToQString(ctx, argv[0]));
		return JS_UNDEFINED;
	}

	static JSValue Log(
			JSContext *ctx, JSValueConst, int argc, JSValueConst *argv) {
		auto parts = QStringList();
		for (auto i = 0; i < argc; ++i) {
			parts.push_back(JsToQString(ctx, argv[i]));
		}
		Engine::Instance().appendLog(parts.join(' '));
		return JS_UNDEFINED;
	}

	static JSValue ThemeSetColor(
			JSContext *ctx, JSValueConst, int argc, JSValueConst *argv) {
		if (argc < 2) {
			return JS_NewBool(ctx, false);
		}
		const auto key = JsToQString(ctx, argv[0]).trimmed().toLatin1();
		const auto hex = JsToQString(ctx, argv[1]).trimmed();
		const auto color = QColor(hex);
		if (key.isEmpty() || !color.isValid()) {
			return JS_NewBool(ctx, false);
		}
		const auto status = style::main_palette::setColor(
			QLatin1String(key.constData(), key.size()),
			uchar(color.red()),
			uchar(color.green()),
			uchar(color.blue()),
			uchar(color.alpha()));
		if (status == style::palette::SetResult::Ok) {
			Window::Theme::Background()->appliedEditedPalette();
			for (auto *w : QApplication::allWidgets()) {
				w->update();
			}
			return JS_NewBool(ctx, true);
		}
		return JS_NewBool(ctx, false);
	}

	static JSValue ThemeSetBubbleRadius(
			JSContext *ctx, JSValueConst, int argc, JSValueConst *argv) {
		if (argc < 1) {
			return JS_UNDEFINED;
		}
		int32 px = 16;
		if (JS_ToInt32(ctx, &px, argv[0]) == 0) {
			AyuSettings::getInstance().setMessageBubbleRadius(
				std::clamp(px, 0, 24));
		}
		return JS_UNDEFINED;
	}

	static JSValue ThemeSetWideMultiplier(
			JSContext *ctx, JSValueConst, int argc, JSValueConst *argv) {
		if (argc < 1) {
			return JS_UNDEFINED;
		}
		double mult = 1.0;
		if (JS_ToFloat64(ctx, &mult, argv[0]) == 0) {
			AyuSettings::getInstance().setWideMultiplier(
				std::clamp(mult, 0.5, 2.5));
		}
		return JS_UNDEFINED;
	}

	static JSValue ThemeSetAvatarCorners(
			JSContext *ctx, JSValueConst, int argc, JSValueConst *argv) {
		if (argc < 1) {
			return JS_UNDEFINED;
		}
		int32 px = 23;
		if (JS_ToInt32(ctx, &px, argv[0]) == 0) {
			AyuSettings::getInstance().setAvatarCorners(
				std::clamp(px, 0, 23));
		}
		return JS_UNDEFINED;
	}

	static JSValue ThemeSetWindowTitle(
			JSContext *ctx, JSValueConst, int argc, JSValueConst *argv) {
		if (argc < 1) {
			return JS_UNDEFINED;
		}
		Settings::Instance().setCustomWindowTitle(JsToQString(ctx, argv[0]));
		return JS_UNDEFINED;
	}

	static JSValue ThemeSetWindowOpacity(
			JSContext *ctx, JSValueConst, int argc, JSValueConst *argv) {
		if (argc < 1 || !Core::IsAppLaunched()) {
			return JS_UNDEFINED;
		}
		double alpha = 1.0;
		if (JS_ToFloat64(ctx, &alpha, argv[0]) == 0) {
			if (const auto w = Core::App().activeWindow()) {
				w->widget()->setWindowOpacity(std::clamp(alpha, 0.35, 1.0));
			}
		}
		return JS_UNDEFINED;
	}

	static JSValue MenuAddMessageAction(
			JSContext *ctx, JSValueConst, int argc, JSValueConst *argv) {
		if (argc < 2 || !JS_IsFunction(ctx, argv[1])) {
			return JS_UNDEFINED;
		}
		const auto label = JsToQString(ctx, argv[0]).trimmed();
		if (label.isEmpty()) {
			return JS_UNDEFINED;
		}
		auto &eng = Engine::Instance();
		auto entry = std::make_shared<Engine::MenuActionEntry>();
		entry->id = eng._nextMenuActionId++;
		entry->label = label;
		entry->fn = JS_DupValue(ctx, argv[1]);
		eng._messageMenuActions.push_back(std::move(entry));
		return JS_UNDEFINED;
	}

	static JSValue MenuAddChatAction(
			JSContext *ctx, JSValueConst, int argc, JSValueConst *argv) {
		if (argc < 2 || !JS_IsFunction(ctx, argv[1])) {
			return JS_UNDEFINED;
		}
		const auto label = JsToQString(ctx, argv[0]).trimmed();
		if (label.isEmpty()) {
			return JS_UNDEFINED;
		}
		auto &eng = Engine::Instance();
		auto entry = std::make_shared<Engine::MenuActionEntry>();
		entry->id = eng._nextMenuActionId++;
		entry->label = label;
		entry->fn = JS_DupValue(ctx, argv[1]);
		eng._chatMenuActions.push_back(std::move(entry));
		return JS_UNDEFINED;
	}

	static JSValue HookOnBeforeSend(
			JSContext *ctx, JSValueConst, int argc, JSValueConst *argv) {
		if (argc < 1 || !JS_IsFunction(ctx, argv[0])) {
			return JS_UNDEFINED;
		}
		auto entry = std::make_shared<Engine::HookEntry>();
		entry->fn = JS_DupValue(ctx, argv[0]);
		Engine::Instance()._beforeSendHooks.push_back(std::move(entry));
		return JS_UNDEFINED;
	}

	static JSValue HookShouldHideMessage(
			JSContext *ctx, JSValueConst, int argc, JSValueConst *argv) {
		if (argc < 1 || !JS_IsFunction(ctx, argv[0])) {
			return JS_UNDEFINED;
		}
		auto entry = std::make_shared<Engine::HookEntry>();
		entry->fn = JS_DupValue(ctx, argv[0]);
		Engine::Instance()._messageHideHooks.push_back(std::move(entry));
		return JS_UNDEFINED;
	}
};

Engine &Engine::Instance() {
	static auto instance = Engine();
	return instance;
}

Engine::~Engine() {
	shutdown();
}

QString Engine::AiPromptText() {
	return QString::fromUtf8(kAiScriptingPrompt);
}

void Engine::init() {
	_suppressWatcher = true;
	ensureStarterFiles();
	_suppressWatcher = false;
	reloadAllScripts();
	_lastScriptsFingerprint = computeScriptsFingerprint();
	setupFileWatcher();
}

void Engine::shutdown() {
	if (_watchDebounceTimer) {
		_watchDebounceTimer->stop();
		_watchDebounceTimer.reset();
	}
	_watcher.reset();
	destroyRuntime();
}

QString Engine::computeScriptsFingerprint() const {
	const auto dir = QDir(Settings::ScriptsDir());
	const auto entries = dir.entryInfoList(
		{ u"*.js"_q },
		QDir::Files | QDir::Readable,
		QDir::Name);
	auto parts = QStringList();
	parts.reserve(entries.size());
	for (const auto &fi : entries) {
		parts.push_back(u"%1|%2|%3"_q
			.arg(fi.fileName())
			.arg(fi.size())
			.arg(fi.lastModified().toMSecsSinceEpoch()));
	}
	return parts.join('\n');
}

void Engine::setupFileWatcher() {
	if (_watcher) {
		return;
	}
	_watcher = std::make_unique<QFileSystemWatcher>();
	_watchDebounceTimer = std::make_unique<QTimer>();
	_watchDebounceTimer->setSingleShot(true);
	_watchDebounceTimer->setInterval(350);

	QObject::connect(
		_watchDebounceTimer.get(),
		&QTimer::timeout,
		[this] {
			refreshWatchedPaths();
			const auto fp = computeScriptsFingerprint();
			if (fp == _lastScriptsFingerprint) {
				return;
			}
			_lastScriptsFingerprint = fp;
			reloadAllScripts();
			auto loaded = 0;
			auto errors = 0;
			for (const auto &s : _scripts) {
				if (s.loaded) {
					++loaded;
				} else if (!s.error.isEmpty()) {
					++errors;
				}
			}
			showFeedbackToast(
				u"NightGram: Auto-reloaded %1 script(s)%2"_q
					.arg(loaded)
					.arg(errors ? u" (%1 error(s))"_q.arg(errors) : QString()));
		});

	QObject::connect(
		_watcher.get(),
		&QFileSystemWatcher::directoryChanged,
		[this](const QString &) {
			scheduleWatchedReload();
		});
	QObject::connect(
		_watcher.get(),
		&QFileSystemWatcher::fileChanged,
		[this](const QString &) {
			scheduleWatchedReload();
		});

	refreshWatchedPaths();
}

void Engine::refreshWatchedPaths() {
	if (!_watcher) {
		return;
	}
	const auto scriptsDir = Settings::ScriptsDir();
	if (!_watcher->directories().contains(scriptsDir)) {
		_watcher->addPath(scriptsDir);
	}
	const auto dir = QDir(scriptsDir);
	const auto entries = dir.entryInfoList(
		{ u"*.js"_q },
		QDir::Files | QDir::Readable,
		QDir::Name);
	auto desired = QStringList();
	desired.reserve(entries.size());
	for (const auto &fi : entries) {
		desired.push_back(fi.absoluteFilePath());
	}
	const auto existing = _watcher->files();
	for (const auto &path : existing) {
		if (!desired.contains(path)) {
			_watcher->removePath(path);
		}
	}
	for (const auto &path : desired) {
		if (!existing.contains(path)) {
			_watcher->addPath(path);
		}
	}
}

void Engine::scheduleWatchedReload() {
	if (_suppressWatcher || !_watchDebounceTimer) {
		return;
	}
	_watchDebounceTimer->start();
}

void Engine::ensureStarterFiles() {
	const auto dir = Settings::ScriptsDir();
	const auto writeIfChanged = [&](const QString &name, const char *content) {
		auto file = QFile(dir + '/' + name);
		if (file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
			file.write(content);
		}
	};
	writeIfChanged(u"nightgram.d.ts"_q, kNightGramDts);
	writeIfChanged(u"AI_PROMPT.md"_q, kAiScriptingPrompt);

	const auto examplePath = dir + u"/example_automations.js.disabled"_q;
	if (!QFileInfo::exists(examplePath)
		&& !QFileInfo::exists(dir + u"/example_automations.js"_q)) {
		writeIfChanged(u"example_automations.js.disabled"_q, kExampleScript);
	}
}

void Engine::clearAllTimers() {
	for (auto &[id, entry] : _timers) {
		entry->timer.stop();
		if (_ctx) {
			JS_FreeValue(_ctx, entry->fn);
		}
	}
	_timers.clear();
}

void Engine::destroyRuntime() {
	clearAllTimers();
	if (_ctx) {
		for (auto &[name, entry] : _commands) {
			JS_FreeValue(_ctx, entry->fn);
		}
		for (auto &entry : _messageHandlers) {
			JS_FreeValue(_ctx, entry->fn);
		}
		for (auto &entry : _messageMenuActions) {
			JS_FreeValue(_ctx, entry->fn);
		}
		for (auto &entry : _chatMenuActions) {
			JS_FreeValue(_ctx, entry->fn);
		}
		for (auto &entry : _beforeSendHooks) {
			JS_FreeValue(_ctx, entry->fn);
		}
		for (auto &entry : _messageHideHooks) {
			JS_FreeValue(_ctx, entry->fn);
		}
	}
	_commands.clear();
	_messageHandlers.clear();
	_messageMenuActions.clear();
	_chatMenuActions.clear();
	_beforeSendHooks.clear();
	_messageHideHooks.clear();
	if (_ctx) {
		JS_FreeContext(_ctx);
		_ctx = nullptr;
	}
	if (_rt) {
		JS_FreeRuntime(_rt);
		_rt = nullptr;
	}
}

void Engine::createRuntime() {
	destroyRuntime();
	_rt = JS_NewRuntime();
	if (!_rt) {
		return;
	}
	JS_SetMemoryLimit(_rt, 32 * 1024 * 1024);
	JS_SetMaxStackSize(_rt, 1024 * 1024);
	JS_SetInterruptHandler(_rt, &JsBridge::InterruptHandler, this);
	_ctx = JS_NewContext(_rt);
	if (!_ctx) {
		return;
	}
	registerApiBindings();
	registerHelperBootstrap();
}

void Engine::registerApiBindings() {
	const auto global = JS_GetGlobalObject(_ctx);
	const auto ng = JS_NewObject(_ctx);
	const auto storage = JS_NewObject(_ctx);
	const auto console = JS_NewObject(_ctx);

	const auto bind = [&](JSValue obj, const char *name, JSCFunction *fn, int argc) {
		JS_SetPropertyStr(_ctx, obj, name, JS_NewCFunction(_ctx, fn, name, argc));
	};

	JS_SetPropertyStr(_ctx, ng, "version", QStringToJs(_ctx, u"1.0.0"_q));
	bind(ng, "registerScript", &JsBridge::RegisterScript, 1);
	bind(ng, "onCommand", &JsBridge::OnCommand, 2);
	bind(ng, "onMessage", &JsBridge::OnMessage, 1);
	bind(ng, "send", &JsBridge::Send, 3);
	bind(ng, "reply", &JsBridge::Reply, 4);
	bind(ng, "edit", &JsBridge::Edit, 3);
	bind(ng, "deleteMessages", &JsBridge::DeleteMessages, 3);
	bind(ng, "forward", &JsBridge::Forward, 3);
	bind(ng, "sendFile", &JsBridge::SendFile, 3);
	bind(ng, "sendFolder", &JsBridge::SendFolder, 3);
	bind(ng, "sendGif", &JsBridge::SendGif, 3);
	bind(ng, "pin", &JsBridge::Pin, 4);
	bind(ng, "unpin", &JsBridge::Unpin, 2);
	bind(ng, "archive", &JsBridge::Archive, 1);
	bind(ng, "unarchive", &JsBridge::Unarchive, 1);
	bind(ng, "mute", &JsBridge::Mute, 2);
	bind(ng, "unmute", &JsBridge::Unmute, 1);
	bind(ng, "markRead", &JsBridge::MarkRead, 1);
	bind(ng, "react", &JsBridge::React, 3);
	bind(ng, "typing", &JsBridge::Typing, 1);
	bind(ng, "getCurrentChat", &JsBridge::GetCurrentChat, 0);
	bind(ng, "getChat", &JsBridge::GetChat, 1);
	bind(ng, "getMe", &JsBridge::GetMe, 0);
	bind(ng, "getRecentMessages", &JsBridge::GetRecentMessages, 2);
	bind(ng, "setTimeout", &JsBridge::SetTimeout, 2);
	bind(ng, "setInterval", &JsBridge::SetInterval, 2);
	bind(ng, "clearTimer", &JsBridge::ClearTimer, 1);
	bind(ng, "toast", &JsBridge::Toast, 1);
	bind(ng, "log", &JsBridge::Log, 1);

	bind(storage, "get", &JsBridge::StorageGet, 1);
	bind(storage, "set", &JsBridge::StorageSet, 2);
	bind(storage, "remove", &JsBridge::StorageRemove, 1);
	JS_SetPropertyStr(_ctx, ng, "storage", storage);

	const auto theme = JS_NewObject(_ctx);
	bind(theme, "setColor", &JsBridge::ThemeSetColor, 2);
	bind(theme, "setBubbleRadius", &JsBridge::ThemeSetBubbleRadius, 1);
	bind(theme, "setWideMultiplier", &JsBridge::ThemeSetWideMultiplier, 1);
	bind(theme, "setAvatarCorners", &JsBridge::ThemeSetAvatarCorners, 1);
	bind(theme, "setWindowTitle", &JsBridge::ThemeSetWindowTitle, 1);
	bind(theme, "setWindowOpacity", &JsBridge::ThemeSetWindowOpacity, 1);
	JS_SetPropertyStr(_ctx, ng, "theme", theme);

	const auto menu = JS_NewObject(_ctx);
	bind(menu, "addMessageAction", &JsBridge::MenuAddMessageAction, 2);
	bind(menu, "addChatAction", &JsBridge::MenuAddChatAction, 2);
	JS_SetPropertyStr(_ctx, ng, "menu", menu);

	const auto hooks = JS_NewObject(_ctx);
	bind(hooks, "onBeforeSend", &JsBridge::HookOnBeforeSend, 1);
	bind(hooks, "shouldHideMessage", &JsBridge::HookShouldHideMessage, 1);
	JS_SetPropertyStr(_ctx, ng, "hooks", hooks);

	bind(console, "log", &JsBridge::Log, 1);
	bind(console, "warn", &JsBridge::Log, 1);
	bind(console, "error", &JsBridge::Log, 1);
	JS_SetPropertyStr(_ctx, global, "console", console);
	JS_SetPropertyStr(_ctx, global, "ng", ng);
	JS_FreeValue(_ctx, global);
}

void Engine::registerHelperBootstrap() {
	static constexpr auto kBootstrap = R"JS(
globalThis.__ngWrapMessage = function(m) {
  m.reply = (text, opts) => ng.reply(m.chatId, m.msgId, text, opts);
  m.send = (text, opts) => ng.send(m.chatId, text, opts);
  m.react = (emoji) => ng.react(m.chatId, m.msgId, emoji);
  m.pin = (silent, oneside) => ng.pin(m.chatId, m.msgId, silent, oneside);
  m.unpin = () => ng.unpin(m.chatId, m.msgId);
  m.archive = () => ng.archive(m.chatId);
  m.unarchive = () => ng.unarchive(m.chatId);
  m.mute = (sec) => ng.mute(m.chatId, sec);
  m.unmute = () => ng.unmute(m.chatId);
  m.del = (revoke) => ng.deleteMessages(m.chatId, [m.msgId], revoke !== false);
  return m;
};
globalThis.__ngWrapContext = function(c) {
  c.send = (text, opts) => ng.send(c.chatId, text, opts);
  c.reply = (text, opts) => {
    if (c.replyToMsgId > 0) ng.reply(c.chatId, c.replyToMsgId, text, opts);
    else ng.send(c.chatId, text, opts);
  };
  c.sendFile = (path, caption) => ng.sendFile(c.chatId, path, caption);
  c.sendFolder = (path, caption) => ng.sendFolder(c.chatId, path, caption);
  c.sendGif = (q, replyId) => ng.sendGif(c.chatId, q, replyId !== undefined ? replyId : c.replyToMsgId);
  c.pin = (msgId, silent, oneside) => ng.pin(c.chatId, msgId || c.replyToMsgId, silent, oneside);
  c.unpin = (msgId) => ng.unpin(c.chatId, msgId || c.replyToMsgId);
  c.archive = () => ng.archive(c.chatId);
  c.unarchive = () => ng.unarchive(c.chatId);
  c.mute = (sec) => ng.mute(c.chatId, sec);
  c.unmute = () => ng.unmute(c.chatId);
  c.react = (emoji, msgId) => ng.react(c.chatId, msgId || c.replyToMsgId, emoji);
  c.toast = (text) => ng.toast(text);
  return c;
};
)JS";
	const auto val = JS_Eval(
		_ctx,
		kBootstrap,
		strlen(kBootstrap),
		"<nightgram-bootstrap>",
		JS_EVAL_TYPE_GLOBAL);
	JS_FreeValue(_ctx, val);
}

void Engine::reloadAllScripts() {
	createRuntime();
	_scripts.clear();

	const auto dir = QDir(Settings::ScriptsDir());
	const auto entries = dir.entryInfoList(
		{ u"*.js"_q },
		QDir::Files | QDir::Readable,
		QDir::Name);

	for (const auto &fi : entries) {
		auto info = ScriptInfo{
			.fileName = fi.fileName(),
			.filePath = fi.absoluteFilePath(),
			.name = fi.completeBaseName(),
			.enabled = Settings::Instance().isScriptEnabled(fi.fileName()),
		};
		_scripts.push_back(std::move(info));
		if (!_scripts.back().enabled || !_ctx) {
			continue;
		}
		auto file = QFile(fi.absoluteFilePath());
		if (!file.open(QIODevice::ReadOnly)) {
			_scripts.back().error = u"Failed to open file."_q;
			continue;
		}
		const auto code = file.readAll();
		const auto fileNameUtf8 = fi.fileName().toUtf8();
		_loadingScriptIndex = int(_scripts.size()) - 1;
		_execDeadline = crl::now() + kMaxScriptExecMs;
		const auto res = JS_Eval(
			_ctx,
			code.constData(),
			size_t(code.size()),
			fileNameUtf8.constData(),
			JS_EVAL_TYPE_GLOBAL);
		_execDeadline = 0;
		_loadingScriptIndex = -1;
		if (JS_IsException(res)) {
			const auto err = ExtractJsException(_ctx);
			_scripts.back().error = err;
			appendLog(u"[Load Error: %1] %2"_q.arg(fi.fileName(), err));
		} else {
			_scripts.back().loaded = true;
		}
		JS_FreeValue(_ctx, res);
	}
	_scriptsChanged.fire({});
}

QStringList Engine::registeredCommandNames() const {
	auto names = QStringList();
	for (const auto &[k, v] : _commands) {
		names.push_back(k);
	}
	names.sort();
	return names;
}

bool Engine::installScriptFromText(
		const QString &fileName,
		const QString &code,
		QString *outError) {
	auto safe = fileName.trimmed();
	for (const auto ch : { '/', '\\', ':', '*', '?', '"', '<', '>', '|' }) {
		safe.replace(QChar(ch), '_');
	}
	if (safe.isEmpty()) {
		safe = u"script_%1.js"_q.arg(QDateTime::currentSecsSinceEpoch());
	}
	if (!safe.endsWith(u".js"_q, Qt::CaseInsensitive)) {
		safe += u".js"_q;
	}
	_suppressWatcher = true;
	const auto fullPath = Settings::ScriptsDir() + '/' + safe;
	auto file = QFile(fullPath);
	if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
		_suppressWatcher = false;
		if (outError) {
			*outError = u"Cannot write script file."_q;
		}
		return false;
	}
	file.write(code.toUtf8());
	file.close();
	Settings::Instance().setScriptEnabled(safe, true);
	reloadAllScripts();
	_lastScriptsFingerprint = computeScriptsFingerprint();
	refreshWatchedPaths();
	_suppressWatcher = false;
	for (const auto &s : _scripts) {
		if (s.fileName == safe && !s.error.isEmpty()) {
			if (outError) {
				*outError = s.error;
			}
			return false;
		}
	}
	return true;
}

void Engine::sendGifImpl(
		not_null<PeerData*> peer,
		const QString &queryOrPath,
		int savedIndex,
		MsgId replyToMsgId) {
	const auto session = &peer->session();
	const auto history = peer->owner().history(peer);
	auto action = Api::SendAction(history);
	action.clearDraft = false;
	if (replyToMsgId.bare > 0) {
		action.replyTo = FullReplyTo{
			.messageId = FullMsgId(peer->id, replyToMsgId),
		};
	}

	if (!queryOrPath.isEmpty() && QFileInfo::exists(queryOrPath) && QFileInfo(queryOrPath).isFile()) {
		auto list = Storage::PrepareMediaList(
			QStringList{ queryOrPath },
			st::sendMediaPreviewSize,
			session->premium());
		if (!list.files.empty()) {
			session->api().sendFiles(
				std::move(list),
				SendMediaType::Photo,
				nullptr,
				action);
			return;
		}
	}

	const auto &saved = session->data().stickers().savedGifs();
	if (savedIndex >= 0 || queryOrPath.trimmed().isEmpty()) {
		const auto idx = (savedIndex >= 0) ? savedIndex : 0;
		if (idx < int(saved.size())) {
			auto msg = Api::MessageToSend(action);
			Api::SendExistingDocument(std::move(msg), saved[idx]);
			return;
		}
		showFeedbackToast(u"NightGram: No saved GIF at index %1."_q.arg(idx));
		return;
	}

	const auto query = queryOrPath.trimmed();
	const auto botUsername = session->appConfig().get<QString>(
		u"gif_search_username"_q,
		u"gif"_q);

	const auto runInlineSearch = [=](not_null<UserData*> bot) {
		session->api().request(MTPmessages_GetInlineBotResults(
			MTP_flags(0),
			bot->inputUser(),
			peer->input(),
			MTPInputGeoPoint(),
			MTP_string(query),
			MTP_string()
		)).done([=](const MTPmessages_BotResults &result) {
			const auto &data = result.data();
			const auto &results = data.vresults().v;
			if (results.isEmpty()) {
				showFeedbackToast(u"NightGram: No GIF found for \"%1\"."_q.arg(query));
				return;
			}
			const auto resultId = results.front().match(
				[](const MTPDbotInlineResult &r) { return qs(r.vid()); },
				[](const MTPDbotInlineMediaResult &r) { return qs(r.vid()); });
			auto flags = MTPmessages_SendInlineBotResult::Flags(0);
			auto mtpReply = MTPInputReplyTo();
			if (replyToMsgId.bare > 0) {
				flags |= MTPmessages_SendInlineBotResult::Flag::f_reply_to;
				mtpReply = action.mtpReplyTo();
			}
			session->api().request(MTPmessages_SendInlineBotResult(
				MTP_flags(flags),
				peer->input(),
				mtpReply,
				MTP_long(base::RandomValue<uint64>()),
				data.vquery_id(),
				MTP_string(resultId),
				MTP_int(0),
				MTPInputPeer(),
				MTPInputQuickReplyShortcut(),
				MTP_long(0)
			)).done([=](const MTPUpdates &updates) {
				session->api().applyUpdates(updates);
			}).send();
		}).fail([=](const MTP::Error &error) {
			showFeedbackToast(u"NightGram GIF search failed: %1"_q.arg(error.type()));
		}).send();
	};

	if (const auto existing = session->data().peerByUsername(botUsername)) {
		if (const auto bot = existing->asUser()) {
			runInlineSearch(bot);
			return;
		}
	}
	session->api().request(MTPcontacts_ResolveUsername(
		MTP_flags(0),
		MTP_string(botUsername),
		MTP_string()
	)).done([=](const MTPcontacts_ResolvedPeer &result) {
		const auto &d = result.data();
		session->data().processUsers(d.vusers());
		if (const auto peerResolved = session->data().peerLoaded(peerFromMTP(d.vpeer()))) {
			if (const auto bot = peerResolved->asUser()) {
				runInlineSearch(bot);
			}
		}
	}).send();
}

bool Engine::executeBuiltInCommand(
		not_null<History*> history,
		const QString &cmd,
		const QStringList &args,
		const QString &rawArgs,
		FullReplyTo replyTo,
		Window::SessionController *controller) {
	const auto peer = history->peer;
	const auto session = &history->session();
	const auto replyMsgId = (replyTo.messageId.peer == peer->id)
		? replyTo.messageId.msg
		: MsgId(0);

	if (cmd == u"help"_q) {
		const auto pfx = Settings::Instance().commandPrefix();
		const auto custom = registeredCommandNames();
		auto text = u"NightGram Commands (%1): help, reload, scripts, transfers, pause, resume, pin, unpin, archive, unarchive, mute, unmute, gif, sendfolder, react, del, eval"_q.arg(pfx);
		if (!custom.isEmpty()) {
			text += u"\nScript commands: "_q + custom.join(u", "_q);
		}
		showFeedbackToast(text);
		return true;
	}
	if (cmd == u"transfers"_q) {
		const auto list = Transfer::TransferManager::Instance().trackedTransfers();
		if (list.empty()) {
			showFeedbackToast(u"NightGram: No active or paused split transfers."_q);
		} else {
			auto lines = QStringList();
			for (const auto &t : list) {
				lines.push_back(u"%1 %2 (%3/%4%5)"_q
					.arg(t.isUpload ? u"UP"_q : u"DL"_q, t.displayName)
					.arg(t.completedParts)
					.arg(std::max(1, t.totalParts))
					.arg(t.paused ? u" PAUSED"_q : QString()));
			}
			showFeedbackToast(lines.join(u" • "_q));
		}
		return true;
	}
	if (cmd == u"pause"_q) {
		auto &mgr = Transfer::TransferManager::Instance();
		if (!args.isEmpty()) {
			const auto ok = mgr.pauseTransfer(args[0]);
			showFeedbackToast(ok
				? u"NightGram: Paused transfer %1."_q.arg(args[0])
				: u"NightGram: Transfer %1 not found."_q.arg(args[0]));
		} else {
			const auto n = mgr.pauseAllTransfers();
			showFeedbackToast(u"NightGram: Paused %1 active transfer(s)."_q.arg(n));
		}
		return true;
	}
	if (cmd == u"resume"_q) {
		auto &mgr = Transfer::TransferManager::Instance();
		if (!args.isEmpty()) {
			const auto ok = mgr.resumeTransfer(args[0]);
			if (!ok) {
				showFeedbackToast(u"NightGram: Transfer %1 not found."_q.arg(args[0]));
			}
		} else {
			const auto n = mgr.resumeAllTransfers();
			showFeedbackToast(u"NightGram: Resumed %1 paused transfer(s)."_q.arg(n));
		}
		return true;
	}
	if (cmd == u"reload"_q) {
		reloadAllScripts();
		auto loaded = 0;
		auto errors = 0;
		for (const auto &s : _scripts) {
			if (s.loaded) {
				++loaded;
			} else if (!s.error.isEmpty()) {
				++errors;
			}
		}
		showFeedbackToast(
			u"NightGram: Reloaded %1 script(s)%2"_q
				.arg(loaded)
				.arg(errors ? u" (%1 error(s))"_q.arg(errors) : QString()));
		return true;
	}
	if (cmd == u"scripts"_q) {
		if (_scripts.empty()) {
			showFeedbackToast(u"No scripts in tdata/nightgram/scripts/"_q);
		} else {
			auto lines = QStringList();
			for (const auto &s : _scripts) {
				const auto st = !s.enabled
					? u"disabled"_q
					: s.loaded
					? u"active"_q
					: u"error"_q;
				lines.push_back(u"%1 [%2]"_q.arg(s.name, st));
			}
			showFeedbackToast(lines.join(u" • "_q));
		}
		return true;
	}
	if (cmd == u"pin"_q) {
		if (replyMsgId.bare <= 0) {
			showFeedbackToast(u"Reply to a message to pin it."_q);
			return true;
		}
		const auto silent = !args.isEmpty()
			&& args[0].compare(u"silent"_q, Qt::CaseInsensitive) == 0;
		PerformPin(peer, replyMsgId, false, silent, false);
		showFeedbackToast(u"Pinned message."_q);
		return true;
	}
	if (cmd == u"unpin"_q) {
		if (replyMsgId.bare <= 0) {
			showFeedbackToast(u"Reply to a message to unpin it."_q);
			return true;
		}
		PerformPin(peer, replyMsgId, true, false, false);
		showFeedbackToast(u"Unpinned message."_q);
		return true;
	}
	if (cmd == u"archive"_q) {
		session->api().toggleHistoryArchived(history, true, [=] {
			showFeedbackToast(u"Archived %1."_q.arg(peer->name()));
		});
		return true;
	}
	if (cmd == u"unarchive"_q) {
		session->api().toggleHistoryArchived(history, false, [=] {
			showFeedbackToast(u"Unarchived %1."_q.arg(peer->name()));
		});
		return true;
	}
	if (cmd == u"mute"_q) {
		const auto mins = (!args.isEmpty()) ? args[0].toInt() : 0;
		peer->owner().notifySettings().update(peer, Data::MuteValue{
			.unmute = false,
			.forever = (mins <= 0),
			.period = (mins > 0) ? (mins * 60) : 0,
		});
		showFeedbackToast(mins > 0
			? u"Muted for %1 min."_q.arg(mins)
			: u"Muted forever."_q);
		return true;
	}
	if (cmd == u"unmute"_q) {
		peer->owner().notifySettings().update(peer, Data::MuteValue{
			.unmute = true,
		});
		showFeedbackToast(u"Unmuted %1."_q.arg(peer->name()));
		return true;
	}
	if (cmd == u"gif"_q) {
		auto ok = false;
		const auto idx = rawArgs.trimmed().toInt(&ok);
		if (ok && idx >= 0) {
			sendGifImpl(peer, QString(), idx, replyMsgId);
		} else {
			sendGifImpl(peer, rawArgs.trimmed(), -1, replyMsgId);
		}
		return true;
	}
	if (cmd == u"sendfolder"_q) {
		if (!rawArgs.trimmed().isEmpty() && QFileInfo(rawArgs.trimmed()).isDir()) {
			Transfer::TransferManager::Instance().sendFolder(
				history,
				rawArgs.trimmed());
		} else if (controller) {
			Transfer::TransferManager::Instance().chooseAndSendFolder(
				controller,
				history);
		} else if (const auto w = Core::App().activeWindow()) {
			if (const auto sc = w->sessionController()) {
				Transfer::TransferManager::Instance().chooseAndSendFolder(
					sc,
					history);
			}
		}
		return true;
	}
	if (cmd == u"react"_q) {
		if (replyMsgId.bare <= 0 || args.isEmpty()) {
			showFeedbackToast(u"Reply to a message and pass an emoji: .react 🔥"_q);
			return true;
		}
		if (const auto item = peer->owner().message(peer->id, replyMsgId)) {
			item->toggleReaction(
				Data::ReactionId{ args[0] },
				HistoryReactionSource::Selector);
		}
		return true;
	}
	if (cmd == u"del"_q) {
		if (replyMsgId.bare <= 0) {
			showFeedbackToast(u"Reply to a message to delete it."_q);
			return true;
		}
		session->data().histories().deleteMessages(
			history,
			QVector<MTPint>{ MTP_int(replyMsgId) },
			true);
		return true;
	}
	if (cmd == u"eval"_q) {
		if (!_ctx || rawArgs.trimmed().isEmpty()) {
			return true;
		}
		const auto utf8 = rawArgs.toUtf8();
		_execDeadline = crl::now() + kMaxScriptExecMs;
		const auto res = JS_Eval(
			_ctx,
			utf8.constData(),
			size_t(utf8.size()),
			"<eval>",
			JS_EVAL_TYPE_GLOBAL);
		_execDeadline = 0;
		if (JS_IsException(res)) {
			showFeedbackToast(u"JS Error: %1"_q.arg(ExtractJsException(_ctx)));
		} else {
			const auto out = JsToQString(_ctx, res);
			if (!out.isEmpty()) {
				showFeedbackToast(out.left(300));
			}
		}
		JS_FreeValue(_ctx, res);
		return true;
	}
	return false;
}

bool Engine::dispatchScriptCommand(
		not_null<History*> history,
		const QString &cmd,
		const QStringList &args,
		const QString &rawArgs,
		FullReplyTo replyTo) {
	if (!_ctx) {
		return false;
	}
	const auto it = _commands.find(cmd);
	if (it == _commands.end()) {
		return false;
	}
	const auto fn = JS_DupValue(_ctx, it->second->fn);
	const auto peer = history->peer;
	const auto replyMsgId = (replyTo.messageId.peer == peer->id)
		? replyTo.messageId.msg
		: MsgId(0);

	auto ctxObj = JS_NewObject(_ctx);
	JS_SetPropertyStr(_ctx, ctxObj, "command", QStringToJs(_ctx, cmd));
	JS_SetPropertyStr(_ctx, ctxObj, "rawArgs", QStringToJs(_ctx, rawArgs));
	JS_SetPropertyStr(_ctx, ctxObj, "chatId", QStringToJs(_ctx, PeerToExternalId(peer)));
	JS_SetPropertyStr(_ctx, ctxObj, "chatTitle", QStringToJs(_ctx, peer->name()));
	JS_SetPropertyStr(_ctx, ctxObj, "replyToMsgId", JS_NewInt64(_ctx, replyMsgId.bare));

	const auto argsArr = JS_NewArray(_ctx);
	for (auto i = 0; i < args.size(); ++i) {
		JS_SetPropertyUint32(_ctx, argsArr, uint32(i), QStringToJs(_ctx, args[i]));
	}
	JS_SetPropertyStr(_ctx, ctxObj, "args", argsArr);

	const auto global = JS_GetGlobalObject(_ctx);
	const auto wrapper = JS_GetPropertyStr(_ctx, global, "__ngWrapContext");
	auto wrapped = JS_Call(_ctx, wrapper, JS_UNDEFINED, 1, &ctxObj);
	JS_FreeValue(_ctx, wrapper);
	JS_FreeValue(_ctx, global);
	JS_FreeValue(_ctx, ctxObj);

	_execDeadline = crl::now() + kMaxScriptExecMs;
	const auto res = JS_Call(_ctx, fn, JS_UNDEFINED, 1, &wrapped);
	_execDeadline = 0;
	if (JS_IsException(res)) {
		const auto err = ExtractJsException(_ctx);
		appendLog(u"[Command Error: %1] %2"_q.arg(cmd, err));
		showFeedbackToast(u"Script error in %1: %2"_q.arg(cmd, err.left(200)));
	}
	JS_FreeValue(_ctx, res);
	JS_FreeValue(_ctx, wrapped);
	JS_FreeValue(_ctx, fn);
	return true;
}

bool Engine::handleOutgoingCommand(
		not_null<History*> history,
		const QString &text,
		FullReplyTo replyTo,
		Window::SessionController *controller) {
	const auto &settings = Settings::Instance();
	if (!settings.automatorEnabled()) {
		return false;
	}
	const auto prefix = settings.commandPrefix();
	const auto trimmed = text.trimmed();
	if (prefix.isEmpty() || !trimmed.startsWith(prefix)) {
		return false;
	}
	const auto rest = trimmed.mid(prefix.size());
	if (rest.isEmpty() || rest.at(0).isSpace()) {
		return false;
	}
	// Avoid hijacking ellipsis like "..." or URLs/decimals
	if (!rest.at(0).isLetter()) {
		return false;
	}

	auto spaceIdx = -1;
	for (auto i = 0; i < rest.size(); ++i) {
		if (rest.at(i).isSpace()) {
			spaceIdx = i;
			break;
		}
	}
	const auto cmd = ((spaceIdx > 0) ? rest.left(spaceIdx) : rest).toLower();
	const auto rawArgs = (spaceIdx > 0) ? rest.mid(spaceIdx + 1).trimmed() : QString();
	const auto args = SplitCommandArgs(rawArgs);

	if (dispatchScriptCommand(history, cmd, args, rawArgs, replyTo)) {
		return true;
	}
	return executeBuiltInCommand(history, cmd, args, rawArgs, replyTo, controller);
}

void Engine::onIncomingMessage(not_null<HistoryItem*> item) {
	const auto &settings = Settings::Instance();
	if (!settings.automatorEnabled()
		|| !settings.allowIncomingTriggers()
		|| !_ctx
		|| _messageHandlers.empty()
		|| _inMessageDispatch
		|| !item->isRegular()) {
		return;
	}
	_inMessageDispatch = true;
	auto msgObj = BuildMessageJsObject(_ctx, item);
	const auto global = JS_GetGlobalObject(_ctx);
	const auto wrapper = JS_GetPropertyStr(_ctx, global, "__ngWrapMessage");
	auto wrapped = JS_Call(_ctx, wrapper, JS_UNDEFINED, 1, &msgObj);
	JS_FreeValue(_ctx, wrapper);
	JS_FreeValue(_ctx, global);
	JS_FreeValue(_ctx, msgObj);

	const auto handlersCopy = _messageHandlers;
	for (const auto &entry : handlersCopy) {
		const auto fn = JS_DupValue(_ctx, entry->fn);
		_execDeadline = crl::now() + kMaxScriptExecMs;
		const auto res = JS_Call(_ctx, fn, JS_UNDEFINED, 1, &wrapped);
		_execDeadline = 0;
		if (JS_IsException(res)) {
			appendLog(u"[onMessage Error] %1"_q.arg(ExtractJsException(_ctx)));
		}
		JS_FreeValue(_ctx, res);
		JS_FreeValue(_ctx, fn);
	}
	JS_FreeValue(_ctx, wrapped);
	_inMessageDispatch = false;
}

std::optional<QString> Engine::runBeforeSendHooks(
		not_null<History*> history,
		const QString &text,
		FullReplyTo replyTo) {
	if (!Settings::Instance().automatorEnabled()
		|| !_ctx
		|| _beforeSendHooks.empty()) {
		return text;
	}
	const auto peer = history->peer;
	const auto replyMsgId = (replyTo.messageId.peer == peer->id)
		? replyTo.messageId.msg
		: MsgId(0);
	auto currentText = text;
	const auto hooksCopy = _beforeSendHooks;
	for (const auto &entry : hooksCopy) {
		auto draftObj = JS_NewObject(_ctx);
		JS_SetPropertyStr(_ctx, draftObj, "chatId", QStringToJs(_ctx, PeerToExternalId(peer)));
		JS_SetPropertyStr(_ctx, draftObj, "chatTitle", QStringToJs(_ctx, peer->name()));
		JS_SetPropertyStr(_ctx, draftObj, "text", QStringToJs(_ctx, currentText));
		JS_SetPropertyStr(_ctx, draftObj, "replyToMsgId", JS_NewInt64(_ctx, replyMsgId.bare));

		const auto fn = JS_DupValue(_ctx, entry->fn);
		_execDeadline = crl::now() + kMaxScriptExecMs;
		const auto res = JS_Call(_ctx, fn, JS_UNDEFINED, 1, &draftObj);
		_execDeadline = 0;
		JS_FreeValue(_ctx, fn);
		JS_FreeValue(_ctx, draftObj);

		if (JS_IsException(res)) {
			appendLog(u"[onBeforeSend Error] %1"_q.arg(ExtractJsException(_ctx)));
			JS_FreeValue(_ctx, res);
			continue;
		}
		if (JS_IsNull(res) || (JS_IsBool(res) && JS_ToBool(_ctx, res) == 0)) {
			JS_FreeValue(_ctx, res);
			return std::nullopt;
		}
		if (JS_IsString(res)) {
			currentText = JsToQString(_ctx, res);
		}
		JS_FreeValue(_ctx, res);
	}
	return currentText;
}

bool Engine::shouldHideMessageByScripts(not_null<HistoryItem*> item) {
	if (!Settings::Instance().automatorEnabled()
		|| !_ctx
		|| _messageHideHooks.empty()
		|| _inFilterDispatch) {
		return false;
	}
	_inFilterDispatch = true;
	auto msgObj = BuildMessageJsObject(_ctx, item);
	auto hide = false;
	const auto hooksCopy = _messageHideHooks;
	for (const auto &entry : hooksCopy) {
		const auto fn = JS_DupValue(_ctx, entry->fn);
		_execDeadline = crl::now() + 200;
		const auto res = JS_Call(_ctx, fn, JS_UNDEFINED, 1, &msgObj);
		_execDeadline = 0;
		JS_FreeValue(_ctx, fn);
		if (JS_IsException(res)) {
			appendLog(u"[shouldHideMessage Error] %1"_q.arg(ExtractJsException(_ctx)));
			JS_FreeValue(_ctx, res);
			continue;
		}
		const auto val = JS_ToBool(_ctx, res);
		JS_FreeValue(_ctx, res);
		if (val > 0) {
			hide = true;
			break;
		}
	}
	JS_FreeValue(_ctx, msgObj);
	_inFilterDispatch = false;
	return hide;
}

std::vector<ExtensionMenuItem> Engine::messageMenuActions() const {
	auto result = std::vector<ExtensionMenuItem>();
	if (!Settings::Instance().automatorEnabled()) {
		return result;
	}
	result.reserve(_messageMenuActions.size());
	for (const auto &entry : _messageMenuActions) {
		result.push_back({ entry->id, entry->label });
	}
	return result;
}

void Engine::triggerMessageMenuAction(int actionId, not_null<HistoryItem*> item) {
	if (!_ctx || !Settings::Instance().automatorEnabled()) {
		return;
	}
	for (const auto &entry : _messageMenuActions) {
		if (entry->id != actionId) {
			continue;
		}
		auto msgObj = BuildMessageJsObject(_ctx, item);
		const auto global = JS_GetGlobalObject(_ctx);
		const auto wrapper = JS_GetPropertyStr(_ctx, global, "__ngWrapMessage");
		auto wrapped = JS_Call(_ctx, wrapper, JS_UNDEFINED, 1, &msgObj);
		JS_FreeValue(_ctx, wrapper);
		JS_FreeValue(_ctx, global);
		JS_FreeValue(_ctx, msgObj);

		const auto fn = JS_DupValue(_ctx, entry->fn);
		_execDeadline = crl::now() + kMaxScriptExecMs;
		const auto res = JS_Call(_ctx, fn, JS_UNDEFINED, 1, &wrapped);
		_execDeadline = 0;
		if (JS_IsException(res)) {
			const auto err = ExtractJsException(_ctx);
			appendLog(u"[Menu Action Error] %1"_q.arg(err));
			showFeedbackToast(u"Extension error: %1"_q.arg(err.left(180)));
		}
		JS_FreeValue(_ctx, res);
		JS_FreeValue(_ctx, fn);
		JS_FreeValue(_ctx, wrapped);
		return;
	}
}

std::vector<ExtensionMenuItem> Engine::chatMenuActions() const {
	auto result = std::vector<ExtensionMenuItem>();
	if (!Settings::Instance().automatorEnabled()) {
		return result;
	}
	result.reserve(_chatMenuActions.size());
	for (const auto &entry : _chatMenuActions) {
		result.push_back({ entry->id, entry->label });
	}
	return result;
}

void Engine::triggerChatMenuAction(int actionId, not_null<PeerData*> peer) {
	if (!_ctx || !Settings::Instance().automatorEnabled()) {
		return;
	}
	for (const auto &entry : _chatMenuActions) {
		if (entry->id != actionId) {
			continue;
		}
		auto chatObj = BuildChatJsObject(_ctx, peer);
		const auto fn = JS_DupValue(_ctx, entry->fn);
		_execDeadline = crl::now() + kMaxScriptExecMs;
		const auto res = JS_Call(_ctx, fn, JS_UNDEFINED, 1, &chatObj);
		_execDeadline = 0;
		if (JS_IsException(res)) {
			const auto err = ExtractJsException(_ctx);
			appendLog(u"[Chat Action Error] %1"_q.arg(err));
			showFeedbackToast(u"Extension error: %1"_q.arg(err.left(180)));
		}
		JS_FreeValue(_ctx, res);
		JS_FreeValue(_ctx, fn);
		JS_FreeValue(_ctx, chatObj);
		return;
	}
}

void Engine::appendLog(const QString &line) {
	const auto path = Settings::StorageDir() + u"/automator.log"_q;
	auto file = QFile(path);
	if (file.open(QIODevice::WriteOnly | QIODevice::Append)) {
		const auto stamp = QDateTime::currentDateTime().toString(Qt::ISODate);
		const auto entry = u"[%1] %2\n"_q.arg(stamp, line).toUtf8();
		file.write(entry);
	}
}

void Engine::showFeedbackToast(const QString &text) {
	if (!Settings::Instance().commandFeedbackToasts() || text.isEmpty()) {
		return;
	}
	if (Core::IsAppLaunched()) {
		if (const auto window = Core::App().activeWindow()) {
			if (const auto controller = window->sessionController()) {
				controller->showToast(text);
				return;
			}
		}
	}
	Ui::Toast::Show(text);
}

} // namespace NightGram::Automator
