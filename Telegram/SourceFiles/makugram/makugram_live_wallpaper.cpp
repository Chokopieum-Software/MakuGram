#include "makugram/makugram_live_wallpaper.h"

#include "api/api_common.h"
#include "apiwrap.h"
#include "base/event_filter.h"
#include "base/qt/qt_common_adapters.h"
#include "base/timer.h"
#include "base/weak_ptr.h"
#include "core/file_utilities.h"
#include "data/data_channel.h"
#include "data/data_document.h"
#include "data/data_document_media.h"
#include "data/data_file_origin.h"
#include "data/data_media_types.h"
#include "data/data_peer.h"
#include "data/data_session.h"
#include "data/stickers/data_stickers.h"
#include "history/history.h"
#include "history/history_item.h"
#include "lang/lang_keys.h"
#include "main/main_session.h"
#include "mtproto/sender.h"
#include "makugram/makugram_lang.h"
#include "makugram/makugram_settings.h"
#include "media/clip/media_clip_reader.h"
#include "media/media_video_encode.h"
#include "media/streaming/media_streaming_common.h"
#include "media/streaming/media_streaming_document.h"
#include "media/streaming/media_streaming_instance.h"
#include "media/streaming/media_streaming_loader_local.h"
#include "media/streaming/media_streaming_player.h"
#include "settings/settings_common.h"
#include "storage/localimageloader.h"
#include "storage/storage_media_prepare.h"
#include "ui/chat/attach/attach_prepare.h"
#include "ui/image/image.h"
#include "ui/layers/generic_box.h"
#include "ui/painter.h"
#include "ui/rp_widget.h"
#include "ui/ui_utility.h"
#include "ui/vertical_list.h"
#include "ui/widgets/buttons.h"
#include "ui/widgets/checkbox.h"
#include "ui/widgets/continuous_sliders.h"
#include "ui/widgets/labels.h"
#include "ui/widgets/menu/menu_action.h"
#include "ui/widgets/popup_menu.h"
#include "ui/wrap/slide_wrap.h"
#include "ui/wrap/vertical_layout.h"
#include "window/window_session_controller.h"

#include "styles/style_boxes.h"
#include "styles/style_layers.h"
#include "styles/style_menu_icons.h"
#include "styles/style_settings.h"
#include "styles/style_widgets.h"

#include <crl/crl_async.h>
#include <QtCore/QCoreApplication>
#include <QtCore/QCryptographicHash>
#include <QtCore/QDateTime>
#include <QtCore/QDir>
#include <QtCore/QFile>
#include <QtCore/QFileInfo>
#include <QtCore/QHash>
#include <QtCore/QMap>
#include <QtCore/QPointer>
#include <QtCore/QSettings>
#include <QtCore/QSet>
#include <QtGui/QContextMenuEvent>
#include <QtGui/QMouseEvent>
#include <QtGui/QPainter>
#include <QtGui/QPainterPath>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <deque>

namespace MakuGram::LiveWallpaper {
namespace {

constexpr auto kMaxWallpaperWidth = 1600;
constexpr auto kMaxWallpaperHeight = 900;
constexpr auto kMaxDecodeWidth = 1600;
constexpr auto kMaxDecodeHeight = 900;
constexpr auto kMaxWallpaperBitrate = 8'000'000;
constexpr auto kMaxImportFileSizeBytes = 300LL * 1024 * 1024;
constexpr auto kDefaultCropAspect = 4.0 / 3.0;
constexpr auto kMaxDimPercent = 75;
constexpr auto kMinCropNorm = 0.12;
constexpr auto kPickerBoxWidth = 480;
constexpr auto kCropBoxWidth = 560;
constexpr auto kMaxConcurrentThumbDecodes = 2;
constexpr auto kMaxChatVideoDurationMs = crl::time(2 * 60 * 1000);

struct ActiveJobState {
	uint64 jobId = 0;
	ActiveEncodingJob info;
	std::shared_ptr<std::atomic<bool>> cancelled;
	Fn<void()> onCancel;
	rpl::event_stream<> changes;
	bool active = false;
	bool minimized = false;
};

ActiveJobState &GlobalJobState() {
	static ActiveJobState state;
	return state;
}

[[nodiscard]] uint64 StartActiveJob(
		uint64 accountId,
		uint64 peerId,
		bool applyAll,
		const std::shared_ptr<std::atomic<bool>> &cancelled,
		bool isDownloading = false,
		bool noBitrateCompression = false,
		Fn<void()> onCancel = nullptr,
		bool isSharedDownload = false) {
	auto &state = GlobalJobState();
	if (state.active) {
		if (state.cancelled) {
			state.cancelled->store(true);
		}
		if (state.onCancel) {
			auto cb = std::move(state.onCancel);
			cb();
		}
	}
	++state.jobId;
	state.active = true;
	state.minimized = false;
	state.info = {
		.accountId = accountId,
		.peerId = peerId,
		.applyAll = applyAll,
		.isDownloading = isDownloading,
		.isSharedDownload = isSharedDownload,
		.noBitrateCompression = noBitrateCompression,
		.percent = -1,
	};
	state.cancelled = cancelled;
	state.onCancel = std::move(onCancel);
	state.changes.fire({});
	return state.jobId;
}

void MarkActiveJobMinimized(uint64 jobId) {
	auto &state = GlobalJobState();
	if (!state.active || state.jobId != jobId || state.minimized) {
		return;
	}
	state.minimized = true;
	state.changes.fire({});
}

void UpdateActiveJobProgress(uint64 jobId, int percent) {
	auto &state = GlobalJobState();
	if (!state.active || state.jobId != jobId) {
		return;
	}
	if (state.info.percent != percent) {
		state.info.percent = percent;
		if (state.minimized) {
			state.changes.fire({});
		}
	}
}

void FinishActiveJob(uint64 jobId) {
	auto &state = GlobalJobState();
	if (!state.active || state.jobId != jobId) {
		return;
	}
	const auto wasMinimized = state.minimized;
	state.active = false;
	state.minimized = false;
	state.cancelled.reset();
	state.onCancel = nullptr;
	if (wasMinimized) {
		state.changes.fire({});
	}
}

[[nodiscard]] int EvenSize(int value) {
	return std::max(2, value - (value % 2));
}

[[nodiscard]] QSize CappedDecodeSize(QSize native) {
	if (native.isEmpty()) {
		return QSize();
	}
	auto w = native.width();
	auto h = native.height();
	if (w > kMaxDecodeWidth || h > kMaxDecodeHeight) {
		const auto scale = std::min(
			double(kMaxDecodeWidth) / double(w),
			double(kMaxDecodeHeight) / double(h));
		w = int(std::lround(w * scale));
		h = int(std::lround(h * scale));
	}
	return QSize(EvenSize(w), EvenSize(h));
}

[[nodiscard]] QSize CoverAspectDecodeSize(QSize native, QSize targetPx) {
	if (native.isEmpty() || targetPx.isEmpty()) {
		return native;
	}
	const auto scale = std::max(
		double(targetPx.width()) / double(native.width()),
		double(targetPx.height()) / double(native.height()));
	const auto clampedScale = std::min(scale, 1.0);
	const auto w = EvenSize(int(std::lround(native.width() * clampedScale)));
	const auto h = EvenSize(int(std::lround(native.height() * clampedScale)));
	return QSize(w, h);
}

void DrawCoverImage(QPainter &p, const QRect &target, const QImage &img) {
	if (img.isNull() || img.width() <= 0 || img.height() <= 0) {
		return;
	}
	const auto iw = double(img.width());
	const auto ih = double(img.height());
	const auto ta = double(target.width()) / double(target.height());
	const auto ia = iw / ih;
	auto sw = iw;
	auto sh = ih;
	if (ia > ta) {
		sw = ih * ta;
	} else {
		sh = iw / ta;
	}
	const auto sx = (iw - sw) * 0.5;
	const auto sy = (ih - sh) * 0.5;
	p.setRenderHint(QPainter::SmoothPixmapTransform, true);
	p.drawImage(QRectF(target), img, QRectF(sx, sy, sw, sh));
}

[[nodiscard]] QString TempImportDir() {
	const auto dir = QDir::cleanPath(QDir::tempPath() + u"/MakuGramLiveWpTmp"_q);
	QDir().mkpath(dir);
	return dir;
}

[[nodiscard]] QStringList ListCachedWallpaperFiles() {
	const auto dir = QDir(Settings::instance().liveWallpapersDir());
	if (!dir.exists()) {
		return {};
	}
	const auto filters = QStringList{
		u"*.mp4"_q,
		u"*.gif"_q,
		u"*.webm"_q,
		u"*.mov"_q,
	};
	const auto infos = dir.entryInfoList(
		filters,
		QDir::Files | QDir::NoDotAndDotDot,
		QDir::Time);
	QStringList result;
	result.reserve(infos.size());
	for (const auto &info : infos) {
		if (info.size() <= 0) {
			continue;
		}
		const auto name = info.fileName();
		if (name.startsWith(u"tg_chatvid_"_q, Qt::CaseInsensitive)
			|| name.startsWith(u"tg_gif_"_q, Qt::CaseInsensitive)) {
			continue;
		}
		result.push_back(QDir::cleanPath(info.absoluteFilePath()));
	}
	return result;
}

[[nodiscard]] QString FormatVideoDuration(crl::time durationMs) {
	const auto totalSec = std::max(0, int(durationMs / 1000));
	const auto hours = totalSec / 3600;
	const auto mins = (totalSec % 3600) / 60;
	const auto secs = totalSec % 60;
	if (hours > 0) {
		return QString::fromLatin1("%1:%2:%3")
			.arg(hours)
			.arg(mins, 2, 10, QChar('0'))
			.arg(secs, 2, 10, QChar('0'));
	}
	return QString::fromLatin1("%1:%2")
		.arg(mins)
		.arg(secs, 2, 10, QChar('0'));
}

[[nodiscard]] QRectF ComputeSourceRect(
		QSize frameSize,
		QSize targetSize,
		const LiveWallpaperEntry &entry) {
	if (frameSize.isEmpty() || targetSize.isEmpty()) {
		return QRectF();
	}
	const auto vw = double(frameSize.width());
	const auto vh = double(frameSize.height());
	const auto rx = std::clamp(entry.cropX, 0.0, 0.95) * vw;
	const auto ry = std::clamp(entry.cropY, 0.0, 0.95) * vh;
	const auto rw = std::clamp(entry.cropW, 0.05, 1.0 - entry.cropX) * vw;
	const auto rh = std::clamp(entry.cropH, 0.05, 1.0 - entry.cropY) * vh;

	if (entry.stretch) {
		return QRectF(rx, ry, rw, rh);
	}

	const auto cx = rx + rw * 0.5;
	const auto cy = ry + rh * 0.5;
	const auto targetAspect = double(targetSize.width()) / double(targetSize.height());
	const auto cropAspect = rw / std::max(1.0, rh);

	auto sw = rw;
	auto sh = rh;
	if (targetAspect > cropAspect) {
		sw = sh * targetAspect;
		if (sw > vw) {
			sw = vw;
			sh = sw / targetAspect;
		}
	} else if (targetAspect < cropAspect) {
		sh = sw / targetAspect;
		if (sh > vh) {
			sh = vh;
			sw = sh * targetAspect;
		}
	}
	sw = std::clamp(sw, 1.0, vw);
	sh = std::clamp(sh, 1.0, vh);
	const auto sx = std::clamp(cx - sw * 0.5, 0.0, vw - sw);
	const auto sy = std::clamp(cy - sh * 0.5, 0.0, vh - sh);
	return QRectF(sx, sy, sw, sh);
}

[[nodiscard]] QRectF ComputeCenteredAspectCrop(
		QSize videoSize,
		double targetAspect,
		double centerX,
		double centerY) {
	if (videoSize.isEmpty() || targetAspect <= 0.0) {
		return QRectF(0.0, 0.0, 1.0, 1.0);
	}
	const auto vw = double(videoSize.width());
	const auto vh = double(videoSize.height());
	const auto videoAspect = vw / vh;
	auto w = 1.0;
	auto h = 1.0;
	if (videoAspect > targetAspect) {
		w = targetAspect / videoAspect;
		h = 1.0;
	} else {
		w = 1.0;
		h = videoAspect / targetAspect;
	}
	const auto x = std::clamp(centerX - w * 0.5, 0.0, 1.0 - w);
	const auto y = std::clamp(centerY - h * 0.5, 0.0, 1.0 - h);
	return QRectF(x, y, w, h);
}

[[nodiscard]] QString MakeManagedWallpaperPath(
		const QString &managedDir,
		const QString &seed,
		const QString &ext) {
	const auto cleanDir = QDir::cleanPath(QDir(managedDir).absolutePath());
	const auto hash = QString::fromLatin1(
		QCryptographicHash::hash(
			(seed + QString::number(QDateTime::currentMSecsSinceEpoch())).toUtf8(),
			QCryptographicHash::Sha1).toHex().left(12));
	return QDir::cleanPath(
		cleanDir + u"/lw_"_q + QString::number(QDateTime::currentSecsSinceEpoch())
		+ u"_"_q + hash + u"."_q + (ext.isEmpty() ? u"mp4"_q : ext));
}

[[nodiscard]] QString CopyFileToManagedDir(
		const QString &sourcePath,
		const QString &managedDir) {
	const auto cleanSource = QDir::cleanPath(QFileInfo(sourcePath).absoluteFilePath());
	const auto cleanDir = QDir::cleanPath(QDir(managedDir).absolutePath());
	if (cleanSource.startsWith(cleanDir + '/', Qt::CaseInsensitive)
		&& QFileInfo::exists(cleanSource)) {
		return cleanSource;
	}
	const auto ext = QFileInfo(cleanSource).suffix().toLower();
	const auto destPath = MakeManagedWallpaperPath(managedDir, cleanSource, ext);
	if (QFile::exists(destPath)) {
		QFile::remove(destPath);
	}
	if (QFile::copy(cleanSource, destPath)) {
		return destPath;
	}
	return cleanSource;
}

struct ImportResult {
	QString path;
	bool cropBaked = false;
};

[[nodiscard]] ImportResult CompressAndImportFile(
		const QString &sourcePath,
		const QString &managedDir,
		const QRectF &cropNorm,
		bool noBitrateCompression,
		const std::shared_ptr<std::atomic<bool>> &cancelled,
		Fn<void(int)> onProgress) {
	const auto info = Media::Encode::ProbeSource(sourcePath);
	if (info.empty() || info.display.isEmpty()) {
		return { CopyFileToManagedDir(sourcePath, managedDir), false };
	}

	const auto fullW = info.display.width();
	const auto fullH = info.display.height();
	const auto nx = std::clamp(cropNorm.x(), 0.0, 0.95);
	const auto ny = std::clamp(cropNorm.y(), 0.0, 0.95);
	const auto nw = std::clamp(cropNorm.width(), 0.05, 1.0 - nx);
	const auto nh = std::clamp(cropNorm.height(), 0.05, 1.0 - ny);
	const auto hasCrop = (nx > 0.001 || ny > 0.001 || nw < 0.999 || nh < 0.999);

	const auto fullRect = QRect(0, 0, fullW, fullH);
	auto cropRect = fullRect;
	if (hasCrop) {
		const auto cx = std::clamp(int(std::lround(nx * fullW)), 0, std::max(0, fullW - 2));
		const auto cy = std::clamp(int(std::lround(ny * fullH)), 0, std::max(0, fullH - 2));
		const auto cw = std::clamp(int(std::lround(nw * fullW)), 2, fullW - cx);
		const auto ch = std::clamp(int(std::lround(nh * fullH)), 2, fullH - cy);
		cropRect = QRect(cx, cy, cw, ch);
	}
	const auto needsCrop = (cropRect != fullRect);

	const auto bitrateOk = noBitrateCompression
		|| (info.videoBitrate > 0 && info.videoBitrate <= kMaxWallpaperBitrate + 400'000);
	const auto isAlreadyOptimized = !needsCrop
		&& info.videoH264
		&& !info.hasAudio
		&& (info.rotation == 0)
		&& (fullW > 0 && fullW <= kMaxWallpaperWidth)
		&& (fullH > 0 && fullH <= kMaxWallpaperHeight)
		&& bitrateOk;

	if (isAlreadyOptimized) {
		return { CopyFileToManagedDir(sourcePath, managedDir), true };
	}

	auto targetW = cropRect.width();
	auto targetH = cropRect.height();
	if (targetW > kMaxWallpaperWidth || targetH > kMaxWallpaperHeight) {
		const auto scale = std::min(
			double(kMaxWallpaperWidth) / double(targetW),
			double(kMaxWallpaperHeight) / double(targetH));
		targetW = int(std::lround(targetW * scale));
		targetH = int(std::lround(targetH * scale));
	}
	const auto exactSize = QSize(EvenSize(targetW), EvenSize(targetH));

	auto source = Media::Encode::VideoSource();
	source.path = sourcePath;
	if (needsCrop) {
		source.crop = cropRect;
	}
	source.exactSize = exactSize;
	source.fpsLimit = 0.;
	source.maxBitrate = noBitrateCompression ? -1 : kMaxWallpaperBitrate;
	source.removeAudio = true;
	source.mode = Media::Encode::VideoSource::Mode::Mp4;

	auto lastPct = -1;
	const auto transcoded = Media::Encode::TranscodeVideo(
		source,
		[&](float64 progress) {
			if (cancelled && cancelled->load()) {
				return false;
			}
			const auto pct = std::clamp(int(std::lround(progress * 100.0)), 0, 100);
			if (pct != lastPct) {
				lastPct = pct;
				if (onProgress) {
					onProgress(pct);
				}
			}
			return true;
		});

	if (cancelled && cancelled->load()) {
		if (!transcoded.empty()) {
			QFile::remove(transcoded.path);
		}
		return {};
	}

	if (!transcoded.empty() && QFileInfo::exists(transcoded.path) && QFileInfo(transcoded.path).size() > 0) {
		const auto destPath = MakeManagedWallpaperPath(managedDir, sourcePath, u"mp4"_q);
		if (QFile::exists(destPath)) {
			QFile::remove(destPath);
		}
		const auto moved = QFile::rename(transcoded.path, destPath)
			|| QFile::copy(transcoded.path, destPath);
		if (QFile::exists(transcoded.path) && transcoded.path != destPath) {
			QFile::remove(transcoded.path);
		}
		if (moved && QFileInfo::exists(destPath) && QFileInfo(destPath).size() > 0) {
			return { destPath, true };
		}
	}

	return { CopyFileToManagedDir(sourcePath, managedDir), false };
}

class VideoPlayback final : public base::has_weak_ptr {
public:
	explicit VideoPlayback(Fn<void()> onRepaint)
	: _onRepaint(std::move(onRepaint)) {
	}

	~VideoPlayback() {
		stop();
	}

	void open(const QString &path) {
		if (_path == path && (_streaming || _clip)) {
			return;
		}
		stop();
		_path = path;
		_failed = false;
		_lastFrame = QImage();
		_videoSize = QSize();
		_frameDirty = true;
		if (_path.isEmpty() || !QFileInfo::exists(_path)) {
			_failed = true;
			return;
		}
		startStreaming();
	}

	void stop() {
		_streaming = nullptr;
		_clip.reset();
		_path.clear();
		_lastFrame = QImage();
		_videoSize = QSize();
		_paused = false;
		_failed = false;
		_frameDirty = true;
	}

	[[nodiscard]] bool paused() const {
		return _paused;
	}

	[[nodiscard]] const QString &path() const {
		return _path;
	}

	[[nodiscard]] bool failed() const {
		return _failed;
	}

	[[nodiscard]] QSize videoSize() const {
		if (!_videoSize.isEmpty()) {
			return _videoSize;
		}
		if (_streaming && _streaming->player().ready()) {
			return _streaming->player().videoSize();
		}
		if (_clip && _clip->ready()) {
			return QSize(_clip->width(), _clip->height());
		}
		return QSize();
	}

	[[nodiscard]] bool ready() const {
		if (_streaming && _streaming->player().ready()
			&& !_streaming->player().videoSize().isEmpty()) {
			return true;
		}
		if (_clip && _clip->ready() && _clip->width() > 0 && _clip->height() > 0) {
			return true;
		}
		return !_lastFrame.isNull();
	}

	void setPaused(bool paused) {
		if (_paused == paused) {
			return;
		}
		_paused = paused;
		if (_paused) {
			if (!_lastFrame.isNull()) {
				_lastFrame = _lastFrame.copy();
			}
			_frameDirty = false;
		} else {
			_frameDirty = true;
		}
		if (_streaming) {
			if (_paused) {
				_streaming->pause();
			} else {
				_streaming->resume();
			}
		}
	}

	[[nodiscard]] QImage currentFrame(bool paused) {
		setPaused(paused);
		if (_paused && !_lastFrame.isNull()) {
			return _lastFrame;
		}
		if (!_frameDirty && !_lastFrame.isNull()) {
			return _lastFrame;
		}
		if (_streaming && _streaming->player().ready()) {
			const auto native = _streaming->player().videoSize();
			if (!native.isEmpty()) {
				_videoSize = native;
				const auto decodeSize = CappedDecodeSize(native);
				auto req = Media::Streaming::FrameRequest();
				req.resize = decodeSize;
				req.outer = decodeSize;
				req.keepAlpha = false;
				auto img = _streaming->frame(req);
				if (!img.isNull()) {
					_lastFrame = img.copy();
					_frameDirty = false;
				}
			}
		} else if (_clip && _clip->ready()) {
			const auto native = QSize(_clip->width(), _clip->height());
			if (!native.isEmpty()) {
				_videoSize = native;
				const auto decodeSize = CappedDecodeSize(native);
				auto req = Media::Clip::FrameRequest();
				req.frame = decodeSize;
				req.outer = decodeSize;
				req.factor = 1;
				if (!_clip->started()) {
					_clip->start(req);
				}
				auto img = _paused
					? _clip->frameInfo(req, crl::now()).image
					: _clip->current(req, crl::now());
				if (!img.isNull()) {
					_lastFrame = img.copy();
					_frameDirty = false;
				}
			}
		}
		return _lastFrame;
	}

private:
	void startStreaming() {
		using namespace Media::Streaming;
		auto loader = MakeFileLoader(_path);
		if (!loader || loader->size() <= 0) {
			startClipFallback();
			return;
		}
		_streaming = std::make_unique<Instance>(
			std::make_shared<Document>(std::move(loader)),
			nullptr);
		if (!_streaming->valid()) {
			_streaming = nullptr;
			startClipFallback();
			return;
		}
		_streaming->lockPlayer();
		_streaming->player().updates(
		) | rpl::on_next_error([=](Update &&update) {
			v::match(update.data, [&](Information &info) {
				if (!info.video.size.isEmpty()) {
					_videoSize = info.video.size;
				}
				_frameDirty = true;
				notifyRepaint();
			}, [&](PreloadedVideo) {
			}, [&](UpdateVideo &) {
				if (!_paused) {
					_frameDirty = true;
					notifyRepaint();
				}
			}, [&](PreloadedAudio) {
			}, [&](UpdateAudio &) {
			}, [&](WaitingForData) {
			}, [&](SpeedEstimate) {
			}, [&](MutedByOther) {
			}, [&](Finished) {
				restartStreamingLoop();
			});
		}, [=](Error &&) {
			crl::on_main(base::make_weak(this), [=] {
				_streaming = nullptr;
				startClipFallback();
			});
		}, _streaming->lifetime());

		restartStreamingLoop();
	}

	void restartStreamingLoop() {
		if (!_streaming) {
			return;
		}
		auto options = Media::Streaming::PlaybackOptions();
		options.mode = Media::Streaming::Mode::Video;
		options.position = 0;
		options.loop = true;
		options.hwAllowed = true;
		options.waitForMarkAsShown = false;
		_streaming->play(options);
		if (_paused) {
			_streaming->pause();
		}
		notifyRepaint();
	}

	void startClipFallback() {
		_clip = Media::Clip::MakeReader(_path, crl::guard(this, [=](Media::Clip::Notification n) {
			if (!_clip) {
				return;
			}
			if (n == Media::Clip::Notification::Reinit) {
				if (_clip->state() == Media::Clip::State::Error) {
					_clip.setBad();
					_failed = true;
					notifyRepaint();
					return;
				}
				if (_clip->ready() && !_clip->started()) {
					const auto decodeSize = CappedDecodeSize(
						QSize(_clip->width(), _clip->height()));
					if (!decodeSize.isEmpty()) {
						auto req = Media::Clip::FrameRequest();
						req.frame = decodeSize;
						req.outer = decodeSize;
						req.factor = 1;
						_clip->start(req);
					}
				}
			}
			if (!_paused) {
				_frameDirty = true;
				notifyRepaint();
			}
		}));
	}

	void notifyRepaint() {
		if (_onRepaint) {
			_onRepaint();
		}
	}

	Fn<void()> _onRepaint;
	QString _path;
	std::unique_ptr<Media::Streaming::Instance> _streaming;
	Media::Clip::ReaderPointer _clip;
	QImage _lastFrame;
	QSize _videoSize;
	bool _paused = false;
	bool _failed = false;
	bool _frameDirty = true;

};

struct WidgetPlayerState;
struct SharedPlayback;

[[nodiscard]] QString NormalizeWallpaperPathKey(const QString &path) {
	if (path.isEmpty()) {
		return QString();
	}
	return QDir::cleanPath(QFileInfo(path).absoluteFilePath()).toLower();
}

QMap<QWidget*, WidgetPlayerState*> &WidgetPlayerRegistry() {
	static QMap<QWidget*, WidgetPlayerState*> registry;
	return registry;
}

QMap<QString, std::shared_ptr<SharedPlayback>> &SharedPlaybackPool() {
	static QMap<QString, std::shared_ptr<SharedPlayback>> pool;
	return pool;
}

void DestroySharedPlayback(const QString &key);
void ReleaseAllSharedPlaybacks();
void PruneIdleSharedPlaybacks();

struct SharedPlayback {
	SharedPlayback(QString keyValue, QString pathValue)
	: key(std::move(keyValue))
	, filePath(std::move(pathValue))
	, playback([this] {
		notifySubscribers();
	})
	, idleTimer([k = key] {
		DestroySharedPlayback(k);
	}) {
		playback.open(filePath);
	}

	~SharedPlayback() {
		idleTimer.cancel();
		playback.stop();
	}

	void notifySubscribers();
	void updatePauseState();

	QString key;
	QString filePath;
	VideoPlayback playback;
	QSet<WidgetPlayerState*> subscribers;
	base::Timer idleTimer;
};

struct WidgetPlayerState {
	WidgetPlayerState(
		not_null<Ui::RpWidget*> widget,
		not_null<Window::SessionController*> controller)
	: widget(widget)
	, controller(controller) {
		rpl::merge(
			Settings::instance().liveWallpapersEnabledChanges() | rpl::to_empty,
			Settings::instance().liveWallpapersChanges() | rpl::to_empty
		) | rpl::on_next([=] {
			const auto current = Settings::instance().liveWallpaperForChat(
				activeAccountId,
				activePeerId);
			if (!current) {
				detach(true);
				currentEntry = std::nullopt;
			} else {
				currentEntry = current;
				attachToPath(current->filePath);
			}
			syncPauseState();
		}, widget->lifetime());

		rpl::merge(
			Settings::instance().liveWallpapersKeepPlayingMinimizedChanges() | rpl::to_empty,
			controller->gifPauseLevelChanged()
		) | rpl::on_next([=] {
			syncPauseState();
		}, widget->lifetime());

		if (const auto win = widget->window()) {
			base::install_event_filter(widget.get(), win, [=](not_null<QEvent*> e) {
				const auto type = e->type();
				if (type == QEvent::WindowStateChange
					|| type == QEvent::WindowActivate
					|| type == QEvent::WindowDeactivate
					|| type == QEvent::Show
					|| type == QEvent::Hide) {
					syncPauseState();
				}
				return base::EventFilterResult::Continue;
			});
		}
	}

	~WidgetPlayerState() {
		detach(false);
	}

	void attachToPath(const QString &filePath);
	void detach(bool immediateIfUnused);

	void syncPauseState() {
		const auto keepPlaying = Settings::instance().liveWallpapersKeepPlayingMinimized();
		const auto win = widget->window();
		const auto minimized = !widget->isVisible() || (win && win->isMinimized());
		const auto shouldPause = !keepPlaying
			&& (minimized || controller->isGifPausedAtLeastFor(Window::GifPauseReason::Any));
		const auto wasPaused = wantsPause;
		wantsPause = shouldPause;
		if (shared) {
			shared->updatePauseState();
		}
		if (!minimized && (!shouldPause || keepPlaying || wasPaused != shouldPause)) {
			widget->update();
		}
	}

	not_null<Ui::RpWidget*> widget;
	not_null<Window::SessionController*> controller;
	std::shared_ptr<SharedPlayback> shared;
	std::optional<LiveWallpaperEntry> currentEntry;
	uint64 activeAccountId = 0;
	uint64 activePeerId = 0;
	bool wantsPause = false;
};

void EnsurePoolCleanupSubscription() {
	static bool initialized = false;
	if (initialized) {
		return;
	}
	initialized = true;
	static rpl::lifetime poolLifetime;
	Settings::instance().liveWallpapersEnabledChanges(
	) | rpl::on_next([](bool enabled) {
		if (!enabled) {
			ReleaseAllSharedPlaybacks();
		}
	}, poolLifetime);
	Settings::instance().liveWallpapersChanges(
	) | rpl::on_next([](bool) {
		PruneIdleSharedPlaybacks();
	}, poolLifetime);
	if (const auto app = QCoreApplication::instance()) {
		QObject::connect(app, &QCoreApplication::aboutToQuit, [] {
			ReleaseAllSharedPlaybacks();
		});
	}
}

void SharedPlayback::notifySubscribers() {
	const auto keepPlaying = Settings::instance().liveWallpapersKeepPlayingMinimized();
	const auto copy = subscribers;
	for (const auto sub : copy) {
		if (!sub || !sub->widget->isVisible()) {
			continue;
		}
		if (const auto win = sub->widget->window(); win && win->isMinimized()) {
			continue;
		}
		if (!keepPlaying && sub->wantsPause) {
			continue;
		}
		sub->widget->update();
	}
}

void SharedPlayback::updatePauseState() {
	const auto keepPlaying = Settings::instance().liveWallpapersKeepPlayingMinimized();
	if (subscribers.isEmpty()) {
		playback.setPaused(true);
		if (!idleTimer.isActive()) {
			idleTimer.callOnce(2000);
		}
		return;
	}
	idleTimer.cancel();
	if (keepPlaying) {
		playback.setPaused(false);
		return;
	}
	bool anyActive = false;
	for (const auto sub : subscribers) {
		if (!sub || !sub->widget->isVisible()) {
			continue;
		}
		if (const auto win = sub->widget->window(); win && win->isMinimized()) {
			continue;
		}
		if (!sub->wantsPause) {
			anyActive = true;
			break;
		}
	}
	playback.setPaused(!anyActive);
}

std::shared_ptr<SharedPlayback> AcquireSharedPlayback(const QString &filePath) {
	EnsurePoolCleanupSubscription();
	const auto key = NormalizeWallpaperPathKey(filePath);
	if (key.isEmpty()) {
		return nullptr;
	}
	auto &pool = SharedPlaybackPool();
	const auto it = pool.find(key);
	if (it != pool.end() && it.value()) {
		it.value()->idleTimer.cancel();
		return it.value();
	}
	auto created = std::make_shared<SharedPlayback>(key, filePath);
	pool.insert(key, created);
	return created;
}

void DestroySharedPlayback(const QString &key) {
	auto &pool = SharedPlaybackPool();
	const auto it = pool.find(key);
	if (it == pool.end()) {
		return;
	}
	auto item = std::move(it.value());
	pool.erase(it);
	if (item) {
		item->idleTimer.cancel();
		const auto subs = item->subscribers;
		item->subscribers.clear();
		for (const auto sub : subs) {
			if (sub && sub->shared == item) {
				sub->shared.reset();
			}
		}
		item->playback.stop();
	}
}

void ReleaseAllSharedPlaybacks() {
	auto &pool = SharedPlaybackPool();
	const auto keys = pool.keys();
	for (const auto &k : keys) {
		DestroySharedPlayback(k);
	}
}

void PruneIdleSharedPlaybacks() {
	auto &pool = SharedPlaybackPool();
	QStringList idleKeys;
	for (auto it = pool.constBegin(); it != pool.constEnd(); ++it) {
		if (!it.value() || it.value()->subscribers.isEmpty()) {
			idleKeys.append(it.key());
		}
	}
	for (const auto &k : idleKeys) {
		DestroySharedPlayback(k);
	}
}

void WidgetPlayerState::attachToPath(const QString &filePath) {
	const auto key = NormalizeWallpaperPathKey(filePath);
	if (key.isEmpty()) {
		detach(false);
		return;
	}
	if (shared && shared->key == key) {
		shared->idleTimer.cancel();
		return;
	}
	detach(false);
	shared = AcquireSharedPlayback(filePath);
	if (shared) {
		shared->subscribers.insert(this);
		shared->idleTimer.cancel();
		shared->updatePauseState();
	}
}

void WidgetPlayerState::detach(bool immediateIfUnused) {
	if (!shared) {
		return;
	}
	auto old = std::move(shared);
	old->subscribers.remove(this);
	if (old->subscribers.isEmpty()) {
		if (immediateIfUnused || !Settings::instance().liveWallpapersEnabled()) {
			DestroySharedPlayback(old->key);
		} else {
			old->updatePauseState();
		}
	} else {
		old->updatePauseState();
	}
}

void ReleaseFileHandlesForPath(const QString &path) {
	const auto key = NormalizeWallpaperPathKey(path);
	if (key.isEmpty()) {
		return;
	}
	DestroySharedPlayback(key);
}

WidgetPlayerState *GetOrCreateWidgetPlayer(
		not_null<Ui::RpWidget*> widget,
		not_null<Window::SessionController*> controller) {
	auto &reg = WidgetPlayerRegistry();
	const auto it = reg.find(widget.get());
	if (it != reg.end()) {
		return it.value();
	}
	const auto state = widget->lifetime().make_state<WidgetPlayerState>(
		widget,
		controller);
	reg.insert(widget.get(), state);
	widget->lifetime().add([raw = widget.get()] {
		WidgetPlayerRegistry().remove(raw);
	});
	return state;
}

class CropCanvasWidget final : public Ui::RpWidget {
public:
	CropCanvasWidget(
		QWidget *parent,
		const QString &sourcePath,
		const LiveWallpaperEntry &initialEntry,
		bool previewOnly = false,
		Fn<void(bool)> onInitialFreeDetected = nullptr)
	: RpWidget(parent)
	, _playback([=] {
		onPlaybackUpdated();
	})
	, _onInitialFreeDetected(std::move(onInitialFreeDetected))
	, _previewOnly(previewOnly)
	, _freeSelection(previewOnly || initialEntry.stretch)
	, _crop(
		previewOnly ? 0.0 : initialEntry.cropX,
		previewOnly ? 0.0 : initialEntry.cropY,
		previewOnly ? 1.0 : initialEntry.cropW,
		previewOnly ? 1.0 : initialEntry.cropH)
	, _dimPercent(initialEntry.dimPercent)
	, _useInitialCrop(
		previewOnly
		|| initialEntry.stretch
		|| initialEntry.cropX > 0.001
		|| initialEntry.cropY > 0.001
		|| initialEntry.cropW < 0.999
		|| initialEntry.cropH < 0.999)
	, _interactive(!previewOnly) {
		setMouseTracking(!previewOnly);
		_playback.open(sourcePath);
	}

	void setFreeSelection(bool free) {
		if (_freeSelection == free) {
			return;
		}
		_freeSelection = free;
		if (!_freeSelection) {
			const auto vs = _playback.videoSize();
			if (!vs.isEmpty()) {
				const auto cx = _crop.center().x();
				const auto cy = _crop.center().y();
				_crop = ComputeCenteredAspectCrop(vs, kDefaultCropAspect, cx, cy);
			}
		}
		update();
	}

	void selectFullArea() {
		_useInitialCrop = true;
		_crop = QRectF(0.0, 0.0, 1.0, 1.0);
		update();
	}

	void setInteractive(bool interactive) {
		if (_interactive == interactive) {
			return;
		}
		_interactive = interactive;
		if (!_interactive) {
			_dragMode = DragMode::None;
			setCursor(style::cur_default);
		}
		update();
	}

	void setDimPercent(int dimPercent) {
		_dimPercent = std::clamp(dimPercent, 0, kMaxDimPercent);
		update();
	}

	void stopPlayback() {
		_playback.stop();
	}

	[[nodiscard]] bool videoReady() const {
		return _playback.ready();
	}

	[[nodiscard]] bool videoFailed() const {
		return _playback.failed();
	}

	[[nodiscard]] QRectF cropNorm() const {
		return _crop;
	}

	[[nodiscard]] int dimPercent() const {
		return _dimPercent;
	}

protected:
	int resizeGetHeight(int newWidth) override {
		return 310;
	}

	void paintEvent(QPaintEvent *e) override {
		auto p = QPainter(this);
		auto hq = PainterHighQualityEnabler(p);

		QPainterPath clipPath;
		clipPath.addRoundedRect(rect(), 10, 10);
		p.setClipPath(clipPath);
		p.fillRect(rect(), QColor(14, 20, 27));

		const auto frame = _playback.currentFrame(false);
		if (frame.isNull()) {
			p.setPen(st::windowSubTextFg);
			p.setFont(st::normalFont);
			p.drawText(
				rect(),
				_playback.failed()
					? Tr::Get(
						QString::fromUtf8("Не удалось открыть видео или GIF"),
						u"Failed to open video or GIF"_q)
					: Tr::Get(
						QString::fromUtf8("Загрузка предпросмотра..."),
						u"Loading preview..."_q),
				style::al_center);
			return;
		}

		if (_previewOnly) {
			const auto previewRect = videoDisplayRect(QSize(4, 3));
			p.save();
			QPainterPath previewClip;
			previewClip.addRoundedRect(previewRect, 8, 8);
			p.setClipPath(previewClip);
			DrawCoverImage(p, previewRect.toRect(), frame);
			if (_dimPercent > 0) {
				p.fillRect(previewRect, QColor(0, 0, 0, (_dimPercent * 255) / 100));
			}
			p.restore();
			return;
		}

		const auto vidRect = videoDisplayRect(frame.size());
		p.drawImage(vidRect, frame);

		const auto cropPx = cropDisplayRect(vidRect);

		if (_dimPercent > 0) {
			p.fillRect(cropPx, QColor(0, 0, 0, (_dimPercent * 255) / 100));
		}

		QPainterPath outside;
		outside.addRect(rect());
		QPainterPath hole;
		hole.addRect(cropPx);
		p.fillPath(outside.subtracted(hole), QColor(0, 0, 0, 155));

		p.setPen(QPen(QColor(255, 255, 255, 80), 1.0));
		for (int i = 1; i <= 2; ++i) {
			const auto gx = cropPx.left() + cropPx.width() * i / 3.0;
			const auto gy = cropPx.top() + cropPx.height() * i / 3.0;
			p.drawLine(QPointF(gx, cropPx.top()), QPointF(gx, cropPx.bottom()));
			p.drawLine(QPointF(cropPx.left(), gy), QPointF(cropPx.right(), gy));
		}

		p.setPen(QPen(QColor(255, 255, 255, 230), 1.5));
		p.setBrush(Qt::NoBrush);
		p.drawRect(cropPx);

		const auto arm = std::min(16.0, std::min(cropPx.width(), cropPx.height()) * 0.3);
		p.setPen(QPen(Qt::white, 3.0, Qt::SolidLine, Qt::SquareCap, Qt::MiterJoin));
		const auto l = cropPx.left();
		const auto t = cropPx.top();
		const auto r = cropPx.right();
		const auto b = cropPx.bottom();
		p.drawLine(QPointF(l, t + arm), QPointF(l, t));
		p.drawLine(QPointF(l, t), QPointF(l + arm, t));
		p.drawLine(QPointF(r - arm, t), QPointF(r, t));
		p.drawLine(QPointF(r, t), QPointF(r, t + arm));
		p.drawLine(QPointF(l, b - arm), QPointF(l, b));
		p.drawLine(QPointF(l, b), QPointF(l + arm, b));
		p.drawLine(QPointF(r - arm, b), QPointF(r, b));
		p.drawLine(QPointF(r, b), QPointF(r, b - arm));
	}

	void mousePressEvent(QMouseEvent *e) override {
		if (!_interactive || e->button() != Qt::LeftButton || !_playback.ready()) {
			return;
		}
		const auto vs = _playback.videoSize();
		if (vs.isEmpty()) {
			return;
		}
		const auto vidRect = videoDisplayRect(vs);
		const auto cropPx = cropDisplayRect(vidRect);
		const auto pos = QPointF(e->pos());
		_dragMode = hitTest(pos, cropPx);
		if (_dragMode != DragMode::None) {
			_dragStartPos = pos;
			_dragStartCrop = _crop;
		}
	}

	void mouseMoveEvent(QMouseEvent *e) override {
		if (!_interactive) {
			return;
		}
		const auto vs = _playback.videoSize();
		if (vs.isEmpty()) {
			return;
		}
		const auto vidRect = videoDisplayRect(vs);
		const auto pos = QPointF(e->pos());

		if (_dragMode == DragMode::None) {
			const auto cropPx = cropDisplayRect(vidRect);
			updateCursorForMode(hitTest(pos, cropPx));
			return;
		}

		const auto dx = (pos.x() - _dragStartPos.x()) / std::max(1.0, vidRect.width());
		const auto dy = (pos.y() - _dragStartPos.y()) / std::max(1.0, vidRect.height());

		if (_dragMode == DragMode::Move) {
			const auto nx = std::clamp(_dragStartCrop.x() + dx, 0.0, 1.0 - _dragStartCrop.width());
			const auto ny = std::clamp(_dragStartCrop.y() + dy, 0.0, 1.0 - _dragStartCrop.height());
			_crop = QRectF(nx, ny, _dragStartCrop.width(), _dragStartCrop.height());
			update();
			return;
		}

		auto left = _dragStartCrop.left();
		auto top = _dragStartCrop.top();
		auto right = _dragStartCrop.right();
		auto bottom = _dragStartCrop.bottom();

		if (_dragMode == DragMode::TopLeft
			|| _dragMode == DragMode::BottomLeft
			|| _dragMode == DragMode::Left) {
			left = std::clamp(left + dx, 0.0, right - kMinCropNorm);
		}
		if (_dragMode == DragMode::TopRight
			|| _dragMode == DragMode::BottomRight
			|| _dragMode == DragMode::Right) {
			right = std::clamp(right + dx, left + kMinCropNorm, 1.0);
		}
		if (_dragMode == DragMode::TopLeft
			|| _dragMode == DragMode::TopRight
			|| _dragMode == DragMode::Top) {
			top = std::clamp(top + dy, 0.0, bottom - kMinCropNorm);
		}
		if (_dragMode == DragMode::BottomLeft
			|| _dragMode == DragMode::BottomRight
			|| _dragMode == DragMode::Bottom) {
			bottom = std::clamp(bottom + dy, top + kMinCropNorm, 1.0);
		}

		if (!_freeSelection) {
			const auto videoAspect = double(vs.width()) / double(vs.height());
			const auto normAspect = kDefaultCropAspect / videoAspect;
			auto w = right - left;
			auto h = w / normAspect;

			const auto anchorRight = (_dragMode == DragMode::TopLeft || _dragMode == DragMode::BottomLeft);
			const auto anchorBottom = (_dragMode == DragMode::TopLeft || _dragMode == DragMode::TopRight);

			const auto maxW = anchorRight ? right : (1.0 - left);
			const auto maxH = anchorBottom ? bottom : (1.0 - top);
			if (h > maxH) {
				h = maxH;
				w = h * normAspect;
			}
			if (w > maxW) {
				w = maxW;
				h = w / normAspect;
			}
			const auto minW = std::max(kMinCropNorm, kMinCropNorm * normAspect);
			if (w < minW) {
				w = std::min(minW, maxW);
				h = w / normAspect;
				if (h > maxH) {
					h = maxH;
					w = h * normAspect;
				}
			}
			left = anchorRight ? (right - w) : left;
			right = anchorRight ? right : (left + w);
			top = anchorBottom ? (bottom - h) : top;
			bottom = anchorBottom ? bottom : (top + h);
		}

		_crop = QRectF(
			std::clamp(left, 0.0, 1.0 - kMinCropNorm),
			std::clamp(top, 0.0, 1.0 - kMinCropNorm),
			std::clamp(right - left, kMinCropNorm, 1.0),
			std::clamp(bottom - top, kMinCropNorm, 1.0));
		update();
	}

	void mouseReleaseEvent(QMouseEvent *e) override {
		if (!_interactive) {
			return;
		}
		if (e->button() == Qt::LeftButton) {
			_dragMode = DragMode::None;
		}
	}

private:
	enum class DragMode {
		None,
		Move,
		TopLeft,
		TopRight,
		BottomLeft,
		BottomRight,
		Left,
		Right,
		Top,
		Bottom,
	};

	void onPlaybackUpdated() {
		if (!_initializedCrop && _playback.ready()) {
			const auto vs = _playback.videoSize();
			if (!vs.isEmpty()) {
				_initializedCrop = true;
				if (!_useInitialCrop) {
					_crop = ComputeCenteredAspectCrop(
						vs,
						kDefaultCropAspect,
						0.5,
						0.5);
				} else {
					const auto cropPxAspect = (_crop.width() * vs.width())
						/ std::max(1.0, _crop.height() * vs.height());
					if (std::abs(cropPxAspect - kDefaultCropAspect) > 0.04) {
						_freeSelection = true;
						if (_onInitialFreeDetected) {
							_onInitialFreeDetected(true);
						}
					}
				}
			}
		}
		update();
	}

	[[nodiscard]] QRectF videoDisplayRect(QSize videoSize) const {
		const auto pad = 8.0;
		const auto availW = std::max(1.0, width() - 2.0 * pad);
		const auto availH = std::max(1.0, height() - 2.0 * pad);
		const auto scale = std::min(
			availW / double(videoSize.width()),
			availH / double(videoSize.height()));
		const auto w = videoSize.width() * scale;
		const auto h = videoSize.height() * scale;
		return QRectF(
			(width() - w) * 0.5,
			(height() - h) * 0.5,
			w,
			h);
	}

	[[nodiscard]] QRectF cropDisplayRect(const QRectF &vidRect) const {
		return QRectF(
			vidRect.left() + _crop.x() * vidRect.width(),
			vidRect.top() + _crop.y() * vidRect.height(),
			_crop.width() * vidRect.width(),
			_crop.height() * vidRect.height());
	}

	[[nodiscard]] DragMode hitTest(const QPointF &pos, const QRectF &cropPx) const {
		constexpr auto kHit = 16.0;
		const auto isNear = [&](const QPointF &pt) {
			return (std::abs(pos.x() - pt.x()) <= kHit)
				&& (std::abs(pos.y() - pt.y()) <= kHit);
		};
		if (isNear(cropPx.topLeft())) return DragMode::TopLeft;
		if (isNear(cropPx.topRight())) return DragMode::TopRight;
		if (isNear(cropPx.bottomLeft())) return DragMode::BottomLeft;
		if (isNear(cropPx.bottomRight())) return DragMode::BottomRight;
		if (_freeSelection) {
			constexpr auto kEdge = 10.0;
			if (std::abs(pos.x() - cropPx.left()) <= kEdge
				&& pos.y() >= cropPx.top() && pos.y() <= cropPx.bottom()) {
				return DragMode::Left;
			}
			if (std::abs(pos.x() - cropPx.right()) <= kEdge
				&& pos.y() >= cropPx.top() && pos.y() <= cropPx.bottom()) {
				return DragMode::Right;
			}
			if (std::abs(pos.y() - cropPx.top()) <= kEdge
				&& pos.x() >= cropPx.left() && pos.x() <= cropPx.right()) {
				return DragMode::Top;
			}
			if (std::abs(pos.y() - cropPx.bottom()) <= kEdge
				&& pos.x() >= cropPx.left() && pos.x() <= cropPx.right()) {
				return DragMode::Bottom;
			}
		}
		if (cropPx.contains(pos)) return DragMode::Move;
		return DragMode::None;
	}

	void updateCursorForMode(DragMode mode) {
		switch (mode) {
		case DragMode::TopLeft:
		case DragMode::BottomRight:
			setCursor(Qt::SizeFDiagCursor);
			break;
		case DragMode::TopRight:
		case DragMode::BottomLeft:
			setCursor(Qt::SizeBDiagCursor);
			break;
		case DragMode::Left:
		case DragMode::Right:
			setCursor(Qt::SizeHorCursor);
			break;
		case DragMode::Top:
		case DragMode::Bottom:
			setCursor(Qt::SizeVerCursor);
			break;
		case DragMode::Move:
			setCursor(Qt::SizeAllCursor);
			break;
		case DragMode::None:
			setCursor(style::cur_default);
			break;
		}
	}

	VideoPlayback _playback;
	Fn<void(bool)> _onInitialFreeDetected;
	bool _previewOnly = false;
	bool _freeSelection = false;
	QRectF _crop = QRectF(0.0, 0.0, 1.0, 1.0);
	int _dimPercent = 20;
	bool _useInitialCrop = false;
	bool _initializedCrop = false;
	bool _interactive = true;
	DragMode _dragMode = DragMode::None;
	QPointF _dragStartPos;
	QRectF _dragStartCrop;

};

class SavedGifsGridWidget final : public Ui::RpWidget {
public:
	SavedGifsGridWidget(
		QWidget *parent,
		not_null<Main::Session*> session,
		Fn<void(not_null<DocumentData*>)> onChosen)
	: RpWidget(parent)
	, _session(session)
	, _onChosen(std::move(onChosen)) {
		setMouseTracking(true);
		setCursor(style::cur_pointer);

		reloadGifs();

		_session->data().stickers().savedGifsUpdated(
		) | rpl::on_next([=] {
			reloadGifs();
		}, lifetime());

		_session->downloaderTaskFinished(
		) | rpl::on_next([=] {
			ensureVisibleLoaded();
			if (_hoveredIndex >= 0 && !_hoverClip) {
				startHoverPreview();
			}
			update();
		}, lifetime());

		if (_gifs.empty()
			|| _session->data().stickers().savedGifsUpdateNeeded(crl::now())) {
			_session->api().updateSavedGifs();
		}
	}

	~SavedGifsGridWidget() {
		_activeDecoders.clear();
		_hoverClip.reset();
	}

protected:
	int resizeGetHeight(int newWidth) override {
		if (_gifs.empty()) {
			return 64;
		}
		const auto tileW = tileWidthFor(newWidth);
		const auto tileH = tileHeightFor(tileW);
		const auto rows = (int(_gifs.size()) + kColumns - 1) / kColumns;
		ensureVisibleLoaded();
		return rows * tileH + std::max(0, rows - 1) * kGap;
	}

	void visibleTopBottomUpdated(int visibleTop, int visibleBottom) override {
		_visibleTop = visibleTop;
		_visibleBottom = visibleBottom;
		ensureVisibleLoaded();
	}

	void paintEvent(QPaintEvent *e) override {
		auto p = QPainter(this);
		auto hq = PainterHighQualityEnabler(p);

		if (_gifs.empty()) {
			p.setPen(st::windowSubTextFg);
			p.setFont(st::normalFont);
			p.drawText(
				rect(),
				Tr::Get(
					QString::fromUtf8("В вашей библиотеке Telegram пока нет сохранённых GIF."),
					u"No saved GIFs in your Telegram library yet."_q),
				style::al_center);
			return;
		}

		const auto tileW = tileWidthFor(width());
		const auto tileH = tileHeightFor(tileW);
		const auto targetPx = QSize(tileW, tileH) * style::DevicePixelRatio();

		for (int i = 0; i < int(_gifs.size()); ++i) {
			const auto row = i / kColumns;
			const auto col = i % kColumns;
			const auto tileRect = QRect(
				col * (tileW + kGap),
				row * (tileH + kGap),
				tileW,
				tileH);
			if (!tileRect.intersects(e->rect())) {
				continue;
			}

			p.save();
			QPainterPath path;
			path.addRoundedRect(tileRect, 8, 8);
			p.setClipPath(path);
			p.fillRect(tileRect, st::windowBgOver);

			QImage frameImg;
			if (i == _hoveredIndex && _hoverClip && _hoverClip->ready()) {
				const auto native = QSize(_hoverClip->width(), _hoverClip->height());
				const auto reqSize = CoverAspectDecodeSize(native, targetPx);
				auto req = Media::Clip::FrameRequest();
				req.frame = reqSize;
				req.outer = reqSize;
				req.factor = 1;
				if (!_hoverClip->started()) {
					_hoverClip->start(req);
				}
				frameImg = _hoverClip->current(req, crl::now());
			}

			if (!frameImg.isNull()) {
				drawCoverImage(p, tileRect, frameImg);
			} else if (const auto it = _crispThumbs.constFind(_gifs[i]->id);
					it != _crispThumbs.constEnd() && !it.value().isNull()) {
				drawCoverImage(p, tileRect, it.value());
			} else if (i < int(_mediaViews.size()) && _mediaViews[i]) {
				const auto &mv = _mediaViews[i];
				const auto thumb = mv->thumbnail()
					? mv->thumbnail()
					: mv->thumbnailInline();
				if (thumb) {
					drawCoverImage(p, tileRect, thumb->pix().toImage());
				}
			}

			if (i == _hoveredIndex) {
				p.setPen(QPen(st::windowBgActive->c, 2.0));
				p.setBrush(Qt::NoBrush);
				p.drawRoundedRect(tileRect.adjusted(1, 1, -1, -1), 7, 7);
			}
			p.restore();
		}
	}

	void mouseMoveEvent(QMouseEvent *e) override {
		const auto idx = indexAt(e->pos());
		if (idx != _hoveredIndex) {
			_hoveredIndex = idx;
			startHoverPreview();
			update();
		}
		setCursor((idx >= 0) ? style::cur_pointer : style::cur_default);
	}

	void leaveEventHook(QEvent *e) override {
		if (_hoveredIndex != -1) {
			_hoveredIndex = -1;
			_hoverClip.reset();
			update();
		}
		RpWidget::leaveEventHook(e);
	}

	void mousePressEvent(QMouseEvent *e) override {
		if (e->button() != Qt::LeftButton) {
			return;
		}
		const auto idx = indexAt(e->pos());
		if (idx >= 0 && idx < int(_gifs.size()) && _onChosen) {
			const auto chosen = _gifs[idx];
			_onChosen(chosen);
		}
	}

private:
	struct ThumbDecoder {
		DocumentId docId = 0;
		Media::Clip::ReaderPointer reader;
	};

	static constexpr auto kColumns = 3;
	static constexpr auto kGap = 8;

	[[nodiscard]] int tileWidthFor(int totalWidth) const {
		return std::max(40, (totalWidth - (kColumns - 1) * kGap) / kColumns);
	}

	[[nodiscard]] int tileHeightFor(int tileW) const {
		return std::max(30, int(std::lround(tileW * 3.0 / 4.0)));
	}

	[[nodiscard]] int indexAt(QPoint pos) const {
		if (_gifs.empty()) {
			return -1;
		}
		const auto tileW = tileWidthFor(width());
		const auto tileH = tileHeightFor(tileW);
		for (int i = 0; i < int(_gifs.size()); ++i) {
			const auto row = i / kColumns;
			const auto col = i % kColumns;
			const auto tileRect = QRect(
				col * (tileW + kGap),
				row * (tileH + kGap),
				tileW,
				tileH);
			if (tileRect.contains(pos)) {
				return i;
			}
		}
		return -1;
	}

	void drawCoverImage(QPainter &p, const QRect &target, const QImage &img) const {
		if (img.isNull() || img.width() <= 0 || img.height() <= 0) {
			return;
		}
		const auto iw = double(img.width());
		const auto ih = double(img.height());
		const auto ta = double(target.width()) / double(target.height());
		const auto ia = iw / ih;
		auto sw = iw;
		auto sh = ih;
		if (ia > ta) {
			sw = ih * ta;
		} else {
			sh = iw / ta;
		}
		const auto sx = (iw - sw) * 0.5;
		const auto sy = (ih - sh) * 0.5;
		p.setRenderHint(QPainter::SmoothPixmapTransform, true);
		p.drawImage(QRectF(target), img, QRectF(sx, sy, sw, sh));
	}

	void reloadGifs() {
		_hoverClip.reset();
		_activeDecoders.clear();
		_queuedThumbIds.clear();
		_thumbQueue.clear();
		_requestedDownloads.clear();
		_hoveredIndex = -1;
		_gifs.clear();
		_mediaViews.clear();
		const auto &saved = _session->data().stickers().savedGifs();
		_gifs.reserve(saved.size());
		_mediaViews.reserve(saved.size());
		for (const auto &doc : saved) {
			if (!doc) {
				continue;
			}
			_gifs.push_back(doc);
			_mediaViews.push_back(doc->createMediaView());
		}
		if (width() > 0) {
			resizeToWidth(width());
		}
		ensureVisibleLoaded();
		update();
	}

	void ensureVisibleLoaded() {
		if (_gifs.empty()) {
			return;
		}
		const auto w = (width() > 0) ? width() : (kPickerBoxWidth - 48);
		const auto tileW = tileWidthFor(w);
		const auto tileH = tileHeightFor(tileW);
		const auto rowStride = tileH + kGap;

		const auto visTop = std::max(0, _visibleTop - rowStride);
		const auto visBottom = (_visibleBottom > _visibleTop)
			? (_visibleBottom + rowStride)
			: (rowStride * 4);

		const auto firstRow = std::max(0, visTop / std::max(1, rowStride));
		const auto lastRow = visBottom / std::max(1, rowStride);
		const auto startIdx = firstRow * kColumns;
		const auto endIdx = std::min(int(_gifs.size()), (lastRow + 1) * kColumns);

		for (int i = startIdx; i < endIdx; ++i) {
			if (i >= int(_mediaViews.size()) || !_mediaViews[i]) {
				continue;
			}
			const auto doc = _gifs[i];
			const auto &mv = _mediaViews[i];
			if (!_requestedDownloads.contains(doc->id)) {
				_requestedDownloads.insert(doc->id);
				mv->thumbnailWanted(Data::FileOriginSavedGifs());
				mv->automaticLoad(Data::FileOriginSavedGifs(), nullptr);
			}
			if (mv->loaded()
				&& !_crispThumbs.contains(doc->id)
				&& !_queuedThumbIds.contains(doc->id)) {
				_queuedThumbIds.insert(doc->id);
				_thumbQueue.push_back(i);
			}
		}
		pumpThumbQueue();
	}

	void pumpThumbQueue() {
		const auto w = (width() > 0) ? width() : (kPickerBoxWidth - 48);
		const auto tileW = tileWidthFor(w);
		const auto tileH = tileHeightFor(tileW);
		const auto targetPx = QSize(tileW, tileH) * style::DevicePixelRatio();

		while (int(_activeDecoders.size()) < kMaxConcurrentThumbDecodes
			&& !_thumbQueue.empty()) {
			const auto idx = _thumbQueue.front();
			_thumbQueue.pop_front();
			if (idx < 0 || idx >= int(_gifs.size()) || idx >= int(_mediaViews.size())) {
				continue;
			}
			const auto doc = _gifs[idx];
			const auto &mv = _mediaViews[idx];
			if (!mv || !mv->loaded() || _crispThumbs.contains(doc->id)) {
				continue;
			}

			auto decoder = std::make_unique<ThumbDecoder>();
			decoder->docId = doc->id;
			const auto rawDecoder = decoder.get();
			const auto docId = doc->id;
			decoder->reader = Media::Clip::MakeReader(
				mv->owner()->location(),
				mv->bytes(),
				crl::guard(this, [=](Media::Clip::Notification n) {
					if (!rawDecoder->reader) {
						return;
					}
					if (n == Media::Clip::Notification::Reinit) {
						if (rawDecoder->reader->state() == Media::Clip::State::Error) {
							finishThumbDecoder(docId, QImage());
							return;
						}
						if (rawDecoder->reader->ready() && !rawDecoder->reader->started()) {
							const auto native = QSize(
								rawDecoder->reader->width(),
								rawDecoder->reader->height());
							const auto reqSize = CoverAspectDecodeSize(native, targetPx);
							if (!reqSize.isEmpty()) {
								auto req = Media::Clip::FrameRequest();
								req.frame = reqSize;
								req.outer = reqSize;
								req.factor = 1;
								rawDecoder->reader->start(req);
							}
						}
					}
					if (rawDecoder->reader && rawDecoder->reader->ready() && rawDecoder->reader->started()) {
						const auto native = QSize(
							rawDecoder->reader->width(),
							rawDecoder->reader->height());
						const auto reqSize = CoverAspectDecodeSize(native, targetPx);
						auto req = Media::Clip::FrameRequest();
						req.frame = reqSize;
						req.outer = reqSize;
						req.factor = 1;
						auto img = rawDecoder->reader->frameInfo(req, crl::now()).image;
						if (!img.isNull()) {
							finishThumbDecoder(docId, img.copy());
						}
					}
				}));
			_activeDecoders.push_back(std::move(decoder));
		}
	}

	void finishThumbDecoder(DocumentId docId, QImage img) {
		if (!img.isNull()) {
			_crispThumbs.insert(docId, std::move(img));
		}
		_activeDecoders.erase(
			std::remove_if(_activeDecoders.begin(), _activeDecoders.end(), [&](const auto &d) {
				return !d || d->docId == docId;
			}),
			_activeDecoders.end());
		update();
		pumpThumbQueue();
	}

	void startHoverPreview() {
		_hoverClip.reset();
		if (_hoveredIndex < 0 || _hoveredIndex >= int(_mediaViews.size())) {
			return;
		}
		const auto &mv = _mediaViews[_hoveredIndex];
		if (!mv || !mv->loaded()) {
			if (mv) {
				mv->automaticLoad(Data::FileOriginSavedGifs(), nullptr);
			}
			return;
		}
		_hoverClip = Media::Clip::MakeReader(
			mv->owner()->location(),
			mv->bytes(),
			crl::guard(this, [=](Media::Clip::Notification n) {
				if (n == Media::Clip::Notification::Reinit
					&& _hoverClip
					&& _hoverClip->state() == Media::Clip::State::Error) {
					_hoverClip.setBad();
				}
				update();
			}));
	}

	not_null<Main::Session*> _session;
	Fn<void(not_null<DocumentData*>)> _onChosen;
	std::vector<not_null<DocumentData*>> _gifs;
	std::vector<std::shared_ptr<Data::DocumentMedia>> _mediaViews;
	QHash<DocumentId, QImage> _crispThumbs;
	QSet<DocumentId> _requestedDownloads;
	QSet<DocumentId> _queuedThumbIds;
	std::deque<int> _thumbQueue;
	std::vector<std::unique_ptr<ThumbDecoder>> _activeDecoders;
	Media::Clip::ReaderPointer _hoverClip;
	int _hoveredIndex = -1;
	int _visibleTop = 0;
	int _visibleBottom = 0;

};

class CachedWallpapersGridWidget final : public Ui::RpWidget {
public:
	CachedWallpapersGridWidget(
		QWidget *parent,
		QStringList files,
		Fn<void(QString)> onChosen,
		Fn<void(QString, bool)> onDeleted = nullptr)
	: RpWidget(parent)
	, _files(std::move(files))
	, _onChosen(std::move(onChosen))
	, _onDeleted(std::move(onDeleted)) {
		setMouseTracking(true);
		setCursor(style::cur_pointer);
		ensureVisibleLoaded();
	}

	~CachedWallpapersGridWidget() {
		_contextMenu = nullptr;
		_activeDecoders.clear();
		_hoverPlayback.reset();
	}

protected:
	int resizeGetHeight(int newWidth) override {
		if (_files.isEmpty()) {
			return 0;
		}
		const auto tileW = tileWidthFor(newWidth);
		const auto tileH = tileHeightFor(tileW);
		const auto rows = (int(_files.size()) + kColumns - 1) / kColumns;
		ensureVisibleLoaded();
		return rows * tileH + std::max(0, rows - 1) * kGap;
	}

	void visibleTopBottomUpdated(int visibleTop, int visibleBottom) override {
		_visibleTop = visibleTop;
		_visibleBottom = visibleBottom;
		ensureVisibleLoaded();
	}

	void paintEvent(QPaintEvent *e) override {
		if (_files.isEmpty()) {
			return;
		}
		auto p = QPainter(this);
		auto hq = PainterHighQualityEnabler(p);
		const auto tileW = tileWidthFor(width());
		const auto tileH = tileHeightFor(tileW);

		for (int i = 0; i < int(_files.size()); ++i) {
			const auto row = i / kColumns;
			const auto col = i % kColumns;
			const auto tileRect = QRect(
				col * (tileW + kGap),
				row * (tileH + kGap),
				tileW,
				tileH);
			if (!tileRect.intersects(e->rect())) {
				continue;
			}

			p.save();
			QPainterPath path;
			path.addRoundedRect(tileRect, 8, 8);
			p.setClipPath(path);
			p.fillRect(tileRect, st::windowBgOver);

			QImage frameImg;
			if (i == _hoveredIndex && _hoverPlayback && _hoverPlayback->ready()) {
				frameImg = _hoverPlayback->currentFrame(false);
			}

			if (!frameImg.isNull()) {
				DrawCoverImage(p, tileRect, frameImg);
			} else if (const auto it = _thumbs.constFind(_files[i]);
					it != _thumbs.constEnd() && !it.value().isNull()) {
				DrawCoverImage(p, tileRect, it.value());
			}

			if (i == _hoveredIndex) {
				p.setPen(QPen(st::windowBgActive->c, 2.0));
				p.setBrush(Qt::NoBrush);
				p.drawRoundedRect(tileRect.adjusted(1, 1, -1, -1), 7, 7);
			}
			p.restore();
		}
	}

	void mouseMoveEvent(QMouseEvent *e) override {
		const auto idx = indexAt(e->pos());
		if (idx != _hoveredIndex) {
			_hoveredIndex = idx;
			startHoverPreview();
			update();
		}
		setCursor((idx >= 0) ? style::cur_pointer : style::cur_default);
	}

	void leaveEventHook(QEvent *e) override {
		if (_hoveredIndex != -1) {
			_hoveredIndex = -1;
			_hoverPlayback.reset();
			update();
		}
		RpWidget::leaveEventHook(e);
	}

	void mousePressEvent(QMouseEvent *e) override {
		if (e->button() != Qt::LeftButton) {
			return;
		}
		const auto idx = indexAt(e->pos());
		if (idx >= 0 && idx < int(_files.size()) && _onChosen) {
			const auto chosen = _files[idx];
			_hoverPlayback.reset();
			_activeDecoders.clear();
			_onChosen(chosen);
		}
	}

	void contextMenuEvent(QContextMenuEvent *e) override {
		const auto idx = indexAt(e->pos());
		if (idx < 0 || idx >= int(_files.size())) {
			return;
		}
		const auto filePath = _files[idx];
		_hoverPlayback.reset();
		_contextMenu = base::make_unique_q<Ui::PopupMenu>(
			this,
			st::popupMenuWithIcons);
		_contextMenu->addAction(base::make_unique_q<Ui::Menu::Action>(
			_contextMenu->menu(),
			st::menuWithIconsAttention,
			Tr::Get(
				QString::fromUtf8("Удалить из кэша"),
				u"Delete from cache"_q),
			crl::guard(this, [=] {
				deleteCachedFile(filePath);
			}),
			&st::menuIconDeleteAttention,
			&st::menuIconDeleteAttention));
		_contextMenu->popup(e->globalPos());
	}

private:
	struct ThumbDecoder {
		QString path;
		std::unique_ptr<VideoPlayback> playback;
		bool finished = false;
	};

	static constexpr auto kColumns = 3;
	static constexpr auto kGap = 8;

	[[nodiscard]] int tileWidthFor(int totalWidth) const {
		return std::max(40, (totalWidth - (kColumns - 1) * kGap) / kColumns);
	}

	[[nodiscard]] int tileHeightFor(int tileW) const {
		return std::max(30, int(std::lround(tileW * 3.0 / 4.0)));
	}

	[[nodiscard]] int indexAt(QPoint pos) const {
		if (_files.isEmpty()) {
			return -1;
		}
		const auto tileW = tileWidthFor(width());
		const auto tileH = tileHeightFor(tileW);
		for (int i = 0; i < int(_files.size()); ++i) {
			const auto row = i / kColumns;
			const auto col = i % kColumns;
			const auto tileRect = QRect(
				col * (tileW + kGap),
				row * (tileH + kGap),
				tileW,
				tileH);
			if (tileRect.contains(pos)) {
				return i;
			}
		}
		return -1;
	}

	void ensureVisibleLoaded() {
		if (_files.isEmpty()) {
			return;
		}
		const auto w = (width() > 0) ? width() : (kPickerBoxWidth - 48);
		const auto tileW = tileWidthFor(w);
		const auto tileH = tileHeightFor(tileW);
		const auto rowStride = tileH + kGap;

		const auto visTop = std::max(0, _visibleTop - rowStride);
		const auto visBottom = (_visibleBottom > _visibleTop)
			? (_visibleBottom + rowStride)
			: (rowStride * 4);

		const auto firstRow = std::max(0, visTop / std::max(1, rowStride));
		const auto lastRow = visBottom / std::max(1, rowStride);
		const auto startIdx = firstRow * kColumns;
		const auto endIdx = std::min(int(_files.size()), (lastRow + 1) * kColumns);

		for (int i = startIdx; i < endIdx; ++i) {
			const auto &path = _files[i];
			if (!_thumbs.contains(path) && !_queuedPaths.contains(path)) {
				_queuedPaths.insert(path);
				_thumbQueue.push_back(i);
			}
		}
		pumpThumbQueue();
	}

	void pumpThumbQueue() {
		const auto w = (width() > 0) ? width() : (kPickerBoxWidth - 48);
		const auto tileW = tileWidthFor(w);
		const auto tileH = tileHeightFor(tileW);
		const auto targetPx = QSize(tileW, tileH) * style::DevicePixelRatio();
		const auto weakSelf = QPointer<CachedWallpapersGridWidget>(this);

		while (int(_activeDecoders.size()) < kMaxConcurrentThumbDecodes
			&& !_thumbQueue.empty()) {
			const auto idx = _thumbQueue.front();
			_thumbQueue.pop_front();
			if (idx < 0 || idx >= int(_files.size())) {
				continue;
			}
			const auto path = _files[idx];
			if (_thumbs.contains(path)) {
				continue;
			}
			auto decoder = std::make_unique<ThumbDecoder>();
			decoder->path = path;
			const auto rawDecoder = decoder.get();
			decoder->playback = std::make_unique<VideoPlayback>([=] {
				if (rawDecoder->finished || !rawDecoder->playback) {
					return;
				}
				if (rawDecoder->playback->failed()) {
					rawDecoder->finished = true;
					crl::on_main([=] {
						if (const auto self = weakSelf.data()) {
							self->finishThumbDecoder(path, QImage());
						}
					});
					return;
				}
				const auto frame = rawDecoder->playback->currentFrame(false);
				if (!frame.isNull()) {
					rawDecoder->finished = true;
					const auto scaledSize = CoverAspectDecodeSize(frame.size(), targetPx);
					const auto thumb = (!scaledSize.isEmpty() && scaledSize != frame.size())
						? frame.scaled(scaledSize, Qt::IgnoreAspectRatio, Qt::SmoothTransformation)
						: frame.copy();
					crl::on_main([=] {
						if (const auto self = weakSelf.data()) {
							self->finishThumbDecoder(path, thumb);
						}
					});
				}
			});
			decoder->playback->open(path);
			if (decoder->playback->failed()) {
				continue;
			}
			_activeDecoders.push_back(std::move(decoder));
		}
	}

	void finishThumbDecoder(const QString &path, QImage img) {
		if (!img.isNull()) {
			_thumbs.insert(path, std::move(img));
		}
		_activeDecoders.erase(
			std::remove_if(_activeDecoders.begin(), _activeDecoders.end(), [&](const auto &d) {
				return !d || d->path == path;
			}),
			_activeDecoders.end());
		update();
		pumpThumbQueue();
	}

	void startHoverPreview() {
		_hoverPlayback.reset();
		if (_hoveredIndex < 0 || _hoveredIndex >= int(_files.size())) {
			return;
		}
		const auto weakSelf = QPointer<CachedWallpapersGridWidget>(this);
		_hoverPlayback = std::make_unique<VideoPlayback>([=] {
			if (const auto self = weakSelf.data()) {
				self->update();
			}
		});
		_hoverPlayback->open(_files[_hoveredIndex]);
	}

	void deleteCachedFile(const QString &filePath) {
		_hoverPlayback.reset();
		_activeDecoders.erase(
			std::remove_if(_activeDecoders.begin(), _activeDecoders.end(), [&](const auto &d) {
				return !d || d->path.compare(filePath, Qt::CaseInsensitive) == 0;
			}),
			_activeDecoders.end());
		ReleaseFileHandlesForPath(filePath);

		if (!Settings::instance().removeLiveWallpaperFileFromCache(filePath)) {
			return;
		}

		for (int i = int(_files.size()) - 1; i >= 0; --i) {
			if (_files[i].compare(filePath, Qt::CaseInsensitive) == 0) {
				_files.removeAt(i);
			}
		}
		_thumbs.remove(filePath);
		_thumbQueue.clear();
		_queuedPaths.clear();
		for (const auto &d : _activeDecoders) {
			if (d) {
				_queuedPaths.insert(d->path);
			}
		}
		_hoveredIndex = -1;
		if (width() > 0) {
			resizeToWidth(width());
		}
		ensureVisibleLoaded();
		update();
		if (_onDeleted) {
			_onDeleted(filePath, _files.isEmpty());
		}
	}

	QStringList _files;
	Fn<void(QString)> _onChosen;
	Fn<void(QString, bool)> _onDeleted;
	QHash<QString, QImage> _thumbs;
	QSet<QString> _queuedPaths;
	std::deque<int> _thumbQueue;
	std::vector<std::unique_ptr<ThumbDecoder>> _activeDecoders;
	std::unique_ptr<VideoPlayback> _hoverPlayback;
	base::unique_qptr<Ui::PopupMenu> _contextMenu;
	int _hoveredIndex = -1;
	int _visibleTop = 0;
	int _visibleBottom = 0;
};

class ChatVideosGridWidget final : public Ui::RpWidget {
public:
	ChatVideosGridWidget(
		QWidget *parent,
		not_null<Main::Session*> session,
		not_null<PeerData*> peer,
		Fn<void(not_null<DocumentData*>, FullMsgId)> onChosen)
	: RpWidget(parent)
	, _session(session)
	, _peer(peer)
	, _api(&session->mtp())
	, _onChosen(std::move(onChosen)) {
		setMouseTracking(true);
		setCursor(style::cur_pointer);

		_session->downloaderTaskFinished(
		) | rpl::on_next([=] {
			update();
		}, lifetime());

		loadMore();
	}

protected:
	int resizeGetHeight(int newWidth) override {
		if (_items.empty()) {
			return 80;
		}
		const auto tileW = tileWidthFor(newWidth);
		const auto tileH = tileHeightFor(tileW);
		const auto rows = (int(_items.size()) + kColumns - 1) / kColumns;
		ensureVisibleThumbs();
		return rows * tileH + std::max(0, rows - 1) * kGap + (_loadingMore ? 36 : 0);
	}

	void visibleTopBottomUpdated(int visibleTop, int visibleBottom) override {
		_visibleTop = visibleTop;
		_visibleBottom = visibleBottom;
		ensureVisibleThumbs();
		if (!_allLoaded && !_loadingMore && height() > 0 && visibleBottom >= height() - 260) {
			loadMore();
		}
	}

	void paintEvent(QPaintEvent *e) override {
		auto p = QPainter(this);
		auto hq = PainterHighQualityEnabler(p);

		if (_items.empty()) {
			p.setPen(st::windowSubTextFg);
			p.setFont(st::normalFont);
			p.drawText(
				rect(),
				_loadingMore
					? Tr::Get(
						QString::fromUtf8("Загрузка видео из переписки..."),
						u"Loading chat videos..."_q)
					: Tr::Get(
						QString::fromUtf8("В этой переписке пока нет видео."),
						u"No videos in this chat yet."_q),
				style::al_center);
			return;
		}

		const auto tileW = tileWidthFor(width());
		const auto tileH = tileHeightFor(tileW);

		for (int i = 0; i < int(_items.size()); ++i) {
			const auto row = i / kColumns;
			const auto col = i % kColumns;
			const auto tileRect = QRect(
				col * (tileW + kGap),
				row * (tileH + kGap),
				tileW,
				tileH);
			if (!tileRect.intersects(e->rect())) {
				continue;
			}

			p.save();
			QPainterPath path;
			path.addRoundedRect(tileRect, 8, 8);
			p.setClipPath(path);
			p.fillRect(tileRect, st::windowBgOver);

			if (const auto &mv = _items[i].mediaView) {
				const auto thumb = mv->thumbnail()
					? mv->thumbnail()
					: mv->thumbnailInline();
				if (thumb) {
					DrawCoverImage(p, tileRect, thumb->pix().toImage());
				}
			}

			if (!_items[i].durationText.isEmpty()) {
				const auto &font = st::normalFont;
				const auto textW = font->width(_items[i].durationText);
				const auto pillW = textW + 10;
				const auto pillH = font->height + 2;
				const auto pillRect = QRect(
					tileRect.right() - pillW - 5,
					tileRect.bottom() - pillH - 5,
					pillW,
					pillH);
				QPainterPath pillPath;
				pillPath.addRoundedRect(pillRect, 4, 4);
				p.fillPath(pillPath, QColor(0, 0, 0, 165));
				p.setPen(Qt::white);
				p.setFont(font);
				p.drawText(pillRect, _items[i].durationText, style::al_center);
			}

			if (i == _hoveredIndex) {
				p.setPen(QPen(st::windowBgActive->c, 2.0));
				p.setBrush(Qt::NoBrush);
				p.drawRoundedRect(tileRect.adjusted(1, 1, -1, -1), 7, 7);
			}
			p.restore();
		}

		if (_loadingMore) {
			const auto footer = QRect(0, height() - 32, width(), 28);
			p.setPen(st::windowSubTextFg);
			p.setFont(st::normalFont);
			p.drawText(
				footer,
				Tr::Get(QString::fromUtf8("Загрузка..."), u"Loading..."_q),
				style::al_center);
		}
	}

	void mouseMoveEvent(QMouseEvent *e) override {
		const auto idx = indexAt(e->pos());
		if (idx != _hoveredIndex) {
			_hoveredIndex = idx;
			update();
		}
		setCursor((idx >= 0) ? style::cur_pointer : style::cur_default);
	}

	void leaveEventHook(QEvent *e) override {
		if (_hoveredIndex != -1) {
			_hoveredIndex = -1;
			update();
		}
		RpWidget::leaveEventHook(e);
	}

	void mousePressEvent(QMouseEvent *e) override {
		if (e->button() != Qt::LeftButton) {
			return;
		}
		const auto idx = indexAt(e->pos());
		if (idx >= 0 && idx < int(_items.size()) && _onChosen) {
			const auto doc = _items[idx].doc;
			const auto fid = _items[idx].fullId;
			_onChosen(doc, fid);
		}
	}

private:
	struct ChatVideoItem {
		not_null<DocumentData*> doc;
		FullMsgId fullId;
		std::shared_ptr<Data::DocumentMedia> mediaView;
		QString durationText;
	};

	static constexpr auto kColumns = 3;
	static constexpr auto kGap = 8;
	static constexpr auto kPageLimit = 45;

	[[nodiscard]] int tileWidthFor(int totalWidth) const {
		return std::max(40, (totalWidth - (kColumns - 1) * kGap) / kColumns);
	}

	[[nodiscard]] int tileHeightFor(int tileW) const {
		return std::max(30, int(std::lround(tileW * 3.0 / 4.0)));
	}

	[[nodiscard]] int indexAt(QPoint pos) const {
		if (_items.empty()) {
			return -1;
		}
		const auto tileW = tileWidthFor(width());
		const auto tileH = tileHeightFor(tileW);
		for (int i = 0; i < int(_items.size()); ++i) {
			const auto row = i / kColumns;
			const auto col = i % kColumns;
			const auto tileRect = QRect(
				col * (tileW + kGap),
				row * (tileH + kGap),
				tileW,
				tileH);
			if (tileRect.contains(pos)) {
				return i;
			}
		}
		return -1;
	}

	void ensureVisibleThumbs() {
		if (_items.empty()) {
			return;
		}
		const auto w = (width() > 0) ? width() : (kPickerBoxWidth - 48);
		const auto tileW = tileWidthFor(w);
		const auto tileH = tileHeightFor(tileW);
		const auto rowStride = tileH + kGap;

		const auto visTop = std::max(0, _visibleTop - rowStride);
		const auto visBottom = (_visibleBottom > _visibleTop)
			? (_visibleBottom + rowStride)
			: (rowStride * 5);

		const auto firstRow = std::max(0, visTop / std::max(1, rowStride));
		const auto lastRow = visBottom / std::max(1, rowStride);
		const auto startIdx = firstRow * kColumns;
		const auto endIdx = std::min(int(_items.size()), (lastRow + 1) * kColumns);

		for (int i = startIdx; i < endIdx; ++i) {
			const auto &item = _items[i];
			if (!_requestedThumbs.contains(item.fullId.msg.bare) && item.mediaView) {
				_requestedThumbs.insert(item.fullId.msg.bare);
				item.mediaView->thumbnailWanted(Data::FileOrigin(item.fullId));
			}
		}
	}

	void loadMore() {
		if (_loadingMore || _allLoaded) {
			return;
		}
		_loadingMore = true;
		update();

		const auto mtpOffsetId = int(std::clamp(
			_offsetId.bare,
			int64(0),
			int64(0x3FFFFFFF)));
		_api.request(MTPmessages_Search(
			MTP_flags(0),
			_peer->input(),
			MTP_string(QString()),
			MTP_inputPeerEmpty(),
			MTPInputPeer(),
			MTPVector<MTPReaction>(),
			MTP_int(0),
			MTP_inputMessagesFilterVideo(),
			MTP_int(0),
			MTP_int(0),
			MTP_int(mtpOffsetId),
			MTP_int(0),
			MTP_int(kPageLimit),
			MTP_int(0),
			MTP_int(0),
			MTP_long(0)
		)).done([=](const MTPmessages_Messages &result) {
			_loadingMore = false;
			const QVector<MTPMessage> *messages = nullptr;
			switch (result.type()) {
			case mtpc_messages_messages: {
				const auto &d = result.c_messages_messages();
				_peer->owner().processUsers(d.vusers());
				_peer->owner().processChats(d.vchats());
				_peer->processTopics(d.vtopics());
				messages = &d.vmessages().v;
				_allLoaded = true;
			} break;
			case mtpc_messages_messagesSlice: {
				const auto &d = result.c_messages_messagesSlice();
				_peer->owner().processUsers(d.vusers());
				_peer->owner().processChats(d.vchats());
				_peer->processTopics(d.vtopics());
				messages = &d.vmessages().v;
			} break;
			case mtpc_messages_channelMessages: {
				const auto &d = result.c_messages_channelMessages();
				_peer->owner().processUsers(d.vusers());
				_peer->owner().processChats(d.vchats());
				_peer->processTopics(d.vtopics());
				messages = &d.vmessages().v;
			} break;
			case mtpc_messages_messagesNotModified:
				_allLoaded = true;
				break;
			}

			if (!messages || messages->isEmpty()) {
				_allLoaded = true;
			} else {
				auto minId = _offsetId;
				auto addedAny = false;
				for (const auto &message : *messages) {
					const auto item = _peer->owner().addNewMessage(
						message,
						MessageFlags(),
						NewMessageType::Existing);
					if (!item) {
						continue;
					}
					if (!minId || item->id < minId) {
						minId = item->id;
					}
					if (_seenMsgs.contains(item->fullId().msg.bare)) {
						continue;
					}
					const auto media = item->media();
					const auto doc = media ? media->document() : nullptr;
					if (!doc || (!doc->isVideoFile() && !doc->isAnimation())) {
						continue;
					}
					if (doc->hasDuration() && doc->duration() > kMaxChatVideoDurationMs) {
						continue;
					}
					_seenMsgs.insert(item->fullId().msg.bare);
					auto mv = doc->createMediaView();
					const auto dur = doc->hasDuration()
						? FormatVideoDuration(doc->duration())
						: QString();
					_items.push_back({
						.doc = doc,
						.fullId = item->fullId(),
						.mediaView = std::move(mv),
						.durationText = dur,
					});
					addedAny = true;
				}
				if (minId == _offsetId || int(messages->size()) < kPageLimit) {
					_allLoaded = true;
				} else {
					_offsetId = minId;
				}
				Q_UNUSED(addedAny);
			}

			if (width() > 0) {
				resizeToWidth(width());
			}
			ensureVisibleThumbs();
			update();
			if (!_allLoaded && int(_items.size()) < 9) {
				loadMore();
			}
		}).fail([=] {
			_loadingMore = false;
			_allLoaded = true;
			if (width() > 0) {
				resizeToWidth(width());
			}
			update();
		}).send();
	}

	not_null<Main::Session*> _session;
	not_null<PeerData*> _peer;
	MTP::Sender _api;
	Fn<void(not_null<DocumentData*>, FullMsgId)> _onChosen;
	std::vector<ChatVideoItem> _items;
	QSet<int64> _seenMsgs;
	QSet<int64> _requestedThumbs;
	MsgId _offsetId = 0;
	bool _loadingMore = false;
	bool _allLoaded = false;
	int _hoveredIndex = -1;
	int _visibleTop = 0;
	int _visibleBottom = 0;
};

void FinishSharedWallpaperImport(
		not_null<Window::SessionController*> controller,
		not_null<PeerData*> peer,
		DocumentId docId,
		const QString &tempPath) {
	const auto info = Media::Encode::ProbeSource(tempPath);
	const auto isReadyWallpaper = !info.empty()
		&& !info.display.isEmpty()
		&& info.videoH264
		&& !info.hasAudio
		&& (info.rotation == 0)
		&& (info.display.width() <= kMaxWallpaperWidth)
		&& (info.display.height() <= kMaxWallpaperHeight);

	if (!isReadyWallpaper) {
		ShowCropBox(controller, peer, tempPath, true, false);
		return;
	}

	const auto managedDir = Settings::instance().liveWallpapersDir();
	const auto cachedPath = QDir::cleanPath(
		managedDir + u"/lw_shared_"_q + QString::number(docId) + u".mp4"_q);
	if (QFileInfo::exists(cachedPath) && QFileInfo(cachedPath).size() > 0) {
		if (QDir::cleanPath(QFileInfo(tempPath).absoluteFilePath()).compare(
				cachedPath,
				Qt::CaseInsensitive) != 0) {
			QFile::remove(tempPath);
		}
		ShowCropBox(controller, peer, cachedPath, false, true);
		return;
	}
	if (QFile::exists(cachedPath)) {
		QFile::remove(cachedPath);
	}
	const auto moved = QFile::rename(tempPath, cachedPath)
		|| QFile::copy(tempPath, cachedPath);
	if (moved && QFileInfo::exists(cachedPath) && QFileInfo(cachedPath).size() > 0) {
		if (QFile::exists(tempPath) && tempPath != cachedPath) {
			QFile::remove(tempPath);
		}
		ShowCropBox(controller, peer, cachedPath, false, true);
		return;
	}
	ShowCropBox(controller, peer, tempPath, true, false);
}

void ImportChatVideoAndOpenCrop(
		not_null<Window::SessionController*> controller,
		not_null<PeerData*> peer,
		not_null<DocumentData*> document,
		FullMsgId fullId,
		bool isSharedWallpaper = false) {
	if (document->size > kMaxImportFileSizeBytes) {
		controller->showToast(Tr::Get(
			QString::fromUtf8("Файл слишком большой (максимум 300 МБ)"),
			u"File is too large (maximum 300 MB)"_q));
		return;
	}

	const auto openDownloaded = [=](not_null<Window::SessionController*> strong, const QString &path) {
		if (isSharedWallpaper) {
			FinishSharedWallpaperImport(strong, peer, document->id, path);
		} else {
			ShowCropBox(strong, peer, path, true, false);
		}
	};

	if (isSharedWallpaper) {
		const auto cachedPath = QDir::cleanPath(
			Settings::instance().liveWallpapersDir()
			+ u"/lw_shared_"_q
			+ QString::number(document->id)
			+ u".mp4"_q);
		if (QFileInfo::exists(cachedPath) && QFileInfo(cachedPath).size() > 0) {
			ShowCropBox(controller, peer, cachedPath, false, true);
			return;
		}
	}

	const auto dir = TempImportDir();
	const auto isRawGif = document->mimeString().contains(u"gif"_q, Qt::CaseInsensitive);
	const auto ext = isRawGif ? u"gif"_q : u"mp4"_q;
	const auto destPath = QDir::cleanPath(
		dir + u"/tg_chatvid_"_q + QString::number(document->id) + u"."_q + ext);

	if (QFileInfo::exists(destPath) && QFileInfo(destPath).size() > 0 && !document->loading()) {
		openDownloaded(controller, destPath);
		return;
	}

	const auto mv = document->createMediaView();
	if (mv && !mv->bytes().isEmpty()) {
		QFile f(destPath);
		if (f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
			f.write(mv->bytes());
			f.close();
			openDownloaded(controller, destPath);
			return;
		}
	}

	const auto loc = document->location(true);
	if (!loc.isEmpty() && loc.accessEnable()) {
		if (QFile::exists(destPath)) {
			QFile::remove(destPath);
		}
		const auto copied = QFile::copy(loc.name(), destPath);
		loc.accessDisable();
		if (copied && QFileInfo::exists(destPath) && QFileInfo(destPath).size() > 0) {
			openDownloaded(controller, destPath);
			return;
		}
	}

	if (QFile::exists(destPath)) {
		QFile::remove(destPath);
	}

	const auto accountId = controller->session().userId().bare;
	const auto peerId = peer->id.value;
	const auto weakController = base::make_weak(controller);
	const auto completed = std::make_shared<bool>(false);
	const auto cancelled = std::make_shared<std::atomic<bool>>(false);
	const auto sawLoading = std::make_shared<bool>(false);
	const auto watchLifetime = std::make_shared<rpl::lifetime>();
	controller->lifetime().add([=] {
		watchLifetime->destroy();
	});

	const auto jobId = StartActiveJob(
		accountId,
		peerId,
		false,
		cancelled,
		true,
		false,
		[=] {
			watchLifetime->destroy();
			document->cancel();
			QFile::remove(destPath);
		},
		isSharedWallpaper);
	MarkActiveJobMinimized(jobId);

	const auto checkReady = [=] {
		if (*completed || cancelled->load()) {
			return;
		}
		if (document->loading()) {
			*sawLoading = true;
		}
		if (QFileInfo::exists(destPath) && QFileInfo(destPath).size() > 0 && !document->loading()) {
			*completed = true;
			FinishActiveJob(jobId);
			watchLifetime->destroy();
			if (const auto strong = weakController.get()) {
				openDownloaded(strong, destPath);
			}
			return;
		}
		if (*sawLoading && !document->loading()) {
			cancelled->store(true);
			FinishActiveJob(jobId);
			watchLifetime->destroy();
			QFile::remove(destPath);
			if (const auto strong = weakController.get()) {
				strong->showToast(Tr::Get(
					QString::fromUtf8("Не удалось загрузить видео"),
					u"Failed to download video"_q));
			}
			return;
		}
		const auto total = document->size;
		const auto loaded = document->loadOffset();
		const auto pct = (total > 0 && loaded > 0)
			? std::clamp(int((loaded * 100) / total), 0, 100)
			: 0;
		UpdateActiveJobProgress(jobId, pct);
	};

	const auto timer = watchLifetime->make_state<base::Timer>(checkReady);
	timer->callEach(150);

	controller->session().downloaderTaskFinished(
	) | rpl::on_next(checkReady, *watchLifetime);

	document->save(Data::FileOrigin(fullId), destPath);
}

void ShowChatVideosBox(
		not_null<Window::SessionController*> controller,
		not_null<PeerData*> peer) {
	controller->show(Box([=](not_null<Ui::GenericBox*> box) {
		box->setWidth(kPickerBoxWidth);
		box->setMaxHeight(600);
		box->setTitle(Tr::Value(
			QString::fromUtf8("Видео из переписки"),
			u"Chat Videos"_q));

		const auto content = box->verticalLayout();
		content->add(
			object_ptr<ChatVideosGridWidget>(
				content,
				&controller->session(),
				peer,
				[=](not_null<DocumentData*> doc, FullMsgId fullId) {
					if (doc->size > kMaxImportFileSizeBytes) {
						controller->showToast(Tr::Get(
							QString::fromUtf8("Файл слишком большой (максимум 300 МБ)"),
							u"File is too large (maximum 300 MB)"_q));
						return;
					}
					box->closeBox();
					ImportChatVideoAndOpenCrop(controller, peer, doc, fullId);
				}),
			style::margins(st::boxRowPadding.left(), 6, st::boxRowPadding.right(), 12));

		box->addButton(tr::lng_close(), [=] {
			box->closeBox();
		});
	}));
}

void ImportTelegramGifAndOpenCrop(
		not_null<Window::SessionController*> controller,
		not_null<PeerData*> peer,
		not_null<DocumentData*> document) {
	const auto dir = TempImportDir();
	const auto isRawGif = document->mimeString().contains(u"gif"_q, Qt::CaseInsensitive);
	const auto ext = isRawGif ? u"gif"_q : u"mp4"_q;
	const auto destPath = QDir::cleanPath(
		dir + u"/tg_gif_"_q + QString::number(document->id) + u"."_q + ext);

	if (QFileInfo::exists(destPath) && QFileInfo(destPath).size() > 0 && !document->loading()) {
		ShowCropBox(controller, peer, destPath, true, false);
		return;
	}

	const auto mv = document->createMediaView();
	if (mv && !mv->bytes().isEmpty()) {
		QFile f(destPath);
		if (f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
			f.write(mv->bytes());
			f.close();
			ShowCropBox(controller, peer, destPath, true, false);
			return;
		}
	}

	const auto loc = document->location(true);
	if (!loc.isEmpty() && loc.accessEnable()) {
		if (QFile::exists(destPath)) {
			QFile::remove(destPath);
		}
		const auto copied = QFile::copy(loc.name(), destPath);
		loc.accessDisable();
		if (copied && QFileInfo::exists(destPath) && QFileInfo(destPath).size() > 0) {
			ShowCropBox(controller, peer, destPath, true, false);
			return;
		}
	}

	if (QFile::exists(destPath)) {
		QFile::remove(destPath);
	}

	document->save(Data::FileOriginSavedGifs(), destPath);

	const auto weakController = base::make_weak(controller);
	const auto done = std::make_shared<bool>(false);
	const auto waitLifetime = std::make_shared<rpl::lifetime>();
	controller->lifetime().add([=] {
		waitLifetime->destroy();
	});
	const auto session = &controller->session();
	session->downloaderTaskFinished(
	) | rpl::on_next([=] {
		if (*done) {
			return;
		}
		if (QFileInfo::exists(destPath) && QFileInfo(destPath).size() > 0 && !document->loading()) {
			*done = true;
			waitLifetime->destroy();
			if (const auto strong = weakController.get()) {
				ShowCropBox(strong, peer, destPath, true, false);
			}
		}
	}, *waitLifetime);
}

} // namespace

std::optional<ActiveEncodingJob> ActiveJobFor(
		uint64 accountId,
		uint64 peerId) {
	const auto &state = GlobalJobState();
	if (!state.active || !state.minimized || state.info.accountId != accountId) {
		return std::nullopt;
	}
	if (state.info.applyAll || (peerId != 0 && state.info.peerId == peerId)) {
		return state.info;
	}
	return std::nullopt;
}

rpl::producer<QString> ActiveJobPlaceholderValue(
		uint64 accountId,
		uint64 peerId) {
	const auto compute = [=]() -> QString {
		const auto job = ActiveJobFor(accountId, peerId);
		if (!job) {
			return QString();
		}
		if (job->isDownloading) {
			if (job->isSharedDownload) {
				return (job->percent >= 0)
					? (Tr::Get(
						QString::fromUtf8("Загрузка обоев собеседника... "),
						u"Downloading peer's wallpaper... "_q)
						+ QString::number(job->percent) + '%')
					: Tr::Get(
						QString::fromUtf8("Загрузка обоев собеседника... 0%"),
						u"Downloading peer's wallpaper... 0%"_q);
			}
			return (job->percent >= 0)
				? (Tr::Get(
					QString::fromUtf8("Идёт загрузка видео из переписки... "),
					u"Downloading video from chat... "_q)
					+ QString::number(job->percent) + '%')
				: Tr::Get(
					QString::fromUtf8("Идёт загрузка видео из переписки... 0%"),
					u"Downloading video from chat... 0%"_q);
		}
		if (job->noBitrateCompression) {
			return (job->percent >= 0)
				? (Tr::Get(
					QString::fromUtf8("Сжатие разрешения и установка обоев... "),
					u"Resizing video and setting wallpaper... "_q)
					+ QString::number(job->percent) + '%')
				: Tr::Get(
					QString::fromUtf8("Сжатие разрешения и установка обоев..."),
					u"Resizing video and setting wallpaper..."_q);
		}
		return (job->percent >= 0)
			? (Tr::Get(
				QString::fromUtf8("Сжатие видео и установка обоев... "),
				u"Compressing video and setting wallpaper... "_q)
				+ QString::number(job->percent) + '%')
			: Tr::Get(
				QString::fromUtf8("Сжатие видео и установка обоев..."),
				u"Compressing video and setting wallpaper..."_q);
	};
	return rpl::single(compute())
		| rpl::then(GlobalJobState().changes.events() | rpl::map(compute));
}

rpl::producer<> ActiveJobChanges() {
	return GlobalJobState().changes.events();
}

void CancelActiveJob() {
	auto &state = GlobalJobState();
	if (!state.active) {
		return;
	}
	if (state.cancelled) {
		state.cancelled->store(true);
	}
	auto onCancel = std::move(state.onCancel);
	state.active = false;
	state.minimized = false;
	state.cancelled.reset();
	state.onCancel = nullptr;
	if (onCancel) {
		onCancel();
	}
	state.changes.fire({});
}

void ShowCropBox(
		not_null<Window::SessionController*> controller,
		not_null<PeerData*> peer,
		const QString &sourcePath,
		bool removeTempOnCancel,
		bool fromCache) {
	if (sourcePath.isEmpty() || !QFileInfo::exists(sourcePath) || QFileInfo(sourcePath).size() <= 0) {
		controller->showToast(Tr::Get(
			QString::fromUtf8("Файл живых обоев не найден"),
			u"Live wallpaper file not found"_q));
		return;
	}
	const auto accountId = controller->session().userId().bare;
	const auto peerId = peer->id.value;

	LiveWallpaperEntry initial;
	initial.filePath = sourcePath;
	auto initialGlobal = false;
	const auto ownExisting = Settings::instance().ownLiveWallpaperForChat(accountId, peerId);
	const auto globalExisting = Settings::instance().globalLiveWallpaper();
	const auto cleanSourcePath = QDir::cleanPath(QFileInfo(sourcePath).absoluteFilePath());
	if (ownExisting
		&& QDir::cleanPath(QFileInfo(ownExisting->filePath).absoluteFilePath())
			.compare(cleanSourcePath, Qt::CaseInsensitive) == 0) {
		initial = *ownExisting;
		initialGlobal = false;
	} else if (globalExisting
		&& QDir::cleanPath(QFileInfo(globalExisting->filePath).absoluteFilePath())
			.compare(cleanSourcePath, Qt::CaseInsensitive) == 0) {
		initial = *globalExisting;
		initialGlobal = !ownExisting.has_value();
	}

	const auto applied = std::make_shared<bool>(false);
	const auto encoding = std::make_shared<bool>(false);
	const auto detached = std::make_shared<bool>(false);
	const auto cancelled = std::make_shared<std::atomic<bool>>(false);
	const auto activeJobId = std::make_shared<uint64>(0);
	const auto weakController = base::make_weak(controller);

	controller->show(Box([=](not_null<Ui::GenericBox*> box) {
		box->setWidth(kCropBoxWidth);
		box->setMaxHeight(720);
		box->setTitle(fromCache
			? Tr::Value(
				QString::fromUtf8("Настройка живых обоев"),
				u"Live Wallpaper Settings"_q)
			: Tr::Value(
				QString::fromUtf8("Кадрирование живых обоев"),
				u"Crop Live Wallpaper"_q));

		const auto content = box->verticalLayout();

		const auto freeCheckPtr = std::make_shared<QPointer<Ui::Checkbox>>();

		const auto canvas = content->add(
			object_ptr<CropCanvasWidget>(
				content,
				sourcePath,
				initial,
				fromCache,
				[=](bool detectedFree) {
					if (const auto cb = freeCheckPtr->data()) {
						cb->setChecked(detectedFree, Ui::Checkbox::NotifyAboutChange::DontNotify);
					}
				}),
			style::margins(st::boxRowPadding.left(), 4, st::boxRowPadding.right(), 14));

		QPointer<Ui::Checkbox> stretchCheck;
		QPointer<Ui::Checkbox> freeCheck;
		QPointer<Ui::Checkbox> noBitrateCheck;

		if (!fromCache) {
			stretchCheck = content->add(
				object_ptr<Ui::Checkbox>(
					content,
					Tr::Get(
						QString::fromUtf8("Включить растягивание"),
						u"Enable stretching"_q),
					initial.stretch,
					st::defaultBoxCheckbox),
				style::margins(st::boxRowPadding.left(), 8, st::boxRowPadding.right(), 6));

			freeCheck = content->add(
				object_ptr<Ui::Checkbox>(
					content,
					Tr::Get(
						QString::fromUtf8("Свободное выделение"),
						u"Free selection"_q),
					initial.stretch,
					st::defaultBoxCheckbox),
				style::margins(st::boxRowPadding.left(), 0, st::boxRowPadding.right(), 6));
			*freeCheckPtr = freeCheck;
			freeCheck->checkedChanges() | rpl::on_next([=](bool checked) {
				canvas->setFreeSelection(checked);
			}, freeCheck->lifetime());

			stretchCheck->checkedChanges() | rpl::on_next([=](bool checked) {
				if (checked) {
					if (const auto fc = freeCheckPtr->data()) {
						fc->setChecked(true, Ui::Checkbox::NotifyAboutChange::DontNotify);
					}
					canvas->setFreeSelection(true);
					canvas->selectFullArea();
				}
			}, stretchCheck->lifetime());

			noBitrateCheck = content->add(
				object_ptr<Ui::Checkbox>(
					content,
					Tr::Get(
						QString::fromUtf8("Применить без сжатия битрейта"),
						u"Apply without bitrate compression"_q),
					false,
					st::defaultBoxCheckbox),
				style::margins(st::boxRowPadding.left(), 0, st::boxRowPadding.right(), 6));
		}

		const auto applyAll = content->add(
			object_ptr<Ui::Checkbox>(
				content,
				Tr::Get(
					QString::fromUtf8("Применить ко всем чатам"),
					u"Apply to all chats"_q),
				initialGlobal,
				st::defaultBoxCheckbox),
			style::margins(st::boxRowPadding.left(), fromCache ? 8 : 0, st::boxRowPadding.right(), 10));

		const auto dimText = content->add(
			object_ptr<Ui::FlatLabel>(
				content,
				QString(),
				st::defaultFlatLabel),
			style::margins(st::boxRowPadding.left(), 0, st::boxRowPadding.right(), 4));
		const auto updateDimLabel = [=](int pct) {
			dimText->setText(
				Tr::Get(QString::fromUtf8("Затемнение фона: "), u"Background dimming: "_q)
				+ QString::number(pct) + '%');
		};
		updateDimLabel(initial.dimPercent);

		const auto slider = content->add(
			object_ptr<Ui::MediaSlider>(content, st::defaultContinuousSlider),
			style::margins(st::boxRowPadding.left(), 0, st::boxRowPadding.right(), fromCache ? 8 : 10));
		slider->resize(st::defaultContinuousSlider.seekSize);
		slider->setAlwaysDisplayMarker(true);
		slider->setValue(double(initial.dimPercent) / double(kMaxDimPercent));
		const auto onSlider = [=](float64 value) {
			const auto pct = std::clamp(
				int(std::lround(value * kMaxDimPercent)),
				0,
				kMaxDimPercent);
			canvas->setDimPercent(pct);
			updateDimLabel(pct);
		};
		slider->setChangeProgressCallback(onSlider);
		slider->setChangeFinishedCallback(onSlider);

		QPointer<Ui::FlatLabel> statusLabel;
		if (!fromCache) {
			const auto hintLabel = content->add(
				object_ptr<Ui::FlatLabel>(
					content,
					Tr::Value(
						QString::fromUtf8("По умолчанию используется формат 4:3. Перетащите рамку или потяните за углы. При импорте видео автоматически сжимается до 900p."),
						u"Default aspect ratio is 4:3. Drag the frame or corners to crop. Imported videos are automatically compressed to max 900p."_q),
					st::boxDividerLabel),
				style::margins(st::boxRowPadding.left(), 0, st::boxRowPadding.right(), 8));
			Q_UNUSED(hintLabel);

			statusLabel = content->add(
				object_ptr<Ui::FlatLabel>(
					content,
					QString(),
					st::boxDividerLabel),
				style::margins(st::boxRowPadding.left(), 0, st::boxRowPadding.right(), 6));
		}

		const auto applyBtnPtr = std::make_shared<QPointer<Ui::RoundButton>>();
		const auto minimizeBtnPtr = std::make_shared<QPointer<Ui::RoundButton>>();
		const auto weakCanvas = QPointer<CropCanvasWidget>(canvas);
		const auto weakStretch = stretchCheck;
		const auto weakFree = freeCheck;
		const auto weakSlider = QPointer<Ui::MediaSlider>(slider);
		const auto weakApplyAll = QPointer<Ui::Checkbox>(applyAll);
		const auto weakNoBitrate = noBitrateCheck;
		const auto weakBox = QPointer<Ui::GenericBox>(box.get());
		const auto weakStatus = statusLabel;

		const auto setControlsLocked = [=](bool locked) {
			if (const auto btn = applyBtnPtr->data()) {
				btn->setDisabled(locked);
			}
			if (const auto mbtn = minimizeBtnPtr->data()) {
				mbtn->setVisible(locked);
			}
			if (const auto c = weakCanvas.data()) {
				c->setInteractive(!locked && !fromCache);
			}
			if (const auto cb = weakStretch.data()) {
				cb->setDisabled(locked);
			}
			if (const auto cb = weakFree.data()) {
				cb->setDisabled(locked);
			}
			if (const auto s = weakSlider.data()) {
				s->setDisabled(locked);
			}
			if (const auto cb = weakApplyAll.data()) {
				cb->setDisabled(locked);
			}
			if (const auto cb = weakNoBitrate.data()) {
				cb->setDisabled(locked);
			}
		};

		if (!fromCache) {
			*minimizeBtnPtr = box->addLeftButton(Tr::Value(
				QString::fromUtf8("Свернуть"),
				u"Minimize"_q), [=] {
				*detached = true;
				if (*activeJobId != 0) {
					MarkActiveJobMinimized(*activeJobId);
				}
				box->closeBox();
			});
			if (const auto mbtn = minimizeBtnPtr->data()) {
				mbtn->hide();
			}
		}

		*applyBtnPtr = box->addButton(Tr::Value(
			QString::fromUtf8("Применить"),
			u"Apply"_q), [=] {
			if (*encoding) {
				return;
			}
			if (canvas->videoFailed()) {
				controller->showToast(Tr::Get(
					QString::fromUtf8("Не удалось загрузить этот файл"),
					u"Failed to load this file"_q));
				return;
			}

			const auto dimPct = canvas->dimPercent();
			const auto doGlobal = applyAll->checked();

			if (fromCache) {
				LiveWallpaperEntry entry;
				entry.filePath = sourcePath;
				entry.cropX = 0.0;
				entry.cropY = 0.0;
				entry.cropW = 1.0;
				entry.cropH = 1.0;
				entry.dimPercent = dimPct;
				entry.stretch = initial.stretch;
				*applied = true;
				if (!Settings::instance().liveWallpapersEnabled()) {
					Settings::instance().setLiveWallpapersEnabled(true);
				}
				if (doGlobal) {
					Settings::instance().setGlobalLiveWallpaper(entry);
					Settings::instance().removeLiveWallpaperForChat(accountId, peerId);
				} else {
					Settings::instance().setLiveWallpaperForChat(accountId, peerId, entry);
				}
				if (const auto b = weakBox.data()) {
					b->closeBox();
				}
				if (const auto strong = weakController.get()) {
					strong->showToast(Tr::Get(
						QString::fromUtf8("Живые обои установлены"),
						u"Live wallpaper applied"_q));
				}
				return;
			}

			*encoding = true;
			setControlsLocked(true);
			const auto c = canvas->cropNorm();
			const auto doStretch = weakStretch ? weakStretch->checked() : false;
			const auto noBitrate = weakNoBitrate ? weakNoBitrate->checked() : false;
			const auto managedDir = Settings::instance().liveWallpapersDir();
			const auto jobId = StartActiveJob(
				accountId,
				peerId,
				doGlobal,
				cancelled,
				false,
				noBitrate);
			*activeJobId = jobId;

			if (const auto lbl = weakStatus.data()) {
				lbl->setText(noBitrate
					? Tr::Get(
						QString::fromUtf8("Сжатие разрешения и установка обоев..."),
						u"Resizing video and setting wallpaper..."_q)
					: Tr::Get(
						QString::fromUtf8("Сжатие видео и установка обоев..."),
						u"Compressing video and setting wallpaper..."_q));
			}

			crl::async([=] {
				const auto imported = CompressAndImportFile(
					sourcePath,
					managedDir,
					c,
					noBitrate,
					cancelled,
					[=](int pct) {
						crl::on_main([=] {
							if (cancelled->load()) {
								return;
							}
							UpdateActiveJobProgress(jobId, pct);
							if (const auto lbl = weakStatus.data()) {
								lbl->setText(
									(noBitrate
										? Tr::Get(
											QString::fromUtf8("Сжатие разрешения и установка обоев: "),
											u"Resizing video and setting wallpaper: "_q)
										: Tr::Get(
											QString::fromUtf8("Сжатие видео и установка обоев: "),
											u"Compressing video and setting wallpaper: "_q))
									+ QString::number(pct) + '%');
							}
						});
					});
				crl::on_main([=] {
					FinishActiveJob(jobId);
					*encoding = false;
					if (cancelled->load()) {
						if (const auto c = weakCanvas.data()) {
							c->stopPlayback();
						}
						if (removeTempOnCancel) {
							QFile::remove(sourcePath);
						}
						return;
					}
					const auto &finalPath = imported.path;
					if (finalPath.isEmpty() || !QFileInfo::exists(finalPath)) {
						setControlsLocked(false);
						if (const auto lbl = weakStatus.data()) {
							lbl->setText(QString());
						}
						if (const auto strong = weakController.get()) {
							strong->showToast(Tr::Get(
								QString::fromUtf8("Не удалось сохранить файл живых обоев"),
								u"Failed to save live wallpaper file"_q));
						}
						return;
					}

					if (const auto c = weakCanvas.data()) {
						c->stopPlayback();
					}
					if (removeTempOnCancel
						&& QDir::cleanPath(QFileInfo(finalPath).absoluteFilePath()).compare(
							QDir::cleanPath(QFileInfo(sourcePath).absoluteFilePath()),
							Qt::CaseInsensitive) != 0) {
						QFile::remove(sourcePath);
					}

					const auto prevEntry = doGlobal
						? Settings::instance().globalLiveWallpaper()
						: Settings::instance().ownLiveWallpaperForChat(accountId, peerId);
					if (prevEntry && prevEntry->filePath != finalPath) {
						ReleaseFileHandlesForPath(prevEntry->filePath);
					}

					LiveWallpaperEntry entry;
					entry.filePath = finalPath;
					if (imported.cropBaked) {
						entry.cropX = 0.0;
						entry.cropY = 0.0;
						entry.cropW = 1.0;
						entry.cropH = 1.0;
					} else {
						entry.cropX = c.x();
						entry.cropY = c.y();
						entry.cropW = c.width();
						entry.cropH = c.height();
					}
					entry.dimPercent = dimPct;
					entry.stretch = doStretch;

					*applied = true;
					if (!Settings::instance().liveWallpapersEnabled()) {
						Settings::instance().setLiveWallpapersEnabled(true);
					}
					if (doGlobal) {
						Settings::instance().setGlobalLiveWallpaper(entry);
						Settings::instance().removeLiveWallpaperForChat(accountId, peerId);
					} else {
						Settings::instance().setLiveWallpaperForChat(accountId, peerId, entry);
					}
					if (const auto b = weakBox.data()) {
						b->closeBox();
					}
					if (const auto strong = weakController.get()) {
						strong->showToast(Tr::Get(
							QString::fromUtf8("Живые обои установлены"),
							u"Live wallpaper applied"_q));
					}
				});
			});
		});

		box->addButton(tr::lng_cancel(), [=] {
			cancelled->store(true);
			if (*activeJobId != 0) {
				FinishActiveJob(*activeJobId);
			}
			if (const auto c = weakCanvas.data()) {
				c->stopPlayback();
			}
			box->closeBox();
		});

		box->lifetime().add([=] {
			if (*encoding && !cancelled->load()) {
				*detached = true;
				if (*activeJobId != 0) {
					MarkActiveJobMinimized(*activeJobId);
				}
				return;
			}
			cancelled->store(true);
			if (*activeJobId != 0) {
				FinishActiveJob(*activeJobId);
			}
			if (const auto c = weakCanvas.data()) {
				c->stopPlayback();
			}
			if (removeTempOnCancel && !(*applied)) {
				const auto tempDir = QDir::cleanPath(QDir(TempImportDir()).absolutePath());
				const auto managedDir = QDir::cleanPath(
					QDir(Settings::instance().liveWallpapersDir()).absolutePath());
				const auto cleanSrc = QDir::cleanPath(QFileInfo(sourcePath).absoluteFilePath());
				if (cleanSrc.startsWith(tempDir + '/', Qt::CaseInsensitive)
					|| cleanSrc.startsWith(managedDir + '/', Qt::CaseInsensitive)) {
					const auto existingChat = Settings::instance().ownLiveWallpaperForChat(accountId, peerId);
					const auto existingGlobal = Settings::instance().globalLiveWallpaper();
					const auto usedByChat = existingChat
						&& QDir::cleanPath(QFileInfo(existingChat->filePath).absoluteFilePath())
							.compare(cleanSrc, Qt::CaseInsensitive) == 0;
					const auto usedByGlobal = existingGlobal
						&& QDir::cleanPath(QFileInfo(existingGlobal->filePath).absoluteFilePath())
							.compare(cleanSrc, Qt::CaseInsensitive) == 0;
					if (!usedByChat && !usedByGlobal) {
						QFile::remove(cleanSrc);
					}
				}
			}
		});
	}));
}

void ShareCurrentWallpaper(
		not_null<Window::SessionController*> controller,
		not_null<PeerData*> peer) {
	if (peer->isBroadcast()) {
		return;
	}
	const auto accountId = controller->session().userId().bare;
	const auto entry = Settings::instance().liveWallpaperForChat(accountId, peer->id.value);
	if (!entry || !QFileInfo::exists(entry->filePath) || QFileInfo(entry->filePath).size() <= 0) {
		controller->showToast(Tr::Get(
			QString::fromUtf8("В этом чате не установлены живые обои"),
			u"No live wallpaper is set in this chat"_q));
		return;
	}

	auto &session = controller->session();
	auto list = Storage::PrepareMediaList(
		QStringList{ entry->filePath },
		st::sendMediaPreviewSize,
		session.premium());
	if (list.error != Ui::PreparedList::Error::None || list.files.empty()) {
		controller->showToast(Tr::Get(
			QString::fromUtf8("Не удалось отправить файл живых обоев"),
			u"Failed to send live wallpaper file"_q));
		return;
	}

	const auto captionText = Tr::Get(
		QString::fromUtf8("Ваш собеседник отправил вам обои. Чтобы установить парные обои, установите клиент MakuGram, и нажмите на команду: /makugram_wallpaper"),
		u"Your contact sent you a live wallpaper. To set matching live wallpapers, install MakuGram and click the command: /makugram_wallpaper"_q);
	const auto linkPhrase = Tr::Get(
		QString::fromUtf8("установите клиент MakuGram"),
		u"install MakuGram"_q);
	EntitiesInText entities;
	if (const auto idx = captionText.indexOf(linkPhrase); idx >= 0) {
		entities.push_back(EntityInText(
			EntityType::CustomUrl,
			int(idx),
			int(linkPhrase.size()),
			u"https://adderly.top/makugram"_q));
	}
	list.files.front().caption = TextWithTags{
		captionText,
		TextUtilities::ConvertEntitiesToTextTags(entities),
	};

	auto action = Api::SendAction(session.data().history(peer));
	action.clearDraft = false;
	session.api().sendFiles(
		std::move(list),
		SendMediaType::Photo,
		nullptr,
		action);
}

void HandleSharedWallpaperCommand(
		not_null<Window::SessionController*> controller,
		FullMsgId itemId) {
	if (!itemId) {
		return;
	}
	const auto item = controller->session().data().message(itemId);
	if (!item) {
		return;
	}
	const auto media = item->media();
	const auto doc = media ? media->document() : nullptr;
	if (!doc || (!doc->isVideoFile() && !doc->isAnimation())) {
		return;
	}
	if (doc->size > kMaxImportFileSizeBytes) {
		controller->showToast(Tr::Get(
			QString::fromUtf8("Файл слишком большой (максимум 300 МБ)"),
			u"File is too large (maximum 300 MB)"_q));
		return;
	}
	const auto peer = item->history()->peer;
	ImportChatVideoAndOpenCrop(controller, peer, doc, item->fullId(), true);
}

void ShowPickerBox(
		not_null<Window::SessionController*> controller,
		not_null<PeerData*> peer) {
	const auto accountId = controller->session().userId().bare;
	const auto peerId = peer->id.value;

	controller->show(Box([=](not_null<Ui::GenericBox*> box) {
		box->setWidth(kPickerBoxWidth);
		box->setMaxHeight(600);
		box->setTitle(Tr::Value(
			QString::fromUtf8("Живые обои"),
			u"Live Wallpapers"_q));

		const auto content = box->verticalLayout();

		if (const auto activeJob = ActiveJobFor(accountId, peerId)) {
			const auto label = activeJob->isDownloading
				? ((activeJob->percent >= 0)
					? Tr::Value(
						QString::fromUtf8("Отменить загрузку видео (%1%)").arg(activeJob->percent),
						u"Cancel video download (%1%)"_q.arg(activeJob->percent))
					: Tr::Value(
						QString::fromUtf8("Отменить загрузку видео"),
						u"Cancel video download"_q))
				: ((activeJob->percent >= 0)
					? Tr::Value(
						QString::fromUtf8("Отменить установку обоев (%1%)").arg(activeJob->percent),
						u"Cancel wallpaper setup (%1%)"_q.arg(activeJob->percent))
					: Tr::Value(
						QString::fromUtf8("Отменить установку обоев"),
						u"Cancel wallpaper setup"_q));
			const auto wasDownloading = activeJob->isDownloading;
			::Settings::AddButtonWithIcon(
				content,
				std::move(label),
				st::settingsButton,
				{ &st::menuIconDelete }
			)->setClickedCallback([=] {
				CancelActiveJob();
				box->closeBox();
				controller->showToast(wasDownloading
					? Tr::Get(
						QString::fromUtf8("Загрузка видео отменена"),
						u"Video download cancelled"_q)
					: Tr::Get(
						QString::fromUtf8("Установка живых обоев отменена"),
						u"Live wallpaper setup cancelled"_q));
			});
		}

		::Settings::AddButtonWithIcon(
			content,
			Tr::Value(
				QString::fromUtf8("Выбрать MP4 или GIF с компьютера"),
				u"Choose MP4 or GIF from computer"_q),
			st::settingsButton,
			{ &st::menuIconPhoto }
		)->setClickedCallback([=] {
			const auto filter = QString::fromUtf8("Видео и GIF (*.mp4 *.gif *.webm *.mov);;Все файлы (*.*)");
			FileDialog::GetOpenPath(
				box.get(),
				Tr::Get(
					QString::fromUtf8("Выберите MP4 или GIF для живых обоев"),
					u"Choose MP4 or GIF for live wallpaper"_q),
				filter,
				crl::guard(box, [=](const FileDialog::OpenResult &result) {
					if (result.paths.isEmpty()) {
						return;
					}
					const auto picked = result.paths.front();
					if (QFileInfo(picked).size() > kMaxImportFileSizeBytes) {
						controller->showToast(Tr::Get(
							QString::fromUtf8("Файл слишком большой (максимум 300 МБ)"),
							u"File is too large (maximum 300 MB)"_q));
						return;
					}
					box->closeBox();
					ShowCropBox(controller, peer, picked, false);
				}));
		});

		if (!peer->isBroadcast()) {
			::Settings::AddButtonWithIcon(
				content,
				Tr::Value(
					QString::fromUtf8("Выбрать видео из переписки"),
					u"Choose video from chat"_q),
				st::settingsButton,
				{ &st::menuIconVideoChat }
			)->setClickedCallback([=] {
				box->closeBox();
				ShowChatVideosBox(controller, peer);
			});
		}

		const auto currentEntry = Settings::instance().liveWallpaperForChat(accountId, peerId);
		QPointer<Ui::SlideWrap<Ui::VerticalLayout>> weakCurrentWrap;
		if (currentEntry) {
			const auto currentWrap = content->add(
				object_ptr<Ui::SlideWrap<Ui::VerticalLayout>>(
					content,
					object_ptr<Ui::VerticalLayout>(content)));
			weakCurrentWrap = currentWrap;
			const auto currentInner = currentWrap->entity();

			::Settings::AddButtonWithIcon(
				currentInner,
				Tr::Value(
					QString::fromUtf8("Настроить кадрирование текущих обоев"),
					u"Adjust framing of current wallpaper"_q),
				st::settingsButton,
				{ &st::menuIconChangeColors }
			)->setClickedCallback([=] {
				const auto path = currentEntry->filePath;
				box->closeBox();
				ShowCropBox(controller, peer, path, false);
			});

			const auto hasOwn = Settings::instance().ownLiveWallpaperForChat(accountId, peerId).has_value();
			::Settings::AddButtonWithIcon(
				currentInner,
				hasOwn
					? Tr::Value(
						QString::fromUtf8("Убрать живые обои в этом чате"),
						u"Remove live wallpaper in this chat"_q)
					: Tr::Value(
						QString::fromUtf8("Убрать общие живые обои"),
						u"Remove global live wallpaper"_q),
				st::settingsButton,
				{ &st::menuIconDelete }
			)->setClickedCallback([=] {
				if (hasOwn) {
					Settings::instance().removeLiveWallpaperForChat(accountId, peerId);
				} else {
					Settings::instance().removeGlobalLiveWallpaper();
				}
				box->closeBox();
				controller->showToast(Tr::Get(
					QString::fromUtf8("Живые обои удалены"),
					u"Live wallpaper removed"_q));
			});
		}

		const auto cachedFiles = ListCachedWallpaperFiles();
		if (!cachedFiles.isEmpty()) {
			const auto cachedWrap = content->add(
				object_ptr<Ui::SlideWrap<Ui::VerticalLayout>>(
					content,
					object_ptr<Ui::VerticalLayout>(content)));
			const auto cachedInner = cachedWrap->entity();
			const auto weakCachedWrap = QPointer<Ui::SlideWrap<Ui::VerticalLayout>>(cachedWrap);

			Ui::AddSkip(cachedInner, 8);
			Ui::AddDivider(cachedInner);
			Ui::AddSkip(cachedInner, 8);

			Ui::AddSubsectionTitle(
				cachedInner,
				Tr::Value(
					QString::fromUtf8("Недавно установленные"),
					u"Recently Installed"_q));

			cachedInner->add(
				object_ptr<CachedWallpapersGridWidget>(
					cachedInner,
					cachedFiles,
					[=](QString filePath) {
						box->closeBox();
						ShowCropBox(controller, peer, filePath, false, true);
					},
					[=](QString deletedPath, bool nowEmpty) {
						Q_UNUSED(deletedPath);
						if (nowEmpty) {
							if (const auto w = weakCachedWrap.data()) {
								w->toggle(false, anim::type::instant);
							}
						}
						if (const auto cw = weakCurrentWrap.data()) {
							if (!Settings::instance().liveWallpaperForChat(accountId, peerId)) {
								cw->toggle(false, anim::type::instant);
							}
						}
						controller->showToast(Tr::Get(
							QString::fromUtf8("Обои удалены из кэша"),
							u"Wallpaper deleted from cache"_q));
					}),
				style::margins(st::boxRowPadding.left(), 4, st::boxRowPadding.right(), 8));
		}

		Ui::AddSkip(content, 8);
		Ui::AddDivider(content);
		Ui::AddSkip(content, 8);

		Ui::AddSubsectionTitle(
			content,
			Tr::Value(
				QString::fromUtf8("Библиотека GIF Telegram"),
				u"Telegram GIF Library"_q));

		content->add(
			object_ptr<SavedGifsGridWidget>(
				content,
				&controller->session(),
				[=](not_null<DocumentData*> doc) {
					box->closeBox();
					ImportTelegramGifAndOpenCrop(controller, peer, doc);
				}),
			style::margins(st::boxRowPadding.left(), 4, st::boxRowPadding.right(), 12));

		box->addButton(tr::lng_close(), [=] {
			box->closeBox();
		});
	}));
}

bool Paint(
		not_null<Ui::RpWidget*> widget,
		not_null<Window::SessionController*> controller,
		PeerData *peer,
		QRect targetRect,
		QRect clipRect,
		bool paused) {
	const auto accountId = controller->session().userId().bare;
	const auto peerId = peer ? peer->id.value : uint64(0);
	const auto entry = Settings::instance().liveWallpaperForChat(accountId, peerId);

	auto &reg = WidgetPlayerRegistry();
	if (!entry) {
		if (const auto it = reg.find(widget.get()); it != reg.end()) {
			it.value()->detach(false);
			it.value()->currentEntry = std::nullopt;
		}
		return false;
	}

	const auto state = GetOrCreateWidgetPlayer(widget, controller);
	state->activeAccountId = accountId;
	state->activePeerId = peerId;
	state->currentEntry = *entry;
	state->attachToPath(entry->filePath);
	if (!state->shared) {
		return false;
	}

	const auto keepPlaying = Settings::instance().liveWallpapersKeepPlayingMinimized();
	const auto effectivePaused = keepPlaying ? false : paused;
	state->wantsPause = effectivePaused;
	state->shared->updatePauseState();
	const auto frame = state->shared->playback.currentFrame(
		state->shared->playback.paused());
	if (frame.isNull() || targetRect.isEmpty()) {
		return false;
	}

	const auto srcRect = ComputeSourceRect(
		frame.size(),
		targetRect.size(),
		*entry);
	if (srcRect.isEmpty()) {
		return false;
	}

	auto p = QPainter(widget.get());
	p.setClipRect(clipRect);
	p.setRenderHint(QPainter::SmoothPixmapTransform, true);
	p.drawImage(QRectF(targetRect), frame, srcRect);
	if (entry->dimPercent > 0) {
		p.fillRect(
			clipRect.intersected(targetRect),
			QColor(0, 0, 0, (entry->dimPercent * 255) / 100));
	}
	return true;
}

} // namespace MakuGram::LiveWallpaper
