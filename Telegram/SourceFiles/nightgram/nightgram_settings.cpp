#include "nightgram/nightgram_settings.h"

#include "ayu/ayu_settings.h"
#include "core/application.h"
#include "window/window_controller.h"

#include <QtCore/QDir>
#include <QtCore/QFile>
#include <QtCore/QStandardPaths>
#include <algorithm>

namespace NightGram {
namespace {

constexpr auto kBytesPerMb = int64(1024) * 1024;

[[nodiscard]] QString SettingsPath() {
	return cWorkingDir() + u"tdata/nightgram_settings.json"_q;
}

} // namespace

Settings &Settings::Instance() {
	static auto instance = Settings();
	return instance;
}

QString Settings::ScriptsDir() {
	const auto dir = cWorkingDir() + u"tdata/nightgram/scripts"_q;
	QDir().mkpath(dir);
	return dir;
}

QString Settings::StorageDir() {
	const auto dir = cWorkingDir() + u"tdata/nightgram/storage"_q;
	QDir().mkpath(dir);
	return dir;
}

QString Settings::TempTransferDir() {
	const auto dir = cWorkingDir() + u"tdata/nightgram/transfers"_q;
	QDir().mkpath(dir);
	return dir;
}

QString Settings::CheckpointsDir() {
	const auto dir = TempTransferDir() + u"/checkpoints"_q;
	QDir().mkpath(dir);
	return dir;
}

QString Settings::DefaultExtractDir() {
	auto base = QStandardPaths::writableLocation(
		QStandardPaths::DownloadLocation);
	if (base.isEmpty()) {
		base = cWorkingDir() + u"Downloads"_q;
	}
	const auto dir = base + u"/NightGram"_q;
	QDir().mkpath(dir);
	return dir;
}

int64 Settings::splitThresholdBytes() const {
	return int64(std::clamp(_splitThresholdMb.current(), 1, 3900)) * kBytesPerMb;
}

int64 Settings::splitPartSizeBytes() const {
	const auto maxPart = std::min(_splitThresholdMb.current(), 3800);
	return int64(std::clamp(_splitPartSizeMb.current(), 1, std::max(1, maxPart)))
		* kBytesPerMb;
}

bool Settings::isInactiveChatExempt(uint64 peerIdValue) const {
	return _exemptInactiveChats.contains(peerIdValue);
}

void Settings::setInactiveChatExempt(uint64 peerIdValue, bool exempt) {
	if (exempt) {
		_exemptInactiveChats.insert(peerIdValue);
	} else {
		_exemptInactiveChats.erase(peerIdValue);
	}
	Save();
	_inactiveLayoutChanged.fire({});
}

bool Settings::isScriptEnabled(const QString &fileName) const {
	return !_disabledScripts.contains(fileName);
}

void Settings::setScriptEnabled(const QString &fileName, bool enabled) {
	if (enabled) {
		_disabledScripts.erase(fileName);
	} else {
		_disabledScripts.insert(fileName);
	}
	Save();
}

void Settings::setAutomatorEnabled(bool val) {
	if (_automatorEnabled.current() == val) {
		return;
	}
	_automatorEnabled = val;
	Save();
}

void Settings::setCommandPrefix(const QString &val) {
	const auto trimmed = val.trimmed();
	const auto normalized = trimmed.isEmpty() ? u"."_q : trimmed.left(4);
	if (_commandPrefix.current() == normalized) {
		return;
	}
	_commandPrefix = normalized;
	Save();
}

void Settings::setAllowIncomingTriggers(bool val) {
	if (_allowIncomingTriggers.current() == val) {
		return;
	}
	_allowIncomingTriggers = val;
	Save();
}

void Settings::setCommandFeedbackToasts(bool val) {
	if (_commandFeedbackToasts.current() == val) {
		return;
	}
	_commandFeedbackToasts = val;
	Save();
}

void Settings::setAutoZipFolders(bool val) {
	if (_autoZipFolders.current() == val) {
		return;
	}
	_autoZipFolders = val;
	Save();
}

void Settings::setAutoExtractFolders(bool val) {
	if (_autoExtractFolders.current() == val) {
		return;
	}
	_autoExtractFolders = val;
	Save();
}

void Settings::setAutoSplitLargeFiles(bool val) {
	if (_autoSplitLargeFiles.current() == val) {
		return;
	}
	_autoSplitLargeFiles = val;
	Save();
}

void Settings::setSplitThresholdMb(int val) {
	const auto clamped = std::clamp(val, 1, 3900);
	if (_splitThresholdMb.current() == clamped) {
		return;
	}
	_splitThresholdMb = clamped;
	if (_splitPartSizeMb.current() > clamped) {
		_splitPartSizeMb = clamped;
	}
	Save();
}

void Settings::setSplitPartSizeMb(int val) {
	const auto clamped = std::clamp(val, 1, std::min(_splitThresholdMb.current(), 3800));
	if (_splitPartSizeMb.current() == clamped) {
		return;
	}
	_splitPartSizeMb = clamped;
	Save();
}

void Settings::setCollapseSplitBundles(bool val) {
	if (_collapseSplitBundles.current() == val) {
		return;
	}
	_collapseSplitBundles = val;
	Save();
}

void Settings::setVerifyBundleChecksums(bool val) {
	if (_verifyBundleChecksums.current() == val) {
		return;
	}
	_verifyBundleChecksums = val;
	Save();
}

void Settings::setCleanupTempFiles(bool val) {
	if (_cleanupTempFiles.current() == val) {
		return;
	}
	_cleanupTempFiles = val;
	Save();
}

void Settings::setTurboTransferBoost(bool val) {
	if (_turboTransferBoost.current() == val) {
		return;
	}
	_turboTransferBoost = val;
	Save();
}

void Settings::setParallelTransferStreams(int val) {
	const auto clamped = std::clamp(val, 1, 8);
	if (_parallelTransferStreams.current() == clamped) {
		return;
	}
	_parallelTransferStreams = clamped;
	Save();
}

void Settings::setContactSignupDeleteAction(bool val) {
	if (_contactSignupDeleteAction.current() == val) {
		return;
	}
	_contactSignupDeleteAction = val;
	Save();
}

void Settings::setAutoCollapseInactiveChats(bool val) {
	if (_autoCollapseInactiveChats.current() == val) {
		return;
	}
	_autoCollapseInactiveChats = val;
	Save();
	_inactiveLayoutChanged.fire({});
}

void Settings::setInactiveChatDays(int val) {
	const auto clamped = std::clamp(val, 1, 365);
	if (_inactiveChatDays.current() == clamped) {
		return;
	}
	_inactiveChatDays = clamped;
	Save();
	_inactiveLayoutChanged.fire({});
}

void Settings::setInactiveBotDays(int val) {
	const auto clamped = std::clamp(val, 1, 365);
	if (_inactiveBotDays.current() == clamped) {
		return;
	}
	_inactiveBotDays = clamped;
	Save();
	_inactiveLayoutChanged.fire({});
}

void Settings::setAutoEnableLocalPremium(bool val) {
	if (_autoEnableLocalPremium.current() == val) {
		return;
	}
	_autoEnableLocalPremium = val;
	if (val) {
		AyuSettings::getInstance().setLocalPremium(true);
		AyuSettings::getInstance().setDisableAds(true);
	}
	Save();
}

void Settings::setCustomWindowTitle(const QString &val) {
	const auto trimmed = val.trimmed();
	if (_customWindowTitle.current() == trimmed) {
		return;
	}
	_customWindowTitle = trimmed;
	Save();
	if (Core::IsAppLaunched()) {
		if (const auto window = Core::App().activeWindow()) {
			window->widget()->updateTitle();
		}
	}
}

void Settings::setHideAllAdsAndPromos(bool val) {
	if (_hideAllAdsAndPromos.current() == val) {
		return;
	}
	_hideAllAdsAndPromos = val;
	if (val) {
		AyuSettings::getInstance().setDisableAds(true);
	}
	Save();
}

void Settings::loadFromJson(const nlohmann::json &j) {
	_automatorEnabled = j.value("automatorEnabled", true);
	_commandPrefix = QString::fromStdString(j.value("commandPrefix", std::string(".")));
	if (_commandPrefix.current().isEmpty()) {
		_commandPrefix = u"."_q;
	}
	_allowIncomingTriggers = j.value("allowIncomingTriggers", true);
	_commandFeedbackToasts = j.value("commandFeedbackToasts", true);

	_disabledScripts.clear();
	if (j.contains("disabledScripts") && j["disabledScripts"].is_array()) {
		for (const auto &entry : j["disabledScripts"]) {
			if (entry.is_string()) {
				_disabledScripts.insert(
					QString::fromStdString(entry.get<std::string>()));
			}
		}
	}

	_autoZipFolders = j.value("autoZipFolders", true);
	_autoExtractFolders = j.value("autoExtractFolders", true);
	_autoSplitLargeFiles = j.value("autoSplitLargeFiles", true);
	_splitThresholdMb = std::clamp(j.value("splitThresholdMb", 1900), 1, 3900);
	_splitPartSizeMb = std::clamp(
		j.value("splitPartSizeMb", 1800),
		1,
		std::min(_splitThresholdMb.current(), 3800));
	_collapseSplitBundles = j.value("collapseSplitBundles", true);
	_verifyBundleChecksums = j.value("verifyBundleChecksums", true);
	_cleanupTempFiles = j.value("cleanupTempFiles", true);

	_turboTransferBoost = j.value("turboTransferBoost", true);
	_parallelTransferStreams = std::clamp(j.value("parallelTransferStreams", 4), 1, 8);

	_contactSignupDeleteAction = j.value("contactSignupDeleteAction", true);

	_autoCollapseInactiveChats = j.value("autoCollapseInactiveChats", true);
	_inactiveChatDays = std::clamp(j.value("inactiveChatDays", 30), 1, 365);
	_inactiveBotDays = std::clamp(j.value("inactiveBotDays", 7), 1, 365);

	_exemptInactiveChats.clear();
	if (j.contains("exemptInactiveChats") && j["exemptInactiveChats"].is_array()) {
		for (const auto &entry : j["exemptInactiveChats"]) {
			if (entry.is_number_unsigned()) {
				_exemptInactiveChats.insert(entry.get<uint64>());
			} else if (entry.is_number_integer()) {
				_exemptInactiveChats.insert(uint64(entry.get<int64>()));
			}
		}
	}

	_autoEnableLocalPremium = j.value("autoEnableLocalPremium", true);
	_customWindowTitle = QString::fromStdString(
		j.value("customWindowTitle", std::string("NightGram")));
	_hideAllAdsAndPromos = j.value("hideAllAdsAndPromos", true);
}

nlohmann::json Settings::saveToJson() const {
	auto disabled = nlohmann::json::array();
	for (const auto &name : _disabledScripts) {
		disabled.push_back(name.toStdString());
	}
	auto exempt = nlohmann::json::array();
	for (const auto id : _exemptInactiveChats) {
		exempt.push_back(id);
	}
	return nlohmann::json{
		{ "automatorEnabled", _automatorEnabled.current() },
		{ "commandPrefix", _commandPrefix.current().toStdString() },
		{ "allowIncomingTriggers", _allowIncomingTriggers.current() },
		{ "commandFeedbackToasts", _commandFeedbackToasts.current() },
		{ "disabledScripts", std::move(disabled) },
		{ "autoZipFolders", _autoZipFolders.current() },
		{ "autoExtractFolders", _autoExtractFolders.current() },
		{ "autoSplitLargeFiles", _autoSplitLargeFiles.current() },
		{ "splitThresholdMb", _splitThresholdMb.current() },
		{ "splitPartSizeMb", _splitPartSizeMb.current() },
		{ "collapseSplitBundles", _collapseSplitBundles.current() },
		{ "verifyBundleChecksums", _verifyBundleChecksums.current() },
		{ "cleanupTempFiles", _cleanupTempFiles.current() },
		{ "turboTransferBoost", _turboTransferBoost.current() },
		{ "parallelTransferStreams", _parallelTransferStreams.current() },
		{ "contactSignupDeleteAction", _contactSignupDeleteAction.current() },
		{ "autoCollapseInactiveChats", _autoCollapseInactiveChats.current() },
		{ "inactiveChatDays", _inactiveChatDays.current() },
		{ "inactiveBotDays", _inactiveBotDays.current() },
		{ "exemptInactiveChats", std::move(exempt) },
		{ "autoEnableLocalPremium", _autoEnableLocalPremium.current() },
		{ "customWindowTitle", _customWindowTitle.current().toStdString() },
		{ "hideAllAdsAndPromos", _hideAllAdsAndPromos.current() },
	};
}

void Settings::Load() {
	auto file = QFile(SettingsPath());
	if (!file.exists() || !file.open(QIODevice::ReadOnly)) {
		Save();
		return;
	}
	const auto raw = file.readAll();
	file.close();
	try {
		const auto parsed = nlohmann::json::parse(raw.constData(), raw.constData() + raw.size());
		Instance().loadFromJson(parsed);
	} catch (...) {
		Save();
	}
}

void Settings::Save() {
	const auto path = SettingsPath();
	QDir().mkpath(QFileInfo(path).absolutePath());
	auto file = QFile(path);
	if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
		return;
	}
	const auto dump = Instance().saveToJson().dump(2);
	file.write(dump.data(), qint64(dump.size()));
	file.close();
}

} // namespace NightGram
