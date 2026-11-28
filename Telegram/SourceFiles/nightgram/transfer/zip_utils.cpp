#include "nightgram/transfer/zip_utils.h"

#include "ayu/libs/json.hpp"

#include <QtCore/QCryptographicHash>
#include <QtCore/QDateTime>
#include <QtCore/QDir>
#include <QtCore/QDirIterator>
#include <QtCore/QFile>
#include <QtCore/QFileInfo>
#include <QtCore/QSet>
#include <algorithm>
#include <minizip/unzip.h>
#include <minizip/zip.h>

namespace NightGram::Transfer {
namespace {

constexpr auto kIoBufferSize = int64(1024 * 1024);
constexpr auto kHashBufferSize = int64(4 * 1024 * 1024);
constexpr auto kUtf8NamesFlag = uLong(1) << 11;
constexpr auto kDirectoryAttribute = uLong(0x10);
constexpr auto kArchiveMemLevel = 8;
constexpr auto kMetaEntryName = ".nightgram_folder.json";

[[nodiscard]] bool IsCancelled(const std::shared_ptr<std::atomic_bool> &flag) {
	return flag && flag->load(std::memory_order_relaxed);
}

[[nodiscard]] bool AlreadyCompressedExt(const QString &name) {
	static const auto kStored = QSet<QString>{
		u"3gp"_q, u"7z"_q, u"aac"_q, u"apk"_q, u"avi"_q, u"avif"_q,
		u"bz2"_q, u"cab"_q, u"docx"_q, u"epub"_q, u"flac"_q, u"flv"_q,
		u"gif"_q, u"gz"_q, u"heic"_q, u"heif"_q, u"jar"_q, u"jpeg"_q,
		u"jpg"_q, u"jxl"_q, u"m4a"_q, u"m4v"_q, u"mkv"_q, u"mov"_q,
		u"mp3"_q, u"mp4"_q, u"odp"_q, u"ods"_q, u"odt"_q, u"oga"_q,
		u"ogg"_q, u"opus"_q, u"png"_q, u"pptx"_q, u"rar"_q, u"tgz"_q,
		u"webm"_q, u"webp"_q, u"wma"_q, u"wmv"_q, u"xlsx"_q, u"xz"_q,
		u"zip"_q, u"zst"_q,
	};
	const auto slash = name.lastIndexOf('/');
	const auto dot = name.lastIndexOf('.');
	if (dot <= slash + 1) {
		return false;
	}
	return kStored.contains(name.mid(dot + 1).toLower());
}

void FillZipDate(const QDateTime &dt, zip_fileinfo *info) {
	const auto date = dt.date();
	const auto time = dt.time();
	info->tmz_date.tm_sec = time.second();
	info->tmz_date.tm_min = time.minute();
	info->tmz_date.tm_hour = time.hour();
	info->tmz_date.tm_mday = date.day();
	info->tmz_date.tm_mon = date.month() - 1;
	info->tmz_date.tm_year = std::max(date.year(), 1980);
}

class QFileZipStream {
public:
	QFileZipStream(const QString &path, QIODevice::OpenMode mode)
	: _file(path)
	, _mode(mode) {
	}

	[[nodiscard]] zlib_filefunc64_def funcs() {
		auto f = zlib_filefunc64_def();
		f.opaque = this;
		f.zopen64_file = &QFileZipStream::Open;
		f.zread_file = &QFileZipStream::Read;
		f.zwrite_file = &QFileZipStream::Write;
		f.ztell64_file = &QFileZipStream::Tell;
		f.zseek64_file = &QFileZipStream::Seek;
		f.zclose_file = &QFileZipStream::Close;
		f.zerror_file = &QFileZipStream::Error;
		return f;
	}

private:
	static voidpf Open(voidpf opaque, const void *, int) {
		auto *self = static_cast<QFileZipStream*>(opaque);
		return self->_file.open(self->_mode) ? self : nullptr;
	}

	static uLong Read(voidpf opaque, voidpf, void *buf, uLong size) {
		auto *self = static_cast<QFileZipStream*>(opaque);
		const auto n = self->_file.read(static_cast<char*>(buf), size);
		return (n > 0) ? uLong(n) : 0;
	}

	static uLong Write(voidpf opaque, voidpf, const void *buf, uLong size) {
		auto *self = static_cast<QFileZipStream*>(opaque);
		const auto n = self->_file.write(static_cast<const char*>(buf), size);
		return (n >= 0) ? uLong(n) : 0;
	}

	static ZPOS64_T Tell(voidpf opaque, voidpf) {
		auto *self = static_cast<QFileZipStream*>(opaque);
		return ZPOS64_T(self->_file.pos());
	}

	static long Seek(voidpf opaque, voidpf, ZPOS64_T offset, int origin) {
		auto *self = static_cast<QFileZipStream*>(opaque);
		const auto pos = (origin == ZLIB_FILEFUNC_SEEK_SET)
			? int64(offset)
			: (origin == ZLIB_FILEFUNC_SEEK_CUR)
			? (self->_file.pos() + int64(offset))
			: (self->_file.size() + int64(offset));
		return self->_file.seek(pos) ? 0 : -1;
	}

	static int Close(voidpf opaque, voidpf) {
		static_cast<QFileZipStream*>(opaque)->_file.close();
		return 0;
	}

	static int Error(voidpf opaque, voidpf) {
		auto *self = static_cast<QFileZipStream*>(opaque);
		return (self->_file.error() == QFileDevice::NoError) ? 0 : -1;
	}

	QFile _file;
	QIODevice::OpenMode _mode;

};

[[nodiscard]] QString NormalizeSafeRelativePath(const QString &raw) {
	auto normalized = raw;
	normalized.replace('\\', '/');
	while (normalized.startsWith('/')) {
		normalized.remove(0, 1);
	}
	if (normalized.isEmpty()) {
		return QString();
	}
	const auto parts = normalized.split('/', Qt::SkipEmptyParts);
	auto safe = QStringList();
	for (const auto &part : parts) {
		if (part == u"."_q) {
			continue;
		}
		if (part == u".."_q || part.contains(':')) {
			return QString();
		}
		safe.push_back(part);
	}
	return safe.join('/');
}

} // namespace

QString SanitizeFileComponent(const QString &name) {
	auto out = name.trimmed();
	for (const auto ch : { '/', '\\', ':', '*', '?', '"', '<', '>', '|' }) {
		out.replace(QChar(ch), '_');
	}
	while (out.endsWith('.') || out.endsWith(' ')) {
		out.chop(1);
	}
	return out.isEmpty() ? u"NightGramItem"_q : out;
}

QString UniqueOutputPath(const QString &parentDir, const QString &name) {
	const auto cleanParent = QDir(parentDir).absolutePath();
	QDir().mkpath(cleanParent);
	const auto safeName = SanitizeFileComponent(name);
	auto candidate = cleanParent + '/' + safeName;
	if (!QFileInfo::exists(candidate)) {
		return candidate;
	}
	const auto info = QFileInfo(safeName);
	const auto base = info.completeBaseName();
	const auto ext = info.suffix();
	for (auto idx = 2; idx < 10000; ++idx) {
		const auto nextName = ext.isEmpty()
			? u"%1 (%2)"_q.arg(safeName).arg(idx)
			: u"%1 (%2).%3"_q.arg(base).arg(idx).arg(ext);
		candidate = cleanParent + '/' + nextName;
		if (!QFileInfo::exists(candidate)) {
			return candidate;
		}
	}
	return cleanParent + '/' + safeName + u"_"_q
		+ QString::number(QDateTime::currentMSecsSinceEpoch());
}

int64 EstimateFolderBytes(const QString &folderPath, int *outFileCount) {
	auto total = int64(0);
	auto files = 0;
	auto it = QDirIterator(
		folderPath,
		QDir::Files | QDir::NoDotAndDotDot | QDir::Hidden,
		QDirIterator::Subdirectories);
	while (it.hasNext()) {
		it.next();
		const auto info = it.fileInfo();
		if (info.isSymLink() || !info.isFile()) {
			continue;
		}
		total += info.size();
		++files;
	}
	if (outFileCount) {
		*outFileCount = files;
	}
	return total;
}

PackFolderResult PackFolderToZip(
		const QString &folderPath,
		const QString &outZipPath,
		const std::function<void(float64)> &progress,
		const std::shared_ptr<std::atomic_bool> &cancelled) {
	auto result = PackFolderResult();
	const auto dirInfo = QFileInfo(folderPath);
	if (!dirInfo.exists() || !dirInfo.isDir()) {
		result.error = u"Folder does not exist."_q;
		return result;
	}

	const auto absFolder = dirInfo.absoluteFilePath();
	const auto rootName = SanitizeFileComponent(QDir(absFolder).dirName());
	result.folderName = rootName;

	struct Entry {
		QString absolute;
		QString zipName;
		QDateTime modified;
		int64 size = 0;
		bool isDir = false;
	};
	auto entries = std::vector<Entry>();
	auto totalBytes = int64(0);
	auto fileCount = 0;

	auto it = QDirIterator(
		absFolder,
		QDir::Files | QDir::Dirs | QDir::NoDotAndDotDot | QDir::Hidden,
		QDirIterator::Subdirectories);
	while (it.hasNext()) {
		if (IsCancelled(cancelled)) {
			result.error = u"Cancelled."_q;
			return result;
		}
		it.next();
		const auto info = it.fileInfo();
		if (info.isSymLink()) {
			continue;
		}
		const auto absPath = info.filePath();
		auto rel = absPath.mid(absFolder.size());
		while (rel.startsWith('/')) {
			rel.remove(0, 1);
		}
		if (rel.isEmpty()) {
			continue;
		}
		if (info.isDir()) {
			entries.push_back({
				.absolute = absPath,
				.zipName = rootName + '/' + rel + '/',
				.modified = info.lastModified(),
				.size = 0,
				.isDir = true,
			});
		} else if (info.isFile()) {
			const auto sz = info.size();
			totalBytes += sz;
			++fileCount;
			entries.push_back({
				.absolute = absPath,
				.zipName = rootName + '/' + rel,
				.modified = info.lastModified(),
				.size = sz,
				.isDir = false,
			});
		}
	}

	QDir().mkpath(QFileInfo(outZipPath).absolutePath());
	auto stream = QFileZipStream(
		outZipPath,
		QIODevice::ReadWrite | QIODevice::Truncate);
	auto funcs = stream.funcs();
	const auto zip = zipOpen2_64("", APPEND_STATUS_CREATE, nullptr, &funcs);
	if (!zip) {
		result.error = u"Failed to create ZIP archive."_q;
		return result;
	}

	const auto writeMetadata = [&] {
		const auto meta = nlohmann::json{
			{ "protocol", "nightgram-folder" },
			{ "version", 1 },
			{ "rootName", rootName.toStdString() },
			{ "fileCount", fileCount },
			{ "rawSize", totalBytes },
		}.dump();
		auto zfi = zip_fileinfo();
		FillZipDate(QDateTime::currentDateTime(), &zfi);
		if (zipOpenNewFileInZip4_64(
				zip,
				kMetaEntryName,
				&zfi,
				nullptr, 0, nullptr, 0, nullptr,
				Z_DEFLATED,
				Z_DEFAULT_COMPRESSION,
				0, -MAX_WBITS, kArchiveMemLevel, Z_DEFAULT_STRATEGY,
				nullptr, 0, 0, kUtf8NamesFlag, 0) == ZIP_OK) {
			zipWriteInFileInZip(zip, meta.data(), uInt(meta.size()));
			zipCloseFileInZip(zip);
		}
	};
	writeMetadata();

	auto buffer = QByteArray(kIoBufferSize, Qt::Uninitialized);
	auto processed = int64(0);
	auto failed = false;

	for (const auto &entry : entries) {
		if (IsCancelled(cancelled)) {
			failed = true;
			result.error = u"Cancelled."_q;
			break;
		}
		auto zfi = zip_fileinfo();
		FillZipDate(entry.modified, &zfi);
		zfi.external_fa = entry.isDir ? kDirectoryAttribute : 0;
		const auto utf8Name = entry.zipName.toUtf8();
		const auto useZip64 = (entry.size >= int64(0xFFFFFFFFULL)
			|| totalBytes >= int64(0xFFFFFFFFULL)) ? 1 : 0;
		const auto store = entry.isDir || AlreadyCompressedExt(entry.zipName);
		if (zipOpenNewFileInZip4_64(
				zip,
				utf8Name.constData(),
				&zfi,
				nullptr, 0, nullptr, 0, nullptr,
				store ? 0 : Z_DEFLATED,
				store ? 0 : Z_DEFAULT_COMPRESSION,
				0, -MAX_WBITS, kArchiveMemLevel, Z_DEFAULT_STRATEGY,
				nullptr, 0, 0, kUtf8NamesFlag, useZip64) != ZIP_OK) {
			failed = true;
			result.error = u"Failed writing entry to ZIP."_q;
			break;
		}
		if (!entry.isDir) {
			auto inFile = QFile(entry.absolute);
			if (!inFile.open(QIODevice::ReadOnly)) {
				zipCloseFileInZip(zip);
				failed = true;
				result.error = u"Cannot read file: %1"_q.arg(entry.absolute);
				break;
			}
			while (true) {
				if (IsCancelled(cancelled)) {
					failed = true;
					result.error = u"Cancelled."_q;
					break;
				}
				const auto n = inFile.read(buffer.data(), kIoBufferSize);
				if (n < 0) {
					failed = true;
					result.error = u"Read error while archiving."_q;
					break;
				}
				if (n == 0) {
					break;
				}
				if (zipWriteInFileInZip(zip, buffer.constData(), uInt(n)) != ZIP_OK) {
					failed = true;
					result.error = u"Write error while archiving."_q;
					break;
				}
				processed += n;
				if (progress && totalBytes > 0) {
					progress(std::clamp(processed / float64(totalBytes), 0., 1.));
				}
			}
			inFile.close();
		}
		if (zipCloseFileInZip(zip) != ZIP_OK && !failed) {
			failed = true;
			result.error = u"Failed closing ZIP entry."_q;
		}
		if (failed) {
			break;
		}
	}

	const auto closedOk = (zipClose(zip, nullptr) == ZIP_OK);
	if (failed || !closedOk) {
		QFile::remove(outZipPath);
		if (result.error.isEmpty()) {
			result.error = u"Failed to finalize ZIP archive."_q;
		}
		return result;
	}

	result.ok = true;
	result.zipPath = outZipPath;
	result.zipSize = QFileInfo(outZipPath).size();
	result.rawSize = totalBytes;
	result.fileCount = fileCount;
	if (progress) {
		progress(1.);
	}
	return result;
}

ExtractFolderResult ExtractZipToFolder(
		const QString &zipPath,
		const QString &destParentDir,
		const QString &preferredFolderName,
		const std::function<void(float64)> &progress,
		const std::shared_ptr<std::atomic_bool> &cancelled) {
	auto result = ExtractFolderResult();
	if (!QFileInfo::exists(zipPath)) {
		result.error = u"Archive file not found."_q;
		return result;
	}

	auto stream = QFileZipStream(zipPath, QIODevice::ReadOnly);
	auto funcs = stream.funcs();
	const auto unz = unzOpen2_64("", &funcs);
	if (!unz) {
		result.error = u"Invalid or corrupted ZIP archive."_q;
		return result;
	}

	// Pass 1: inspect total uncompressed size and detect single shared root folder
	auto totalUncompressed = int64(0);
	auto singleRoot = QString();
	auto allShareSingleRoot = true;
	auto hasAnyContent = false;

	if (unzGoToFirstFile(unz) == UNZ_OK) {
		do {
			auto fi = unz_file_info64();
			if (unzGetCurrentFileInfo64(
					unz, &fi, nullptr, 0, nullptr, 0, nullptr, 0) != UNZ_OK) {
				break;
			}
			auto rawName = QByteArray(int(fi.size_filename), Qt::Uninitialized);
			if (unzGetCurrentFileInfo64(
					unz, &fi, rawName.data(), uLong(rawName.size()),
					nullptr, 0, nullptr, 0) != UNZ_OK) {
				break;
			}
			const auto rel = NormalizeSafeRelativePath(QString::fromUtf8(rawName));
			if (rel.isEmpty() || rel == QLatin1String(kMetaEntryName)) {
				continue;
			}
			hasAnyContent = true;
			totalUncompressed += int64(fi.uncompressed_size);
			const auto slash = rel.indexOf('/');
			if (slash <= 0) {
				allShareSingleRoot = false;
			} else {
				const auto top = rel.left(slash);
				if (singleRoot.isEmpty()) {
					singleRoot = top;
				} else if (singleRoot != top) {
					allShareSingleRoot = false;
				}
			}
		} while (unzGoToNextFile(unz) == UNZ_OK);
	}

	const auto chosenName = !preferredFolderName.trimmed().isEmpty()
		? SanitizeFileComponent(preferredFolderName)
		: (!singleRoot.isEmpty() && allShareSingleRoot)
		? SanitizeFileComponent(singleRoot)
		: SanitizeFileComponent(QFileInfo(zipPath).completeBaseName());

	const auto outputRoot = UniqueOutputPath(destParentDir, chosenName);
	if (!QDir().mkpath(outputRoot)) {
		unzClose(unz);
		result.error = u"Failed to create destination folder."_q;
		return result;
	}

	auto buffer = QByteArray(kIoBufferSize, Qt::Uninitialized);
	auto extractedBytes = int64(0);
	auto fileCount = 0;
	auto failed = false;

	if (hasAnyContent && unzGoToFirstFile(unz) == UNZ_OK) {
		do {
			if (IsCancelled(cancelled)) {
				failed = true;
				result.error = u"Cancelled."_q;
				break;
			}
			auto fi = unz_file_info64();
			if (unzGetCurrentFileInfo64(
					unz, &fi, nullptr, 0, nullptr, 0, nullptr, 0) != UNZ_OK) {
				failed = true;
				result.error = u"Failed reading ZIP header."_q;
				break;
			}
			auto rawName = QByteArray(int(fi.size_filename), Qt::Uninitialized);
			if (unzGetCurrentFileInfo64(
					unz, &fi, rawName.data(), uLong(rawName.size()),
					nullptr, 0, nullptr, 0) != UNZ_OK) {
				failed = true;
				result.error = u"Failed reading ZIP entry name."_q;
				break;
			}
			const auto rawStr = QString::fromUtf8(rawName);
			const auto isDirEntry = rawStr.endsWith('/') || rawStr.endsWith('\\');
			auto rel = NormalizeSafeRelativePath(rawStr);
			if (rel.isEmpty() || rel == QLatin1String(kMetaEntryName)) {
				continue;
			}
			if (allShareSingleRoot && !singleRoot.isEmpty()) {
				const auto prefix = singleRoot + '/';
				if (rel.startsWith(prefix)) {
					rel = rel.mid(prefix.size());
				} else if (rel == singleRoot) {
					continue;
				}
			}
			if (rel.isEmpty()) {
				continue;
			}

			const auto targetPath = outputRoot + '/' + rel;
			if (isDirEntry) {
				QDir().mkpath(targetPath);
				continue;
			}
			QDir().mkpath(QFileInfo(targetPath).absolutePath());
			if (unzOpenCurrentFile(unz) != UNZ_OK) {
				failed = true;
				result.error = u"Failed to open ZIP entry: %1"_q.arg(rel);
				break;
			}
			auto outFile = QFile(targetPath);
			if (!outFile.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
				unzCloseCurrentFile(unz);
				failed = true;
				result.error = u"Cannot write extracted file: %1"_q.arg(targetPath);
				break;
			}
			while (true) {
				if (IsCancelled(cancelled)) {
					failed = true;
					result.error = u"Cancelled."_q;
					break;
				}
				const auto n = unzReadCurrentFile(
					unz,
					buffer.data(),
					unsigned(kIoBufferSize));
				if (n < 0) {
					failed = true;
					result.error = u"Decompression error on: %1"_q.arg(rel);
					break;
				}
				if (n == 0) {
					break;
				}
				if (outFile.write(buffer.constData(), n) != n) {
					failed = true;
					result.error = u"Disk write error on: %1"_q.arg(targetPath);
					break;
				}
				extractedBytes += n;
				if (progress && totalUncompressed > 0) {
					progress(std::clamp(
						extractedBytes / float64(totalUncompressed),
						0.,
						1.));
				}
			}
			outFile.close();
			unzCloseCurrentFile(unz);
			if (failed) {
				break;
			}
			++fileCount;
		} while (unzGoToNextFile(unz) == UNZ_OK);
	}

	unzClose(unz);
	if (failed) {
		return result;
	}

	result.ok = true;
	result.outputFolder = outputRoot;
	result.fileCount = fileCount;
	result.extractedBytes = extractedBytes;
	if (progress) {
		progress(1.);
	}
	return result;
}

QString ComputeFileSha256(
		const QString &filePath,
		const std::function<void(float64)> &progress,
		const std::shared_ptr<std::atomic_bool> &cancelled) {
	auto file = QFile(filePath);
	if (!file.open(QIODevice::ReadOnly)) {
		return QString();
	}
	const auto total = file.size();
	auto hasher = QCryptographicHash(QCryptographicHash::Sha256);
	auto buffer = QByteArray(kHashBufferSize, Qt::Uninitialized);
	auto readTotal = int64(0);
	while (!file.atEnd()) {
		if (IsCancelled(cancelled)) {
			return QString();
		}
		const auto n = file.read(buffer.data(), kHashBufferSize);
		if (n < 0) {
			return QString();
		}
		if (n == 0) {
			break;
		}
		hasher.addData(QByteArrayView(buffer.constData(), n));
		readTotal += n;
		if (progress && total > 0) {
			progress(std::clamp(readTotal / float64(total), 0., 1.));
		}
	}
	return QString::fromLatin1(hasher.result().toHex());
}

SplitFileResult SplitFileIntoParts(
		const QString &sourcePath,
		const QString &outDir,
		const QString &baseName,
		const QString &bundleId,
		int64 partSizeBytes,
		const std::function<void(float64)> &progress,
		const std::shared_ptr<std::atomic_bool> &cancelled) {
	auto result = SplitFileResult();
	auto src = QFile(sourcePath);
	if (!src.open(QIODevice::ReadOnly)) {
		result.error = u"Cannot open source file for splitting."_q;
		return result;
	}

	const auto totalSize = src.size();
	if (totalSize <= 0 || partSizeBytes <= 0) {
		result.error = u"Invalid source size or split size."_q;
		return result;
	}

	const auto totalParts = int((totalSize + partSizeBytes - 1) / partSizeBytes);
	const auto safeBase = SanitizeFileComponent(baseName);
	QDir().mkpath(outDir);

	auto totalHash = QCryptographicHash(QCryptographicHash::Sha256);
	auto buffer = QByteArray(kIoBufferSize, Qt::Uninitialized);
	auto writtenTotal = int64(0);

	for (auto idx = 1; idx <= totalParts; ++idx) {
		if (IsCancelled(cancelled)) {
			result.error = u"Cancelled."_q;
			return result;
		}
		const auto partName = u"%1.ngpart.%2.%3of%4.bin"_q
			.arg(safeBase)
			.arg(bundleId)
			.arg(idx, 3, 10, QChar('0'))
			.arg(totalParts, 3, 10, QChar('0'));
		const auto partPath = QDir(outDir).absoluteFilePath(partName);
		auto out = QFile(partPath);
		if (!out.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
			result.error = u"Failed creating part file: %1"_q.arg(partName);
			return result;
		}

		auto partHash = QCryptographicHash(QCryptographicHash::Sha256);
		auto remaining = std::min(partSizeBytes, totalSize - writtenTotal);
		auto partWritten = int64(0);

		while (remaining > 0) {
			if (IsCancelled(cancelled)) {
				out.close();
				result.error = u"Cancelled."_q;
				return result;
			}
			const auto toRead = std::min(kIoBufferSize, remaining);
			const auto n = src.read(buffer.data(), toRead);
			if (n <= 0) {
				out.close();
				result.error = u"Unexpected EOF while splitting file."_q;
				return result;
			}
			if (out.write(buffer.constData(), n) != n) {
				out.close();
				result.error = u"Disk write failed while splitting file."_q;
				return result;
			}
			const auto view = QByteArrayView(buffer.constData(), n);
			totalHash.addData(view);
			partHash.addData(view);
			remaining -= n;
			partWritten += n;
			writtenTotal += n;
			if (progress) {
				progress(std::clamp(writtenTotal / float64(totalSize), 0., 1.));
			}
		}
		out.close();
		result.parts.push_back({
			.index = idx,
			.filePath = partPath,
			.fileName = partName,
			.sha256 = QString::fromLatin1(partHash.result().toHex()),
			.size = partWritten,
		});
	}

	result.ok = true;
	result.totalSize = totalSize;
	result.totalSha256 = QString::fromLatin1(totalHash.result().toHex());
	return result;
}

bool SliceFilePart(
		const QString &sourcePath,
		int64 offset,
		int64 length,
		const QString &outPartPath,
		QString *outSha256,
		QString *outError,
		const std::shared_ptr<std::atomic_bool> &cancelled) {
	auto src = QFile(sourcePath);
	if (!src.open(QIODevice::ReadOnly)) {
		if (outError) {
			*outError = u"Cannot open source file."_q;
		}
		return false;
	}
	if (!src.seek(offset)) {
		if (outError) {
			*outError = u"Failed seeking source file."_q;
		}
		return false;
	}
	QDir().mkpath(QFileInfo(outPartPath).absolutePath());
	auto out = QFile(outPartPath);
	if (!out.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
		if (outError) {
			*outError = u"Cannot create temp part file."_q;
		}
		return false;
	}
	auto hasher = QCryptographicHash(QCryptographicHash::Sha256);
	auto buffer = QByteArray(kIoBufferSize, Qt::Uninitialized);
	auto remaining = length;
	while (remaining > 0) {
		if (IsCancelled(cancelled)) {
			out.close();
			QFile::remove(outPartPath);
			if (outError) {
				*outError = u"Cancelled."_q;
			}
			return false;
		}
		const auto toRead = std::min(kIoBufferSize, remaining);
		const auto n = src.read(buffer.data(), toRead);
		if (n <= 0) {
			out.close();
			QFile::remove(outPartPath);
			if (outError) {
				*outError = u"Unexpected EOF while slicing part."_q;
			}
			return false;
		}
		if (out.write(buffer.constData(), n) != n) {
			out.close();
			QFile::remove(outPartPath);
			if (outError) {
				*outError = u"Disk write failed while slicing part."_q;
			}
			return false;
		}
		hasher.addData(QByteArrayView(buffer.constData(), n));
		remaining -= n;
	}
	out.close();
	if (outSha256) {
		*outSha256 = QString::fromLatin1(hasher.result().toHex());
	}
	return true;
}

ReassembleResult ReassemblePartsToFile(
		const QStringList &partPaths,
		const QString &outFilePath,
		const QString &expectedSha256,
		bool verifySha256,
		const std::function<void(float64)> &progress,
		const std::shared_ptr<std::atomic_bool> &cancelled) {
	auto result = ReassembleResult();
	if (partPaths.isEmpty()) {
		result.error = u"No parts provided for reassembly."_q;
		return result;
	}

	auto expectedTotal = int64(0);
	for (const auto &p : partPaths) {
		const auto info = QFileInfo(p);
		if (!info.exists() || !info.isFile()) {
			result.error = u"Missing downloaded part: %1"_q.arg(p);
			return result;
		}
		expectedTotal += info.size();
	}

	QDir().mkpath(QFileInfo(outFilePath).absolutePath());
	auto out = QFile(outFilePath);
	if (!out.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
		result.error = u"Cannot create reassembled output file."_q;
		return result;
	}

	auto hasher = QCryptographicHash(QCryptographicHash::Sha256);
	auto buffer = QByteArray(kIoBufferSize, Qt::Uninitialized);
	auto written = int64(0);

	for (const auto &p : partPaths) {
		auto in = QFile(p);
		if (!in.open(QIODevice::ReadOnly)) {
			out.close();
			QFile::remove(outFilePath);
			result.error = u"Cannot read part file: %1"_q.arg(p);
			return result;
		}
		while (!in.atEnd()) {
			if (IsCancelled(cancelled)) {
				in.close();
				out.close();
				QFile::remove(outFilePath);
				result.error = u"Cancelled."_q;
				return result;
			}
			const auto n = in.read(buffer.data(), kIoBufferSize);
			if (n < 0) {
				in.close();
				out.close();
				QFile::remove(outFilePath);
				result.error = u"Read error during reassembly."_q;
				return result;
			}
			if (n == 0) {
				break;
			}
			if (out.write(buffer.constData(), n) != n) {
				in.close();
				out.close();
				QFile::remove(outFilePath);
				result.error = u"Disk write error during reassembly."_q;
				return result;
			}
			if (verifySha256) {
				hasher.addData(QByteArrayView(buffer.constData(), n));
			}
			written += n;
			if (progress && expectedTotal > 0) {
				progress(std::clamp(written / float64(expectedTotal), 0., 1.));
			}
		}
		in.close();
	}
	out.close();

	if (verifySha256) {
		result.sha256 = QString::fromLatin1(hasher.result().toHex());
		if (!expectedSha256.isEmpty()
			&& result.sha256.compare(expectedSha256, Qt::CaseInsensitive) != 0) {
			QFile::remove(outFilePath);
			result.error = u"SHA-256 checksum mismatch after reassembly."_q;
			return result;
		}
	}

	result.ok = true;
	result.outputPath = outFilePath;
	result.totalSize = written;
	if (progress) {
		progress(1.);
	}
	return result;
}

} // namespace NightGram::Transfer
