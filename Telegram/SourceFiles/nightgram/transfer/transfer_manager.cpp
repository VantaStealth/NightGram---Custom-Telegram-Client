#include "nightgram/transfer/transfer_manager.h"

#include "apiwrap.h"
#include "ayu/libs/json.hpp"
#include "ayu/ui/toasts.h"
#include "core/application.h"
#include "core/file_utilities.h"
#include "data/data_document.h"
#include "data/data_file_origin.h"
#include "data/data_histories.h"
#include "data/data_media_types.h"
#include "data/data_peer.h"
#include "data/data_session.h"
#include "data/data_user.h"
#include "history/history.h"
#include "history/history_item.h"
#include "main/main_account.h"
#include "main/main_domain.h"
#include "main/main_session.h"
#include "nightgram/nightgram_settings.h"
#include "nightgram/transfer/zip_utils.h"
#include "storage/file_upload.h"
#include "storage/localimageloader.h"
#include "storage/storage_media_prepare.h"
#include "styles/style_boxes.h"
#include "ui/boxes/confirm_box.h"
#include "ui/chat/attach/attach_prepare.h"
#include "ui/toast/toast.h"
#include "window/window_controller.h"
#include "window/window_session_controller.h"

#include <QtCore/QDir>
#include <QtCore/QFile>
#include <QtCore/QFileInfo>
#include <QtCore/QStorageInfo>
#include <QtCore/QTimer>
#include <QtCore/QUrl>
#include <QtGui/QDesktopServices>
#include <algorithm>
#include <unordered_map>

namespace NightGram::Transfer {

struct TransferManager::SplitUploadJob {
	Main::Session *session = nullptr;
	PeerId peerId = 0;
	QString bundleId;
	BundleKind kind = BundleKind::File;
	QString displayName;
	QString sourcePath;
	int64 totalSize = 0;
	int64 partSizeBytes = 0;
	int totalParts = 0;
	QString totalSha256;
	QString userCaption;
	Api::SendOptions options;
	QString tempDir;
	bool deleteSourceAfter = false;
	SplitStorageMode storageMode = SplitStorageMode::LowDiskStreaming;
	bool preparing = false;
	bool paused = false;
	QString pauseReason;
	std::vector<BundlePartRecord> records;
	std::vector<QString> partTempPaths;
	std::vector<bool> partDispatched;
	std::vector<bool> partPreSplitReady;
	std::unordered_map<FullMsgId, int> activeUploadItems;
	int inFlightUploads = 0;
	int completedParts = 0;
	bool sendingManifest = false;
	std::shared_ptr<std::atomic_bool> cancelled = std::make_shared<std::atomic_bool>(false);
};

struct TransferManager::BundleDownloadJob {
	Main::Session *session = nullptr;
	FullMsgId manifestId;
	BundleManifest manifest;
	QString destParentDir;
	QString tempDir;
	QString manifestJsonPath;
	bool manifestJsonLoaded = false;
	DocumentData *waitingManifestDoc = nullptr;
	int completedParts = 0;
	bool finishing = false;
	bool paused = false;
	QString pauseReason;
	std::vector<bool> partStarted;
	std::unordered_map<DocumentData*, int> activePartDocs;
	std::unordered_map<int, QString> partTargetPaths;
	QStringList downloadedPartPaths;
	std::shared_ptr<std::atomic_bool> cancelled = std::make_shared<std::atomic_bool>(false);
};

struct TransferManager::PendingFolderExtract {
	Main::Session *session = nullptr;
	FullMsgId itemId;
	QString destParentDir;
	QString preferredName;
	QString targetZipPath;
};

namespace {

constexpr auto kSafetyFreeFloorBytes = int64(15) * 1024 * 1024 * 1024;

[[nodiscard]] Main::Session *ResolveActiveSession() {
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

[[nodiscard]] PeerData *ResolvePeer(not_null<Main::Session*> session, PeerId peerId) {
	if (peerId == session->userPeerId()) {
		return session->user();
	}
	return session->data().peerLoaded(peerId);
}

struct StorageModeDecision {
	SplitStorageMode mode = SplitStorageMode::LowDiskStreaming;
	int64 availableBytes = -1;
};

[[nodiscard]] StorageModeDecision ChooseUploadStorageMode(
		const QString &tempDir,
		int64 sourceSizeBytes) {
	QDir().mkpath(tempDir);
	const auto storage = QStorageInfo(tempDir);
	const auto available = storage.isValid() ? int64(storage.bytesAvailable()) : int64(-1);
	if (available > 0
		&& available > sourceSizeBytes
		&& (available - sourceSizeBytes) > kSafetyFreeFloorBytes) {
		return { SplitStorageMode::FastPreSplit, available };
	}
	return { SplitStorageMode::LowDiskStreaming, available };
}

[[nodiscard]] QStringList MakeEmptyStringList(int count) {
	auto list = QStringList();
	list.reserve(count);
	for (auto i = 0; i < count; ++i) {
		list.push_back(QString());
	}
	return list;
}

[[nodiscard]] QString CheckpointPath(const QString &bundleId) {
	return Settings::CheckpointsDir()
		+ '/'
		+ SanitizeFileComponent(bundleId)
		+ u".json"_q;
}

void CleanupDirLater(const QString &dirPath) {
	if (dirPath.isEmpty() || !Settings::Instance().cleanupTempFiles()) {
		return;
	}
	crl::async([dirPath] {
		QDir(dirPath).removeRecursively();
	});
}

void CleanupFileLater(const QString &filePath) {
	if (filePath.isEmpty() || !Settings::Instance().cleanupTempFiles()) {
		return;
	}
	crl::async([filePath] {
		QFile::remove(filePath);
	});
}

} // namespace

TransferManager &TransferManager::Instance() {
	static auto instance = TransferManager();
	return instance;
}

void TransferManager::init() {
	QDir().mkpath(Settings::TempTransferDir());
	QDir().mkpath(Settings::CheckpointsDir());
	QDir().mkpath(Settings::DefaultExtractDir());
	loadCheckpointsFromDisk();
}

void TransferManager::ensureSessionHooked(not_null<Main::Session*> session) {
	const auto uid = session->uniqueId();
	if (_sessionLifetimes.contains(uid)) {
		return;
	}
	auto &lifetime = _sessionLifetimes[uid];
	const auto rawSession = session.get();

	session->data().itemIdChanged(
	) | rpl::on_next([=](Data::Session::IdChange change) {
		onItemIdChanged(rawSession, change.newId, change.oldId);
	}, lifetime);

	session->uploader().documentFailed(
	) | rpl::on_next([=](FullMsgId itemId) {
		onDocumentUploadFailed(rawSession, itemId);
	}, lifetime);

	session->data().documentLoadProgress(
	) | rpl::on_next([=](not_null<DocumentData*> document) {
		onDocumentLoadProgress(rawSession, document);
	}, lifetime);
}

void TransferManager::onMessageObserved(not_null<HistoryItem*> item) {
	ensureSessionHooked(&item->history()->session());
	if (item->isSending()) {
		if (const auto part = ParsePartMessage(item)) {
			if (const auto it = _uploadJobs.find(part->bundleId);
				it != _uploadJobs.end()) {
				const auto zeroIdx = part->partIndex - 1;
				if (zeroIdx >= 0 && zeroIdx < it->second->totalParts) {
					it->second->activeUploadItems[item->fullId()] = zeroIdx;
				}
			}
		}
	}
}

bool TransferManager::shouldHideMessage(not_null<HistoryItem*> item) const {
	if (!Settings::Instance().collapseSplitBundles()) {
		return false;
	}
	if (item->isSending()) {
		return false;
	}
	const auto part = ParsePartMessage(item);
	if (!part) {
		return false;
	}
	return !_expandedBundles.contains(part->bundleId);
}

bool TransferManager::isBundleExpanded(const QString &bundleId) const {
	return _expandedBundles.contains(bundleId);
}

void TransferManager::setBundleExpanded(
		not_null<History*> history,
		const QString &bundleId,
		bool expanded) {
	if (expanded) {
		_expandedBundles.insert(bundleId);
	} else {
		_expandedBundles.erase(bundleId);
	}
	history->forceFullResize();
	history->owner().itemVisibilitiesUpdated();
}

std::optional<QString> TransferManager::formatDisplayName(
		not_null<HistoryItem*> item,
		not_null<DocumentData*> document) const {
	const auto fileName = document->filename();
	if (const auto manifest = ParseBundleManifestItem(item)) {
		const auto icon = (manifest->kind == BundleKind::Folder)
			? QString::fromUtf8("📁 ")
			: QString::fromUtf8("📦 ");
		return icon + manifest->name;
	}
	if (IsNightGramFolderFilename(fileName)) {
		return QString::fromUtf8("📁 ") + ExtractFolderDisplayName(fileName);
	}
	return std::nullopt;
}

std::optional<QString> TransferManager::formatStatusText(
		not_null<HistoryItem*> item,
		not_null<DocumentData*> document) const {
	if (const auto it = _itemStates.find(item->fullId()); it != _itemStates.end()) {
		if (!it->second.text.isEmpty()) {
			return it->second.text;
		}
	}
	if (const auto manifest = ParseBundleManifestItem(item)) {
		if (const auto dlIt = _downloadJobs.find(manifest->bundleId);
			dlIt != _downloadJobs.end()) {
			const auto &job = dlIt->second;
			if (job->paused) {
				const auto suffix = job->pauseReason.isEmpty()
					? QString()
					: (u" • "_q + job->pauseReason);
				return u"Paused %1/%2 parts%3 • Click to resume"_q
					.arg(job->completedParts)
					.arg(std::max(1, job->manifest.partCount))
					.arg(suffix);
			}
		}
		const auto kindLabel = (manifest->kind == BundleKind::Folder)
			? u"Folder"_q
			: u"Split File"_q;
		return u"%1 • %2 (%3 parts) • Click to download"_q
			.arg(kindLabel)
			.arg(FormatHumanSize(manifest->totalSize))
			.arg(manifest->partCount);
	}
	if (IsNightGramFolderFilename(document->filename())) {
		if (!document->loading() && !document->uploading()) {
			return u"Folder • %1 • Click to extract"_q
				.arg(FormatHumanSize(document->size));
		}
	}
	return std::nullopt;
}

std::vector<TransferSummary> TransferManager::trackedTransfers() const {
	auto list = std::vector<TransferSummary>();
	list.reserve(_uploadJobs.size() + _downloadJobs.size());
	for (const auto &[id, job] : _uploadJobs) {
		list.push_back(TransferSummary{
			.bundleId = job->bundleId,
			.displayName = job->displayName,
			.isUpload = true,
			.paused = job->paused,
			.pauseReason = job->pauseReason,
			.completedParts = job->completedParts,
			.totalParts = job->totalParts,
			.totalSize = job->totalSize,
			.storageMode = job->storageMode,
		});
	}
	for (const auto &[id, job] : _downloadJobs) {
		list.push_back(TransferSummary{
			.bundleId = job->manifest.bundleId,
			.displayName = job->manifest.name,
			.isUpload = false,
			.paused = job->paused,
			.pauseReason = job->pauseReason,
			.completedParts = job->completedParts,
			.totalParts = std::max(job->manifest.partCount, int(job->manifest.parts.size())),
			.totalSize = job->manifest.totalSize,
		});
	}
	return list;
}

bool TransferManager::isBundleTransferActive(const QString &bundleId) const {
	if (const auto it = _uploadJobs.find(bundleId); it != _uploadJobs.end()) {
		return !it->second->paused;
	}
	if (const auto it = _downloadJobs.find(bundleId); it != _downloadJobs.end()) {
		return !it->second->paused;
	}
	return false;
}

bool TransferManager::isBundleTransferPaused(const QString &bundleId) const {
	if (const auto it = _uploadJobs.find(bundleId); it != _uploadJobs.end()) {
		return it->second->paused;
	}
	if (const auto it = _downloadJobs.find(bundleId); it != _downloadJobs.end()) {
		return it->second->paused;
	}
	return false;
}

bool TransferManager::pauseTransfer(const QString &bundleId, const QString &reason) {
	if (const auto it = _uploadJobs.find(bundleId); it != _uploadJobs.end()) {
		pauseUploadJob(it->second, reason.isEmpty() ? u"Paused by user"_q : reason, true);
		return true;
	}
	if (const auto it = _downloadJobs.find(bundleId); it != _downloadJobs.end()) {
		pauseDownloadJob(it->second, reason.isEmpty() ? u"Paused by user"_q : reason, true);
		return true;
	}
	return false;
}

bool TransferManager::resumeTransfer(const QString &bundleId) {
	if (const auto it = _uploadJobs.find(bundleId); it != _uploadJobs.end()) {
		return resumeUploadJob(it->second);
	}
	if (const auto it = _downloadJobs.find(bundleId); it != _downloadJobs.end()) {
		return resumeDownloadJob(it->second);
	}
	return false;
}

void TransferManager::discardTransfer(const QString &bundleId) {
	if (const auto it = _uploadJobs.find(bundleId); it != _uploadJobs.end()) {
		const auto job = it->second;
		job->cancelled->store(true);
		if (job->session) {
			for (const auto &[msgId, partIdx] : job->activeUploadItems) {
				job->session->uploader().cancel(msgId);
			}
		}
		const auto tempDir = job->tempDir;
		const auto src = job->deleteSourceAfter ? job->sourcePath : QString();
		_uploadJobs.erase(it);
		removeCheckpointFile(bundleId);
		CleanupDirLater(tempDir);
		if (!src.isEmpty()) {
			CleanupFileLater(src);
		}
		showToast(u"NightGram: Discarded upload checkpoint."_q);
		return;
	}
	if (const auto it = _downloadJobs.find(bundleId); it != _downloadJobs.end()) {
		const auto job = it->second;
		job->cancelled->store(true);
		if (job->waitingManifestDoc) {
			job->waitingManifestDoc->cancel();
		}
		for (const auto &[doc, idx] : job->activePartDocs) {
			doc->cancel();
		}
		const auto tempDir = job->tempDir;
		const auto session = job->session ? job->session : ResolveActiveSession();
		const auto manifestId = job->manifestId;
		_downloadJobs.erase(it);
		removeCheckpointFile(bundleId);
		CleanupDirLater(tempDir);
		if (session) {
			_itemStates.erase(manifestId);
			if (const auto item = session->data().message(manifestId)) {
				session->data().requestItemViewRefresh(item);
				session->data().requestItemRepaint(item);
			}
		}
		showToast(u"NightGram: Discarded download checkpoint."_q);
	}
}

int TransferManager::pauseAllTransfers() {
	auto count = 0;
	for (const auto &[id, job] : _uploadJobs) {
		if (!job->paused) {
			pauseUploadJob(job, u"Paused by user"_q, false);
			++count;
		}
	}
	for (const auto &[id, job] : _downloadJobs) {
		if (!job->paused) {
			pauseDownloadJob(job, u"Paused by user"_q, false);
			++count;
		}
	}
	return count;
}

int TransferManager::resumeAllTransfers() {
	auto count = 0;
	auto uploadIds = QStringList();
	for (const auto &[id, job] : _uploadJobs) {
		if (job->paused) {
			uploadIds.push_back(id);
		}
	}
	for (const auto &id : uploadIds) {
		if (resumeTransfer(id)) {
			++count;
		}
	}
	auto downloadIds = QStringList();
	for (const auto &[id, job] : _downloadJobs) {
		if (job->paused) {
			downloadIds.push_back(id);
		}
	}
	for (const auto &id : downloadIds) {
		if (resumeTransfer(id)) {
			++count;
		}
	}
	return count;
}

void TransferManager::saveUploadCheckpoint(
		const std::shared_ptr<SplitUploadJob> &job) const {
	if (!job || job->bundleId.isEmpty()) {
		return;
	}
	auto records = nlohmann::json::array();
	for (auto i = 0; i < int(job->records.size()); ++i) {
		const auto &r = job->records[i];
		const auto preReady = (i < int(job->partPreSplitReady.size()))
			&& job->partPreSplitReady[i];
		records.push_back({
			{ "index", r.index },
			{ "size", r.size },
			{ "sha256", r.sha256.toStdString() },
			{ "msgId", int64(r.msgId.bare) },
			{ "fileName", r.fileName.toStdString() },
			{ "preSplitReady", preReady },
		});
	}
	const auto j = nlohmann::json{
		{ "type", "upload" },
		{ "version", 1 },
		{ "bundleId", job->bundleId.toStdString() },
		{ "peerId", uint64(job->peerId.value) },
		{ "kind", job->kind == BundleKind::Folder ? "folder" : "file" },
		{ "displayName", job->displayName.toStdString() },
		{ "sourcePath", job->sourcePath.toStdString() },
		{ "totalSize", job->totalSize },
		{ "partSizeBytes", job->partSizeBytes },
		{ "totalParts", job->totalParts },
		{ "totalSha256", job->totalSha256.toStdString() },
		{ "userCaption", job->userCaption.toStdString() },
		{ "tempDir", job->tempDir.toStdString() },
		{ "deleteSourceAfter", job->deleteSourceAfter },
		{ "storageMode", job->storageMode == SplitStorageMode::FastPreSplit ? "presplit" : "streaming" },
		{ "paused", job->paused },
		{ "pauseReason", job->pauseReason.toStdString() },
		{ "records", std::move(records) },
	};
	const auto path = CheckpointPath(job->bundleId);
	QDir().mkpath(Settings::CheckpointsDir());
	auto file = QFile(path);
	if (file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
		const auto dump = j.dump(2);
		file.write(dump.data(), qint64(dump.size()));
	}
}

void TransferManager::saveDownloadCheckpoint(
		const std::shared_ptr<BundleDownloadJob> &job) const {
	if (!job || job->manifest.bundleId.isEmpty()) {
		return;
	}
	auto parts = nlohmann::json::array();
	for (const auto &r : job->manifest.parts) {
		parts.push_back({
			{ "index", r.index },
			{ "size", r.size },
			{ "sha256", r.sha256.toStdString() },
			{ "msgId", int64(r.msgId.bare) },
			{ "fileName", r.fileName.toStdString() },
		});
	}
	auto downloaded = nlohmann::json::array();
	for (const auto &p : job->downloadedPartPaths) {
		downloaded.push_back(p.toStdString());
	}
	const auto j = nlohmann::json{
		{ "type", "download" },
		{ "version", 1 },
		{ "bundleId", job->manifest.bundleId.toStdString() },
		{ "peerId", uint64(job->manifestId.peer.value) },
		{ "manifestMsgId", int64(job->manifestId.msg.bare) },
		{ "kind", job->manifest.kind == BundleKind::Folder ? "folder" : "file" },
		{ "displayName", job->manifest.name.toStdString() },
		{ "totalSize", job->manifest.totalSize },
		{ "partCount", job->manifest.partCount },
		{ "sha256", job->manifest.sha256.toStdString() },
		{ "destParentDir", job->destParentDir.toStdString() },
		{ "tempDir", job->tempDir.toStdString() },
		{ "manifestJsonLoaded", job->manifestJsonLoaded },
		{ "paused", job->paused },
		{ "pauseReason", job->pauseReason.toStdString() },
		{ "parts", std::move(parts) },
		{ "downloadedPartPaths", std::move(downloaded) },
	};
	const auto path = CheckpointPath(job->manifest.bundleId);
	QDir().mkpath(Settings::CheckpointsDir());
	auto file = QFile(path);
	if (file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
		const auto dump = j.dump(2);
		file.write(dump.data(), qint64(dump.size()));
	}
}

void TransferManager::removeCheckpointFile(const QString &bundleId) const {
	if (bundleId.isEmpty()) {
		return;
	}
	QFile::remove(CheckpointPath(bundleId));
}

void TransferManager::loadCheckpointsFromDisk() {
	const auto dir = QDir(Settings::CheckpointsDir());
	const auto entries = dir.entryInfoList(
		{ u"*.json"_q },
		QDir::Files | QDir::Readable,
		QDir::Name);
	for (const auto &fi : entries) {
		auto file = QFile(fi.absoluteFilePath());
		if (!file.open(QIODevice::ReadOnly)) {
			continue;
		}
		const auto raw = file.readAll();
		try {
			const auto j = nlohmann::json::parse(raw.constData(), raw.constData() + raw.size());
			const auto type = j.value("type", std::string());
			if (type == "upload") {
				auto job = std::make_shared<SplitUploadJob>();
				job->bundleId = QString::fromStdString(j.value("bundleId", std::string()));
				job->peerId = PeerId(j.value("peerId", uint64(0)));
				job->kind = (j.value("kind", std::string("file")) == "folder")
					? BundleKind::Folder
					: BundleKind::File;
				job->displayName = QString::fromStdString(j.value("displayName", std::string()));
				job->sourcePath = QString::fromStdString(j.value("sourcePath", std::string()));
				job->totalSize = j.value("totalSize", int64(0));
				job->partSizeBytes = j.value("partSizeBytes", int64(0));
				job->totalParts = j.value("totalParts", 0);
				job->totalSha256 = QString::fromStdString(j.value("totalSha256", std::string()));
				job->userCaption = QString::fromStdString(j.value("userCaption", std::string()));
				job->tempDir = QString::fromStdString(j.value("tempDir", std::string()));
				job->deleteSourceAfter = j.value("deleteSourceAfter", false);
				job->storageMode = (j.value("storageMode", std::string("streaming")) == "presplit")
					? SplitStorageMode::FastPreSplit
					: SplitStorageMode::LowDiskStreaming;
				job->paused = true;
				job->pauseReason = QString::fromStdString(
					j.value("pauseReason", std::string("Paused (saved checkpoint)")));
				if (job->pauseReason.isEmpty()) {
					job->pauseReason = u"Saved checkpoint"_q;
				}
				if (job->bundleId.isEmpty() || job->totalParts <= 0) {
					continue;
				}
				job->records.resize(job->totalParts);
				job->partTempPaths.resize(job->totalParts);
				job->partDispatched.assign(job->totalParts, false);
				job->partPreSplitReady.assign(job->totalParts, false);
				if (j.contains("records") && j["records"].is_array()) {
					const auto &arr = j["records"];
					for (auto i = 0; i < int(arr.size()) && i < job->totalParts; ++i) {
						const auto &r = arr[i];
						job->records[i] = BundlePartRecord{
							.index = r.value("index", i + 1),
							.size = r.value("size", int64(0)),
							.sha256 = QString::fromStdString(r.value("sha256", std::string())),
							.msgId = MsgId(r.value("msgId", int64(0))),
							.fileName = QString::fromStdString(r.value("fileName", std::string())),
						};
						job->partTempPaths[i] = QDir(job->tempDir).absoluteFilePath(
							job->records[i].fileName);
						if (job->records[i].msgId.bare > 0) {
							++job->completedParts;
							job->partDispatched[i] = true;
						} else if (r.value("preSplitReady", false)
							&& QFileInfo::exists(job->partTempPaths[i])) {
							job->partPreSplitReady[i] = true;
						}
					}
				}
				_uploadJobs.emplace(job->bundleId, std::move(job));
			} else if (type == "download") {
				auto job = std::make_shared<BundleDownloadJob>();
				job->manifest.version = 1;
				job->manifest.bundleId = QString::fromStdString(j.value("bundleId", std::string()));
				job->manifestId = FullMsgId(
					PeerId(j.value("peerId", uint64(0))),
					MsgId(j.value("manifestMsgId", int64(0))));
				job->manifest.kind = (j.value("kind", std::string("file")) == "folder")
					? BundleKind::Folder
					: BundleKind::File;
				job->manifest.name = QString::fromStdString(j.value("displayName", std::string()));
				job->manifest.totalSize = j.value("totalSize", int64(0));
				job->manifest.partCount = j.value("partCount", 0);
				job->manifest.sha256 = QString::fromStdString(j.value("sha256", std::string()));
				job->destParentDir = QString::fromStdString(j.value("destParentDir", std::string()));
				job->tempDir = QString::fromStdString(j.value("tempDir", std::string()));
				job->manifestJsonLoaded = j.value("manifestJsonLoaded", false);
				job->paused = true;
				job->pauseReason = QString::fromStdString(
					j.value("pauseReason", std::string("Saved checkpoint")));
				if (job->pauseReason.isEmpty()) {
					job->pauseReason = u"Saved checkpoint"_q;
				}
				if (job->manifest.bundleId.isEmpty()) {
					continue;
				}
				if (j.contains("parts") && j["parts"].is_array()) {
					for (const auto &r : j["parts"]) {
						job->manifest.parts.push_back(BundlePartRecord{
							.index = r.value("index", int(job->manifest.parts.size()) + 1),
							.size = r.value("size", int64(0)),
							.sha256 = QString::fromStdString(r.value("sha256", std::string())),
							.msgId = MsgId(r.value("msgId", int64(0))),
							.fileName = QString::fromStdString(r.value("fileName", std::string())),
						});
					}
				}
				const auto count = int(job->manifest.parts.size());
				job->downloadedPartPaths = MakeEmptyStringList(count);
				job->partStarted.assign(count, false);
				if (j.contains("downloadedPartPaths") && j["downloadedPartPaths"].is_array()) {
					const auto &arr = j["downloadedPartPaths"];
					for (auto i = 0; i < int(arr.size()) && i < count; ++i) {
						const auto path = QString::fromStdString(arr[i].get<std::string>());
						if (!path.isEmpty() && QFileInfo::exists(path)) {
							job->downloadedPartPaths[i] = path;
							job->partStarted[i] = true;
							++job->completedParts;
						}
					}
				}
				_downloadJobs.emplace(job->manifest.bundleId, std::move(job));
			}
		} catch (...) {
		}
	}
}

void TransferManager::chooseAndSendFolder(
		not_null<Window::SessionController*> controller,
		not_null<History*> history) {
	FileDialog::GetFolder(
		Core::App().getFileDialogParent(),
		u"Select Folder to Send (NightGram)"_q,
		QString(),
		crl::guard(controller, [=](QString &&folderPath) {
			if (!folderPath.isEmpty()) {
				sendFolder(history, folderPath);
			}
		}));
}

void TransferManager::sendFolder(
		not_null<History*> history,
		const QString &folderPath,
		const TextWithTags &caption,
		Api::SendOptions options) {
	const auto session = &history->session();
	ensureSessionHooked(session);

	const auto peerId = history->peer->id;
	const auto info = QFileInfo(folderPath);
	if (!info.exists() || !info.isDir()) {
		showToast(u"NightGram: Folder not found."_q);
		return;
	}
	const auto folderName = SanitizeFileComponent(QDir(info.absoluteFilePath()).dirName());
	const auto jobDir = Settings::TempTransferDir() + u"/pack_"_q + GenerateBundleId();
	const auto zipPath = jobDir + '/' + folderName + QLatin1String(kFolderSuffix);

	showToast(u"NightGram: Packing folder \"%1\"..."_q.arg(folderName));

	crl::async([=] {
		auto packed = PackFolderToZip(folderPath, zipPath);
		crl::on_main([=] {
			if (!packed.ok) {
				CleanupDirLater(jobDir);
				showToast(u"NightGram: Failed packing folder (%1)"_q.arg(packed.error));
				return;
			}
			const auto peer = ResolvePeer(session, peerId);
			if (!peer) {
				CleanupDirLater(jobDir);
				return;
			}
			const auto targetHistory = peer->owner().history(peer);
			const auto &settings = Settings::Instance();
			const auto limitBytes = settings.splitThresholdBytes();

			if (settings.autoSplitLargeFiles() && packed.zipSize > limitBytes) {
				startSplitArtifactUpload(
					targetHistory,
					packed.zipPath,
					packed.folderName,
					BundleKind::Folder,
					caption,
					options,
					true);
				return;
			}

			auto list = Storage::PrepareMediaList(
				QStringList{ packed.zipPath },
				st::sendMediaPreviewSize,
				session->premium());
			if (list.files.empty()) {
				CleanupDirLater(jobDir);
				showToast(u"NightGram: Failed preparing zipped folder for upload."_q);
				return;
			}
			list.files[0].displayName = packed.folderName + QLatin1String(kFolderSuffix);
			list.files[0].caption = caption;

			auto action = Api::SendAction(targetHistory, options);
			action.clearDraft = false;
			session->api().sendFiles(
				std::move(list),
				SendMediaType::File,
				nullptr,
				action);
			showToast(u"NightGram: Sending folder \"%1\" (%2)"_q
				.arg(packed.folderName, FormatHumanSize(packed.zipSize)));
		});
	});
}

bool TransferManager::sendFileAutoSplit(
		not_null<History*> history,
		const QString &filePath,
		const TextWithTags &caption,
		Api::SendOptions options) {
	const auto info = QFileInfo(filePath);
	if (!info.exists() || !info.isFile()) {
		return false;
	}
	const auto session = &history->session();
	ensureSessionHooked(session);

	const auto &settings = Settings::Instance();
	if (!settings.autoSplitLargeFiles()
		|| info.size() <= settings.splitThresholdBytes()) {
		auto list = Storage::PrepareMediaList(
			QStringList{ filePath },
			st::sendMediaPreviewSize,
			session->premium());
		if (list.files.empty()) {
			return false;
		}
		list.files[0].caption = caption;
		auto action = Api::SendAction(history, options);
		action.clearDraft = false;
		session->api().sendFiles(
			std::move(list),
			SendMediaType::File,
			nullptr,
			action);
		return true;
	}

	startSplitArtifactUpload(
		history,
		info.absoluteFilePath(),
		info.fileName(),
		BundleKind::File,
		caption,
		options,
		false);
	return true;
}

void TransferManager::startSplitArtifactUpload(
		not_null<History*> history,
		const QString &sourcePath,
		const QString &displayName,
		BundleKind kind,
		const TextWithTags &caption,
		Api::SendOptions options,
		bool deleteSourceAfter) {
	const auto session = &history->session();
	ensureSessionHooked(session);

	const auto info = QFileInfo(sourcePath);
	const auto totalSize = info.size();
	const auto partBytes = Settings::Instance().splitPartSizeBytes();
	if (totalSize <= 0 || partBytes <= 0) {
		showToast(u"NightGram: Invalid file size for split upload."_q);
		return;
	}

	const auto totalParts = int((totalSize + partBytes - 1) / partBytes);
	const auto bundleId = GenerateBundleId();
	const auto jobDir = Settings::TempTransferDir() + u"/up_"_q + bundleId;
	QDir().mkpath(jobDir);

	const auto decision = ChooseUploadStorageMode(jobDir, totalSize);

	auto job = std::make_shared<SplitUploadJob>();
	job->session = session;
	job->peerId = history->peer->id;
	job->bundleId = bundleId;
	job->kind = kind;
	job->displayName = displayName;
	job->sourcePath = sourcePath;
	job->totalSize = totalSize;
	job->partSizeBytes = partBytes;
	job->totalParts = totalParts;
	job->userCaption = caption.text;
	job->options = options;
	job->tempDir = jobDir;
	job->deleteSourceAfter = deleteSourceAfter;
	job->storageMode = decision.mode;
	job->preparing = true;
	job->records.resize(totalParts);
	job->partTempPaths.resize(totalParts);
	job->partDispatched.assign(totalParts, false);
	job->partPreSplitReady.assign(totalParts, false);

	const auto safeBase = SanitizeFileComponent(displayName);
	for (auto i = 0; i < totalParts; ++i) {
		const auto offset = int64(i) * partBytes;
		const auto len = std::min(partBytes, totalSize - offset);
		const auto partName = u"%1.ngpart.%2.%3of%4.bin"_q
			.arg(safeBase)
			.arg(bundleId)
			.arg(i + 1, 3, 10, QChar('0'))
			.arg(totalParts, 3, 10, QChar('0'));
		job->records[i] = BundlePartRecord{
			.index = i + 1,
			.size = len,
			.msgId = 0,
			.fileName = partName,
		};
		job->partTempPaths[i] = QDir(jobDir).absoluteFilePath(partName);
	}
	_uploadJobs.emplace(bundleId, job);
	saveUploadCheckpoint(job);

	const auto freeLabel = (decision.availableBytes > 0)
		? FormatHumanSize(decision.availableBytes)
		: u"unknown"_q;
	if (decision.mode == SplitStorageMode::FastPreSplit) {
		showToast(u"NightGram: Fast Pre-Split \"%1\" (%2, %3 parts • %4 free)..."_q
			.arg(displayName, FormatHumanSize(totalSize))
			.arg(totalParts)
			.arg(freeLabel));
		crl::async([=] {
			auto splitRes = SplitFileIntoParts(
				sourcePath,
				jobDir,
				safeBase,
				bundleId,
				partBytes,
				nullptr,
				job->cancelled);
			crl::on_main([=] {
				job->preparing = false;
				if (job->cancelled->load()) {
					_uploadJobs.erase(bundleId);
					removeCheckpointFile(bundleId);
					CleanupDirLater(jobDir);
					return;
				}
				if (!splitRes.ok || int(splitRes.parts.size()) != job->totalParts) {
					job->storageMode = SplitStorageMode::LowDiskStreaming;
					pauseUploadJob(
						job,
						u"Pre-split interrupted (%1)"_q.arg(splitRes.error),
						true);
					return;
				}
				job->totalSha256 = splitRes.totalSha256;
				for (auto i = 0; i < job->totalParts; ++i) {
					job->records[i].sha256 = splitRes.parts[i].sha256;
					job->records[i].fileName = splitRes.parts[i].fileName;
					job->partTempPaths[i] = splitRes.parts[i].filePath;
					job->partPreSplitReady[i] = true;
				}
				saveUploadCheckpoint(job);
				if (!job->paused) {
					uploadNextPart(job);
				}
			});
		});
		return;
	}

	showToast(u"NightGram: Low-Disk Streaming \"%1\" (%2, %3 parts • %4 free, keeping 15 GB floor)..."_q
		.arg(displayName, FormatHumanSize(totalSize))
		.arg(totalParts)
		.arg(freeLabel));

	const auto computeHash = Settings::Instance().verifyBundleChecksums();
	crl::async([=] {
		const auto sha = computeHash
			? ComputeFileSha256(sourcePath, nullptr, job->cancelled)
			: QString();
		crl::on_main([=] {
			job->preparing = false;
			if (job->cancelled->load()) {
				_uploadJobs.erase(bundleId);
				removeCheckpointFile(bundleId);
				CleanupDirLater(jobDir);
				return;
			}
			job->totalSha256 = sha;
			saveUploadCheckpoint(job);
			if (!job->paused) {
				uploadNextPart(job);
			}
		});
	});
}

void TransferManager::dispatchPreparedPartFile(
		const std::shared_ptr<SplitUploadJob> &job,
		int partIdx) {
	if (!job || !job->session || job->cancelled->load() || job->paused) {
		if (job && partIdx >= 0 && partIdx < job->totalParts) {
			job->partDispatched[partIdx] = false;
			job->inFlightUploads = std::max(0, job->inFlightUploads - 1);
		}
		return;
	}
	const auto peer = ResolvePeer(job->session, job->peerId);
	if (!peer) {
		job->partDispatched[partIdx] = false;
		job->inFlightUploads = std::max(0, job->inFlightUploads - 1);
		pauseUploadJob(job, u"Target chat unavailable"_q, true);
		return;
	}
	const auto outPath = job->partTempPaths[partIdx];
	const auto history = peer->owner().history(peer);
	auto list = Storage::PrepareMediaList(
		QStringList{ outPath },
		st::sendMediaPreviewSize,
		job->session->premium());
	if (list.files.empty()) {
		job->partDispatched[partIdx] = false;
		job->inFlightUploads = std::max(0, job->inFlightUploads - 1);
		pauseUploadJob(job, u"Failed preparing part %1"_q.arg(partIdx + 1), true);
		return;
	}
	list.files[0].displayName = job->records[partIdx].fileName;
	list.files[0].caption = TextWithTags{
		BuildPartCaption(job->bundleId, partIdx + 1, job->totalParts),
	};

	auto partOptions = job->options;
	partOptions.silent = true;
	auto action = Api::SendAction(history, partOptions);
	action.clearDraft = false;
	job->session->api().sendFiles(
		std::move(list),
		SendMediaType::File,
		nullptr,
		action);
}

void TransferManager::uploadNextPart(const std::shared_ptr<SplitUploadJob> &job) {
	if (!job || !job->session || job->cancelled->load() || job->paused || job->preparing) {
		return;
	}
	if (job->completedParts >= job->totalParts) {
		sendManifestForJob(job);
		return;
	}
	const auto maxConcurrent = std::clamp(
		Settings::Instance().parallelTransferStreams(),
		1,
		8);

	while (job->inFlightUploads < maxConcurrent) {
		auto nextIdx = -1;
		for (auto i = 0; i < job->totalParts; ++i) {
			if (job->records[i].msgId.bare == 0 && !job->partDispatched[i]) {
				nextIdx = i;
				break;
			}
		}
		if (nextIdx < 0) {
			break;
		}
		job->partDispatched[nextIdx] = true;
		++job->inFlightUploads;

		const auto outPath = job->partTempPaths[nextIdx];
		if (job->partPreSplitReady[nextIdx]
			&& QFileInfo::exists(outPath)
			&& QFileInfo(outPath).size() == job->records[nextIdx].size) {
			dispatchPreparedPartFile(job, nextIdx);
			continue;
		}

		const auto offset = int64(nextIdx) * job->partSizeBytes;
		const auto len = job->records[nextIdx].size;
		const auto srcPath = job->sourcePath;

		crl::async([=] {
			auto partSha = QString();
			auto err = QString();
			const auto ok = SliceFilePart(
				srcPath,
				offset,
				len,
				outPath,
				&partSha,
				&err,
				job->cancelled);
			crl::on_main([=] {
				if (job->cancelled->load()) {
					return;
				}
				if (!ok || !job->session) {
					job->partDispatched[nextIdx] = false;
					job->inFlightUploads = std::max(0, job->inFlightUploads - 1);
					pauseUploadJob(
						job,
						err.isEmpty() ? u"Slice interrupted"_q : err,
						true);
					return;
				}
				job->records[nextIdx].sha256 = partSha;
				job->partPreSplitReady[nextIdx] = true;
				if (job->paused) {
					job->partDispatched[nextIdx] = false;
					job->inFlightUploads = std::max(0, job->inFlightUploads - 1);
					saveUploadCheckpoint(job);
					return;
				}
				dispatchPreparedPartFile(job, nextIdx);
			});
		});
	}
}

void TransferManager::pauseUploadJob(
		const std::shared_ptr<SplitUploadJob> &job,
		const QString &reason,
		bool notifyUser) {
	if (!job || job->cancelled->load()) {
		return;
	}
	const auto wasPaused = job->paused;
	job->paused = true;
	job->pauseReason = reason;
	job->sendingManifest = false;

	if (job->session) {
		const auto activeCopy = job->activeUploadItems;
		job->activeUploadItems.clear();
		for (const auto &[msgId, partIdx] : activeCopy) {
			job->session->uploader().cancel(msgId);
			if (partIdx >= 0
				&& partIdx < job->totalParts
				&& job->records[partIdx].msgId.bare == 0) {
				job->partDispatched[partIdx] = false;
			}
		}
	}
	for (auto i = 0; i < job->totalParts; ++i) {
		if (job->records[i].msgId.bare == 0) {
			job->partDispatched[i] = false;
		}
	}
	job->inFlightUploads = 0;
	saveUploadCheckpoint(job);

	if (notifyUser && !wasPaused) {
		showToast(u"NightGram: Upload paused \"%1\" (%2/%3 parts • %4)"_q
			.arg(job->displayName)
			.arg(job->completedParts)
			.arg(job->totalParts)
			.arg(reason));
	}
}

bool TransferManager::resumeUploadJob(const std::shared_ptr<SplitUploadJob> &job) {
	if (!job || job->cancelled->load()) {
		return false;
	}
	if (!job->session) {
		job->session = ResolveActiveSession();
	}
	if (!job->session) {
		showToast(u"NightGram: Sign in first to resume \"%1\"."_q.arg(job->displayName));
		return false;
	}
	ensureSessionHooked(job->session);

	if (!ResolvePeer(job->session, job->peerId)) {
		showToast(u"NightGram: Open the target chat once so NightGram can resume \"%1\"."_q
			.arg(job->displayName));
		return false;
	}
	auto needsSource = false;
	for (auto i = 0; i < job->totalParts; ++i) {
		if (job->records[i].msgId.bare == 0) {
			const auto ready = job->partPreSplitReady[i]
				&& QFileInfo::exists(job->partTempPaths[i])
				&& QFileInfo(job->partTempPaths[i]).size() == job->records[i].size;
			if (!ready) {
				needsSource = true;
				break;
			}
		}
	}
	if (needsSource && !QFileInfo::exists(job->sourcePath)) {
		showToast(u"NightGram: Source file missing (%1) — cannot resume."_q.arg(job->sourcePath));
		return false;
	}

	QDir().mkpath(job->tempDir);
	job->paused = false;
	job->pauseReason.clear();
	job->inFlightUploads = 0;
	for (auto i = 0; i < job->totalParts; ++i) {
		job->partDispatched[i] = (job->records[i].msgId.bare > 0);
	}
	saveUploadCheckpoint(job);
	showToast(u"NightGram: Resuming upload \"%1\" (%2/%3 parts done)..."_q
		.arg(job->displayName)
		.arg(job->completedParts)
		.arg(job->totalParts));
	uploadNextPart(job);
	return true;
}

void TransferManager::sendManifestForJob(const std::shared_ptr<SplitUploadJob> &job) {
	if (!job || !job->session || job->sendingManifest || job->paused) {
		return;
	}
	job->sendingManifest = true;

	const auto peer = ResolvePeer(job->session, job->peerId);
	if (!peer) {
		job->sendingManifest = false;
		pauseUploadJob(job, u"Target chat unavailable"_q, true);
		return;
	}

	const auto manifest = BundleManifest{
		.version = 1,
		.bundleId = job->bundleId,
		.kind = job->kind,
		.name = job->displayName,
		.totalSize = job->totalSize,
		.partCount = int(job->records.size()),
		.sha256 = job->totalSha256,
		.parts = job->records,
		.userCaption = job->userCaption,
	};

	const auto manifestFileName = SanitizeFileComponent(job->displayName)
		+ QLatin1String(kBundleManifestSuffix);
	QDir().mkpath(job->tempDir);
	const auto manifestPath = job->tempDir + '/' + manifestFileName;
	{
		auto f = QFile(manifestPath);
		if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
			job->sendingManifest = false;
			pauseUploadJob(job, u"Failed writing manifest"_q, true);
			return;
		}
		f.write(SerializeManifestJson(manifest));
	}

	auto list = Storage::PrepareMediaList(
		QStringList{ manifestPath },
		st::sendMediaPreviewSize,
		job->session->premium());
	if (list.files.empty()) {
		job->sendingManifest = false;
		pauseUploadJob(job, u"Failed preparing manifest"_q, true);
		return;
	}
	list.files[0].displayName = manifestFileName;
	list.files[0].caption = TextWithTags{ BuildManifestCaption(manifest) };

	const auto history = peer->owner().history(peer);
	auto action = Api::SendAction(history, job->options);
	action.clearDraft = false;
	job->session->api().sendFiles(
		std::move(list),
		SendMediaType::File,
		nullptr,
		action);
}

void TransferManager::onDocumentUploadFailed(
		not_null<Main::Session*> session,
		FullMsgId itemId) {
	const auto item = session->data().message(itemId);
	if (!item) {
		return;
	}
	if (const auto part = ParsePartMessage(item)) {
		if (const auto it = _uploadJobs.find(part->bundleId);
			it != _uploadJobs.end()) {
			const auto job = it->second;
			job->activeUploadItems.erase(itemId);
			if (!job->paused && !job->cancelled->load()) {
				pauseUploadJob(
					job,
					u"Network interrupted at part %1/%2"_q
						.arg(part->partIndex)
						.arg(part->partCount),
					true);
			}
		}
		return;
	}
	if (const auto manifest = ParseBundleManifestItem(item)) {
		if (const auto it = _uploadJobs.find(manifest->bundleId);
			it != _uploadJobs.end()) {
			const auto job = it->second;
			if (!job->paused && !job->cancelled->load()) {
				pauseUploadJob(job, u"Manifest upload interrupted"_q, true);
			}
		}
	}
}

void TransferManager::onItemIdChanged(
		not_null<Main::Session*> session,
		FullMsgId newId,
		MsgId oldId) {
	const auto item = session->data().message(newId);
	if (!item) {
		return;
	}
	if (const auto part = ParsePartMessage(item)) {
		const auto it = _uploadJobs.find(part->bundleId);
		if (it != _uploadJobs.end()) {
			const auto job = it->second;
			job->activeUploadItems.erase(FullMsgId(newId.peer, oldId));
			const auto zeroIdx = part->partIndex - 1;
			if (zeroIdx >= 0
				&& zeroIdx < int(job->records.size())
				&& job->records[zeroIdx].msgId.bare == 0) {
				job->records[zeroIdx].msgId = newId.msg;
				job->partDispatched[zeroIdx] = true;
				job->partPreSplitReady[zeroIdx] = false;
				++job->completedParts;
				job->inFlightUploads = std::max(0, job->inFlightUploads - 1);
				CleanupFileLater(job->partTempPaths[zeroIdx]);
				saveUploadCheckpoint(job);
			}
			item->history()->forceFullResize();
			if (!job->paused) {
				QTimer::singleShot(100, [this, job] {
					uploadNextPart(job);
				});
			}
		}
		return;
	}

	if (const auto manifest = ParseBundleManifestItem(item)) {
		const auto it = _uploadJobs.find(manifest->bundleId);
		if (it != _uploadJobs.end()) {
			const auto job = it->second;
			const auto tempDir = job->tempDir;
			const auto name = job->displayName;
			const auto count = job->records.size();
			if (job->deleteSourceAfter) {
				CleanupFileLater(job->sourcePath);
				CleanupDirLater(QFileInfo(job->sourcePath).absolutePath());
			}
			_uploadJobs.erase(it);
			removeCheckpointFile(manifest->bundleId);
			CleanupDirLater(tempDir);
			item->history()->forceFullResize();
			showToast(u"NightGram: Sent \"%1\" (%2 parts unified) ✓"_q
				.arg(name)
				.arg(count));
		}
	}
}

bool TransferManager::handleDocumentOpenOrSave(
		Window::SessionController *controller,
		not_null<DocumentData*> document,
		HistoryItem *item) {
	if (!item) {
		return false;
	}
	ensureSessionHooked(&item->history()->session());

	if (const auto manifest = ParseBundleManifestItem(item)) {
		if (const auto dlIt = _downloadJobs.find(manifest->bundleId);
			dlIt != _downloadJobs.end()) {
			if (dlIt->second->paused) {
				dlIt->second->session = &item->history()->session();
				dlIt->second->manifestId = item->fullId();
				resumeDownloadJob(dlIt->second);
			} else {
				pauseDownloadJob(dlIt->second, u"Paused by user"_q, true);
			}
			return true;
		}
		if (const auto it = _itemStates.find(item->fullId()); it != _itemStates.end()) {
			if (!it->second.active && !it->second.completedPath.isEmpty()
				&& QFileInfo::exists(it->second.completedPath)) {
				QDesktopServices::openUrl(QUrl::fromLocalFile(it->second.completedPath));
				return true;
			}
		}
		downloadAndReassembleBundle(controller, item, false);
		return true;
	}

	if (Settings::Instance().autoExtractFolders()
		&& IsNightGramFolderFilename(document->filename())) {
		if (const auto it = _itemStates.find(item->fullId()); it != _itemStates.end()) {
			if (!it->second.active && !it->second.completedPath.isEmpty()
				&& QFileInfo::exists(it->second.completedPath)) {
				QDesktopServices::openUrl(QUrl::fromLocalFile(it->second.completedPath));
				return true;
			}
		}
		extractZipAsFolder(controller, document, item, false);
		return true;
	}

	return false;
}

void TransferManager::downloadAndReassembleBundle(
		Window::SessionController *controller,
		not_null<HistoryItem*> manifestItem,
		bool askDestination) {
	const auto parsed = ParseBundleManifestItem(manifestItem);
	if (!parsed) {
		return;
	}
	if (const auto it = _downloadJobs.find(parsed->bundleId); it != _downloadJobs.end()) {
		if (it->second->paused) {
			it->second->session = &manifestItem->history()->session();
			it->second->manifestId = manifestItem->fullId();
			resumeDownloadJob(it->second);
			return;
		}
		showToast(u"NightGram: Already downloading \"%1\"."_q.arg(parsed->name));
		return;
	}
	if (askDestination && controller) {
		const auto manifestId = manifestItem->fullId();
		const auto session = &manifestItem->history()->session();
		FileDialog::GetFolder(
			Core::App().getFileDialogParent(),
			u"Choose Destination Folder (NightGram)"_q,
			Settings::DefaultExtractDir(),
			crl::guard(controller, [=](QString &&dest) {
				if (dest.isEmpty()) {
					return;
				}
				if (const auto item = session->data().message(manifestId)) {
					startBundleDownloadToDir(item, *parsed, dest);
				}
			}));
		return;
	}
	startBundleDownloadToDir(manifestItem, *parsed, Settings::DefaultExtractDir());
}

void TransferManager::startBundleDownloadToDir(
		not_null<HistoryItem*> manifestItem,
		BundleManifest manifest,
		const QString &destParentDir) {
	const auto session = &manifestItem->history()->session();
	ensureSessionHooked(session);

	auto job = std::make_shared<BundleDownloadJob>();
	job->session = session;
	job->manifestId = manifestItem->fullId();
	job->manifest = std::move(manifest);
	job->destParentDir = destParentDir;
	job->tempDir = Settings::TempTransferDir() + u"/dl_"_q + job->manifest.bundleId;
	QDir().mkpath(job->tempDir);

	_downloadJobs.emplace(job->manifest.bundleId, job);

	setItemStatus(
		session,
		job->manifestId,
		u"Preparing bundle (%1 parts)..."_q.arg(job->manifest.partCount),
		true);

	if (const auto media = manifestItem->media()) {
		if (const auto doc = media->document()) {
			const auto existing = doc->filepath(true);
			if (!existing.isEmpty() && QFileInfo::exists(existing)) {
				auto f = QFile(existing);
				if (f.open(QIODevice::ReadOnly)) {
					if (const auto full = ParseManifestJson(f.readAll())) {
						job->manifest = *full;
						job->manifestJsonLoaded = true;
					}
				}
			} else {
				job->manifestJsonPath = job->tempDir + u"/manifest.json"_q;
				job->waitingManifestDoc = doc;
				saveDownloadCheckpoint(job);
				doc->save(job->manifestId, job->manifestJsonPath);
				return;
			}
		}
	}

	const auto count = int(job->manifest.parts.size());
	job->downloadedPartPaths = MakeEmptyStringList(count);
	job->partStarted.assign(count, false);
	saveDownloadCheckpoint(job);
	advanceBundleDownload(job);
}

void TransferManager::pauseDownloadJob(
		const std::shared_ptr<BundleDownloadJob> &job,
		const QString &reason,
		bool notifyUser) {
	if (!job || job->cancelled->load() || job->finishing) {
		return;
	}
	const auto wasPaused = job->paused;
	job->paused = true;
	job->pauseReason = reason;

	if (job->waitingManifestDoc) {
		job->waitingManifestDoc->cancel();
		job->waitingManifestDoc = nullptr;
	}
	const auto activeDocs = job->activePartDocs;
	job->activePartDocs.clear();
	for (const auto &[doc, partIdx] : activeDocs) {
		doc->cancel();
		if (partIdx >= 0
			&& partIdx < int(job->partStarted.size())
			&& (partIdx >= job->downloadedPartPaths.size()
				|| job->downloadedPartPaths[partIdx].isEmpty())) {
			job->partStarted[partIdx] = false;
		}
	}
	saveDownloadCheckpoint(job);

	const auto totalParts = std::max(job->manifest.partCount, int(job->manifest.parts.size()));
	if (job->session) {
		setItemStatus(
			job->session,
			job->manifestId,
			u"Paused %1/%2 parts (%3) • Click to resume"_q
				.arg(job->completedParts)
				.arg(std::max(1, totalParts))
				.arg(reason),
			false);
	}
	if (notifyUser && !wasPaused) {
		showToast(u"NightGram: Download paused \"%1\" (%2/%3 parts • %4)"_q
			.arg(job->manifest.name)
			.arg(job->completedParts)
			.arg(std::max(1, totalParts))
			.arg(reason));
	}
}

bool TransferManager::resumeDownloadJob(const std::shared_ptr<BundleDownloadJob> &job) {
	if (!job || job->cancelled->load() || job->finishing) {
		return false;
	}
	if (!job->session) {
		job->session = ResolveActiveSession();
	}
	if (!job->session) {
		showToast(u"NightGram: Sign in first to resume \"%1\"."_q.arg(job->manifest.name));
		return false;
	}
	ensureSessionHooked(job->session);

	QDir().mkpath(job->tempDir);
	job->paused = false;
	job->pauseReason.clear();
	job->activePartDocs.clear();

	const auto count = int(job->manifest.parts.size());
	if (count == 0) {
		if (const auto item = job->session->data().message(job->manifestId)) {
			if (const auto media = item->media()) {
				if (const auto doc = media->document()) {
					job->manifestJsonPath = job->tempDir + u"/manifest.json"_q;
					job->waitingManifestDoc = doc;
					saveDownloadCheckpoint(job);
					doc->save(job->manifestId, job->manifestJsonPath);
					return true;
				}
			}
		}
		pauseDownloadJob(job, u"Open bundle chat to resume"_q, true);
		return false;
	}

	if (job->downloadedPartPaths.size() != count) {
		job->downloadedPartPaths = MakeEmptyStringList(count);
	}
	job->partStarted.assign(count, false);
	job->completedParts = 0;
	for (auto i = 0; i < count; ++i) {
		const auto &p = job->downloadedPartPaths[i];
		if (!p.isEmpty() && QFileInfo::exists(p) && QFileInfo(p).size() > 0) {
			job->partStarted[i] = true;
			++job->completedParts;
		} else {
			job->downloadedPartPaths[i].clear();
		}
	}
	saveDownloadCheckpoint(job);
	showToast(u"NightGram: Resuming download \"%1\" (%2/%3 parts ready)..."_q
		.arg(job->manifest.name)
		.arg(job->completedParts)
		.arg(count));
	advanceBundleDownload(job);
	return true;
}

void TransferManager::advanceBundleDownload(
		const std::shared_ptr<BundleDownloadJob> &job) {
	if (!job || !job->session || job->cancelled->load() || job->finishing || job->paused) {
		return;
	}
	const auto totalParts = int(job->manifest.parts.size());
	if (totalParts == 0) {
		pauseDownloadJob(job, u"Bundle metadata incomplete"_q, true);
		return;
	}
	if (job->downloadedPartPaths.size() != totalParts) {
		job->downloadedPartPaths = MakeEmptyStringList(totalParts);
	}
	if (int(job->partStarted.size()) != totalParts) {
		job->partStarted.assign(totalParts, false);
		for (auto i = 0; i < totalParts; ++i) {
			if (!job->downloadedPartPaths[i].isEmpty()) {
				job->partStarted[i] = true;
			}
		}
	}
	if (job->completedParts >= totalParts) {
		job->finishing = true;
		finishBundleDownload(job);
		return;
	}

	const auto maxConcurrent = std::clamp(
		Settings::Instance().parallelTransferStreams(),
		1,
		8);
	const auto peerId = job->manifestId.peer;

	while (int(job->activePartDocs.size()) < maxConcurrent) {
		auto partIdx = -1;
		for (auto i = 0; i < totalParts; ++i) {
			if (!job->partStarted[i]) {
				partIdx = i;
				break;
			}
		}
		if (partIdx < 0) {
			break;
		}

		const auto &rec = job->manifest.parts[partIdx];
		const auto partItem = job->session->data().message(peerId, rec.msgId);
		if (!partItem) {
			if (const auto peer = ResolvePeer(job->session, peerId)) {
				setItemStatus(
					job->session,
					job->manifestId,
					u"Fetching part %1/%2 metadata..."_q
						.arg(partIdx + 1)
						.arg(totalParts),
					true);
				job->session->api().requestMessageData(peer, rec.msgId, [=] {
					if (job->paused || job->cancelled->load()) {
						return;
					}
					if (!job->session->data().message(peerId, rec.msgId)) {
						pauseDownloadJob(
							job,
							u"Could not reach part %1/%2"_q.arg(partIdx + 1).arg(totalParts),
							true);
						return;
					}
					advanceBundleDownload(job);
				});
			} else {
				pauseDownloadJob(job, u"Target chat not loaded"_q, true);
			}
			return;
		}
		job->partStarted[partIdx] = true;

		const auto media = partItem->media();
		const auto doc = media ? media->document() : nullptr;
		if (!doc) {
			job->partStarted[partIdx] = false;
			pauseDownloadJob(job, u"Part %1 missing media"_q.arg(partIdx + 1), true);
			return;
		}

		const auto existingPath = doc->filepath(true);
		if (!existingPath.isEmpty() && QFileInfo::exists(existingPath)) {
			job->downloadedPartPaths[partIdx] = existingPath;
			++job->completedParts;
			saveDownloadCheckpoint(job);
			continue;
		}

		const auto partOutPath = job->tempDir
			+ u"/part_%1.bin"_q.arg(partIdx + 1, 3, 10, QChar('0'));
		if (QFileInfo::exists(partOutPath)
			&& rec.size > 0
			&& QFileInfo(partOutPath).size() == rec.size) {
			job->downloadedPartPaths[partIdx] = partOutPath;
			++job->completedParts;
			saveDownloadCheckpoint(job);
			continue;
		}
		job->activePartDocs[doc] = partIdx;
		job->partTargetPaths[partIdx] = partOutPath;
		doc->save(partItem->fullId(), partOutPath);
	}

	if (job->completedParts >= totalParts) {
		job->finishing = true;
		finishBundleDownload(job);
	} else {
		setItemStatus(
			job->session,
			job->manifestId,
			u"Downloading %1/%2 parts (%3 streams) • Click to pause"_q
				.arg(job->completedParts)
				.arg(totalParts)
				.arg(int(job->activePartDocs.size())),
			true);
	}
}

void TransferManager::finishBundleDownload(
		const std::shared_ptr<BundleDownloadJob> &job) {
	const auto session = job->session;
	const auto manifestId = job->manifestId;
	const auto manifest = job->manifest;
	const auto partPaths = job->downloadedPartPaths;
	const auto destParent = job->destParentDir;
	const auto tempDir = job->tempDir;
	const auto verifySha = Settings::Instance().verifyBundleChecksums();
	const auto extractFolder = (manifest.kind == BundleKind::Folder)
		&& Settings::Instance().autoExtractFolders();

	setItemStatus(
		session,
		manifestId,
		u"Reassembling %1 parts..."_q.arg(partPaths.size()),
		true);

	crl::async([=] {
		const auto assembledPath = extractFolder
			? (tempDir + u"/reassembled.zip"_q)
			: UniqueOutputPath(destParent, manifest.name);

		const auto reassembled = ReassemblePartsToFile(
			partPaths,
			assembledPath,
			manifest.sha256,
			verifySha);

		if (!reassembled.ok) {
			crl::on_main([=] {
				job->finishing = false;
				pauseDownloadJob(
					job,
					u"Reassembly failed (%1)"_q.arg(reassembled.error),
					true);
			});
			return;
		}

		if (extractFolder) {
			crl::on_main([=] {
				setItemStatus(session, manifestId, u"Extracting folder..."_q, true);
			});
			const auto extracted = ExtractZipToFolder(
				reassembled.outputPath,
				destParent,
				manifest.name);
			crl::on_main([=] {
				_downloadJobs.erase(manifest.bundleId);
				removeCheckpointFile(manifest.bundleId);
				CleanupDirLater(tempDir);
				if (!extracted.ok) {
					setItemStatus(
						session,
						manifestId,
						u"Extract failed: %1"_q.arg(extracted.error),
						false);
					showToast(u"NightGram: Extract failed (%1)"_q.arg(extracted.error));
					return;
				}
				setItemStatus(
					session,
					manifestId,
					u"Folder ready (%1 files) ✓ • Click to open"_q
						.arg(extracted.fileCount),
					false,
					extracted.outputFolder);
				showToast(
					u"NightGram: Extracted folder \"%1\" (%2 files)"_q
						.arg(manifest.name)
						.arg(extracted.fileCount),
					extracted.outputFolder);
			});
			return;
		}

		crl::on_main([=] {
			_downloadJobs.erase(manifest.bundleId);
			removeCheckpointFile(manifest.bundleId);
			CleanupDirLater(tempDir);
			setItemStatus(
				session,
				manifestId,
				u"Saved (%1) ✓ • Click to open"_q.arg(FormatHumanSize(reassembled.totalSize)),
				false,
				reassembled.outputPath);
			showToast(
				u"NightGram: Reassembled \"%1\""_q.arg(manifest.name),
				QFileInfo(reassembled.outputPath).absolutePath());
		});
	});
}

void TransferManager::extractZipAsFolder(
		Window::SessionController *controller,
		not_null<DocumentData*> document,
		HistoryItem *item,
		bool askDestination) {
	if (!item) {
		return;
	}
	const auto session = &item->history()->session();
	ensureSessionHooked(session);

	const auto itemId = item->fullId();
	const auto preferredName = ExtractFolderDisplayName(document->filename());

	const auto startWithDir = [=](const QString &destParent) {
		const auto existingPath = document->filepath(true);
		if (!existingPath.isEmpty() && QFileInfo::exists(existingPath)) {
			runFolderExtraction(session, itemId, existingPath, destParent, preferredName);
			return;
		}
		const auto tempZip = Settings::TempTransferDir()
			+ u"/fld_%1_%2.zip"_q.arg(document->id).arg(GenerateBundleId());
		_pendingFolderExtracts[document.get()] = PendingFolderExtract{
			.session = session,
			.itemId = itemId,
			.destParentDir = destParent,
			.preferredName = preferredName,
			.targetZipPath = tempZip,
		};
		setItemStatus(session, itemId, u"Downloading folder (0%)..."_q, true);
		document->save(itemId, tempZip);
	};

	if (askDestination && controller) {
		FileDialog::GetFolder(
			Core::App().getFileDialogParent(),
			u"Choose Extract Destination (NightGram)"_q,
			Settings::DefaultExtractDir(),
			crl::guard(controller, [=](QString &&dest) {
				if (!dest.isEmpty()) {
					startWithDir(dest);
				}
			}));
		return;
	}
	startWithDir(Settings::DefaultExtractDir());
}

void TransferManager::runFolderExtraction(
		not_null<Main::Session*> session,
		FullMsgId itemId,
		const QString &zipPath,
		const QString &destParentDir,
		const QString &preferredName) {
	setItemStatus(session, itemId, u"Extracting folder..."_q, true);
	const auto deleteZip = zipPath.startsWith(Settings::TempTransferDir());

	crl::async([=] {
		const auto res = ExtractZipToFolder(zipPath, destParentDir, preferredName);
		if (deleteZip && Settings::Instance().cleanupTempFiles()) {
			QFile::remove(zipPath);
		}
		crl::on_main([=] {
			if (!res.ok) {
				setItemStatus(
					session,
					itemId,
					u"Extract failed: %1"_q.arg(res.error),
					false);
				showToast(u"NightGram: Folder extract failed (%1)"_q.arg(res.error));
				return;
			}
			setItemStatus(
				session,
				itemId,
				u"Folder ready (%1 files) ✓ • Click to open"_q.arg(res.fileCount),
				false,
				res.outputFolder);
			showToast(
				u"NightGram: Extracted \"%1\" (%2 files)"_q
					.arg(preferredName)
					.arg(res.fileCount),
				res.outputFolder);
		});
	});
}

void TransferManager::onDocumentLoadProgress(
		not_null<Main::Session*> session,
		not_null<DocumentData*> document) {
	if (const auto it = _pendingFolderExtracts.find(document.get());
		it != _pendingFolderExtracts.end()) {
		if (document->loading()) {
			const auto pct = int(document->progress() * 100);
			setItemStatus(
				it->second.session,
				it->second.itemId,
				u"Downloading folder (%1%)..."_q.arg(pct),
				true);
		} else {
			const auto pending = it->second;
			_pendingFolderExtracts.erase(it);
			const auto path = !document->filepath(true).isEmpty()
				? document->filepath(true)
				: pending.targetZipPath;
			if (QFileInfo::exists(path)) {
				runFolderExtraction(
					pending.session,
					pending.itemId,
					path,
					pending.destParentDir,
					pending.preferredName);
			} else {
				setItemStatus(
					pending.session,
					pending.itemId,
					u"Download cancelled or failed"_q,
					false);
			}
		}
	}

	for (const auto &[bundleId, job] : _downloadJobs) {
		if (job->paused) {
			continue;
		}
		if (job->waitingManifestDoc == document.get()) {
			if (document->loading()) {
				return;
			}
			job->waitingManifestDoc = nullptr;
			const auto path = !document->filepath(true).isEmpty()
				? document->filepath(true)
				: job->manifestJsonPath;
			auto f = QFile(path);
			if (f.open(QIODevice::ReadOnly)) {
				if (const auto full = ParseManifestJson(f.readAll())) {
					job->manifest = *full;
					job->manifestJsonLoaded = true;
				}
			}
			const auto count = int(job->manifest.parts.size());
			job->downloadedPartPaths = MakeEmptyStringList(count);
			job->partStarted.assign(count, false);
			saveDownloadCheckpoint(job);
			advanceBundleDownload(job);
			return;
		}

		const auto partIt = job->activePartDocs.find(document.get());
		if (partIt == job->activePartDocs.end()) {
			continue;
		}
		const auto partIdx = partIt->second;
		const auto totalParts = int(job->manifest.parts.size());

		if (document->loading()) {
			auto aggregate = float64(job->completedParts);
			for (const auto &[activeDoc, idx] : job->activePartDocs) {
				aggregate += activeDoc->progress();
			}
			const auto pct = int(std::clamp(
				(aggregate / std::max(1, totalParts)) * 100.0,
				0.0,
				99.0));
			setItemStatus(
				session,
				job->manifestId,
				u"Downloading %1/%2 parts (%3% • %4 streams) • Click to pause"_q
					.arg(job->completedParts)
					.arg(totalParts)
					.arg(pct)
					.arg(int(job->activePartDocs.size())),
				true);
			return;
		}

		job->activePartDocs.erase(partIt);
		const auto expectedPath = job->partTargetPaths[partIdx];
		const auto finalPath = !document->filepath(true).isEmpty()
			? document->filepath(true)
			: expectedPath;
		if (!QFileInfo::exists(finalPath)) {
			job->partStarted[partIdx] = false;
			pauseDownloadJob(
				job,
				u"Network interrupted at part %1/%2"_q.arg(partIdx + 1).arg(totalParts),
				true);
			return;
		}
		job->downloadedPartPaths[partIdx] = finalPath;
		++job->completedParts;
		saveDownloadCheckpoint(job);
		advanceBundleDownload(job);
		return;
	}
}

void TransferManager::deleteEntireBundle(
		not_null<HistoryItem*> manifestItem,
		bool revoke) {
	const auto parsed = ParseBundleManifestItem(manifestItem);
	if (!parsed) {
		return;
	}
	discardTransfer(parsed->bundleId);
	const auto history = manifestItem->history();
	auto ids = QVector<MTPint>();
	ids.push_back(MTP_int(manifestItem->id));
	for (const auto &part : parsed->parts) {
		if (part.msgId.bare > 0) {
			ids.push_back(MTP_int(part.msgId));
		}
	}
	history->session().data().histories().deleteMessages(history, ids, revoke);
	showToast(u"NightGram: Deleted bundle (%1 messages)."_q.arg(ids.size()));
}

void TransferManager::showBundleInfo(
		not_null<Window::SessionController*> controller,
		not_null<HistoryItem*> manifestItem) {
	const auto parsed = ParseBundleManifestItem(manifestItem);
	if (!parsed) {
		return;
	}
	auto info = u"Name: %1\nType: %2\nTotal Size: %3\nParts: %4\nBundle ID: %5"_q
		.arg(parsed->name)
		.arg(parsed->kind == BundleKind::Folder ? u"Folder (Auto-Extract)"_q : u"Split File"_q)
		.arg(FormatHumanSize(parsed->totalSize))
		.arg(parsed->partCount)
		.arg(parsed->bundleId);
	if (!parsed->sha256.isEmpty()) {
		info += u"\nSHA-256: %1"_q.arg(parsed->sha256);
	}
	controller->show(Ui::MakeInformBox(info));
}

void TransferManager::setItemStatus(
		not_null<Main::Session*> session,
		FullMsgId itemId,
		const QString &status,
		bool active,
		const QString &completedPath) {
	_itemStates[itemId] = ItemProgressState{
		.text = status,
		.active = active,
		.completedPath = completedPath,
	};
	if (const auto item = session->data().message(itemId)) {
		session->data().requestItemViewRefresh(item);
		session->data().requestItemRepaint(item);
	}
}

void TransferManager::showToast(const QString &text, const QString &openPath) {
	if (!openPath.isEmpty()) {
		Ayu::Ui::ShowToastWithAction(
			Ui::Toast::Config{
				.text = TextWithEntities{ text },
				.duration = 5 * crl::time(1000),
			},
			u"Open"_q,
			[openPath] {
				QDesktopServices::openUrl(QUrl::fromLocalFile(openPath));
			});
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

} // namespace NightGram::Transfer
