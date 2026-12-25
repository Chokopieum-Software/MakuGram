#include "makugram/makugram_quote_creator.h"

#include "apiwrap.h"
#include "base/event_filter.h"
#include "core/file_utilities.h"
#include "data/data_changes.h"
#include "data/data_document.h"
#include "data/data_document_media.h"
#include "data/data_file_origin.h"
#include "data/data_media_types.h"
#include "data/data_peer.h"
#include "data/data_photo.h"
#include "data/data_photo_media.h"
#include "data/data_session.h"
#include "history/history.h"
#include "history/history_item.h"
#include "history/view/history_view_element.h"
#include "lang/lang_keys.h"
#include "main/main_session.h"
#include "makugram/makugram_lang.h"
#include "mtproto/sender.h"
#include "styles/style_boxes.h"
#include "styles/style_layers.h"
#include "styles/style_menu_icons.h"
#include "styles/style_settings.h"
#include "styles/style_widgets.h"
#include "ui/image/image.h"
#include "ui/layers/generic_box.h"
#include "ui/painter.h"
#include "ui/rp_widget.h"
#include "ui/vertical_list.h"
#include "ui/widgets/buttons.h"
#include "ui/widgets/labels.h"
#include "ui/widgets/scroll_area.h"
#include "ui/wrap/vertical_layout.h"
#include "window/window_session_controller.h"

#include <QtCore/QDateTime>
#include <QtCore/QPointer>
#include <QtCore/QSettings>
#include <QtGui/QClipboard>
#include <QtGui/QFontMetrics>
#include <QtGui/QGuiApplication>
#include <QtGui/QImage>
#include <QtGui/QLinearGradient>
#include <QtGui/QMouseEvent>
#include <QtGui/QPainter>
#include <QtGui/QPainterPath>
#include <QtGui/QTextLayout>
#include <QtGui/QTextOption>
#include <QtGui/QWheelEvent>

#include <algorithm>
#include <array>
#include <cmath>
#include <vector>

namespace MakuGram::QuoteCreator {
namespace {

constexpr auto kMaxQuoteMessages = 10;
constexpr auto kOutputSize = 1080;

enum class BgMode {
	NightBlue = 0,
	ClassicBlue = 1,
	Violet = 2,
	Emerald = 3,
	Sunset = 4,
	LightDay = 5,
	Transparent = 6,
	CustomImage = 7,
};

struct QuoteMessageItem {
	not_null<PeerData*> sender;
	QString senderName;
	QString text;
	QString timeText;
	bool isOutgoing = false;
	bool selected = false;
	double offsetX = 0.0;
	double offsetY = 0.0;
	double rotationDeg = 0.0;
	int zOrder = 0;
	Ui::PeerUserpicView userpic;
	std::shared_ptr<Data::PhotoMedia> photoView;
	std::shared_ptr<Data::DocumentMedia> docView;
};

struct LayerGeometry {
	int itemIdx = -1;
	QPointF centerCanvas;
	QSizeF sizeCanvas;
	double rotationDeg = 0.0;
	int zOrder = 0;
};

[[nodiscard]] QColor SenderNameColor(not_null<PeerData*> peer, bool lightTheme) {
	static const std::array<QColor, 7> kDarkPalette = {
		QColor(0xFF, 0x7A, 0x70),
		QColor(0xFF, 0xA8, 0x5C),
		QColor(0xB6, 0x8F, 0xFF),
		QColor(0x6E, 0xDF, 0x81),
		QColor(0x5E, 0xD2, 0xE8),
		QColor(0x67, 0xB3, 0xFF),
		QColor(0xF5, 0x79, 0xB7),
	};
	static const std::array<QColor, 7> kLightPalette = {
		QColor(0xCC, 0x3F, 0x35),
		QColor(0xC9, 0x6F, 0x1A),
		QColor(0x7B, 0x45, 0xCC),
		QColor(0x2E, 0x8B, 0x3C),
		QColor(0x1E, 0x87, 0x99),
		QColor(0x25, 0x72, 0xC4),
		QColor(0xB8, 0x35, 0x78),
	};
	const auto idx = size_t(peer->colorIndex()) % 7;
	return lightTheme ? kLightPalette[idx] : kDarkPalette[idx];
}

[[nodiscard]] QImage ExtractMessageMediaThumb(const QuoteMessageItem &item) {
	if (item.photoView) {
		if (const auto img = item.photoView->image(Data::PhotoSize::Large)) {
			return img->pix().toImage();
		}
		if (const auto img = item.photoView->image(Data::PhotoSize::Small)) {
			return img->pix().toImage();
		}
		if (const auto img = item.photoView->image(Data::PhotoSize::Thumbnail)) {
			return img->pix().toImage();
		}
	}
	if (item.docView) {
		item.docView->goodThumbnailWanted();
		if (const auto gt = item.docView->goodThumbnail()) {
			return gt->pix().toImage();
		}
		if (const auto t = item.docView->thumbnail()) {
			return t->pix().toImage();
		}
	}
	return QImage();
}

void DrawCoverImage(QPainter &p, QRectF target, const QImage &img) {
	if (img.isNull() || target.isEmpty()) {
		return;
	}
	const auto iw = double(img.width());
	const auto ih = double(img.height());
	const auto ta = target.width() / target.height();
	const auto ia = iw / ih;
	double sw = iw;
	double sh = ih;
	if (ia > ta) {
		sw = ih * ta;
	} else {
		sh = iw / ta;
	}
	const auto sx = (iw - sw) * 0.5;
	const auto sy = (ih - sh) * 0.5;
	p.setRenderHint(QPainter::SmoothPixmapTransform, true);
	p.drawImage(target, img, QRectF(sx, sy, sw, sh));
}

void DrawCheckerboard(QPainter &p, QRect rect, int cellSize) {
	const auto c1 = QColor(210, 210, 210);
	const auto c2 = QColor(175, 175, 175);
	for (int y = rect.top(); y < rect.bottom(); y += cellSize) {
		for (int x = rect.left(); x < rect.right(); x += cellSize) {
			const auto alt = (((x - rect.left()) / cellSize) + ((y - rect.top()) / cellSize)) % 2;
			p.fillRect(
				QRect(x, y, std::min(cellSize, rect.right() - x + 1), std::min(cellSize, rect.bottom() - y + 1)),
				alt ? c1 : c2);
		}
	}
}

void DrawPresetBackground(
		QPainter &p,
		QRectF rect,
		BgMode mode,
		const QImage &customBg,
		bool checkerboardForTransparent) {
	if (mode == BgMode::Transparent) {
		if (checkerboardForTransparent) {
			DrawCheckerboard(p, rect.toRect(), std::max(6, int(rect.width() / 24)));
		}
		return;
	}
	if (mode == BgMode::CustomImage && !customBg.isNull()) {
		DrawCoverImage(p, rect, customBg);
		p.fillRect(rect, QColor(0, 0, 0, 45));
		return;
	}
	QLinearGradient grad(rect.topLeft(), rect.bottomRight());
	switch (mode) {
	case BgMode::NightBlue:
		grad.setColorAt(0.0, QColor(0x17, 0x24, 0x33));
		grad.setColorAt(1.0, QColor(0x0D, 0x15, 0x20));
		break;
	case BgMode::ClassicBlue:
		grad.setColorAt(0.0, QColor(0x52, 0x3A, 0x1E));
		grad.setColorAt(1.0, QColor(0x24, 0x18, 0x0C));
		break;
	case BgMode::Violet:
		grad.setColorAt(0.0, QColor(0x36, 0x22, 0x5A));
		grad.setColorAt(1.0, QColor(0x16, 0x11, 0x29));
		break;
	case BgMode::Emerald:
		grad.setColorAt(0.0, QColor(0x16, 0x45, 0x3B));
		grad.setColorAt(1.0, QColor(0x0B, 0x21, 0x22));
		break;
	case BgMode::Sunset:
		grad.setColorAt(0.0, QColor(0x54, 0x26, 0x42));
		grad.setColorAt(1.0, QColor(0x23, 0x18, 0x33));
		break;
	case BgMode::LightDay:
		grad.setColorAt(0.0, QColor(0xDB, 0xEA, 0xF7));
		grad.setColorAt(1.0, QColor(0xC2, 0xDA, 0xEE));
		break;
	default:
		grad.setColorAt(0.0, QColor(0x17, 0x24, 0x33));
		grad.setColorAt(1.0, QColor(0x0D, 0x15, 0x20));
		break;
	}
	p.fillRect(rect, grad);
}

struct MeasuredBubble {
	int itemIdx = 0;
	bool showHeader = true;
	int bubbleW = 0;
	int bubbleH = 0;
	int textW = 0;
	int textH = 0;
	QSize mediaDrawSize;
	QImage mediaThumb;
};

[[nodiscard]] QImage RenderQuoteCard(
		std::vector<QuoteMessageItem> &items,
		BgMode mode,
		const QImage &customBg,
		std::vector<LayerGeometry> *outLayers = nullptr) {
	if (outLayers) {
		outLayers->clear();
	}
	QImage canvas(kOutputSize, kOutputSize, QImage::Format_ARGB32_Premultiplied);
	canvas.fill(Qt::transparent);

	QPainter p(&canvas);
	p.setRenderHint(QPainter::Antialiasing, true);
	p.setRenderHint(QPainter::TextAntialiasing, true);
	p.setRenderHint(QPainter::SmoothPixmapTransform, true);

	DrawPresetBackground(p, QRectF(0, 0, kOutputSize, kOutputSize), mode, customBg, false);

	std::vector<int> activeIndices;
	for (int i = 0; i < int(items.size()); ++i) {
		if (items[i].selected) {
			activeIndices.push_back(i);
		}
	}
	if (activeIndices.empty()) {
		return canvas;
	}

	const auto lightTheme = (mode == BgMode::LightDay);
	const auto bubbleBg = lightTheme ? QColor(255, 255, 255, 245) : QColor(0x18, 0x25, 0x33, 242);
	const auto bubbleOutBg = lightTheme ? QColor(0xEE, 0xFF, 0xDE, 245) : QColor(0x2B, 0x52, 0x78, 242);
	const auto textFg = lightTheme ? QColor(0x12, 0x16, 0x1A) : QColor(0xF2, 0xF5, 0xF8);
	const auto timeFg = lightTheme ? QColor(0x6D, 0x7A, 0x86) : QColor(0x8C, 0xA2, 0xB8);

	const auto outerPad = 76;
	const auto avatarSize = 72;
	const auto avatarGap = 20;
	const auto maxBubbleW = kOutputSize - outerPad * 2 - avatarSize - avatarGap;
	const auto padX = 28;
	const auto padY = 20;
	const auto maxTextW = maxBubbleW - padX * 2;

	QFont nameFont = st::semiboldFont->f;
	nameFont.setPixelSize(29);
	nameFont.setWeight(QFont::DemiBold);
	QFont bodyFont = st::normalFont->f;
	bodyFont.setPixelSize(31);
	QFont timeFont = st::normalFont->f;
	timeFont.setPixelSize(22);

	const QFontMetrics nameFm(nameFont);
	const QFontMetrics bodyFm(bodyFont);
	const QFontMetrics timeFm(timeFont);

	std::vector<MeasuredBubble> measured;
	measured.reserve(activeIndices.size());

	int totalContentH = 0;
	PeerId prevSender = 0;
	for (int k = 0; k < int(activeIndices.size()); ++k) {
		const auto idx = activeIndices[k];
		const auto &it = items[idx];
		const auto moved = (std::abs(it.offsetX) > 0.5)
			|| (std::abs(it.offsetY) > 0.5)
			|| (std::abs(it.rotationDeg) > 0.5);
		const auto sameSender = !moved && (k > 0 && prevSender == it.sender->id);
		prevSender = it.sender->id;

		MeasuredBubble mb;
		mb.itemIdx = idx;
		mb.showHeader = !sameSender;
		mb.mediaThumb = ExtractMessageMediaThumb(it);
		if (!mb.mediaThumb.isNull()) {
			const auto maxMediaW = maxTextW;
			const auto maxMediaH = 340;
			auto scaled = mb.mediaThumb.size().scaled(maxMediaW, maxMediaH, Qt::KeepAspectRatio);
			if (scaled.width() < 120) {
				scaled = mb.mediaThumb.size().scaled(180, maxMediaH, Qt::KeepAspectRatio);
			}
			mb.mediaDrawSize = scaled;
		}

		const auto timeW = timeFm.horizontalAdvance(it.timeText) + 18;
		int textW = 0;
		int textH = 0;
		if (!it.text.isEmpty()) {
			const auto bound = bodyFm.boundingRect(
				QRect(0, 0, maxTextW, 10000),
				Qt::TextWordWrap | Qt::AlignLeft,
				it.text);
			textW = std::min(maxTextW, bound.width() + 6);
			textH = bound.height();
		}
		mb.textW = textW;
		mb.textH = textH;

		int contentW = std::max(textW, mb.mediaDrawSize.width());
		if (mb.showHeader) {
			contentW = std::max(contentW, std::min(maxTextW, nameFm.horizontalAdvance(it.senderName) + 6));
		}
		contentW = std::max(contentW, timeW + 40);
		const auto inlineTime = !it.text.isEmpty()
			&& mb.mediaDrawSize.isEmpty()
			&& (textH <= bodyFm.height() + 6)
			&& (mb.textW + timeW <= maxTextW);
		if (inlineTime) {
			contentW = std::max(contentW, mb.textW + timeW);
		}

		int contentH = padY * 2;
		if (mb.showHeader) {
			contentH += nameFm.height() + 8;
		}
		if (!mb.mediaDrawSize.isEmpty()) {
			contentH += mb.mediaDrawSize.height() + (it.text.isEmpty() ? 0 : 12);
		}
		if (!it.text.isEmpty()) {
			contentH += textH;
			if (!inlineTime) {
				contentH += timeFm.height() + 4;
			}
		} else {
			contentH += timeFm.height() + 6;
		}

		mb.bubbleW = std::clamp(contentW + padX * 2, 180, maxBubbleW);
		mb.bubbleH = std::max(mb.showHeader ? 84 : 68, contentH);
		if (k > 0) {
			totalContentH += sameSender ? 10 : 22;
		}
		totalContentH += mb.bubbleH;
		measured.push_back(std::move(mb));
	}

	const auto maxAvailH = kOutputSize - outerPad * 2;
	const auto scale = (totalContentH > maxAvailH && totalContentH > 0)
		? (double(maxAvailH) / double(totalContentH))
		: 1.0;

	const auto scaledTotalH = double(totalContentH) * scale;
	const auto startY = (double(kOutputSize) - scaledTotalH) * 0.5;
	const auto blockLeftX = (double(kOutputSize) / scale - double(avatarSize + avatarGap + maxBubbleW)) * 0.5;

	struct PositionedLayer {
		int order = 0;
		int measuredIdx = 0;
		int zOrder = 0;
		double baseY = 0.0;
		double localLeft = 0.0;
		double localW = 0.0;
		double localH = 0.0;
	};
	std::vector<PositionedLayer> layers;
	layers.reserve(measured.size());

	int curY = 0;
	for (int k = 0; k < int(measured.size()); ++k) {
		const auto &mb = measured[k];
		if (k > 0) {
			curY += mb.showHeader ? 22 : 10;
		}
		const auto hasAvatar = mb.showHeader;
		const auto leftX = hasAvatar ? blockLeftX : (blockLeftX + avatarSize + avatarGap);
		const auto totalW = hasAvatar ? double(avatarSize + avatarGap + mb.bubbleW) : double(mb.bubbleW);
		layers.push_back({
			.order = k,
			.measuredIdx = k,
			.zOrder = items[mb.itemIdx].zOrder,
			.baseY = double(curY),
			.localLeft = leftX,
			.localW = totalW,
			.localH = double(mb.bubbleH),
		});
		curY += mb.bubbleH;
	}

	std::stable_sort(layers.begin(), layers.end(), [](const PositionedLayer &a, const PositionedLayer &b) {
		if (a.zOrder != b.zOrder) {
			return a.zOrder < b.zOrder;
		}
		return a.order < b.order;
	});

	for (const auto &layer : layers) {
		const auto &mb = measured[layer.measuredIdx];
		auto &it = items[mb.itemIdx];

		const auto baseCenterX = (layer.localLeft + layer.localW * 0.5) * scale;
		const auto baseCenterY = startY + (layer.baseY + layer.localH * 0.5) * scale;
		const auto centerX = baseCenterX + it.offsetX;
		const auto centerY = baseCenterY + it.offsetY;

		if (outLayers) {
			outLayers->push_back({
				.itemIdx = mb.itemIdx,
				.centerCanvas = QPointF(centerX, centerY),
				.sizeCanvas = QSizeF(layer.localW * scale, layer.localH * scale),
				.rotationDeg = it.rotationDeg,
				.zOrder = it.zOrder,
			});
		}

		p.save();
		p.translate(centerX, centerY);
		if (std::abs(it.rotationDeg) > 0.01) {
			p.rotate(it.rotationDeg);
		}
		p.scale(scale, scale);

		const auto drawLeft = -layer.localW * 0.5;
		const auto drawTop = -layer.localH * 0.5;
		const auto avX = int(std::lround(drawLeft));
		const auto avY = int(std::lround(drawTop));
		const auto bubbleX = mb.showHeader ? (avX + avatarSize + avatarGap) : avX;
		const auto bubbleRect = QRect(bubbleX, avY, mb.bubbleW, mb.bubbleH);

		if (mb.showHeader) {
			p.save();
			QPainterPath avClip;
			avClip.addEllipse(avX, avY, avatarSize, avatarSize);
			p.setClipPath(avClip);
			it.sender->paintUserpic(p, it.userpic, avX, avY, avatarSize);
			p.restore();
		}

		QPainterPath shPath;
		shPath.addRoundedRect(QRectF(bubbleRect).translated(0, 4), 24, 24);
		p.fillPath(shPath, QColor(0, 0, 0, lightTheme ? 24 : 52));

		QPainterPath bPath;
		bPath.addRoundedRect(QRectF(bubbleRect), 24, 24);
		p.fillPath(bPath, it.isOutgoing ? bubbleOutBg : bubbleBg);

		int yInside = avY + padY;
		if (mb.showHeader) {
			p.setFont(nameFont);
			p.setPen(SenderNameColor(it.sender, lightTheme));
			p.drawText(
				QRect(bubbleX + padX, yInside, mb.bubbleW - padX * 2, nameFm.height() + 4),
				Qt::AlignLeft | Qt::AlignVCenter,
				nameFm.elidedText(it.senderName, Qt::ElideRight, mb.bubbleW - padX * 2));
			yInside += nameFm.height() + 8;
		}

		if (!mb.mediaDrawSize.isEmpty()) {
			const auto mediaRect = QRect(
				bubbleX + padX,
				yInside,
				mb.mediaDrawSize.width(),
				mb.mediaDrawSize.height());
			p.save();
			QPainterPath mp;
			mp.addRoundedRect(QRectF(mediaRect), 14, 14);
			p.setClipPath(mp);
			DrawCoverImage(p, QRectF(mediaRect), mb.mediaThumb);
			p.restore();
			yInside += mb.mediaDrawSize.height() + (it.text.isEmpty() ? 0 : 12);
		}

		if (!it.text.isEmpty()) {
			p.setFont(bodyFont);
			p.setPen(textFg);
			p.drawText(
				QRect(bubbleX + padX, yInside, mb.bubbleW - padX * 2, mb.textH + 10),
				Qt::TextWordWrap | Qt::AlignLeft | Qt::AlignTop,
				it.text);
		}

		p.setFont(timeFont);
		p.setPen(timeFg);
		p.drawText(
			QRect(
				bubbleX + padX,
				avY + mb.bubbleH - padY - timeFm.height() + 4,
				mb.bubbleW - padX * 2,
				timeFm.height() + 2),
			Qt::AlignRight | Qt::AlignBottom,
			it.timeText);

		p.restore();
	}

	return canvas;
}

[[nodiscard]] QuoteMessageItem BuildQuoteItem(not_null<HistoryItem*> item) {
	const auto from = item->from();
	QuoteMessageItem q{ .sender = from };
	q.senderName = from->rawName().trimmed();
	q.text = item->originalText().text.trimmed();
	q.timeText = QDateTime::fromSecsSinceEpoch(int64(item->date())).toString(u"HH:mm"_q);
	q.isOutgoing = item->out();
	q.userpic = from->createUserpicView();

	if (const auto media = item->media()) {
		if (const auto photo = media->photo()) {
			q.photoView = photo->createMediaView();
			if (q.photoView) {
				if (!q.photoView->image(Data::PhotoSize::Small)) {
					q.photoView->wanted(Data::PhotoSize::Small, Data::FileOrigin(item->fullId()));
				}
				if (!q.photoView->image(Data::PhotoSize::Large)) {
					q.photoView->wanted(Data::PhotoSize::Large, Data::FileOrigin(item->fullId()));
				}
			}
			if (q.text.isEmpty()) {
				q.text = Tr::Get(QString::fromUtf8("[Фото]"), u"[Photo]"_q);
			}
		} else if (const auto doc = media->document()) {
			if (doc->isVideoFile() || doc->isAnimation() || doc->sticker() || doc->hasThumbnail()) {
				q.docView = doc->createMediaView();
				if (q.docView) {
					if (!q.docView->thumbnail() && doc->hasThumbnail()) {
						q.docView->thumbnailWanted(Data::FileOrigin(item->fullId()));
					}
					q.docView->goodThumbnailWanted();
				}
			}
			if (q.text.isEmpty()) {
				if (doc->isVoiceMessage()) {
					q.text = Tr::Get(QString::fromUtf8("[Голосовое сообщение]"), u"[Voice message]"_q);
				} else if (doc->isVideoMessage()) {
					q.text = Tr::Get(QString::fromUtf8("[Видеосообщение]"), u"[Video message]"_q);
				} else if (doc->isVideoFile()) {
					q.text = Tr::Get(QString::fromUtf8("[Видео]"), u"[Video]"_q);
				} else if (doc->isAnimation()) {
					q.text = u"[GIF]"_q;
				} else if (doc->sticker()) {
					q.text = Tr::Get(QString::fromUtf8("[Стикер]"), u"[Sticker]"_q);
				} else {
					q.text = Tr::Get(QString::fromUtf8("[Файл]"), u"[File]"_q);
				}
			}
		} else if (q.text.isEmpty()) {
			q.text = Tr::Get(QString::fromUtf8("[Медиа]"), u"[Media]"_q);
		}
	}
	return q;
}

[[nodiscard]] std::vector<QuoteMessageItem> CollectLastTenMessages(
		not_null<PeerData*> peer,
		bool *outNeedsServerFetch = nullptr) {
	std::vector<QuoteMessageItem> out;
	const auto history = peer->owner().historyLoaded(peer);
	if (!history) {
		if (outNeedsServerFetch) {
			*outNeedsServerFetch = true;
		}
		return out;
	}
	std::vector<not_null<HistoryItem*>> rawItems;
	for (auto bit = history->blocks.rbegin(); bit != history->blocks.rend(); ++bit) {
		const auto &msgs = (*bit)->messages;
		for (auto mit = msgs.rbegin(); mit != msgs.rend(); ++mit) {
			const auto item = (*mit)->data();
			if (item->isService() || !item->isRegular()) {
				continue;
			}
			rawItems.push_back(item);
			if (int(rawItems.size()) >= kMaxQuoteMessages) {
				break;
			}
		}
		if (int(rawItems.size()) >= kMaxQuoteMessages) {
			break;
		}
	}
	std::reverse(rawItems.begin(), rawItems.end());

	for (const auto item : rawItems) {
		out.push_back(BuildQuoteItem(item));
	}
	if (!out.empty()) {
		out.back().selected = true;
		if (out.size() >= 2) {
			out[out.size() - 2].selected = true;
		}
	}
	if (outNeedsServerFetch) {
		*outNeedsServerFetch = (int(out.size()) < kMaxQuoteMessages)
			|| !history->loadedAtBottom();
	}
	return out;
}

} // namespace

bool IsEnabled() {
	QSettings s(u"MakuGram"_q, u"MakuGram"_q);
	return s.value(u"quoteCreatorEnabled"_q, false).toBool();
}

void SetEnabled(bool enabled) {
	QSettings s(u"MakuGram"_q, u"MakuGram"_q);
	s.setValue(u"quoteCreatorEnabled"_q, enabled);
}

void ShowQuoteCreatorBox(
		not_null<Window::SessionController*> controller,
		not_null<PeerData*> peer) {
	bool needsServerFetch = false;
	auto collected = CollectLastTenMessages(peer, &needsServerFetch);

	controller->show(Box([=, initialItems = std::move(collected)](not_null<Ui::GenericBox*> box) mutable {
		const auto boxW = style::ConvertScale(840);
		box->setWidth(boxW);
		box->setMaxHeight(style::ConvertScale(600));
		box->setTitle(Tr::Value(
			QString::fromUtf8("Создать картинку"),
			u"Create Quote Image"_q));

		const auto session = &controller->session();
		enum class DragMode {
			None,
			Move,
			Rotate,
		};
		struct State {
			std::vector<QuoteMessageItem> items;
			std::vector<LayerGeometry> layers;
			BgMode bgMode = BgMode::NightBlue;
			QImage customBg;
			QImage rendered;
			bool loading = false;
			int activeLayerIdx = -1;
			int nextZOrder = 1;
			DragMode dragMode = DragMode::None;
			QPointF dragStartCanvas;
			double dragStartOffX = 0.0;
			double dragStartOffY = 0.0;
			double dragStartAngle = 0.0;
			double dragStartRot = 0.0;
		};
		const auto state = std::make_shared<State>();
		state->items = std::move(initialItems);
		state->loading = needsServerFetch;

		const auto content = box->verticalLayout();
		const auto bodyH = style::ConvertScale(470);
		const auto body = content->add(
			object_ptr<Ui::RpWidget>(content),
			QMargins());
		body->resize(boxW, bodyH);

		const auto padL = st::boxRowPadding.left();
		const auto padR = st::boxRowPadding.right();
		const auto previewSide = style::ConvertScale(344);
		const auto leftColW = previewSide;
		const auto sepX = padL + leftColW + style::ConvertScale(16);
		const auto rightX = sepX + style::ConvertScale(16);
		const auto rightW = std::max(style::ConvertScale(260), boxW - rightX - padR);

		const auto previewWrap = Ui::CreateChild<Ui::RpWidget>(body);
		previewWrap->setGeometry(padL, style::ConvertScale(4), previewSide, previewSide);
		previewWrap->setMouseTracking(true);
		const auto weakPreview = QPointer<Ui::RpWidget>(previewWrap);

		const auto resetLayoutBtn = Ui::CreateChild<Ui::LinkButton>(
			body,
			Tr::Get(QString::fromUtf8("Сбросить слои"), u"Reset layers"_q),
			st::defaultLinkButton);
		resetLayoutBtn->hide();
		const auto weakResetBtn = QPointer<Ui::LinkButton>(resetLayoutBtn);

		const auto swSize = style::ConvertScale(36);
		const auto swGap = style::ConvertScale(8);
		const auto bgRow = Ui::CreateChild<Ui::RpWidget>(body);
		bgRow->setGeometry(
			padL,
			previewSide + style::ConvertScale(44),
			leftColW,
			swSize + style::ConvertScale(6));
		bgRow->setCursor(style::cur_pointer);

		const auto rightHeader = Ui::CreateChild<Ui::RpWidget>(body);
		rightHeader->setGeometry(rightX, style::ConvertScale(2), rightW, style::ConvertScale(28));
		const auto weakRightHeader = QPointer<Ui::RpWidget>(rightHeader);

		const auto scrollArea = Ui::CreateChild<Ui::ScrollArea>(body, st::defaultScrollArea);
		scrollArea->setGeometry(
			rightX,
			style::ConvertScale(32),
			rightW,
			bodyH - style::ConvertScale(36));
		const auto listWrap = scrollArea->setOwnedWidget(
			object_ptr<Ui::VerticalLayout>(scrollArea));
		listWrap->resizeToWidth(rightW);
		const auto weakList = QPointer<Ui::VerticalLayout>(listWrap);
		const auto weakScroll = QPointer<Ui::ScrollArea>(scrollArea);

		body->paintRequest() | rpl::on_next([=] {
			auto p = QPainter(body);
			p.fillRect(sepX, style::ConvertScale(4), 1, bodyH - style::ConvertScale(8), st::shadowFg);
			p.setFont(st::semiboldFont);
			p.setPen(st::windowActiveTextFg);
			p.drawText(
				QRect(padL, previewSide + style::ConvertScale(14), leftColW, style::ConvertScale(24)),
				Qt::AlignLeft | Qt::AlignVCenter,
				Tr::Get(QString::fromUtf8("Фон картинки"), u"Background"_q));
		}, body->lifetime());

		rightHeader->paintRequest() | rpl::on_next([=] {
			auto p = QPainter(rightHeader);
			const auto w = rightHeader->width();
			const auto h = rightHeader->height();
			int selectedCount = 0;
			for (const auto &it : state->items) {
				if (it.selected) {
					++selectedCount;
				}
			}
			const auto title = Tr::Get(
				QString::fromUtf8("Последние 10 сообщений"),
				u"Last 10 messages"_q);
			const auto counter = state->items.empty()
				? QString()
				: u"%1 / %2"_q.arg(selectedCount).arg(state->items.size());
			p.setFont(st::semiboldFont);
			p.setPen(st::windowActiveTextFg);
			p.drawText(QRect(0, 0, w - style::ConvertScale(60), h), Qt::AlignLeft | Qt::AlignVCenter, title);
			if (!counter.isEmpty()) {
				p.setFont(st::normalFont);
				p.setPen(st::windowSubTextFg);
				p.drawText(QRect(0, 0, w, h), Qt::AlignRight | Qt::AlignVCenter, counter);
			}
		}, rightHeader->lifetime());

		const auto hasCustomTransforms = [=] {
			return std::any_of(state->items.begin(), state->items.end(), [](const QuoteMessageItem &m) {
				return m.selected && (std::abs(m.offsetX) > 0.5 || std::abs(m.offsetY) > 0.5 || std::abs(m.rotationDeg) > 0.5);
			});
		};

		const auto rerender = [=] {
			state->rendered = RenderQuoteCard(state->items, state->bgMode, state->customBg, &state->layers);
			if (state->activeLayerIdx >= 0) {
				const auto stillActive = std::any_of(
					state->layers.begin(),
					state->layers.end(),
					[&](const LayerGeometry &lg) { return lg.itemIdx == state->activeLayerIdx; });
				if (!stillActive) {
					state->activeLayerIdx = -1;
				}
			}
			if (const auto rb = weakResetBtn.data()) {
				const auto showReset = hasCustomTransforms();
				rb->setVisible(showReset);
				if (showReset) {
					rb->moveToLeft(
						padL + leftColW - rb->width(),
						previewSide + style::ConvertScale(16));
				}
			}
			if (const auto pw = weakPreview.data()) {
				pw->update();
			}
			if (const auto rh = weakRightHeader.data()) {
				rh->update();
			}
		};

		resetLayoutBtn->setClickedCallback([=] {
			for (auto &it : state->items) {
				it.offsetX = 0.0;
				it.offsetY = 0.0;
				it.rotationDeg = 0.0;
				it.zOrder = 0;
			}
			state->activeLayerIdx = -1;
			state->nextZOrder = 1;
			rerender();
		});

		const auto previewSquareRect = [=] {
			const auto side = std::min(previewWrap->width(), previewWrap->height());
			return QRect((previewWrap->width() - side) / 2, 0, side, side);
		};

		const auto previewToCanvas = [=](QPointF pt) {
			const auto r = previewSquareRect();
			const auto scaleToCanvas = double(kOutputSize) / double(std::max(1, r.width()));
			return QPointF((pt.x() - r.left()) * scaleToCanvas, (pt.y() - r.top()) * scaleToCanvas);
		};

		const auto canvasToPreview = [=](QPointF cpt) {
			const auto r = previewSquareRect();
			const auto scaleToPreview = double(r.width()) / double(kOutputSize);
			return QPointF(r.left() + cpt.x() * scaleToPreview, r.top() + cpt.y() * scaleToPreview);
		};

		const auto rotateHandlePreviewPos = [=](const LayerGeometry &lg) {
			const auto r = previewSquareRect();
			const auto s = double(r.width()) / double(kOutputSize);
			const auto centerP = canvasToPreview(lg.centerCanvas);
			const auto halfH = lg.sizeCanvas.height() * 0.5 * s;
			const auto stem = style::ConvertScale(20);
			const auto rad = lg.rotationDeg * 3.14159265358979323846 / 180.0;
			const auto localX = 0.0;
			const auto localY = -(halfH + stem);
			const auto rx = localX * std::cos(rad) - localY * std::sin(rad);
			const auto ry = localX * std::sin(rad) + localY * std::cos(rad);
			return QPointF(centerP.x() + rx, centerP.y() + ry);
		};

		const auto hitTestLayer = [=](QPointF canvasPt) -> int {
			for (auto it = state->layers.rbegin(); it != state->layers.rend(); ++it) {
				const auto dx = canvasPt.x() - it->centerCanvas.x();
				const auto dy = canvasPt.y() - it->centerCanvas.y();
				const auto rad = -it->rotationDeg * 3.14159265358979323846 / 180.0;
				const auto lx = dx * std::cos(rad) - dy * std::sin(rad);
				const auto ly = dx * std::sin(rad) + dy * std::cos(rad);
				const auto pad = 16.0;
				if (std::abs(lx) <= it->sizeCanvas.width() * 0.5 + pad
					&& std::abs(ly) <= it->sizeCanvas.height() * 0.5 + pad) {
					return it->itemIdx;
				}
			}
			return -1;
		};

		const auto findActiveLayer = [=]() -> const LayerGeometry* {
			if (state->activeLayerIdx < 0) {
				return nullptr;
			}
			for (const auto &lg : state->layers) {
				if (lg.itemIdx == state->activeLayerIdx) {
					return &lg;
				}
			}
			return nullptr;
		};

		base::install_event_filter(previewWrap, [=](not_null<QEvent*> e) {
			if (e->type() == QEvent::MouseButtonPress) {
				const auto me = static_cast<QMouseEvent*>(e.get());
				if (me->button() == Qt::LeftButton) {
					const auto pos = me->position();
					if (const auto active = findActiveLayer()) {
						const auto handlePos = rotateHandlePreviewPos(*active);
						const auto dist = std::hypot(pos.x() - handlePos.x(), pos.y() - handlePos.y());
						if (dist <= style::ConvertScale(14)) {
							const auto cPt = previewToCanvas(pos);
							state->dragMode = DragMode::Rotate;
							state->dragStartAngle = std::atan2(
								cPt.y() - active->centerCanvas.y(),
								cPt.x() - active->centerCanvas.x());
							state->dragStartRot = state->items[active->itemIdx].rotationDeg;
							previewWrap->setCursor(Qt::ClosedHandCursor);
							previewWrap->update();
							return base::EventFilterResult::Cancel;
						}
					}
					const auto cPt = previewToCanvas(pos);
					const auto hit = hitTestLayer(cPt);
					if (hit >= 0 && hit < int(state->items.size())) {
						state->activeLayerIdx = hit;
						state->items[hit].zOrder = ++state->nextZOrder;
						state->dragMode = DragMode::Move;
						state->dragStartCanvas = cPt;
						state->dragStartOffX = state->items[hit].offsetX;
						state->dragStartOffY = state->items[hit].offsetY;
						previewWrap->setCursor(Qt::ClosedHandCursor);
						rerender();
						return base::EventFilterResult::Cancel;
					} else {
						if (state->activeLayerIdx != -1) {
							state->activeLayerIdx = -1;
							previewWrap->update();
						}
					}
				}
			} else if (e->type() == QEvent::MouseMove) {
				const auto me = static_cast<QMouseEvent*>(e.get());
				const auto pos = me->position();
				if (state->dragMode == DragMode::Move
					&& state->activeLayerIdx >= 0
					&& state->activeLayerIdx < int(state->items.size())) {
					const auto cPt = previewToCanvas(pos);
					auto &item = state->items[state->activeLayerIdx];
					item.offsetX = std::clamp(
						state->dragStartOffX + (cPt.x() - state->dragStartCanvas.x()),
						-560.0,
						560.0);
					item.offsetY = std::clamp(
						state->dragStartOffY + (cPt.y() - state->dragStartCanvas.y()),
						-560.0,
						560.0);
					rerender();
					return base::EventFilterResult::Cancel;
				} else if (state->dragMode == DragMode::Rotate
					&& state->activeLayerIdx >= 0
					&& state->activeLayerIdx < int(state->items.size())) {
					if (const auto active = findActiveLayer()) {
						const auto cPt = previewToCanvas(pos);
						const auto curAngle = std::atan2(
							cPt.y() - active->centerCanvas.y(),
							cPt.x() - active->centerCanvas.x());
						auto deg = state->dragStartRot
							+ (curAngle - state->dragStartAngle) * 180.0 / 3.14159265358979323846;
						while (deg > 180.0) deg -= 360.0;
						while (deg < -180.0) deg += 360.0;
						for (const auto snap : { 0.0, 90.0, -90.0, 180.0, -180.0 }) {
							if (std::abs(deg - snap) < 3.5) {
								deg = (snap == -180.0) ? 180.0 : snap;
								break;
							}
						}
						state->items[state->activeLayerIdx].rotationDeg = deg;
						rerender();
					}
					return base::EventFilterResult::Cancel;
				} else {
					bool overHandle = false;
					if (const auto active = findActiveLayer()) {
						const auto handlePos = rotateHandlePreviewPos(*active);
						overHandle = (std::hypot(pos.x() - handlePos.x(), pos.y() - handlePos.y()) <= style::ConvertScale(14));
					}
					if (overHandle) {
						previewWrap->setCursor(style::cur_pointer);
					} else if (hitTestLayer(previewToCanvas(pos)) >= 0) {
						previewWrap->setCursor(Qt::OpenHandCursor);
					} else {
						previewWrap->setCursor(style::cur_default);
					}
				}
			} else if (e->type() == QEvent::MouseButtonRelease) {
				if (state->dragMode != DragMode::None) {
					state->dragMode = DragMode::None;
					previewWrap->setCursor(Qt::OpenHandCursor);
					previewWrap->update();
					return base::EventFilterResult::Cancel;
				}
			} else if (e->type() == QEvent::Wheel) {
				const auto we = static_cast<QWheelEvent*>(e.get());
				const auto pos = we->position();
				auto targetIdx = state->activeLayerIdx;
				if (targetIdx < 0) {
					targetIdx = hitTestLayer(previewToCanvas(pos));
				}
				if (targetIdx >= 0 && targetIdx < int(state->items.size())) {
					state->activeLayerIdx = targetIdx;
					const auto step = (we->angleDelta().y() > 0) ? -5.0 : 5.0;
					auto deg = state->items[targetIdx].rotationDeg + step;
					while (deg > 180.0) deg -= 360.0;
					while (deg < -180.0) deg += 360.0;
					state->items[targetIdx].rotationDeg = deg;
					rerender();
					return base::EventFilterResult::Cancel;
				}
			}
			return base::EventFilterResult::Continue;
		});

		previewWrap->paintRequest() | rpl::on_next([=] {
			auto p = QPainter(previewWrap);
			auto hq = PainterHighQualityEnabler(p);
			const auto rect = previewSquareRect();
			p.save();
			QPainterPath clip;
			clip.addRoundedRect(rect, 12, 12);
			p.setClipPath(clip);
			if (state->bgMode == BgMode::Transparent) {
				DrawCheckerboard(p, rect, style::ConvertScale(10));
			}
			if (!state->rendered.isNull()) {
				p.setRenderHint(QPainter::SmoothPixmapTransform, true);
				p.drawImage(rect, state->rendered);
			}
			if (const auto active = findActiveLayer()) {
				const auto s = double(rect.width()) / double(kOutputSize);
				const auto centerP = canvasToPreview(active->centerCanvas);
				const auto wP = active->sizeCanvas.width() * s;
				const auto hP = active->sizeCanvas.height() * s;
				const auto pad = double(style::ConvertScale(4));
				const auto stem = double(style::ConvertScale(20));

				p.save();
				p.translate(centerP);
				p.rotate(active->rotationDeg);

				QPen boxPen(st::windowBgActive->c, 1.8, Qt::DashLine);
				p.setPen(boxPen);
				p.setBrush(Qt::NoBrush);
				p.drawRoundedRect(
					QRectF(-wP * 0.5 - pad, -hP * 0.5 - pad, wP + pad * 2, hP + pad * 2),
					8,
					8);

				p.setPen(QPen(st::windowBgActive->c, 1.8, Qt::SolidLine));
				p.drawLine(QPointF(0, -hP * 0.5 - pad), QPointF(0, -hP * 0.5 - stem));

				const auto knobR = double(style::ConvertScale(7));
				const auto knobCenter = QPointF(0, -hP * 0.5 - stem);
				p.setBrush(st::windowBgActive);
				p.setPen(QPen(QColor(255, 255, 255), 2.0));
				p.drawEllipse(knobCenter, knobR, knobR);
				p.restore();

				if (state->dragMode == DragMode::Rotate) {
					const auto angleText = u"%1\u00B0"_q.arg(int(std::lround(active->rotationDeg)));
					const auto fm = st::semiboldFont;
					const auto tw = fm->width(angleText) + style::ConvertScale(14);
					const auto th = fm->height + style::ConvertScale(6);
					const auto badgeRect = QRect(
						rect.right() - tw - style::ConvertScale(8),
						rect.top() + style::ConvertScale(8),
						tw,
						th);
					QPainterPath bp;
					bp.addRoundedRect(badgeRect, th / 2.0, th / 2.0);
					p.fillPath(bp, QColor(0, 0, 0, 175));
					p.setFont(fm);
					p.setPen(QColor(255, 255, 255));
					p.drawText(badgeRect, Qt::AlignCenter, angleText);
				}
			}
			p.restore();
			p.setPen(QPen(st::shadowFg->c, 1.0));
			p.setBrush(Qt::NoBrush);
			p.drawRoundedRect(rect.adjusted(0, 0, -1, -1), 12, 12);
		}, previewWrap->lifetime());

		constexpr int kBgCount = 8;
		const auto swatchRect = [=](int idx) {
			return QRect(idx * (swSize + swGap), style::ConvertScale(3), swSize, swSize);
		};

		base::install_event_filter(bgRow, [=](not_null<QEvent*> e) {
			if (e->type() == QEvent::MouseButtonRelease) {
				const auto me = static_cast<QMouseEvent*>(e.get());
				if (me->button() == Qt::LeftButton) {
					for (int i = 0; i < kBgCount; ++i) {
						if (swatchRect(i).contains(me->pos())) {
							if (i == int(BgMode::CustomImage)) {
								const auto filter = QString::fromUtf8("Изображения (*.png *.jpg *.jpeg *.webp *.bmp)");
								FileDialog::GetOpenPath(
									box.get(),
									Tr::Get(QString::fromUtf8("Выберите фон"), u"Choose background image"_q),
									filter,
									crl::guard(box, [=](const FileDialog::OpenResult &res) {
										if (res.paths.isEmpty()) {
											return;
										}
										QImage img(res.paths.front());
										if (img.isNull()) {
											controller->showToast(Tr::Get(
												QString::fromUtf8("Не удалось загрузить изображение"),
												u"Failed to load image"_q));
											return;
										}
										state->customBg = img;
										state->bgMode = BgMode::CustomImage;
										bgRow->update();
										rerender();
									}));
							} else {
								state->bgMode = BgMode(i);
								bgRow->update();
								rerender();
							}
							return base::EventFilterResult::Cancel;
						}
					}
				}
			}
			return base::EventFilterResult::Continue;
		});

		bgRow->paintRequest() | rpl::on_next([=] {
			auto p = QPainter(bgRow);
			auto hq = PainterHighQualityEnabler(p);
			for (int i = 0; i < kBgCount; ++i) {
				const auto r = swatchRect(i);
				const auto m = BgMode(i);
				p.save();
				QPainterPath clip;
				clip.addRoundedRect(r, 8, 8);
				p.setClipPath(clip);
				if (m == BgMode::CustomImage) {
					if (!state->customBg.isNull()) {
						DrawCoverImage(p, QRectF(r), state->customBg);
					} else {
						p.fillRect(r, st::windowBgOver);
						st::menuIconPhoto.paintInCenter(p, r, st::windowSubTextFg->c);
					}
				} else {
					DrawPresetBackground(p, QRectF(r), m, state->customBg, true);
				}
				p.restore();
				if (state->bgMode == m) {
					p.setPen(QPen(st::windowBgActive->c, 2.5));
					p.setBrush(Qt::NoBrush);
					p.drawRoundedRect(r.adjusted(1, 1, -1, -1), 8, 8);
				} else {
					p.setPen(QPen(st::shadowFg->c, 1.0));
					p.setBrush(Qt::NoBrush);
					p.drawRoundedRect(r.adjusted(0, 0, -1, -1), 8, 8);
				}
			}
		}, bgRow->lifetime());

		const auto rebuildRows = [=] {
			const auto lw = weakList.data();
			if (!lw) {
				return;
			}
			while (lw->count() > 0) {
				delete lw->widgetAt(0);
			}
			if (state->items.empty()) {
				const auto emptyLbl = lw->add(
					object_ptr<Ui::FlatLabel>(
						lw,
						state->loading
							? Tr::Get(QString::fromUtf8("Загрузка сообщений..."), u"Loading messages..."_q)
							: Tr::Get(QString::fromUtf8("В этом чате нет доступных сообщений"), u"No messages available in this chat"_q),
						st::boxDividerLabel),
					style::margins(style::ConvertScale(8), style::ConvertScale(16), style::ConvertScale(8), 0));
				emptyLbl->resizeToWidth(rightW - style::ConvertScale(16));
				lw->resizeToWidth(rightW);
				return;
			}
			const auto rowH = style::ConvertScale(43);
			for (int i = 0; i < int(state->items.size()); ++i) {
				const auto idx = i;
				const auto row = lw->add(
					object_ptr<Ui::RpWidget>(lw),
					QMargins());
				row->resize(rightW, rowH);
				row->setCursor(style::cur_pointer);

				struct RowHover {
					bool hovered = false;
				};
				const auto rh = row->lifetime().make_state<RowHover>();

				base::install_event_filter(row, [=](not_null<QEvent*> e) {
					if (e->type() == QEvent::Enter) {
						rh->hovered = true;
						row->update();
					} else if (e->type() == QEvent::Leave) {
						rh->hovered = false;
						row->update();
					} else if (e->type() == QEvent::MouseButtonRelease) {
						const auto me = static_cast<QMouseEvent*>(e.get());
						if (me->button() == Qt::LeftButton) {
							state->items[idx].selected = !state->items[idx].selected;
							row->update();
							rerender();
							return base::EventFilterResult::Cancel;
						}
					}
					return base::EventFilterResult::Continue;
				});

				row->paintRequest() | rpl::on_next([=] {
					auto p = QPainter(row);
					auto hq = PainterHighQualityEnabler(p);
					const auto w = row->width();
					const auto h = row->height();
					if (rh->hovered) {
						QPainterPath bgPath;
						bgPath.addRoundedRect(QRectF(0, 1, w - 4, h - 2), 8, 8);
						p.fillPath(bgPath, st::windowBgOver);
					}
					auto &it = state->items[idx];
					const auto padItemL = style::ConvertScale(6);
					const auto padItemR = style::ConvertScale(10);
					const auto avSize = style::ConvertScale(32);
					it.sender->paintUserpic(p, it.userpic, padItemL, (h - avSize) / 2, avSize);

					const auto checkSize = style::ConvertScale(20);
					const auto tx = padItemL + avSize + style::ConvertScale(10);
					const auto tw = std::max(40, w - padItemR - checkSize - style::ConvertScale(10) - tx);
					const auto f1 = st::semiboldFont;
					const auto f2 = st::normalFont;
					const auto tot = f1->height + f2->height + 1;
					const auto y0 = (h - tot) / 2;

					p.setFont(f1);
					p.setPen(st::windowFg);
					p.drawText(tx, y0 + f1->ascent, f1->elided(it.senderName + u"  "_q + it.timeText, tw));

					p.setFont(f2);
					p.setPen(st::windowSubTextFg);
					p.drawText(tx, y0 + f1->height + 1 + f2->ascent, f2->elided(it.text.simplified(), tw));

					const auto cx = w - padItemR - checkSize;
					const auto cy = (h - checkSize) / 2;
					const auto cRect = QRect(cx, cy, checkSize, checkSize);
					if (it.selected) {
						p.setPen(Qt::NoPen);
						p.setBrush(st::windowBgActive);
						p.drawEllipse(cRect);
						p.setPen(QPen(st::activeButtonFg->c, 2.0, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
						p.drawLine(
							cx + int(checkSize * 0.27),
							cy + int(checkSize * 0.52),
							cx + int(checkSize * 0.44),
							cy + int(checkSize * 0.69));
						p.drawLine(
							cx + int(checkSize * 0.44),
							cy + int(checkSize * 0.69),
							cx + int(checkSize * 0.74),
							cy + int(checkSize * 0.34));
					} else {
						p.setPen(QPen(st::checkboxFg->c, 1.8));
						p.setBrush(Qt::NoBrush);
						p.drawEllipse(cRect.adjusted(1, 1, -1, -1));
					}
				}, row->lifetime());
			}
			lw->resizeToWidth(rightW);
			if (const auto sa = weakScroll.data()) {
				sa->scrollToY(sa->scrollTopMax());
			}
		};

		rebuildRows();
		rerender();

		if (needsServerFetch) {
			const auto api = box->lifetime().make_state<MTP::Sender>(&session->mtp());
			api->request(MTPmessages_GetHistory(
				peer->input(),
				MTP_int(0),
				MTP_int(0),
				MTP_int(0),
				MTP_int(30),
				MTP_int(0),
				MTP_int(0),
				MTP_long(0)
			)).done(crl::guard(box, [=](const MTPmessages_Messages &result) {
				state->loading = false;
				const QVector<MTPMessage> *messages = nullptr;
				switch (result.type()) {
				case mtpc_messages_messages: {
					const auto &d = result.c_messages_messages();
					session->data().processUsers(d.vusers());
					session->data().processChats(d.vchats());
					messages = &d.vmessages().v;
				} break;
				case mtpc_messages_messagesSlice: {
					const auto &d = result.c_messages_messagesSlice();
					session->data().processUsers(d.vusers());
					session->data().processChats(d.vchats());
					messages = &d.vmessages().v;
				} break;
				case mtpc_messages_channelMessages: {
					const auto &d = result.c_messages_channelMessages();
					session->data().processUsers(d.vusers());
					session->data().processChats(d.vchats());
					messages = &d.vmessages().v;
				} break;
				case mtpc_messages_messagesNotModified:
					break;
				}
				if (messages && !messages->isEmpty()) {
					std::vector<not_null<HistoryItem*>> rawItems;
					for (const auto &msg : *messages) {
						if (const auto item = session->data().addNewMessage(
								msg,
								MessageFlags(),
								NewMessageType::Existing)) {
							if (item->isService() || !item->isRegular()) {
								continue;
							}
							rawItems.push_back(item);
							if (int(rawItems.size()) >= kMaxQuoteMessages) {
								break;
							}
						}
					}
					std::reverse(rawItems.begin(), rawItems.end());
					std::vector<QuoteMessageItem> fresh;
					fresh.reserve(rawItems.size());
					for (const auto item : rawItems) {
						fresh.push_back(BuildQuoteItem(item));
					}
					if (!fresh.empty()) {
						fresh.back().selected = true;
						if (fresh.size() >= 2) {
							fresh[fresh.size() - 2].selected = true;
						}
						state->activeLayerIdx = -1;
						state->dragMode = DragMode::None;
						state->nextZOrder = 1;
						state->items = std::move(fresh);
					}
				}
				rebuildRows();
				rerender();
			})).fail(crl::guard(box, [=] {
				state->loading = false;
				rebuildRows();
			})).send();
		}

		session->downloaderTaskFinished() | rpl::on_next([=] {
			rerender();
			if (const auto lw = weakList.data()) {
				lw->update();
				for (auto *ch : lw->findChildren<QWidget*>(QString(), Qt::FindDirectChildrenOnly)) {
					if (ch && ch->isVisible()) {
						ch->update();
					}
				}
			}
		}, box->lifetime());

		const auto hasSelected = [=] {
			return std::any_of(state->items.begin(), state->items.end(), [](const QuoteMessageItem &m) {
				return m.selected;
			});
		};

		box->addLeftButton(
			Tr::Value(QString::fromUtf8("Копировать"), u"Copy"_q),
			[=] {
				if (!hasSelected()) {
					controller->showToast(Tr::Get(
						QString::fromUtf8("Выберите хотя бы одно сообщение"),
						u"Select at least one message"_q));
					return;
				}
				const auto finalImg = RenderQuoteCard(state->items, state->bgMode, state->customBg);
				if (const auto cb = QGuiApplication::clipboard()) {
					cb->setImage(finalImg);
				}
				controller->showToast(Tr::Get(
					QString::fromUtf8("Картинка скопирована в буфер обмена"),
					u"Image copied to clipboard"_q));
			});

		box->addButton(
			Tr::Value(QString::fromUtf8("Сохранить PNG"), u"Save PNG"_q),
			[=] {
				if (!hasSelected()) {
					controller->showToast(Tr::Get(
						QString::fromUtf8("Выберите хотя бы одно сообщение"),
						u"Select at least one message"_q));
					return;
				}
				const auto finalImg = RenderQuoteCard(state->items, state->bgMode, state->customBg);
				const auto defaultName = u"MakuGram_Quote_%1.png"_q.arg(
					QDateTime::currentDateTime().toString(u"yyyyMMdd_HHmmss"_q));
				FileDialog::GetWritePath(
					box.get(),
					Tr::Get(QString::fromUtf8("Сохранить картинку"), u"Save Quote Image"_q),
					u"PNG Image (*.png)"_q,
					defaultName,
					crl::guard(box, [=](const QString &path) {
						if (path.isEmpty()) {
							return;
						}
						if (finalImg.save(path, "PNG")) {
							controller->showToast(Tr::Get(
								QString::fromUtf8("Картинка сохранена"),
								u"Image saved"_q));
						} else {
							controller->showToast(Tr::Get(
								QString::fromUtf8("Не удалось сохранить картинку"),
								u"Failed to save image"_q));
						}
					}));
			});

		box->addButton(tr::lng_close(), [=] {
			box->closeBox();
		});
	}));
}

} // namespace MakuGram::QuoteCreator
