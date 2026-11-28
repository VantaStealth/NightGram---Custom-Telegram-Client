#include "nightgram/transfer/transfer_manager.h"

#include "apiwrap.h"
#include "ayu/ui/toasts.h"
#include "core/application.h"
#include "core/file_utilities.h"
#include "data/data_document.h"
#include "data/data_histories.h"
#include "data/data_media_types.h"
#include "data/data_peer.h"
#include "data/data_session.h"
#include "history/history.h"
#include "history/history_item.h"
#include "main/main_account.h"
#include "main/main_domain.h"
#include "main/main_session.h"
#include "nightgram/nightgram_settings.h"
#include "nightgram/transfer/zip_utils.h"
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
	std::vector<BundlePartRecord> records;
	std::vector<QString> partTempPaths;
	int nextPartToDispatch = 0;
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
	int nextPartToStart = 0;
	int completedParts = 0;
	bool finishing = false;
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
	QDir().mkpath(Settings::DefaultExtractDir());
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

	session->data().documentLoadProgress(
	) | rpl::on_next([=](not_null<DocumentData*> document) {
		onDocumentLoadProgress(rawSession, document);
	}, lifetime);
}

void TransferManager::onMessageObserved(not_null<HistoryItem*> item) {
	ensureSessionHooked(&item->history()->session());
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

void TransferManager::chooseAndSendFolder(
		not_null<Window::SessionController*> controller,
		not_null<History*> history) {
	const auto parentWidget = controller->content().get();
	FileDialog::GetFolder(
		parentWidget,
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
			const auto peer = session->data().peerLoaded(peerId);
			if (!peer) {
				CleanupDirLater(jobDir);
				return;
			}
			const auto targetHistory = peer->owner().history(peer);
			const auto &settings = Settings::Instance();
			const auto limitBytes = settings.splitThresholdBytes();

			if (settings.autoSplitLargeFiles() && packed.zipSize > limitBytes) {
				showToast(u"NightGram: Folder archive is %1 — streaming split upload..."_q
					.arg(FormatHumanSize(packed.zipSize)));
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

	showToast(u"NightGram: \"%1\" (%2) exceeds %3 MB — streaming split upload..."_q
		.arg(info.fileName())
		.arg(FormatHumanSize(info.size()))
		.arg(settings.splitThresholdMb()));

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
	job->records.resize(totalParts);
	job->partTempPaths.resize(totalParts);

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

	// Compute whole-file SHA-256 asynchronously in streaming 4MB chunks when enabled,
	// then dispatch parallel on-demand slices (tiny temp disk footprint even for 100GB+).
	const auto computeHash = Settings::Instance().verifyBundleChecksums();
	crl::async([=] {
		const auto sha = computeHash
			? ComputeFileSha256(sourcePath, nullptr, job->cancelled)
			: QString();
		crl::on_main([=] {
			if (job->cancelled->load()) {
				_uploadJobs.erase(bundleId);
				CleanupDirLater(jobDir);
				return;
			}
			job->totalSha256 = sha;
			const auto streams = Settings::Instance().parallelTransferStreams();
			showToast(u"NightGram: Uploading \"%1\" (%2 parts, %3 parallel streams)..."_q
				.arg(job->displayName)
				.arg(job->totalParts)
				.arg(streams));
			uploadNextPart(job);
		});
	});
}

void TransferManager::uploadNextPart(const std::shared_ptr<SplitUploadJob> &job) {
	if (!job || !job->session || job->cancelled->load()) {
		return;
	}
	if (job->completedParts >= job->totalParts) {
		sendManifestForJob(job);
		return;
	}
	const auto maxConcurrent = std::clamp(
		Settings::Instance().parallelTransferStreams(),
		1,
		6);

	while (job->inFlightUploads < maxConcurrent
		&& job->nextPartToDispatch < job->totalParts) {
		const auto idx = job->nextPartToDispatch++;
		++job->inFlightUploads;

		const auto offset = int64(idx) * job->partSizeBytes;
		const auto len = job->records[idx].size;
		const auto outPath = job->partTempPaths[idx];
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
				if (!ok || job->cancelled->load() || !job->session) {
					job->cancelled->store(true);
					_uploadJobs.erase(job->bundleId);
					CleanupDirLater(job->tempDir);
					if (job->deleteSourceAfter) {
						CleanupFileLater(job->sourcePath);
					}
					if (!err.isEmpty()) {
						showToast(u"NightGram: Split slice failed (%1)"_q.arg(err));
					}
					return;
				}
				job->records[idx].sha256 = partSha;

				const auto peer = job->session->data().peerLoaded(job->peerId);
				if (!peer) {
					job->cancelled->store(true);
					_uploadJobs.erase(job->bundleId);
					CleanupDirLater(job->tempDir);
					return;
				}
				const auto history = peer->owner().history(peer);
				auto list = Storage::PrepareMediaList(
					QStringList{ outPath },
					st::sendMediaPreviewSize,
					job->session->premium());
				if (list.files.empty()) {
					job->cancelled->store(true);
					_uploadJobs.erase(job->bundleId);
					CleanupDirLater(job->tempDir);
					return;
				}
				list.files[0].displayName = job->records[idx].fileName;
				list.files[0].caption = TextWithTags{
					BuildPartCaption(job->bundleId, idx + 1, job->totalParts),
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
			});
		});
	}
}

void TransferManager::sendManifestForJob(const std::shared_ptr<SplitUploadJob> &job) {
	if (!job || !job->session || job->sendingManifest) {
		return;
	}
	job->sendingManifest = true;

	if (job->deleteSourceAfter) {
		CleanupFileLater(job->sourcePath);
		CleanupDirLater(QFileInfo(job->sourcePath).absolutePath());
	}

	const auto peer = job->session->data().peerLoaded(job->peerId);
	if (!peer) {
		_uploadJobs.erase(job->bundleId);
		CleanupDirLater(job->tempDir);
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
	const auto manifestPath = job->tempDir + '/' + manifestFileName;
	{
		auto f = QFile(manifestPath);
		if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
			_uploadJobs.erase(job->bundleId);
			CleanupDirLater(job->tempDir);
			showToast(u"NightGram: Failed writing bundle manifest."_q);
			return;
		}
		f.write(SerializeManifestJson(manifest));
	}

	auto list = Storage::PrepareMediaList(
		QStringList{ manifestPath },
		st::sendMediaPreviewSize,
		job->session->premium());
	if (list.files.empty()) {
		_uploadJobs.erase(job->bundleId);
		CleanupDirLater(job->tempDir);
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

void TransferManager::onItemIdChanged(
		not_null<Main::Session*> session,
		FullMsgId newId,
		MsgId) {
	const auto item = session->data().message(newId);
	if (!item) {
		return;
	}
	if (const auto part = ParsePartMessage(item)) {
		const auto it = _uploadJobs.find(part->bundleId);
		if (it != _uploadJobs.end()) {
			const auto job = it->second;
			const auto zeroIdx = part->partIndex - 1;
			if (zeroIdx >= 0
				&& zeroIdx < int(job->records.size())
				&& job->records[zeroIdx].msgId.bare == 0) {
				job->records[zeroIdx].msgId = newId.msg;
				++job->completedParts;
				job->inFlightUploads = std::max(0, job->inFlightUploads - 1);
				CleanupFileLater(job->partTempPaths[zeroIdx]);
			}
			item->history()->forceFullResize();
			QTimer::singleShot(150, [this, job] {
				uploadNextPart(job);
			});
		}
		return;
	}

	if (const auto manifest = ParseBundleManifestItem(item)) {
		const auto it = _uploadJobs.find(manifest->bundleId);
		if (it != _uploadJobs.end()) {
			const auto tempDir = it->second->tempDir;
			const auto name = it->second->displayName;
			const auto count = it->second->records.size();
			_uploadJobs.erase(it);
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

	if (ParseBundleManifestItem(item).has_value()) {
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
	if (_downloadJobs.contains(parsed->bundleId)) {
		showToast(u"NightGram: Already downloading \"%1\"."_q.arg(parsed->name));
		return;
	}
	if (askDestination && controller) {
		const auto manifestId = manifestItem->fullId();
		const auto session = &manifestItem->history()->session();
		FileDialog::GetFolder(
			controller->content().get(),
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
				doc->save(job->manifestId, job->manifestJsonPath);
				return;
			}
		}
	}

	job->downloadedPartPaths = QStringList(int(job->manifest.parts.size()));
	advanceBundleDownload(job);
}

void TransferManager::advanceBundleDownload(
		const std::shared_ptr<BundleDownloadJob> &job) {
	if (!job || !job->session || job->cancelled->load() || job->finishing) {
		return;
	}
	const auto totalParts = int(job->manifest.parts.size());
	if (totalParts == 0) {
		_downloadJobs.erase(job->manifest.bundleId);
		CleanupDirLater(job->tempDir);
		setItemStatus(job->session, job->manifestId, u"Bundle metadata incomplete"_q, false);
		return;
	}
	if (job->downloadedPartPaths.size() != totalParts) {
		job->downloadedPartPaths = QStringList(totalParts);
	}
	if (job->completedParts >= totalParts) {
		job->finishing = true;
		finishBundleDownload(job);
		return;
	}

	const auto maxConcurrent = std::clamp(
		Settings::Instance().parallelTransferStreams(),
		1,
		6);
	const auto peerId = job->manifestId.peer;

	while (int(job->activePartDocs.size()) < maxConcurrent
		&& job->nextPartToStart < totalParts) {
		const auto partIdx = job->nextPartToStart;
		const auto &rec = job->manifest.parts[partIdx];
		const auto partItem = job->session->data().message(peerId, rec.msgId);
		if (!partItem) {
			if (const auto peer = job->session->data().peerLoaded(peerId)) {
				setItemStatus(
					job->session,
					job->manifestId,
					u"Fetching part %1/%2 metadata..."_q
						.arg(partIdx + 1)
						.arg(totalParts),
					true);
				job->session->api().requestMessageData(peer, rec.msgId, [=] {
					if (!job->session->data().message(peerId, rec.msgId)) {
						job->cancelled->store(true);
						_downloadJobs.erase(job->manifest.bundleId);
						CleanupDirLater(job->tempDir);
						setItemStatus(
							job->session,
							job->manifestId,
							u"Missing part %1/%2 on server"_q
								.arg(partIdx + 1)
								.arg(totalParts),
							false);
						return;
					}
					advanceBundleDownload(job);
				});
			}
			return;
		}
		++job->nextPartToStart;

		const auto media = partItem->media();
		const auto doc = media ? media->document() : nullptr;
		if (!doc) {
			job->cancelled->store(true);
			_downloadJobs.erase(job->manifest.bundleId);
			CleanupDirLater(job->tempDir);
			setItemStatus(job->session, job->manifestId, u"Part missing document media"_q, false);
			return;
		}

		const auto existingPath = doc->filepath(true);
		if (!existingPath.isEmpty() && QFileInfo::exists(existingPath)) {
			job->downloadedPartPaths[partIdx] = existingPath;
			++job->completedParts;
			continue;
		}

		const auto partOutPath = job->tempDir
			+ u"/part_%1.bin"_q.arg(partIdx + 1, 3, 10, QChar('0'));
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
			u"Downloading %1/%2 parts (%3 streams)..."_q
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
				_downloadJobs.erase(manifest.bundleId);
				CleanupDirLater(tempDir);
				setItemStatus(
					session,
					manifestId,
					u"Failed: %1"_q.arg(reassembled.error),
					false);
				showToast(u"NightGram: Reassembly failed (%1)"_q.arg(reassembled.error));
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
			controller->content().get(),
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
			job->downloadedPartPaths = QStringList(int(job->manifest.parts.size()));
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
				u"Downloading %1/%2 parts (%3% • %4 streams)..."_q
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
			const auto idCopy = job->manifest.bundleId;
			const auto tempCopy = job->tempDir;
			job->cancelled->store(true);
			setItemStatus(session, job->manifestId, u"Part download failed"_q, false);
			_downloadJobs.erase(idCopy);
			CleanupDirLater(tempCopy);
			return;
		}
		job->downloadedPartPaths[partIdx] = finalPath;
		++job->completedParts;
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
