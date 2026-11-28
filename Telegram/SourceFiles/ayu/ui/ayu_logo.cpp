// This is the source code of AyuGram for Desktop.
//
// We do not and cannot prevent the use of our code,
// but be respectful and credit the original author.
//
// Copyright @Radolyn, 2026
#include "ayu/ui/ayu_logo.h"

#include "ayu/ayu_settings.h"
#include "core/application.h"
#include "main/main_domain.h"
#include "styles/style_ayu_styles.h"
#include "tray.h"
#include "ui/rect.h"
#include "window/main_window.h"

#ifdef Q_OS_WIN
#include "ayu/utils/windows_utils.h"
#endif

#include <QtCore/QBuffer>
#include <QtCore/QByteArray>
#include <QtCore/QDataStream>
#include <QtCore/QDir>
#include <QtCore/QFile>
#include <QtCore/QFileInfo>
#include <QtSvg/QSvgRenderer>

static QString LAST_LOADED_NAME;
static QImage LAST_LOADED;
static QImage LAST_LOADED_PAD;

namespace AyuAssets {
namespace {

[[nodiscard]] bool WritePngAsIco(const QImage &square256, const QString &icoPath) {
	auto pngBytes = QByteArray();
	{
		auto buffer = QBuffer(&pngBytes);
		if (!buffer.open(QIODevice::WriteOnly) || !square256.save(&buffer, "PNG")) {
			return false;
		}
	}
	auto out = QFile(icoPath);
	if (out.exists()) {
		out.setPermissions(QFile::WriteOther | QFile::ReadOwner | QFile::WriteOwner);
		out.remove();
	}
	if (!out.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
		return false;
	}
	auto ds = QDataStream(&out);
	ds.setByteOrder(QDataStream::LittleEndian);
	ds << quint16(0) << quint16(1) << quint16(1);
	ds << quint8(0) << quint8(0) << quint8(0) << quint8(0)
		<< quint16(1) << quint16(32)
		<< quint32(pngBytes.size()) << quint32(22);
	out.write(pngBytes);
	out.close();
	return true;
}

[[nodiscard]] QImage RenderCustomSquare256(const QString &sourcePath) {
	auto canvas = QImage(256, 256, QImage::Format_ARGB32_Premultiplied);
	canvas.fill(Qt::transparent);

	if (sourcePath.endsWith(u".svg"_q, Qt::CaseInsensitive)) {
		auto svg = QSvgRenderer(sourcePath);
		if (!svg.isValid()) {
			return {};
		}
		auto p = QPainter(&canvas);
		p.setRenderHint(QPainter::Antialiasing, true);
		svg.render(&p, QRectF(0, 0, 256, 256));
		return canvas;
	}

	auto loaded = QImage(sourcePath);
	if (loaded.isNull()) {
		return {};
	}
	const auto scaled = loaded.scaled(
		QSize(256, 256),
		Qt::KeepAspectRatio,
		Qt::SmoothTransformation);
	{
		auto p = QPainter(&canvas);
		p.setRenderHint(QPainter::SmoothPixmapTransform, true);
		const auto x = (256 - scaled.width()) / 2;
		const auto y = (256 - scaled.height()) / 2;
		p.drawImage(QPoint(x, y), scaled);
	}
	return canvas;
}

} // namespace

QString customAppPngPath() {
	return cWorkingDir() + u"tdata/NightGram-custom.png"_q;
}

QString appIcoPath() {
	const auto &settings = AyuSettings::getInstance();
	return cWorkingDir()
		+ u"tdata/NightGram-"_q
		+ settings.appIcon()
		+ u".ico"_q;
}

void loadAppIco() {
	const auto &settings = AyuSettings::getInstance();
	const auto iconPath = appIcoPath();
	if (settings.appIcon() == CUSTOM_ICON && QFileInfo::exists(iconPath)) {
		return;
	}

	auto f = QFile(iconPath);
	if (f.exists()) {
		f.setPermissions(QFile::WriteOther | QFile::ReadOwner | QFile::WriteOwner);
		f.remove();
	}
	f.close();
	const auto resourceIcon = qsl(":/gui/art/ayu/%1/app_icon.ico").arg(settings.appIcon());
	if (QFile::exists(resourceIcon)) {
		QFile::copy(resourceIcon, iconPath);
	} else {
		QFile::copy(qsl(":/gui/art/ayu/default/app_icon.ico"), iconPath);
	}
}

bool setCustomAppIcon(const QString &sourcePath, QString *outError) {
	if (sourcePath.isEmpty() || !QFileInfo::exists(sourcePath)) {
		if (outError) {
			*outError = u"Selected icon file does not exist."_q;
		}
		return false;
	}
	QDir().mkpath(cWorkingDir() + u"tdata"_q);
	const auto square = RenderCustomSquare256(sourcePath);
	if (square.isNull()) {
		if (outError) {
			*outError = u"Unsupported or unreadable image format."_q;
		}
		return false;
	}
	const auto pngPath = customAppPngPath();
	if (!square.save(pngPath, "PNG")) {
		if (outError) {
			*outError = u"Failed to save custom icon PNG."_q;
		}
		return false;
	}
	const auto icoPath = cWorkingDir() + u"tdata/NightGram-custom.ico"_q;
	if (sourcePath.endsWith(u".ico"_q, Qt::CaseInsensitive)) {
		auto existing = QFile(icoPath);
		if (existing.exists()) {
			existing.setPermissions(QFile::WriteOther | QFile::ReadOwner | QFile::WriteOwner);
			existing.remove();
		}
		if (!QFile::copy(sourcePath, icoPath)) {
			WritePngAsIco(square, icoPath);
		}
	} else if (!WritePngAsIco(square, icoPath)) {
		if (outError) {
			*outError = u"Failed to generate Windows .ico file."_q;
		}
		return false;
	}

	LAST_LOADED_NAME.clear();
	AyuSettings::getInstance().setAppIcon(CUSTOM_ICON);
	applyCurrentAppIcon();
	return true;
}

void applyCurrentAppIcon() {
#ifdef Q_OS_WIN
	loadAppIco();
	reloadAppIconFromTaskBar();
#endif

	Window::OverrideApplicationIcon(currentAppLogo());
	Core::App().refreshApplicationIcon();
	Core::App().tray().updateIconCounters();
	Core::App().domain().notifyUnreadBadgeChanged();
}

QImage CreateImage(const QString &name, const QSize resultImageSize, const int padding = 0) {
	const auto iconSize = resultImageSize.shrunkBy(QMargins(padding, padding, padding, padding));

	if (name == CUSTOM_ICON) {
		const auto customPath = customAppPngPath();
		if (QFile::exists(customPath)) {
			const auto loaded = QImage(customPath).scaled(
				iconSize * style::DevicePixelRatio(),
				Qt::KeepAspectRatio,
				Qt::SmoothTransformation);
			auto res = QImage(
				resultImageSize * style::DevicePixelRatio(),
				QImage::Format_ARGB32_Premultiplied);
			res.setDevicePixelRatio(style::DevicePixelRatio());
			res.fill(Qt::transparent);
			{
				auto p = QPainter(&res);
				p.setRenderHint(QPainter::SmoothPixmapTransform, true);
				p.drawImage(QRect(padding, padding, iconSize.width(), iconSize.height()), loaded);
			}
			return res;
		}
	}

	const auto pngPath = qsl(":/gui/art/ayu/%1/app.png").arg(name);
	if (QFile::exists(pngPath)) {
		const auto loaded = QImage(pngPath).scaled(iconSize, Qt::KeepAspectRatio, Qt::SmoothTransformation);
		auto res = QImage(
			resultImageSize * style::DevicePixelRatio(),
			QImage::Format_ARGB32_Premultiplied);
		res.setDevicePixelRatio(style::DevicePixelRatio());
		res.fill(Qt::transparent);
		{
			auto p = QPainter(&res);
			p.drawImage(QRect(padding, padding, iconSize.width(), iconSize.height()), loaded);
		}
		return res;
	}

	const auto svgPath = qsl(":/gui/art/ayu/%1/app.svg").arg(name);
	if (!QFile::exists(svgPath)) {
		return {};
	}

	auto svg = QSvgRenderer(svgPath);
	auto image = QImage(
		resultImageSize * style::DevicePixelRatio(),
		QImage::Format_ARGB32_Premultiplied);
	image.setDevicePixelRatio(style::DevicePixelRatio());
	image.fill(Qt::transparent);
	{
		auto p = QPainter(&image);

		QPainterPath path;
		path.addRoundedRect(
			QRect(padding, padding, iconSize.width(), iconSize.height()),
			iconSize.width() / 2.0f,
			iconSize.height() / 2.0f
		);

		p.save();

		p.setRenderHint(QPainter::Antialiasing, true);
		p.setClipPath(path);
		p.setRenderHint(QPainter::Antialiasing, false);

		svg.render(&p, QRect(padding, padding, iconSize.width(), iconSize.height()));

		p.restore();
	}
	return image;
}

void loadIcons() {
	const auto &settings = AyuSettings::getInstance();
	if (LAST_LOADED_NAME != settings.appIcon()) {
		LAST_LOADED_NAME = settings.appIcon();
		LAST_LOADED = CreateImage(settings.appIcon(), Size(256));
		LAST_LOADED_PAD = CreateImage(settings.appIcon(), Size(256), 12);
		if (LAST_LOADED.isNull() && settings.appIcon() != DEFAULT_ICON) {
			LAST_LOADED = CreateImage(DEFAULT_ICON, Size(256));
			LAST_LOADED_PAD = CreateImage(DEFAULT_ICON, Size(256), 12);
		}
	}
}

QImage loadPreview(const QString &name) {
	return CreateImage(name, Size(st::iconPickerIconSize), st::iconPickerImagePadding);
}

QString currentAppLogoName() {
	return LAST_LOADED_NAME;
}

QImage currentAppLogo() {
	loadIcons();
	return LAST_LOADED;
}

QImage currentAppLogoPad() {
	loadIcons();
	return LAST_LOADED_PAD;
}

}
