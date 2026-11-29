#include "nightgram/transfer/bundle_protocol.h"

#include "ayu/libs/json.hpp"
#include "data/data_document.h"
#include "data/data_media_types.h"
#include "history/history_item.h"

#include <QtCore/QRegularExpression>
#include <QtCore/QUuid>
#include <algorithm>
#include <cstring>

namespace NightGram::Transfer {
namespace {

[[nodiscard]] QString KindToString(BundleKind kind) {
	return (kind == BundleKind::Folder) ? u"folder"_q : u"file"_q;
}

[[nodiscard]] BundleKind KindFromString(const QString &value) {
	return (value.compare(u"folder"_q, Qt::CaseInsensitive) == 0)
		? BundleKind::Folder
		: BundleKind::File;
}

[[nodiscard]] QString DocumentFilenameOf(not_null<const HistoryItem*> item) {
	if (const auto media = item->media()) {
		if (const auto doc = media->document()) {
			return doc->filename();
		}
	}
	return QString();
}

} // namespace

QString GenerateBundleId() {
	return QUuid::createUuid()
		.toString(QUuid::Id128)
		.left(12)
		.toLower();
}

QString FormatHumanSize(int64 bytes) {
	if (bytes < 1024) {
		return u"%1 B"_q.arg(bytes);
	}
	const auto kb = bytes / 1024.0;
	if (kb < 1024.0) {
		return u"%1 KB"_q.arg(QString::number(kb, 'f', 1));
	}
	const auto mb = kb / 1024.0;
	if (mb < 1024.0) {
		return u"%1 MB"_q.arg(QString::number(mb, 'f', 2));
	}
	const auto gb = mb / 1024.0;
	return u"%1 GB"_q.arg(QString::number(gb, 'f', 2));
}

bool IsNightGramFolderFilename(const QString &fileName) {
	return fileName.endsWith(QLatin1String(kFolderSuffix), Qt::CaseInsensitive);
}

QString ExtractFolderDisplayName(const QString &fileName) {
	if (IsNightGramFolderFilename(fileName)) {
		return fileName.left(fileName.size() - int(strlen(kFolderSuffix)));
	}
	if (fileName.endsWith(u".zip"_q, Qt::CaseInsensitive)) {
		return fileName.left(fileName.size() - 4);
	}
	return fileName;
}

bool IsBundleManifestFilename(const QString &fileName) {
	return fileName.endsWith(
		QLatin1String(kBundleManifestSuffix),
		Qt::CaseInsensitive);
}

QString BuildPartCaption(
		const QString &bundleId,
		int partIndex,
		int partCount) {
	return u"[NG:PART|%1|%2/%3]"_q
		.arg(bundleId)
		.arg(partIndex)
		.arg(partCount);
}

QString BuildManifestCaption(const BundleManifest &manifest) {
	auto msgIds = QStringList();
	msgIds.reserve(int(manifest.parts.size()));
	for (const auto &part : manifest.parts) {
		msgIds.push_back(QString::number(part.msgId.bare));
	}
	const auto icon = (manifest.kind == BundleKind::Folder)
		? QString::fromUtf8("📁")
		: QString::fromUtf8("📦");
	const auto kindLabel = (manifest.kind == BundleKind::Folder)
		? u"NightGram Folder"_q
		: u"NightGram Split File"_q;
	const auto summary = u"%1 %2: %3 (%4 • %5 parts)"_q
		.arg(icon)
		.arg(kindLabel)
		.arg(manifest.name)
		.arg(FormatHumanSize(manifest.totalSize))
		.arg(manifest.partCount);
	const auto tag = u"#NG_BUNDLE:v1:%1:%2:%3:%4:%5"_q
		.arg(manifest.bundleId)
		.arg(KindToString(manifest.kind))
		.arg(manifest.totalSize)
		.arg(manifest.partCount)
		.arg(msgIds.join(','));

	if (manifest.userCaption.trimmed().isEmpty()) {
		return summary + '\n' + tag;
	}
	return manifest.userCaption.trimmed() + u"\n\n"_q + summary + '\n' + tag;
}

QByteArray SerializeManifestJson(const BundleManifest &manifest) {
	auto partsJson = nlohmann::json::array();
	for (const auto &part : manifest.parts) {
		partsJson.push_back(nlohmann::json{
			{ "index", part.index },
			{ "size", part.size },
			{ "sha256", part.sha256.toStdString() },
			{ "msgId", int64(part.msgId.bare) },
			{ "fileName", part.fileName.toStdString() },
		});
	}
	const auto root = nlohmann::json{
		{ "protocol", "nightgram-bundle" },
		{ "version", manifest.version },
		{ "bundleId", manifest.bundleId.toStdString() },
		{ "kind", KindToString(manifest.kind).toStdString() },
		{ "name", manifest.name.toStdString() },
		{ "totalSize", manifest.totalSize },
		{ "partCount", manifest.partCount },
		{ "sha256", manifest.sha256.toStdString() },
		{ "userCaption", manifest.userCaption.toStdString() },
		{ "parts", std::move(partsJson) },
	};
	const auto dump = root.dump(2);
	return QByteArray(dump.data(), int(dump.size()));
}

std::optional<BundleManifest> ParseManifestJson(const QByteArray &jsonBytes) {
	try {
		const auto j = nlohmann::json::parse(
			jsonBytes.constData(),
			jsonBytes.constData() + jsonBytes.size());
		if (j.value("protocol", std::string()) != "nightgram-bundle") {
			return std::nullopt;
		}
		auto manifest = BundleManifest();
		manifest.version = j.value("version", 1);
		manifest.bundleId = QString::fromStdString(j.value("bundleId", std::string()));
		manifest.kind = KindFromString(
			QString::fromStdString(j.value("kind", std::string("file"))));
		manifest.name = QString::fromStdString(j.value("name", std::string()));
		manifest.totalSize = j.value("totalSize", int64(0));
		manifest.partCount = j.value("partCount", 0);
		manifest.sha256 = QString::fromStdString(j.value("sha256", std::string()));
		manifest.userCaption = QString::fromStdString(
			j.value("userCaption", std::string()));
		if (j.contains("parts") && j["parts"].is_array()) {
			for (const auto &pj : j["parts"]) {
				manifest.parts.push_back({
					.index = pj.value("index", 0),
					.size = pj.value("size", int64(0)),
					.sha256 = QString::fromStdString(pj.value("sha256", std::string())),
					.msgId = MsgId(pj.value("msgId", int64(0))),
					.fileName = QString::fromStdString(pj.value("fileName", std::string())),
				});
			}
			std::sort(
				manifest.parts.begin(),
				manifest.parts.end(),
				[](const BundlePartRecord &a, const BundlePartRecord &b) {
					return a.index < b.index;
				});
		}
		if (manifest.bundleId.isEmpty() || manifest.partCount <= 0) {
			return std::nullopt;
		}
		return manifest;
	} catch (...) {
		return std::nullopt;
	}
}

std::optional<PartMessageMeta> ParsePartMessage(
		not_null<const HistoryItem*> item) {
	const auto text = item->originalText().text;
	if (text.startsWith(QLatin1String(kPartCaptionPrefix))) {
		static const auto kCaptionRx = QRegularExpression(
			uR"(^\[NG:PART\|([a-fA-F0-9]{6,32})\|(\d+)/(\d+)\])"_q);
		const auto m = kCaptionRx.match(text);
		if (m.hasMatch()) {
			return PartMessageMeta{
				.bundleId = m.captured(1).toLower(),
				.partIndex = m.captured(2).toInt(),
				.partCount = m.captured(3).toInt(),
			};
		}
	}

	const auto fileName = DocumentFilenameOf(item);
	if (!fileName.isEmpty() && fileName.contains(u".ngpart."_q, Qt::CaseInsensitive)) {
		static const auto kNameRx = QRegularExpression(
			uR"(\.ngpart\.([a-fA-F0-9]{6,32})\.(\d+)of(\d+)\.bin$)"_q,
			QRegularExpression::CaseInsensitiveOption);
		const auto m = kNameRx.match(fileName);
		if (m.hasMatch()) {
			return PartMessageMeta{
				.bundleId = m.captured(1).toLower(),
				.partIndex = m.captured(2).toInt(),
				.partCount = m.captured(3).toInt(),
			};
		}
	}
	return std::nullopt;
}

std::optional<BundleManifest> ParseBundleManifestItem(
		not_null<const HistoryItem*> item) {
	const auto fileName = DocumentFilenameOf(item);
	const auto caption = item->originalText().text;
	const auto tagPos = caption.indexOf(QLatin1String(kBundleTagPrefix));
	if (tagPos < 0 && !IsBundleManifestFilename(fileName)) {
		return std::nullopt;
	}

	auto manifest = BundleManifest();
	if (IsBundleManifestFilename(fileName)) {
		manifest.name = fileName.left(
			fileName.size() - int(strlen(kBundleManifestSuffix)));
	}

	if (tagPos >= 0) {
		auto lineEnd = caption.indexOf('\n', tagPos);
		const auto tagLine = (lineEnd >= 0)
			? caption.mid(tagPos, lineEnd - tagPos).trimmed()
			: caption.mid(tagPos).trimmed();
		// Format: #NG_BUNDLE:v1:<bundleId>:<kind>:<totalSize>:<partCount>:<msgIdsCsv>
		const auto fields = tagLine.split(':');
		if (fields.size() >= 7 && fields[0] == u"#NG_BUNDLE"_q && fields[1] == u"v1"_q) {
			manifest.version = 1;
			manifest.bundleId = fields[2].toLower();
			manifest.kind = KindFromString(fields[3]);
			manifest.totalSize = fields[4].toLongLong();
			manifest.partCount = fields[5].toInt();
			const auto idTokens = fields[6].split(',', Qt::SkipEmptyParts);
			auto idx = 1;
			for (const auto &tok : idTokens) {
				auto ok = false;
				const auto rawId = tok.toLongLong(&ok);
				if (ok && rawId > 0) {
					manifest.parts.push_back({
						.index = idx++,
						.msgId = MsgId(rawId),
					});
				}
			}
		}
	}

	if (manifest.bundleId.isEmpty() || manifest.partCount <= 0) {
		return std::nullopt;
	}
	if (manifest.name.isEmpty()) {
		manifest.name = u"Bundle_%1"_q.arg(manifest.bundleId);
	}
	manifest.userCaption = StripBundleMachineTag(caption);
	return manifest;
}

QString StripBundleMachineTag(const QString &caption) {
	const auto lines = caption.split('\n');
	auto kept = QStringList();
	for (const auto &line : lines) {
		const auto trimmed = line.trimmed();
		if (trimmed.startsWith(QLatin1String(kBundleTagPrefix))) {
			continue;
		}
		if (trimmed.startsWith(QString::fromUtf8("📁 NightGram Folder:"))
			|| trimmed.startsWith(QString::fromUtf8("📦 NightGram Split File:"))) {
			continue;
		}
		kept.push_back(line);
	}
	return kept.join('\n').trimmed();
}

} // namespace NightGram::Transfer
