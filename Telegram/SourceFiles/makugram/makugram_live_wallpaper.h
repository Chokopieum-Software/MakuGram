#pragma once

#include <rpl/producer.h>
#include <QtCore/QRect>
#include <QtCore/QString>
#include <optional>

struct FullMsgId;
class PeerData;
class QWidget;

namespace Ui {
class RpWidget;
} // namespace Ui

namespace Window {
class SessionController;
} // namespace Window

namespace MakuGram::LiveWallpaper {

struct ActiveEncodingJob {
	uint64 accountId = 0;
	uint64 peerId = 0;
	bool applyAll = false;
	bool isDownloading = false;
	bool isSharedDownload = false;
	bool noBitrateCompression = false;
	int percent = -1;
};

[[nodiscard]] std::optional<ActiveEncodingJob> ActiveJobFor(
	uint64 accountId,
	uint64 peerId);
[[nodiscard]] rpl::producer<QString> ActiveJobPlaceholderValue(
	uint64 accountId,
	uint64 peerId);
[[nodiscard]] rpl::producer<> ActiveJobChanges();
void CancelActiveJob();

void ShowPickerBox(
	not_null<Window::SessionController*> controller,
	not_null<PeerData*> peer);

void ShareCurrentWallpaper(
	not_null<Window::SessionController*> controller,
	not_null<PeerData*> peer);

void HandleSharedWallpaperCommand(
	not_null<Window::SessionController*> controller,
	FullMsgId itemId);

void ShowCropBox(
	not_null<Window::SessionController*> controller,
	not_null<PeerData*> peer,
	const QString &sourcePath,
	bool removeTempOnCancel = false,
	bool fromCache = false);

[[nodiscard]] bool Paint(
	not_null<Ui::RpWidget*> widget,
	not_null<Window::SessionController*> controller,
	PeerData *peer,
	QRect targetRect,
	QRect clipRect,
	bool paused);

} // namespace MakuGram::LiveWallpaper
