#pragma once

#include "api/api_common.h"
#include "base/basic_types.h"
#include "rpl/event_stream.h"
#include "rpl/producer.h"

#include <QtCore/QFileSystemWatcher>
#include <QtCore/QString>
#include <QtCore/QTimer>
#include <memory>
#include <optional>
#include <unordered_map>
#include <vector>

class History;
class HistoryItem;
class PeerData;

namespace Main {
class Session;
} // namespace Main

namespace Ui {
class PopupMenu;
} // namespace Ui

namespace Window {
class SessionController;
} // namespace Window

struct JSRuntime;
struct JSContext;

namespace NightGram::Automator {

struct ScriptInfo {
	QString fileName;
	QString filePath;
	QString name;
	QString version;
	QString description;
	QString author;
	bool enabled = true;
	bool loaded = false;
	QString error;
};

struct ExtensionMenuItem {
	int id = 0;
	QString label;
};

class Engine {
public:
	Engine(const Engine &) = delete;
	Engine &operator=(const Engine &) = delete;

	[[nodiscard]] static Engine &Instance();

	void init();
	void shutdown();
	void reloadAllScripts();
	void ensureStarterFiles();

	[[nodiscard]] const std::vector<ScriptInfo> &scripts() const {
		return _scripts;
	}
	[[nodiscard]] QStringList registeredCommandNames() const;
	[[nodiscard]] rpl::producer<> scriptsChanged() const {
		return _scriptsChanged.events();
	}

	[[nodiscard]] bool installScriptFromText(
		const QString &fileName,
		const QString &code,
		QString *outError = nullptr);

	[[nodiscard]] bool handleOutgoingCommand(
		not_null<History*> history,
		const QString &text,
		FullReplyTo replyTo,
		Window::SessionController *controller = nullptr);

	// Returns std::nullopt to cancel sending, or the (possibly modified) outgoing text.
	[[nodiscard]] std::optional<QString> runBeforeSendHooks(
		not_null<History*> history,
		const QString &text,
		FullReplyTo replyTo);

	[[nodiscard]] bool shouldHideMessageByScripts(not_null<HistoryItem*> item);

	[[nodiscard]] std::vector<ExtensionMenuItem> messageMenuActions() const;
	void triggerMessageMenuAction(int actionId, not_null<HistoryItem*> item);

	[[nodiscard]] std::vector<ExtensionMenuItem> chatMenuActions() const;
	void triggerChatMenuAction(int actionId, not_null<PeerData*> peer);

	void onIncomingMessage(not_null<HistoryItem*> item);

	void appendLog(const QString &line);
	[[nodiscard]] static QString AiPromptText();

private:
	Engine() = default;
	~Engine();

	void destroyRuntime();
	void createRuntime();
	void registerApiBindings();
	void registerHelperBootstrap();
	void clearAllTimers();
	void setupFileWatcher();
	void refreshWatchedPaths();
	void scheduleWatchedReload();
	[[nodiscard]] QString computeScriptsFingerprint() const;

	[[nodiscard]] bool executeBuiltInCommand(
		not_null<History*> history,
		const QString &cmd,
		const QStringList &args,
		const QString &rawArgs,
		FullReplyTo replyTo,
		Window::SessionController *controller);

	[[nodiscard]] bool dispatchScriptCommand(
		not_null<History*> history,
		const QString &cmd,
		const QStringList &args,
		const QString &rawArgs,
		FullReplyTo replyTo);

	void sendGifImpl(
		not_null<PeerData*> peer,
		const QString &queryOrPath,
		int savedIndex,
		MsgId replyToMsgId);

	void showFeedbackToast(const QString &text);

	struct CommandEntry;
	struct MessageHandlerEntry;
	struct MenuActionEntry;
	struct HookEntry;
	struct TimerEntry;

	JSRuntime *_rt = nullptr;
	JSContext *_ctx = nullptr;
	crl::time _execDeadline = 0;

	std::vector<ScriptInfo> _scripts;
	int _loadingScriptIndex = -1;

	std::unordered_map<QString, std::shared_ptr<CommandEntry>> _commands;
	std::vector<std::shared_ptr<MessageHandlerEntry>> _messageHandlers;
	std::vector<std::shared_ptr<MenuActionEntry>> _messageMenuActions;
	std::vector<std::shared_ptr<MenuActionEntry>> _chatMenuActions;
	std::vector<std::shared_ptr<HookEntry>> _beforeSendHooks;
	std::vector<std::shared_ptr<HookEntry>> _messageHideHooks;
	std::unordered_map<int, std::unique_ptr<TimerEntry>> _timers;
	int _nextTimerId = 1;
	int _nextMenuActionId = 1;

	bool _inMessageDispatch = false;
	bool _inFilterDispatch = false;
	bool _suppressWatcher = false;
	QString _lastScriptsFingerprint;
	std::unique_ptr<QFileSystemWatcher> _watcher;
	std::unique_ptr<QTimer> _watchDebounceTimer;
	rpl::event_stream<> _scriptsChanged;

	friend struct JsBridge;

};

} // namespace NightGram::Automator
