#pragma once

#include "base/basic_types.h"

#include <QtCore/QString>
#include <QtCore/QStringList>
#include <atomic>
#include <functional>
#include <vector>

namespace NightGram::Transfer {

struct PackFolderResult {
	bool ok = false;
	QString zipPath;
	QString folderName;
	QString error;
	int64 zipSize = 0;
	int64 rawSize = 0;
	int fileCount = 0;
};

struct ExtractFolderResult {
	bool ok = false;
	QString outputFolder;
	QString error;
	int fileCount = 0;
	int64 extractedBytes = 0;
};

struct SplitPartInfo {
	int index = 0;
	QString filePath;
	QString fileName;
	QString sha256;
	int64 size = 0;
};

struct SplitFileResult {
	bool ok = false;
	QString totalSha256;
	int64 totalSize = 0;
	std::vector<SplitPartInfo> parts;
	QString error;
};

struct ReassembleResult {
	bool ok = false;
	QString outputPath;
	QString sha256;
	int64 totalSize = 0;
	QString error;
};

[[nodiscard]] QString SanitizeFileComponent(const QString &name);
[[nodiscard]] QString UniqueOutputPath(const QString &parentDir, const QString &name);
[[nodiscard]] int64 EstimateFolderBytes(const QString &folderPath, int *outFileCount = nullptr);

[[nodiscard]] PackFolderResult PackFolderToZip(
	const QString &folderPath,
	const QString &outZipPath,
	const std::function<void(float64)> &progress = nullptr,
	const std::shared_ptr<std::atomic_bool> &cancelled = nullptr);

[[nodiscard]] ExtractFolderResult ExtractZipToFolder(
	const QString &zipPath,
	const QString &destParentDir,
	const QString &preferredFolderName,
	const std::function<void(float64)> &progress = nullptr,
	const std::shared_ptr<std::atomic_bool> &cancelled = nullptr);

[[nodiscard]] QString ComputeFileSha256(
	const QString &filePath,
	const std::function<void(float64)> &progress = nullptr,
	const std::shared_ptr<std::atomic_bool> &cancelled = nullptr);

[[nodiscard]] SplitFileResult SplitFileIntoParts(
	const QString &sourcePath,
	const QString &outDir,
	const QString &baseName,
	const QString &bundleId,
	int64 partSizeBytes,
	const std::function<void(float64)> &progress = nullptr,
	const std::shared_ptr<std::atomic_bool> &cancelled = nullptr);

[[nodiscard]] bool SliceFilePart(
	const QString &sourcePath,
	int64 offset,
	int64 length,
	const QString &outPartPath,
	QString *outSha256 = nullptr,
	QString *outError = nullptr,
	const std::shared_ptr<std::atomic_bool> &cancelled = nullptr);

[[nodiscard]] ReassembleResult ReassemblePartsToFile(
	const QStringList &partPaths,
	const QString &outFilePath,
	const QString &expectedSha256,
	bool verifySha256,
	const std::function<void(float64)> &progress = nullptr,
	const std::shared_ptr<std::atomic_bool> &cancelled = nullptr);

} // namespace NightGram::Transfer
