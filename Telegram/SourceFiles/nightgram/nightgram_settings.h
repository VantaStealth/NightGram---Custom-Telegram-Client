#pragma once

#include "ayu/libs/json.hpp"
#include "rpl/event_stream.h"
#include "rpl/producer.h"
#include "rpl/variable.h"

#include <QtCore/QString>
#include <unordered_set>

namespace NightGram {

class Settings {
public:
	Settings(const Settings &) = delete;
	Settings &operator=(const Settings &) = delete;

	[[nodiscard]] static Settings &Instance();

	static void Load();
	static void Save();

	[[nodiscard]] static QString ScriptsDir();
	[[nodiscard]] static QString StorageDir();
	[[nodiscard]] static QString TempTransferDir();
	[[nodiscard]] static QString CheckpointsDir();
	[[nodiscard]] static QString DefaultExtractDir();

	[[nodiscard]] bool automatorEnabled() const { return _automatorEnabled.current(); }
	[[nodiscard]] const QString &commandPrefix() const { return _commandPrefix.current(); }
	[[nodiscard]] bool allowIncomingTriggers() const { return _allowIncomingTriggers.current(); }
	[[nodiscard]] bool commandFeedbackToasts() const { return _commandFeedbackToasts.current(); }

	[[nodiscard]] bool autoZipFolders() const { return _autoZipFolders.current(); }
	[[nodiscard]] bool autoExtractFolders() const { return _autoExtractFolders.current(); }
	[[nodiscard]] bool autoSplitLargeFiles() const { return _autoSplitLargeFiles.current(); }
	[[nodiscard]] int splitThresholdMb() const { return _splitThresholdMb.current(); }
	[[nodiscard]] int splitPartSizeMb() const { return _splitPartSizeMb.current(); }
	[[nodiscard]] int64 splitThresholdBytes() const;
	[[nodiscard]] int64 splitPartSizeBytes() const;
	[[nodiscard]] bool collapseSplitBundles() const { return _collapseSplitBundles.current(); }
	[[nodiscard]] bool verifyBundleChecksums() const { return _verifyBundleChecksums.current(); }
	[[nodiscard]] bool cleanupTempFiles() const { return _cleanupTempFiles.current(); }

	[[nodiscard]] bool turboTransferBoost() const { return _turboTransferBoost.current(); }
	[[nodiscard]] int parallelTransferStreams() const { return _parallelTransferStreams.current(); }

	[[nodiscard]] bool contactSignupDeleteAction() const { return _contactSignupDeleteAction.current(); }

	[[nodiscard]] bool autoCollapseInactiveChats() const { return _autoCollapseInactiveChats.current(); }
	[[nodiscard]] int inactiveChatDays() const { return _inactiveChatDays.current(); }
	[[nodiscard]] int inactiveBotDays() const { return _inactiveBotDays.current(); }
	[[nodiscard]] bool isInactiveChatExempt(uint64 peerIdValue) const;
	void setInactiveChatExempt(uint64 peerIdValue, bool exempt);

	[[nodiscard]] bool autoEnableLocalPremium() const { return _autoEnableLocalPremium.current(); }
	[[nodiscard]] const QString &customWindowTitle() const { return _customWindowTitle.current(); }
	[[nodiscard]] bool hideAllAdsAndPromos() const { return _hideAllAdsAndPromos.current(); }

	[[nodiscard]] bool isScriptEnabled(const QString &fileName) const;
	void setScriptEnabled(const QString &fileName, bool enabled);
	[[nodiscard]] const std::unordered_set<QString> &disabledScripts() const {
		return _disabledScripts;
	}

	void setAutomatorEnabled(bool val);
	void setCommandPrefix(const QString &val);
	void setAllowIncomingTriggers(bool val);
	void setCommandFeedbackToasts(bool val);

	void setAutoZipFolders(bool val);
	void setAutoExtractFolders(bool val);
	void setAutoSplitLargeFiles(bool val);
	void setSplitThresholdMb(int val);
	void setSplitPartSizeMb(int val);
	void setCollapseSplitBundles(bool val);
	void setVerifyBundleChecksums(bool val);
	void setCleanupTempFiles(bool val);

	void setTurboTransferBoost(bool val);
	void setParallelTransferStreams(int val);

	void setContactSignupDeleteAction(bool val);

	void setAutoCollapseInactiveChats(bool val);
	void setInactiveChatDays(int val);
	void setInactiveBotDays(int val);

	void setAutoEnableLocalPremium(bool val);
	void setCustomWindowTitle(const QString &val);
	void setHideAllAdsAndPromos(bool val);

	[[nodiscard]] rpl::producer<bool> automatorEnabledValue() const { return _automatorEnabled.value(); }
	[[nodiscard]] rpl::producer<QString> commandPrefixValue() const { return _commandPrefix.value(); }
	[[nodiscard]] rpl::producer<int> splitThresholdMbValue() const { return _splitThresholdMb.value(); }
	[[nodiscard]] rpl::producer<int> splitPartSizeMbValue() const { return _splitPartSizeMb.value(); }
	[[nodiscard]] rpl::producer<int> parallelTransferStreamsValue() const { return _parallelTransferStreams.value(); }
	[[nodiscard]] rpl::producer<int> inactiveChatDaysValue() const { return _inactiveChatDays.value(); }
	[[nodiscard]] rpl::producer<int> inactiveBotDaysValue() const { return _inactiveBotDays.value(); }
	[[nodiscard]] rpl::producer<> inactiveLayoutChanged() const { return _inactiveLayoutChanged.events(); }
	[[nodiscard]] rpl::producer<bool> collapseSplitBundlesChanges() const { return _collapseSplitBundles.changes(); }
	[[nodiscard]] rpl::producer<QString> customWindowTitleValue() const { return _customWindowTitle.value(); }
	[[nodiscard]] rpl::producer<QString> customWindowTitleChanges() const { return _customWindowTitle.changes(); }

private:
	Settings() = default;

	void loadFromJson(const nlohmann::json &j);
	[[nodiscard]] nlohmann::json saveToJson() const;

	rpl::variable<bool> _automatorEnabled = true;
	rpl::variable<QString> _commandPrefix = u"."_q;
	rpl::variable<bool> _allowIncomingTriggers = true;
	rpl::variable<bool> _commandFeedbackToasts = true;
	std::unordered_set<QString> _disabledScripts;

	rpl::variable<bool> _autoZipFolders = true;
	rpl::variable<bool> _autoExtractFolders = true;
	rpl::variable<bool> _autoSplitLargeFiles = true;
	rpl::variable<int> _splitThresholdMb = 1900;
	rpl::variable<int> _splitPartSizeMb = 1800;
	rpl::variable<bool> _collapseSplitBundles = true;
	rpl::variable<bool> _verifyBundleChecksums = true;
	rpl::variable<bool> _cleanupTempFiles = true;

	rpl::variable<bool> _turboTransferBoost = true;
	rpl::variable<int> _parallelTransferStreams = 4;

	rpl::variable<bool> _contactSignupDeleteAction = true;

	rpl::variable<bool> _autoCollapseInactiveChats = true;
	rpl::variable<int> _inactiveChatDays = 30;
	rpl::variable<int> _inactiveBotDays = 7;
	std::unordered_set<uint64> _exemptInactiveChats;
	rpl::event_stream<> _inactiveLayoutChanged;

	rpl::variable<bool> _autoEnableLocalPremium = true;
	rpl::variable<QString> _customWindowTitle = u"NightGram"_q;
	rpl::variable<bool> _hideAllAdsAndPromos = true;

};

} // namespace NightGram
