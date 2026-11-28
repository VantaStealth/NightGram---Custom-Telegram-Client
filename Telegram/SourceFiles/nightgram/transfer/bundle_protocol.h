#pragma once

#include "base/basic_types.h"
#include "data/data_msg_id.h"

#include <QtCore/QByteArray>
#include <QtCore/QString>
#include <optional>
#include <vector>

class DocumentData;
class HistoryItem;

namespace NightGram::Transfer {

inline constexpr auto kFolderSuffix = ".ngfolder.zip";
inline constexpr auto kBundleManifestSuffix = ".ngbundle.json";
inline constexpr auto kPartCaptionPrefix = "[NG:PART|";
inline constexpr auto kBundleTagPrefix = "#NG_BUNDLE:v1:";

enum class BundleKind {
	File,
	Folder,
};

struct PartMessageMeta {
	QString bundleId;
	int partIndex = 0;
	int partCount = 0;
};

struct BundlePartRecord {
	int index = 0;
	int64 size = 0;
	QString sha256;
	MsgId msgId = 0;
	QString fileName;
};

struct BundleManifest {
	int version = 1;
	QString bundleId;
	BundleKind kind = BundleKind::File;
	QString name;
	int64 totalSize = 0;
	int partCount = 0;
	QString sha256;
	std::vector<BundlePartRecord> parts;
	QString userCaption;
};

[[nodiscard]] QString GenerateBundleId();
[[nodiscard]] QString FormatHumanSize(int64 bytes);

[[nodiscard]] bool IsNightGramFolderFilename(const QString &fileName);
[[nodiscard]] QString ExtractFolderDisplayName(const QString &fileName);

[[nodiscard]] bool IsBundleManifestFilename(const QString &fileName);

[[nodiscard]] QString BuildPartCaption(
	const QString &bundleId,
	int partIndex,
	int partCount);

[[nodiscard]] QString BuildManifestCaption(const BundleManifest &manifest);
[[nodiscard]] QByteArray SerializeManifestJson(const BundleManifest &manifest);
[[nodiscard]] std::optional<BundleManifest> ParseManifestJson(
	const QByteArray &jsonBytes);

[[nodiscard]] std::optional<PartMessageMeta> ParsePartMessage(
	not_null<const HistoryItem*> item);

[[nodiscard]] std::optional<BundleManifest> ParseBundleManifestItem(
	not_null<const HistoryItem*> item);

[[nodiscard]] QString StripBundleMachineTag(const QString &caption);

} // namespace NightGram::Transfer
