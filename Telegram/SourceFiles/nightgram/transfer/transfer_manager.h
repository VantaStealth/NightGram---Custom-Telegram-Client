#pragma once

#include "api/api_common.h"
#include "base/basic_types.h"
#include "nightgram/transfer/bundle_protocol.h"
#include "rpl/lifetime.h"

#include <QtCore/QString>
#include <QtCore/QStringList>
#include <atomic>
#include <memory>
#include <optional>
#include <unordered_map>
#include <unordered_set>

class DocumentData;
class History;
class HistoryItem;

namespace Main {
class Session;
} // namespace Main

namespace Window {
class SessionController;
} // namespace Window

namespace NightGram::Transfer {

class TransferManager {
public:
	TransferManager(const TransferManager &) = delete;
	TransferManager &operator=(const TransferManager &) = delete;

	[[nodiscard]] static TransferManager &Instance();

	void init();

	void onMessageObserved(not_null<HistoryItem*> item);
	[[nodiscard]] bool shouldHideMessage(not_null<HistoryItem*> item) const;

	[[nodiscard]] bool isBundleExpanded(const QString &bundleId) const;
	void setBundleExpanded(
		not_null<History*> history,
		const QString &bundleId,
		bool expanded);

	[[nodiscard]] std::optional<QString> formatDisplayName(
		not_null<HistoryItem*> item,
		not_null<DocumentData*> document) const;
	[[nodiscard]] std::optional<QString> formatStatusText(
		not_null<HistoryItem*> item,
		not_null<DocumentData*> document) const;

	void chooseAndSendFolder(
		not_null<Window::SessionController*> controller,
		not_null<History*> history);

	void sendFolder(
		not_null<History*> history,
		const QString &folderPath,
		const TextWithTags &caption = {},
		Api::SendOptions options = {});

	[[nodiscard]] bool sendFileAutoSplit(
		not_null<History*> history,
		const QString &filePath,
		const TextWithTags &caption = {},
		Api::SendOptions options = {});

	[[nodiscard]] bool handleDocumentOpenOrSave(
		Window::SessionController *controller,
		not_null<DocumentData*> document,
		HistoryItem *item);

	void downloadAndReassembleBundle(
		Window::SessionController *controller,
		not_null<HistoryItem*> manifestItem,
		bool askDestination);

	void extractZipAsFolder(
		Window::SessionController *controller,
		not_null<DocumentData*> document,
		HistoryItem *item,
		bool askDestination);

	void deleteEntireBundle(
		not_null<HistoryItem*> manifestItem,
		bool revoke);

	void showBundleInfo(
		not_null<Window::SessionController*> controller,
		not_null<HistoryItem*> manifestItem);

private:
	TransferManager() = default;

	struct SplitUploadJob;
	struct BundleDownloadJob;
	struct PendingFolderExtract;
	struct ItemProgressState {
		QString text;
		bool active = false;
		QString completedPath;
	};

	void ensureSessionHooked(not_null<Main::Session*> session);
	void onItemIdChanged(
		not_null<Main::Session*> session,
		FullMsgId newId,
		MsgId oldId);
	void onDocumentLoadProgress(
		not_null<Main::Session*> session,
		not_null<DocumentData*> document);

	void startSplitArtifactUpload(
		not_null<History*> history,
		const QString &sourcePath,
		const QString &displayName,
		BundleKind kind,
		const TextWithTags &caption,
		Api::SendOptions options,
		bool deleteSourceAfter);

	void uploadNextPart(const std::shared_ptr<SplitUploadJob> &job);
	void sendManifestForJob(const std::shared_ptr<SplitUploadJob> &job);

	void startBundleDownloadToDir(
		not_null<HistoryItem*> manifestItem,
		BundleManifest manifest,
		const QString &destParentDir);
	void advanceBundleDownload(const std::shared_ptr<BundleDownloadJob> &job);
	void finishBundleDownload(const std::shared_ptr<BundleDownloadJob> &job);

	void runFolderExtraction(
		not_null<Main::Session*> session,
		FullMsgId itemId,
		const QString &zipPath,
		const QString &destParentDir,
		const QString &preferredName);

	void setItemStatus(
		not_null<Main::Session*> session,
		FullMsgId itemId,
		const QString &status,
		bool active,
		const QString &completedPath = QString());

	void showToast(const QString &text, const QString &openPath = QString());

	std::unordered_map<uint64, rpl::lifetime> _sessionLifetimes;
	std::unordered_set<QString> _expandedBundles;
	std::unordered_map<QString, std::shared_ptr<SplitUploadJob>> _uploadJobs;
	std::unordered_map<QString, std::shared_ptr<BundleDownloadJob>> _downloadJobs;
	std::unordered_map<DocumentData*, PendingFolderExtract> _pendingFolderExtracts;
	std::unordered_map<FullMsgId, ItemProgressState> _itemStates;

};

} // namespace NightGram::Transfer
