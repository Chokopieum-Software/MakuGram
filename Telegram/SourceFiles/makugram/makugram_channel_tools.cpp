#include "makugram/makugram_channel_tools.h"

#include "apiwrap.h"
#include "base/event_filter.h"
#include "base/timer.h"
#include "base/weak_ptr.h"
#include "core/application.h"
#include "core/file_utilities.h"
#include "data/data_changes.h"
#include "data/data_channel.h"
#include "data/data_chat.h"
#include "data/data_document.h"
#include "data/data_document_media.h"
#include "data/data_file_origin.h"
#include "data/data_folder.h"
#include "data/data_media_types.h"
#include "data/data_message_reactions.h"
#include "data/data_peer.h"
#include "data/data_photo.h"
#include "data/data_photo_media.h"
#include "data/data_session.h"
#include "data/data_user.h"
#include "data/stickers/data_custom_emoji.h"
#include "dialogs/dialogs_indexed_list.h"
#include "dialogs/dialogs_main_list.h"
#include "dialogs/dialogs_row.h"
#include "ffmpeg/ffmpeg_utility.h"
#include "history/history.h"
#include "history/history_item.h"
#include "lang/lang_keys.h"
#include "main/main_session.h"
#include "makugram/makugram_lang.h"
#include "media/media_video_encode.h"
#include "mtproto/sender.h"
#include "settings/settings_common.h"
#include "styles/style_boxes.h"
#include "styles/style_info.h"
#include "styles/style_layers.h"
#include "styles/style_menu_icons.h"
#include "styles/style_settings.h"
#include "styles/style_widgets.h"
#include "ui/boxes/calendar_box.h"
#include "ui/delayed_activation.h"
#include "ui/emoji_config.h"
#include "ui/image/image.h"
#include "ui/layers/generic_box.h"
#include "ui/painter.h"
#include "ui/rp_widget.h"
#include "ui/text/custom_emoji_instance.h"
#include "ui/vertical_list.h"
#include "ui/widgets/buttons.h"
#include "ui/widgets/checkbox.h"
#include "ui/widgets/fields/input_field.h"
#include "ui/widgets/labels.h"
#include "ui/widgets/popup_menu.h"
#include "ui/wrap/slide_wrap.h"
#include "ui/wrap/vertical_layout.h"
#include "mainwindow.h"
#include "window/main_window.h"
#include "window/window_controller.h"
#include "window/window_separate_id.h"
#include "window/window_session_controller.h"

#include <crl/crl_async.h>
#include <QtCore/QCoreApplication>
#include <QtCore/QDate>
#include <QtCore/QDateTime>
#include <QtCore/QFile>
#include <QtCore/QFileInfo>
#include <QtCore/QHash>
#include <QtCore/QMap>
#include <QtCore/QPointer>
#include <QtCore/QSet>
#include <QtCore/QSettings>
#include <QtCore/QStringList>
#include <QtGui/QContextMenuEvent>
#include <QtGui/QImage>
#include <QtGui/QPainter>
#include <QtGui/QPainterPath>
#include <QtGui/QTransform>

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cmath>
#include <deque>
#include <functional>
#include <limits>
#include <map>
#include <optional>
#include <vector>

namespace MakuGram::ChannelTools {
namespace {

constexpr auto kMaxVideoSearchPeers = 30;
constexpr auto kMaxDateRangeDays = 731;
constexpr auto kVideoSearchPageLimit = 100;
constexpr auto kReactionSearchPageLimit = 100;
constexpr auto kDialogsPageLimit = 100;
constexpr auto kRequestDelayMs = 120;

[[nodiscard]] bool LoadRememberVideoSearchPeers() {
	QSettings s(u"MakuGram"_q, u"MakuGram"_q);
	return s.value(u"rememberVideoSearchPeers"_q, true).toBool();
}

void SaveRememberVideoSearchPeers(bool enabled) {
	QSettings s(u"MakuGram"_q, u"MakuGram"_q);
	s.setValue(u"rememberVideoSearchPeers"_q, enabled);
}

[[nodiscard]] std::vector<quint64> LoadLastVideoSearchPeerIds(uint64 accountUserId) {
	std::vector<quint64> ids;
	QSettings s(u"MakuGram"_q, u"MakuGram"_q);
	const auto key = u"lastVideoSearchPeers_%1"_q.arg(accountUserId);
	const auto list = s.value(key).toStringList();
	ids.reserve(list.size());
	for (const auto &str : list) {
		bool ok = false;
		const auto val = str.toULongLong(&ok);
		if (ok && val > 0) {
			ids.push_back(val);
		}
	}
	return ids;
}

void SaveLastVideoSearchPeers(
		uint64 accountUserId,
		const std::vector<not_null<PeerData*>> &peers) {
	QStringList list;
	list.reserve(int(peers.size()));
	for (const auto peer : peers) {
		list.append(QString::number(peer->id.value));
	}
	QSettings s(u"MakuGram"_q, u"MakuGram"_q);
	s.setValue(u"lastVideoSearchPeers_%1"_q.arg(accountUserId), list);
}

class LeftButtonsStrip final : public Ui::AbstractButton {
public:
	explicit LeftButtonsStrip(QWidget *parent)
	: Ui::AbstractButton(parent) {
		setPointerCursor(false);
	}
};

Fn<void(bool)> AddStopAndMinimizeLeftButtons(
		not_null<Ui::GenericBox*> box,
		Fn<void()> onStop,
		Fn<void()> onMinimize,
		bool initialShowStop) {
	auto strip = object_ptr<LeftButtonsStrip>(box);
	const auto rawStrip = strip.data();
	const auto stopBtn = Ui::CreateChild<Ui::RoundButton>(
		rawStrip,
		Tr::Value(QString::fromUtf8("Остановить"), u"Stop"_q),
		st::defaultBoxButton);
	const auto minBtn = Ui::CreateChild<Ui::RoundButton>(
		rawStrip,
		Tr::Value(QString::fromUtf8("Свернуть"), u"Minimize"_q),
		st::defaultBoxButton);
	const auto weakBox = QPointer<Ui::GenericBox>(box.get());
	const auto weakStrip = QPointer<LeftButtonsStrip>(rawStrip);
	const auto weakStop = QPointer<Ui::RoundButton>(stopBtn);
	const auto weakMin = QPointer<Ui::RoundButton>(minBtn);
	const auto layoutStrip = [=](bool showStop) {
		const auto s = weakStrip.data();
		const auto sb = weakStop.data();
		const auto mb = weakMin.data();
		if (!s || !sb || !mb) {
			return;
		}
		sb->setVisible(showStop);
		mb->setVisible(true);
		const auto gap = style::ConvertScale(8);
		int totalW = 0;
		int maxH = 0;
		if (showStop) {
			sb->moveToLeft(0, 0);
			totalW = sb->width() + gap;
			maxH = std::max(maxH, sb->height());
		}
		mb->moveToLeft(totalW, 0);
		totalW += mb->width();
		maxH = std::max(maxH, mb->height());
		s->resize(totalW, maxH);
		if (const auto b = weakBox.data()) {
			b->getDelegate()->updateButtonsPositions();
		}
	};
	stopBtn->setClickedCallback([=] {
		if (onStop) {
			onStop();
		}
		layoutStrip(false);
	});
	minBtn->setClickedCallback([=] {
		if (onMinimize) {
			onMinimize();
		}
	});
	box->addLeftButton(std::move(strip));
	layoutStrip(initialShowStop);
	return layoutStrip;
}

struct FrameFingerprint {
	uint64 hDhash = 0;
	uint64 vDhash = 0;
	std::array<float, 256> lumaNorm{};
	std::array<uint8, 192> colorGrid{};
	float lumaStd = 0.0f;
	bool valid = false;
};

struct ReferenceVideoInfo {
	QString filePath;
	QString fileName;
	QSize dimensions;
	crl::time durationMs = 0;
	int64 fileSize = 0;
	bool hasAudio = true;
	QImage preview;
	std::vector<FrameFingerprint> fingerprints;
	bool valid = false;
};

[[nodiscard]] QString NormalizeEmojiKey(QString emoji) {
	emoji = emoji.trimmed();
	emoji.remove(QChar(0xFE0F));
	emoji.remove(QChar(0xFE0E));
	return emoji;
}

[[nodiscard]] QString FormatDurationMs(crl::time durationMs) {
	const auto totalSec = std::max(0, int(std::lround(durationMs / 1000.0)));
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

[[nodiscard]] QString FormatFileSizeShort(int64 bytes) {
	if (bytes >= 1024LL * 1024 * 1024) {
		return QString::number(bytes / (1024.0 * 1024.0 * 1024.0), 'f', 2)
			+ Tr::Get(QString::fromUtf8(" ГБ"), u" GB"_q);
	}
	if (bytes >= 1024LL * 1024) {
		return QString::number(bytes / (1024.0 * 1024.0), 'f', 1)
			+ Tr::Get(QString::fromUtf8(" МБ"), u" MB"_q);
	}
	if (bytes >= 1024) {
		return QString::number(bytes / 1024.0, 'f', 0)
			+ Tr::Get(QString::fromUtf8(" КБ"), u" KB"_q);
	}
	return QString::number(bytes) + Tr::Get(QString::fromUtf8(" Б"), u" B"_q);
}

[[nodiscard]] QString FormatDateTimeShort(int64 unixTs) {
	if (unixTs <= 0) {
		return QString();
	}
	return QDateTime::fromSecsSinceEpoch(unixTs).toString(u"dd.MM.yyyy HH:mm"_q);
}

[[nodiscard]] int32 DateToUnixTs(const QDate &date, bool endOfDay) {
	if (!date.isValid()) {
		return 0;
	}
	const auto dt = QDateTime(
		date,
		endOfDay ? QTime(23, 59, 59) : QTime(0, 0, 0));
	const auto secs = dt.toSecsSinceEpoch();
	if (secs <= 0) {
		return 0;
	}
	return int32(std::min<qint64>(secs, std::numeric_limits<int32>::max()));
}

[[nodiscard]] int MonthSortKey(int64 unixTs) {
	const auto dt = QDateTime::fromSecsSinceEpoch(unixTs).date();
	return dt.year() * 12 + dt.month();
}

[[nodiscard]] QString FormatMonthYear(int64 unixTs) {
	const auto dt = QDateTime::fromSecsSinceEpoch(unixTs).date();
	const auto m = std::clamp(dt.month(), 1, 12);
	static const QString kRuMonths[12] = {
		QString::fromUtf8("Январь"),
		QString::fromUtf8("Февраль"),
		QString::fromUtf8("Март"),
		QString::fromUtf8("Апрель"),
		QString::fromUtf8("Май"),
		QString::fromUtf8("Июнь"),
		QString::fromUtf8("Июль"),
		QString::fromUtf8("Август"),
		QString::fromUtf8("Сентябрь"),
		QString::fromUtf8("Октябрь"),
		QString::fromUtf8("Ноябрь"),
		QString::fromUtf8("Декабрь"),
	};
	static const QString kEnMonths[12] = {
		u"January"_q,
		u"February"_q,
		u"March"_q,
		u"April"_q,
		u"May"_q,
		u"June"_q,
		u"July"_q,
		u"August"_q,
		u"September"_q,
		u"October"_q,
		u"November"_q,
		u"December"_q,
	};
	return Tr::Get(kRuMonths[m - 1], kEnMonths[m - 1])
		+ ' '
		+ QString::number(dt.year());
}

[[nodiscard]] QString FormatCountSpaced(int count) {
	auto s = QString::number(count);
	for (int i = int(s.size()) - 3; i > 0; i -= 3) {
		s.insert(i, QChar(' '));
	}
	return s;
}

[[nodiscard]] int PeerMembersCount(not_null<PeerData*> peer) {
	if (const auto ch = peer->asChannel()) {
		return std::max(0, ch->membersCount());
	}
	if (const auto chat = peer->asChat()) {
		return std::max(0, chat->count);
	}
	return 0;
}

void OpenPostInSeparateWindow(
		not_null<Window::SessionController*> controller,
		not_null<PeerData*> peer,
		MsgId msgId) {
	Ui::PreventDelayedActivation();
	const auto history = peer->owner().history(peer);
	if (const auto channel = peer->asChannel(); channel && channel->isCommunity()) {
		controller->showInNewWindow(
			Window::SeparateId(Window::SeparateType::Community, history),
			msgId);
	} else {
		const auto forum = peer->isForum() && !peer->useSubsectionTabs();
		controller->showInNewWindow(
			Window::SeparateId(
				forum ? Window::SeparateType::Forum : Window::SeparateType::Chat,
				history),
			msgId);
	}
}

void ShowDateCalendarPicker(
		not_null<Window::SessionController*> controller,
		QDate current,
		Fn<void(QDate)> onPicked) {
	const auto baseDate = current.isValid() ? current : QDate::currentDate();
	controller->show(Box<Ui::CalendarBox>(Ui::CalendarBoxArgs{
		.month = baseDate,
		.highlighted = baseDate,
		.callback = [=](QDate chosen, Fn<void()> close) {
			if (onPicked) {
				onPicked(chosen);
			}
			close();
		},
		.minDate = QDate(2013, 8, 1),
		.maxDate = QDate::currentDate(),
	}));
}

void DrawCoverThumb(QPainter &p, QRect target, const QImage &img);

struct BgPillSpec {
	QString key;
	uint64 accountId = 0;
	QString accountName;
	QString title;
	QString subtitle;
	QImage preview;
	const style::icon *icon = &st::menuIconSearch;
	bool running = false;
	bool hasMatches = false;
	Fn<void(not_null<Window::SessionController*>)> onReopen;
	Fn<void()> onDismiss;
};

struct BgPillSlot {
	BgPillSpec spec;
	QPointer<Ui::RpWidget> widget;
	QPointer<Ui::RpWidget> parent;
	bool hovered = false;
	bool closeHovered = false;
	int spinAngle = 0;
	base::Timer spinTimer;
};

struct BgPillRegistry {
	std::vector<std::shared_ptr<BgPillSlot>> slots;
};

void LayoutBgTaskPills();
void RemoveBgTaskPill(const QString &key);
void DestroyAllBgTaskPills();

BgPillRegistry &BgPills() {
	static BgPillRegistry reg;
	static bool quitHooked = false;
	if (!quitHooked) {
		quitHooked = true;
		if (const auto app = QCoreApplication::instance()) {
			QObject::connect(app, &QCoreApplication::aboutToQuit, [] {
				DestroyAllBgTaskPills();
			});
		}
	}
	return reg;
}

[[nodiscard]] Ui::RpWidget *ResolvePrimaryBodyWidget() {
	if (const auto primary = Core::App().activePrimaryWindow()) {
		if (const auto w = primary->widget()) {
			return w->bodyWidget();
		}
	}
	if (const auto active = Core::App().activeWindow()) {
		if (const auto w = active->widget()) {
			return w->bodyWidget();
		}
	}
	return nullptr;
}

[[nodiscard]] Window::SessionController *ResolveActiveSessionController() {
	if (const auto primary = Core::App().activePrimaryWindow()) {
		if (const auto ctrl = primary->sessionController()) {
			return ctrl;
		}
	}
	if (const auto active = Core::App().activeWindow()) {
		if (const auto ctrl = active->sessionController()) {
			return ctrl;
		}
	}
	return nullptr;
}

void ShowWrongAccountToast(
		not_null<Window::SessionController*> controller,
		const QString &accountName) {
	const auto msg = accountName.isEmpty()
		? Tr::Get(
			QString::fromUtf8("Сначала перейдите в аккаунт, на котором начат процесс"),
			u"Switch to the account where this process was started first"_q)
		: Tr::Get(
			QString::fromUtf8("Сначала перейдите в аккаунт \"%1\", на котором начат процесс").arg(accountName),
			u"Switch to account \"%1\" where this process was started first"_q.arg(accountName));
	controller->showToast(msg);
}

void LayoutBgTaskPills() {
	auto &reg = BgPills();
	const auto body = ResolvePrimaryBodyWidget();
	if (!body) {
		return;
	}
	const auto shadowPad = style::ConvertScale(6);
	const auto cardH = style::ConvertScale(48);
	const auto margin = style::ConvertScale(14);
	const auto stackGap = style::ConvertScale(8);
	const auto thumbSize = style::ConvertScale(32);
	const auto closeSize = style::ConvertScale(24);

	int index = 0;
	for (const auto &slot : reg.slots) {
		const auto pill = slot->widget.data();
		if (!pill || slot->parent.data() != body) {
			continue;
		}
		const auto titleW = st::semiboldFont->width(slot->spec.title);
		const auto subW = st::normalFont->width(slot->spec.subtitle);
		const auto textW = std::max(titleW, subW);
		const auto cardW = style::ConvertScale(10)
			+ thumbSize
			+ style::ConvertScale(10)
			+ textW
			+ style::ConvertScale(12)
			+ closeSize
			+ style::ConvertScale(8);
		const auto w = cardW + shadowPad * 2;
		const auto pillH = cardH + shadowPad * 2;
		const auto bottomY = body->height() - margin - index * (cardH + stackGap) - cardH;
		pill->setGeometry(
			std::max(margin - shadowPad, body->width() - cardW - margin - shadowPad),
			std::max(margin - shadowPad, bottomY - shadowPad),
			w,
			pillH);
		pill->raise();
		pill->update();
		++index;
	}
}

void DestroyAllBgTaskPills() {
	auto &reg = BgPills();
	for (const auto &slot : reg.slots) {
		slot->spinTimer.cancel();
		if (const auto p = slot->widget.data()) {
			p->hide();
			p->deleteLater();
		}
		slot->widget = nullptr;
		slot->parent = nullptr;
	}
	reg.slots.clear();
}

void RemoveBgTaskPill(const QString &key) {
	auto &reg = BgPills();
	for (auto it = reg.slots.begin(); it != reg.slots.end(); ++it) {
		if ((*it)->spec.key == key) {
			(*it)->spinTimer.cancel();
			if (const auto p = (*it)->widget.data()) {
				p->hide();
				p->deleteLater();
			}
			(*it)->widget = nullptr;
			(*it)->parent = nullptr;
			reg.slots.erase(it);
			LayoutBgTaskPills();
			return;
		}
	}
}

void UpsertBgTaskPill(BgPillSpec spec) {
	const auto body = ResolvePrimaryBodyWidget();
	if (!body) {
		return;
	}
	auto &reg = BgPills();
	std::shared_ptr<BgPillSlot> slot;
	for (const auto &s : reg.slots) {
		if (s->spec.key == spec.key) {
			slot = s;
			break;
		}
	}
	if (!slot) {
		slot = std::make_shared<BgPillSlot>();
		reg.slots.push_back(slot);
	}
	slot->spec = std::move(spec);

	if (slot->widget && slot->parent == body) {
		if (slot->spec.running && !slot->spinTimer.isActive()) {
			slot->spinTimer.callEach(40);
		} else if (!slot->spec.running && slot->spinTimer.isActive()) {
			slot->spinTimer.cancel();
		}
		LayoutBgTaskPills();
		return;
	}

	if (const auto old = slot->widget.data()) {
		old->hide();
		old->deleteLater();
	}

	const auto shadowPad = style::ConvertScale(6);
	const auto pill = Ui::CreateChild<Ui::RpWidget>(body);
	slot->widget = pill;
	slot->parent = body;
	pill->setCursor(style::cur_pointer);
	pill->setMouseTracking(true);

	const auto weakSlot = std::weak_ptr<BgPillSlot>(slot);
	slot->spinTimer.setCallback([weakSlot] {
		const auto s = weakSlot.lock();
		if (!s || !s->widget || !s->spec.running) {
			if (s) {
				s->spinTimer.cancel();
			}
			return;
		}
		s->spinAngle = (s->spinAngle + 14) % 360;
		s->widget->update();
	});
	if (slot->spec.running) {
		slot->spinTimer.callEach(40);
	}

	const auto closeRectFor = [shadowPad](QSize sz) {
		const auto s = style::ConvertScale(24);
		const auto cardR = sz.width() - shadowPad;
		return QRect(cardR - s - style::ConvertScale(8), (sz.height() - s) / 2, s, s);
	};

	base::install_event_filter(pill, [weakSlot, shadowPad, closeRectFor](not_null<QEvent*> e) {
		const auto s = weakSlot.lock();
		if (!s || !s->widget) {
			return base::EventFilterResult::Continue;
		}
		const auto p = s->widget.data();
		if (e->type() == QEvent::MouseMove) {
			const auto me = static_cast<QMouseEvent*>(e.get());
			const auto cardRect = p->rect().adjusted(shadowPad, shadowPad, -shadowPad, -shadowPad);
			s->hovered = cardRect.contains(me->pos());
			s->closeHovered = closeRectFor(p->size()).contains(me->pos());
			p->update();
		} else if (e->type() == QEvent::Leave) {
			s->hovered = false;
			s->closeHovered = false;
			p->update();
		} else if (e->type() == QEvent::MouseButtonRelease) {
			const auto me = static_cast<QMouseEvent*>(e.get());
			if (me->button() == Qt::LeftButton) {
				const auto cardRect = p->rect().adjusted(shadowPad, shadowPad, -shadowPad, -shadowPad);
				if (!cardRect.contains(me->pos())) {
					return base::EventFilterResult::Continue;
				}
				const auto isClose = closeRectFor(p->size()).contains(me->pos());
				const auto keyCopy = s->spec.key;
				const auto accId = s->spec.accountId;
				const auto accName = s->spec.accountName;
				const auto onReopen = s->spec.onReopen;
				const auto onDismiss = s->spec.onDismiss;
				crl::on_main(p, [=] {
					if (isClose) {
						RemoveBgTaskPill(keyCopy);
						if (onDismiss) {
							onDismiss();
						}
						return;
					}
					const auto activeCtrl = ResolveActiveSessionController();
					if (!activeCtrl) {
						return;
					}
					if (accId != 0 && activeCtrl->session().userId().bare != accId) {
						ShowWrongAccountToast(activeCtrl, accName);
						return;
					}
					RemoveBgTaskPill(keyCopy);
					if (onReopen) {
						onReopen(activeCtrl);
					}
				});
				return base::EventFilterResult::Cancel;
			}
		}
		return base::EventFilterResult::Continue;
	});

	pill->paintRequest() | rpl::on_next([weakSlot, shadowPad, closeRectFor] {
		const auto s = weakSlot.lock();
		if (!s || !s->widget) {
			return;
		}
		const auto pillWidget = s->widget.data();
		auto p = QPainter(pillWidget);
		auto hq = PainterHighQualityEnabler(p);
		const auto cardRect = pillWidget->rect().adjusted(shadowPad, shadowPad, -shadowPad, -shadowPad);
		const auto radius = double(style::ConvertScale(14));

		for (int layer = 3; layer >= 1; --layer) {
			const auto spread = style::ConvertScale(layer);
			const auto shRect = QRectF(cardRect).adjusted(-spread * 0.5, spread * 0.35, spread * 0.5, spread * 0.9);
			QPainterPath shPath;
			shPath.addRoundedRect(shRect, radius + spread * 0.3, radius + spread * 0.3);
			p.fillPath(shPath, QColor(0, 0, 0, 26 - layer * 6));
		}

		QPainterPath path;
		path.addRoundedRect(QRectF(cardRect), radius, radius);
		p.fillPath(path, (s->hovered && !s->closeHovered) ? st::windowBgOver : st::windowBg);
		p.setPen(QPen(st::shadowFg->c, 1.0));
		p.drawPath(path);

		const auto thumbSize = style::ConvertScale(32);
		const auto thumbRect = QRect(
			cardRect.left() + style::ConvertScale(10),
			cardRect.top() + (cardRect.height() - thumbSize) / 2,
			thumbSize,
			thumbSize);
		const auto thumbRadius = double(style::ConvertScale(8));

		const auto hasPreview = !s->spec.preview.isNull();
		p.save();
		QPainterPath tPath;
		tPath.addRoundedRect(QRectF(thumbRect), thumbRadius, thumbRadius);
		p.setClipPath(tPath);
		if (hasPreview) {
			DrawCoverThumb(p, thumbRect, s->spec.preview);
			if (s->spec.running) {
				p.fillRect(thumbRect, QColor(0, 0, 0, 105));
			}
		} else {
			p.fillRect(thumbRect, st::windowBgActive);
			if (!s->spec.running && s->spec.icon) {
				s->spec.icon->paintInCenter(p, thumbRect, st::activeButtonFg->c);
			}
		}
		p.restore();

		if (s->spec.running) {
			const auto ringInset = style::ConvertScale(7);
			const auto arcRect = thumbRect.adjusted(ringInset, ringInset, -ringInset, -ringInset);
			p.setPen(QPen(QColor(255, 255, 255, 70), 2.0));
			p.setBrush(Qt::NoBrush);
			p.drawEllipse(arcRect);
			p.setPen(QPen(QColor(255, 255, 255, 235), 2.0, Qt::SolidLine, Qt::RoundCap));
			p.drawArc(arcRect, -s->spinAngle * 16, 250 * 16);
		}

		const auto cr = closeRectFor(pillWidget->size());
		const auto textLeft = thumbRect.right() + style::ConvertScale(10);
		const auto textW = std::max(20, cr.left() - textLeft - style::ConvertScale(8));
		const auto f1 = st::semiboldFont;
		const auto f2 = st::normalFont;
		const auto totalH = f1->height + f2->height + 1;
		const auto topY = cardRect.top() + (cardRect.height() - totalH) / 2;

		p.setFont(f1);
		p.setPen(st::windowFg);
		p.drawText(
			textLeft,
			topY + f1->ascent,
			f1->elided(s->spec.title, textW));

		p.setFont(f2);
		p.setPen(s->spec.hasMatches ? st::windowActiveTextFg : st::windowSubTextFg);
		p.drawText(
			textLeft,
			topY + f1->height + 1 + f2->ascent,
			f2->elided(s->spec.subtitle, textW));

		if (s->closeHovered) {
			p.setPen(Qt::NoPen);
			p.setBrush(st::windowBgRipple);
			p.drawEllipse(cr);
		}
		const auto cx = cr.center().x();
		const auto cy = cr.center().y();
		const auto half = style::ConvertScale(4);
		p.setPen(QPen(
			(s->closeHovered ? st::windowFg : st::windowSubTextFg)->c,
			1.6,
			Qt::SolidLine,
			Qt::RoundCap));
		p.drawLine(cx - half, cy - half, cx + half, cy + half);
		p.drawLine(cx + half, cy - half, cx - half, cy + half);
	}, pill->lifetime());

	base::install_event_filter(pill, body, [pill](not_null<QEvent*> e) {
		if (e->type() == QEvent::Resize) {
			LayoutBgTaskPills();
		} else if (e->type() == QEvent::ChildAdded) {
			const auto ce = static_cast<QChildEvent*>(e.get());
			if (ce->child() != pill) {
				crl::on_main(pill, [] {
					LayoutBgTaskPills();
				});
			}
		}
		return base::EventFilterResult::Continue;
	});

	LayoutBgTaskPills();
	pill->show();
	pill->raise();
}

[[nodiscard]] FrameFingerprint ComputeFingerprint(const QImage &src) {
	FrameFingerprint fp;
	if (src.isNull() || src.width() <= 0 || src.height() <= 0) {
		return fp;
	}
	const auto rgb = src.convertToFormat(QImage::Format_RGB32);

	const auto gray9x8 = rgb.scaled(
		9,
		8,
		Qt::IgnoreAspectRatio,
		Qt::SmoothTransformation);
	uint64 hBits = 0;
	int bitIdx = 0;
	for (int y = 0; y < 8; ++y) {
		const auto *line = reinterpret_cast<const QRgb*>(gray9x8.constScanLine(y));
		for (int x = 0; x < 8; ++x) {
			if (qGray(line[x]) > qGray(line[x + 1])) {
				hBits |= (uint64(1) << bitIdx);
			}
			++bitIdx;
		}
	}
	fp.hDhash = hBits;

	const auto gray8x9 = rgb.scaled(
		8,
		9,
		Qt::IgnoreAspectRatio,
		Qt::SmoothTransformation);
	uint64 vBits = 0;
	bitIdx = 0;
	for (int y = 0; y < 8; ++y) {
		const auto *line1 = reinterpret_cast<const QRgb*>(gray8x9.constScanLine(y));
		const auto *line2 = reinterpret_cast<const QRgb*>(gray8x9.constScanLine(y + 1));
		for (int x = 0; x < 8; ++x) {
			if (qGray(line1[x]) > qGray(line2[x])) {
				vBits |= (uint64(1) << bitIdx);
			}
			++bitIdx;
		}
	}
	fp.vDhash = vBits;

	const auto gray16x16 = rgb.scaled(
		16,
		16,
		Qt::IgnoreAspectRatio,
		Qt::SmoothTransformation);
	std::array<float, 256> rawLuma{};
	double mean = 0.0;
	int idx = 0;
	for (int y = 0; y < 16; ++y) {
		const auto *line = reinterpret_cast<const QRgb*>(gray16x16.constScanLine(y));
		for (int x = 0; x < 16; ++x) {
			const auto g = float(qGray(line[x]));
			rawLuma[idx++] = g;
			mean += g;
		}
	}
	mean /= 256.0;
	double varSum = 0.0;
	for (int i = 0; i < 256; ++i) {
		const auto diff = rawLuma[i] - float(mean);
		varSum += double(diff) * double(diff);
	}
	const auto stdDev = std::sqrt(varSum / 256.0);
	fp.lumaStd = float(stdDev);
	if (stdDev > 1e-3) {
		for (int i = 0; i < 256; ++i) {
			fp.lumaNorm[i] = float((rawLuma[i] - mean) / stdDev);
		}
	}

	const auto grid8x8 = rgb.scaled(
		8,
		8,
		Qt::IgnoreAspectRatio,
		Qt::SmoothTransformation);
	idx = 0;
	for (int y = 0; y < 8; ++y) {
		const auto *line = reinterpret_cast<const QRgb*>(grid8x8.constScanLine(y));
		for (int x = 0; x < 8; ++x) {
			fp.colorGrid[idx++] = uint8(qRed(line[x]));
			fp.colorGrid[idx++] = uint8(qGreen(line[x]));
			fp.colorGrid[idx++] = uint8(qBlue(line[x]));
		}
	}
	fp.valid = true;
	return fp;
}

[[nodiscard]] int CompareFingerprints(
		const FrameFingerprint &a,
		const FrameFingerprint &b) {
	if (!a.valid || !b.valid) {
		return 0;
	}
	if (a.lumaStd < 5.0f || b.lumaStd < 5.0f) {
		return 0;
	}
	const auto hDist = int(std::popcount(a.hDhash ^ b.hDhash));
	const auto vDist = int(std::popcount(a.vDhash ^ b.vDhash));
	if (hDist > 16 || vDist > 16) {
		return 0;
	}

	double dot = 0.0;
	for (int i = 0; i < 256; ++i) {
		dot += double(a.lumaNorm[i]) * double(b.lumaNorm[i]);
	}
	const auto corr = std::clamp(dot / 256.0, -1.0, 1.0);
	if (corr < 0.68) {
		return 0;
	}

	double totalColorDiff = 0.0;
	for (size_t i = 0; i < a.colorGrid.size(); ++i) {
		totalColorDiff += std::abs(int(a.colorGrid[i]) - int(b.colorGrid[i]));
	}
	const auto avgColorDiff = totalColorDiff / double(a.colorGrid.size());
	if (avgColorDiff > 40.0) {
		return 0;
	}

	const auto hPart = ((64.0 - hDist) / 64.0) * 20.0;
	const auto vPart = ((64.0 - vDist) / 64.0) * 15.0;
	const auto corrPart = corr * 50.0;
	const auto colorPart = std::clamp(1.0 - avgColorDiff / 128.0, 0.0, 1.0) * 15.0;
	return int(std::lround(std::clamp(hPart + vPart + corrPart + colorPart, 0.0, 100.0)));
}

[[nodiscard]] int BestFingerprintSimilarity(
		const std::vector<FrameFingerprint> &refs,
		const FrameFingerprint &candidate) {
	int best = 0;
	for (const auto &ref : refs) {
		best = std::max(best, CompareFingerprints(ref, candidate));
	}
	return best;
}

struct LocalReadFileWrap {
	QFile file;

	static int Read(void *opaque, uint8_t *buffer, int bufferSize) {
		auto &self = *static_cast<LocalReadFileWrap*>(opaque);
		const auto read = self.file.read(
			reinterpret_cast<char*>(buffer),
			bufferSize);
		return (read > 0) ? int(read) : AVERROR_EOF;
	}

	static int64_t Seek(void *opaque, int64_t offset, int whence) {
		auto &self = *static_cast<LocalReadFileWrap*>(opaque);
		if (whence == AVSEEK_SIZE) {
			return self.file.size();
		}
		int64_t target = offset;
		if (whence == SEEK_CUR) {
			target += self.file.pos();
		} else if (whence == SEEK_END) {
			target += self.file.size();
		} else if (whence != SEEK_SET) {
			return -1;
		}
		if (target < 0 || !self.file.seek(target)) {
			return -1;
		}
		return self.file.pos();
	}
};

[[nodiscard]] QImage ConvertAVFrameToQImage(
		not_null<AVFrame*> frame,
		int rotation,
		FFmpeg::SwscalePointer &sws) {
	if (frame->width <= 0 || frame->height <= 0) {
		return QImage();
	}
	const auto dstW = std::min(frame->width, 320);
	const auto dstH = std::max(1, int(std::lround(
		double(frame->height) * double(dstW) / double(frame->width))));
	sws = FFmpeg::MakeSwscalePointer(
		QSize(frame->width, frame->height),
		frame->format,
		QSize(dstW, dstH),
		AV_PIX_FMT_BGRA,
		&sws);
	if (!sws) {
		return QImage();
	}
	QImage img(dstW, dstH, QImage::Format_ARGB32);
	uint8_t *dstData[4] = { img.bits(), nullptr, nullptr, nullptr };
	int dstLinesize[4] = { int(img.bytesPerLine()), 0, 0, 0 };
	sws_scale(
		sws.get(),
		frame->data,
		frame->linesize,
		0,
		frame->height,
		dstData,
		dstLinesize);
	if (rotation != 0) {
		QTransform tr;
		tr.rotate(rotation);
		img = img.transformed(tr, Qt::SmoothTransformation);
	}
	return img;
}

[[nodiscard]] ReferenceVideoInfo ExtractReferenceVideoInfo(const QString &filePath) {
	ReferenceVideoInfo out;
	out.filePath = filePath;
	out.fileName = QFileInfo(filePath).fileName();

	const auto probe = Media::Encode::ProbeSource(filePath);
	if (probe.empty() || probe.display.isEmpty()) {
		return out;
	}
	out.dimensions = probe.display;
	out.durationMs = probe.duration;
	out.fileSize = probe.fileSize;
	out.hasAudio = probe.hasAudio;
	out.valid = true;

	LocalReadFileWrap wrap;
	wrap.file.setFileName(filePath);
	if (!wrap.file.open(QIODevice::ReadOnly)) {
		return out;
	}
	auto input = FFmpeg::MakeFormatPointer(
		&wrap,
		&LocalReadFileWrap::Read,
		nullptr,
		&LocalReadFileWrap::Seek);
	if (!input || avformat_find_stream_info(input.get(), nullptr) < 0) {
		return out;
	}
	const auto videoId = av_find_best_stream(
		input.get(),
		AVMEDIA_TYPE_VIDEO,
		-1,
		-1,
		nullptr,
		0);
	if (videoId < 0) {
		return out;
	}
	const auto stream = input->streams[videoId];
	auto decoder = FFmpeg::MakeCodecPointer({
		.parameters = stream->codecpar,
		.timeBase = stream->time_base,
		.hwAllowed = false,
	});
	if (!decoder) {
		return out;
	}

	auto frame = FFmpeg::MakeFramePointer();
	if (!frame) {
		return out;
	}
	FFmpeg::SwscalePointer sws;

	const auto pushUniqueFingerprint = [&](const QImage &img) {
		if (img.isNull()) {
			return;
		}
		const auto fp = ComputeFingerprint(img);
		if (!fp.valid) {
			return;
		}
		if (out.preview.isNull() || (out.fingerprints.empty() && fp.lumaStd >= 8.0f)) {
			out.preview = img;
		}
		if (fp.lumaStd < 6.0f && !out.fingerprints.empty()) {
			return;
		}
		for (const auto &existing : out.fingerprints) {
			if (std::popcount(existing.hDhash ^ fp.hDhash) <= 3
				&& std::popcount(existing.vDhash ^ fp.vDhash) <= 3) {
				return;
			}
		}
		out.fingerprints.push_back(fp);
	};

	const auto decodeUntilTime = [&](crl::time targetMs, int maxPackets) -> QImage {
		AVPacket *pkt = av_packet_alloc();
		if (!pkt) {
			return QImage();
		}
		QImage bestImg;
		int packetsRead = 0;
		while (packetsRead < maxPackets && av_read_frame(input.get(), pkt) >= 0) {
			if (pkt->stream_index == videoId) {
				++packetsRead;
				if (avcodec_send_packet(decoder.get(), pkt) >= 0) {
					while (avcodec_receive_frame(decoder.get(), frame.get()) == 0) {
						const auto pts = (frame->best_effort_timestamp != AV_NOPTS_VALUE)
							? frame->best_effort_timestamp
							: frame->pts;
						const auto frameMs = (pts != AV_NOPTS_VALUE)
							? FFmpeg::PtsToTime(pts, stream->time_base)
							: crl::time(0);
						bestImg = ConvertAVFrameToQImage(frame.get(), probe.rotation, sws);
						if (targetMs <= 0 || frameMs >= targetMs) {
							av_packet_unref(pkt);
							av_packet_free(&pkt);
							return bestImg;
						}
					}
				}
			}
			av_packet_unref(pkt);
		}
		av_packet_free(&pkt);
		return bestImg;
	};

	{
		AVPacket *pkt = av_packet_alloc();
		if (pkt) {
			const auto scanLimitMs = std::min<crl::time>(
				3500,
				probe.duration > 0 ? probe.duration : crl::time(3500));
			crl::time nextSampleMs = 0;
			int packetsRead = 0;
			bool gotFirst = false;
			while (packetsRead < 320 && av_read_frame(input.get(), pkt) >= 0) {
				if (pkt->stream_index == videoId) {
					++packetsRead;
					if (avcodec_send_packet(decoder.get(), pkt) >= 0) {
						while (avcodec_receive_frame(decoder.get(), frame.get()) == 0) {
							const auto pts = (frame->best_effort_timestamp != AV_NOPTS_VALUE)
								? frame->best_effort_timestamp
								: frame->pts;
							const auto frameMs = (pts != AV_NOPTS_VALUE)
								? FFmpeg::PtsToTime(pts, stream->time_base)
								: crl::time(0);
							if (!gotFirst || frameMs >= nextSampleMs) {
								gotFirst = true;
								const auto img = ConvertAVFrameToQImage(frame.get(), probe.rotation, sws);
								pushUniqueFingerprint(img);
								nextSampleMs = frameMs + 350;
								if (int(out.fingerprints.size()) >= 12 || frameMs >= scanLimitMs) {
									break;
								}
							}
						}
					}
					if (int(out.fingerprints.size()) >= 12) {
						av_packet_unref(pkt);
						break;
					}
				}
				av_packet_unref(pkt);
			}
			av_packet_free(&pkt);
		}
	}

	if (probe.duration >= 4500) {
		const std::array<double, 5> fractions = { 0.20, 0.35, 0.50, 0.65, 0.80 };
		for (const auto frac : fractions) {
			if (int(out.fingerprints.size()) >= 18) {
				break;
			}
			const auto targetMs = crl::time(double(probe.duration) * frac);
			if (targetMs <= 3600) {
				continue;
			}
			const auto seekTs = av_rescale_q(
				targetMs * 1000,
				FFmpeg::kUniversalTimeBase,
				stream->time_base);
			if (av_seek_frame(input.get(), videoId, seekTs, AVSEEK_FLAG_BACKWARD) >= 0) {
				avcodec_flush_buffers(decoder.get());
				const auto img = decodeUntilTime(targetMs, 120);
				pushUniqueFingerprint(img);
			}
		}
	}

	return out;
}

[[nodiscard]] std::vector<not_null<PeerData*>> CollectSubscribedPeers(
		not_null<Main::Session*> session,
		bool channelsOnly) {
	std::vector<not_null<PeerData*>> result;
	QSet<quint64> seen;
	const auto collectFrom = [&](not_null<Dialogs::MainList*> list) {
		for (const auto &row : list->indexed()->all()) {
			const auto history = row->history();
			if (!history) {
				continue;
			}
			const auto peer = history->peer;
			if (channelsOnly) {
				if (!peer->isBroadcast()) {
					continue;
				}
			} else {
				if (!peer->isBroadcast() && !peer->isMegagroup() && !peer->isChat()) {
					continue;
				}
			}
			if (const auto ch = peer->asChannel(); ch && !ch->amIn()) {
				continue;
			}
			if (const auto chat = peer->asChat(); chat && !chat->amIn()) {
				continue;
			}
			if (seen.contains(peer->id.value)) {
				continue;
			}
			seen.insert(peer->id.value);
			result.push_back(peer);
		}
	};
	collectFrom(session->data().chatsList());
	if (const auto archive = session->data().folderLoaded(Data::Folder::kId)) {
		collectFrom(archive->chatsList());
	}
	return result;
}

void DrawCoverThumb(QPainter &p, QRect target, const QImage &img) {
	if (img.isNull() || target.isEmpty()) {
		return;
	}
	const auto iw = double(img.width());
	const auto ih = double(img.height());
	const auto ta = double(target.width()) / double(target.height());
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
	p.drawImage(QRectF(target), img, QRectF(sx, sy, sw, sh));
}

void RepaintChildWidgets(QWidget *root) {
	if (!root) {
		return;
	}
	root->update();
	for (auto *child : root->findChildren<QWidget*>(QString(), Qt::FindDirectChildrenOnly)) {
		if (child && child->isVisible()) {
			child->update();
		}
	}
}

void SubscribeUserpicRepaint(
		not_null<Main::Session*> session,
		not_null<QWidget*> target,
		rpl::lifetime &lifetime) {
	const auto weak = QPointer<QWidget>(target.get());
	session->downloaderTaskFinished(
	) | rpl::on_next([=] {
		RepaintChildWidgets(weak.data());
	}, lifetime);
	session->changes().peerUpdates(
		Data::PeerUpdate::Flag::Photo
	) | rpl::on_next([=] {
		RepaintChildWidgets(weak.data());
	}, lifetime);
}

void DrawNativeEmojiCentered(QPainter &p, QRect rect, const QString &emojiStr) {
	if (const auto emoji = Ui::Emoji::Find(emojiStr)) {
		const auto size = Ui::Emoji::GetSizeLarge();
		const auto visible = size / style::DevicePixelRatio();
		Ui::Emoji::Draw(
			p,
			emoji,
			size,
			rect.x() + (rect.width() - visible) / 2,
			rect.y() + (rect.height() - visible) / 2);
		return;
	}
	auto f = p.font();
	f.setPixelSize(style::ConvertScale(20));
	p.setFont(f);
	p.drawText(rect, Qt::AlignCenter, emojiStr);
}

void ShowMultiPeerPickerBox(
		not_null<Window::SessionController*> controller,
		std::vector<not_null<PeerData*>> currentSelected,
		int maxSelect,
		bool channelsOnly,
		Fn<void(std::vector<not_null<PeerData*>>)> onApplied) {
	controller->show(Box([=](not_null<Ui::GenericBox*> box) {
		box->setWidth(style::ConvertScale(540));
		box->setMaxHeight(style::ConvertScale(660));
		box->setTitle(channelsOnly
			? Tr::Value(QString::fromUtf8("Выбрать канал"), u"Select Channel"_q)
			: Tr::Value(
				QString::fromUtf8("Выбрать каналы и чаты"),
				u"Select Channels & Chats"_q));

		const auto session = &controller->session();
		const auto weakBox = QPointer<Ui::GenericBox>(box.get());
		struct State {
			std::vector<not_null<PeerData*>> channels;
			std::vector<not_null<PeerData*>> groups;
			std::vector<not_null<PeerData*>> selected;
		};
		const auto state = std::make_shared<State>();
		const auto allPeers = CollectSubscribedPeers(session, channelsOnly);
		for (const auto peer : allPeers) {
			if (peer->isBroadcast()) {
				state->channels.push_back(peer);
			} else {
				state->groups.push_back(peer);
			}
		}
		const auto sortByMembers = [](not_null<PeerData*> a, not_null<PeerData*> b) {
			const auto ma = PeerMembersCount(a);
			const auto mb = PeerMembersCount(b);
			if (ma != mb) {
				return ma > mb;
			}
			return QString::localeAwareCompare(
				a->rawName().toLower(),
				b->rawName().toLower()) < 0;
		};
		std::sort(state->channels.begin(), state->channels.end(), sortByMembers);
		std::sort(state->groups.begin(), state->groups.end(), sortByMembers);
		state->selected = currentSelected;

		const auto isSelected = [=](not_null<PeerData*> peer) -> int {
			for (int i = 0; i < int(state->selected.size()); ++i) {
				if (state->selected[i]->id == peer->id) {
					return i;
				}
			}
			return -1;
		};

		auto pinnedTop = object_ptr<Ui::VerticalLayout>(box);
		const auto searchField = pinnedTop->add(
			object_ptr<Ui::InputField>(
				pinnedTop,
				st::defaultInputField,
				channelsOnly
					? Tr::Value(
						QString::fromUtf8("Поиск среди ваших каналов..."),
						u"Search your channels..."_q)
					: Tr::Value(
						QString::fromUtf8("Поиск среди каналов и групп..."),
						u"Search channels and groups..."_q)),
			style::margins(
				st::boxRowPadding.left(),
				4,
				st::boxRowPadding.right(),
				8));
		box->setFocusCallback([=] {
			searchField->setFocusFast();
		});

		QPointer<Ui::FlatLabel> weakCount;
		QPointer<Ui::Checkbox> weakLastPeersCb;
		std::vector<not_null<PeerData*>> lastSearchPeers;
		if (maxSelect > 1 && LoadRememberVideoSearchPeers()) {
			const auto savedIds = LoadLastVideoSearchPeerIds(session->userId().bare);
			if (!savedIds.empty()) {
				QHash<quint64, not_null<PeerData*>> peerById;
				for (const auto peer : allPeers) {
					peerById.insert(peer->id.value, peer);
				}
				for (const auto id : savedIds) {
					const auto it = peerById.constFind(id);
					if (it != peerById.constEnd()) {
						lastSearchPeers.push_back(it.value());
						if (int(lastSearchPeers.size()) >= maxSelect) {
							break;
						}
					}
				}
			}
		}

		const auto allLastSelected = [=] {
			if (lastSearchPeers.empty()) {
				return false;
			}
			for (const auto p : lastSearchPeers) {
				if (isSelected(p) < 0) {
					return false;
				}
			}
			return true;
		};

		const auto syncingLastCb = std::make_shared<bool>(false);

		if (maxSelect > 1) {
			const auto countLabel = pinnedTop->add(
				object_ptr<Ui::FlatLabel>(
					pinnedTop,
					QString(),
					st::boxDividerLabel),
				style::margins(
					st::boxRowPadding.left(),
					0,
					st::boxRowPadding.right(),
					lastSearchPeers.empty() ? style::ConvertScale(8) : style::ConvertScale(6)));
			weakCount = countLabel;

			if (!lastSearchPeers.empty()) {
				const auto lastCb = pinnedTop->add(
					object_ptr<Ui::Checkbox>(
						pinnedTop,
						Tr::Get(
							QString::fromUtf8("Выбрать каналы с последнего поиска"),
							u"Select channels from last search"_q),
						allLastSelected(),
						st::defaultBoxCheckbox),
					style::margins(
						st::boxRowPadding.left(),
						style::ConvertScale(4),
						st::boxRowPadding.right(),
						style::ConvertScale(12)));
				weakLastPeersCb = lastCb;
			}
		}
		Ui::AddDivider(pinnedTop);
		box->setPinnedToTopContent(std::move(pinnedTop));

		const auto updateCount = [=] {
			if (const auto lbl = weakCount.data()) {
				lbl->setText(Tr::Get(
					QString::fromUtf8("Выбрано: %1 из %2")
						.arg(state->selected.size())
						.arg(maxSelect),
					u"Selected: %1 of %2"_q
						.arg(state->selected.size())
						.arg(maxSelect)));
			}
			if (const auto cb = weakLastPeersCb.data()) {
				const auto shouldCheck = allLastSelected();
				if (cb->checked() != shouldCheck) {
					*syncingLastCb = true;
					cb->setChecked(shouldCheck);
					*syncingLastCb = false;
				}
			}
		};
		updateCount();

		const auto listContainer = box->addRow(
			object_ptr<Ui::VerticalLayout>(box),
			QMargins());
		const auto weakList = QPointer<Ui::VerticalLayout>(listContainer);
		SubscribeUserpicRepaint(session, listContainer, box->lifetime());

		if (const auto cb = weakLastPeersCb.data()) {
			cb->checkedChanges() | rpl::on_next([=](bool checked) {
				if (*syncingLastCb) {
					return;
				}
				if (checked) {
					bool hitLimit = false;
					for (const auto p : lastSearchPeers) {
						if (isSelected(p) < 0) {
							if (int(state->selected.size()) >= maxSelect) {
								hitLimit = true;
								break;
							}
							state->selected.push_back(p);
						}
					}
					if (hitLimit) {
						controller->showToast(Tr::Get(
							QString::fromUtf8("Максимум %1 каналов и чатов").arg(maxSelect),
							u"Maximum %1 channels and chats"_q.arg(maxSelect)));
					}
				} else {
					QSet<quint64> lastSet;
					for (const auto p : lastSearchPeers) {
						lastSet.insert(p->id.value);
					}
					state->selected.erase(
						std::remove_if(
							state->selected.begin(),
							state->selected.end(),
							[&](not_null<PeerData*> p) { return lastSet.contains(p->id.value); }),
						state->selected.end());
				}
				updateCount();
				RepaintChildWidgets(weakList.data());
			}, box->lifetime());
		}

		const auto rebuild = [=] {
			const auto container = weakList.data();
			if (!container) {
				return;
			}
			container->clear();
			const auto query = searchField->getLastText().trimmed().toLower();
			int totalShown = 0;

			struct RowState {
				Ui::PeerUserpicView userpic;
				bool hovered = false;
			};

			const auto addPeerGroup = [&](
					const QString &sectionTitle,
					const std::vector<not_null<PeerData*>> &peers,
					bool showHeader) {
				std::vector<not_null<PeerData*>> filtered;
				for (const auto peer : peers) {
					const auto name = peer->rawName().trimmed();
					const auto uname = peer->rawUsername().trimmed();
					if (!query.isEmpty()) {
						if (!name.toLower().contains(query)
							&& !uname.toLower().contains(query)) {
							continue;
						}
					}
					filtered.push_back(peer);
				}
				if (filtered.empty()) {
					return false;
				}
				if (showHeader) {
					Ui::AddSubsectionTitle(
						container,
						rpl::single(QString::fromLatin1("%1 (%2)").arg(sectionTitle).arg(filtered.size())));
				}

				for (const auto peer : filtered) {
					++totalShown;
					const auto name = peer->rawName().trimmed();
					const auto uname = peer->rawUsername().trimmed();
					const auto members = PeerMembersCount(peer);

					const auto row = container->add(
						object_ptr<Ui::RpWidget>(container),
						QMargins());
					row->resize(row->width(), style::ConvertScale(58));
					row->setCursor(style::cur_pointer);
					const auto rs = row->lifetime().make_state<RowState>();
					if (totalShown <= 25) {
						rs->userpic = peer->createUserpicView();
					}

					base::install_event_filter(row, [=](not_null<QEvent*> e) {
						if (e->type() == QEvent::Enter) {
							rs->hovered = true;
							row->update();
						} else if (e->type() == QEvent::Leave) {
							rs->hovered = false;
							row->update();
						} else if (e->type() == QEvent::MouseButtonRelease) {
							const auto me = static_cast<QMouseEvent*>(e.get());
							if (me->button() == Qt::LeftButton) {
								if (maxSelect == 1) {
									crl::on_main([=] {
										if (onApplied) {
											onApplied({ peer });
										}
										if (const auto b = weakBox.data()) {
											b->closeBox();
										}
									});
									return base::EventFilterResult::Cancel;
								}
								const auto idx = isSelected(peer);
								if (idx >= 0) {
									state->selected.erase(state->selected.begin() + idx);
								} else {
									if (int(state->selected.size()) >= maxSelect) {
										controller->showToast(Tr::Get(
											QString::fromUtf8("Максимум %1 каналов и чатов").arg(maxSelect),
											u"Maximum %1 channels and chats"_q.arg(maxSelect)));
										return base::EventFilterResult::Cancel;
									}
									state->selected.push_back(peer);
								}
								updateCount();
								row->update();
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
						if (rs->hovered) {
							p.fillRect(0, 0, w, h, st::windowBgOver);
						}
						const auto padL = st::boxRowPadding.left();
						const auto padR = st::boxRowPadding.right();
						const auto avSize = style::ConvertScale(40);
						const auto avY = (h - avSize) / 2;
						peer->paintUserpic(p, rs->userpic, padL, avY, avSize);

						const auto checkSize = (maxSelect > 1) ? style::ConvertScale(22) : 0;
						const auto textLeft = padL + avSize + style::ConvertScale(12);
						const auto textRight = w - padR - (checkSize > 0 ? checkSize + style::ConvertScale(12) : 0);
						const auto textW = std::max(40, textRight - textLeft);

						const auto titleFont = st::semiboldFont;
						const auto subFont = st::normalFont;
						const auto totalH = titleFont->height + subFont->height + 2;
						const auto topY = (h - totalH) / 2;

						p.setFont(titleFont);
						p.setPen(st::windowFg);
						p.drawText(
							textLeft,
							topY + titleFont->ascent,
							titleFont->elided(name, textW));

						auto sub = peer->isBroadcast()
							? Tr::Get(QString::fromUtf8("Канал"), u"Channel"_q)
							: Tr::Get(QString::fromUtf8("Группа"), u"Group"_q);
						if (!uname.isEmpty()) {
							sub += u" @"_q + uname;
						}
						if (members > 0) {
							sub += u" ("_q + FormatCountSpaced(members) + ')';
						}
						p.setFont(subFont);
						p.setPen(st::windowSubTextFg);
						p.drawText(
							textLeft,
							topY + titleFont->height + 2 + subFont->ascent,
							subFont->elided(sub, textW));

						if (maxSelect > 1) {
							const auto selected = (isSelected(peer) >= 0);
							const auto cx = w - padR - checkSize;
							const auto cy = (h - checkSize) / 2;
							const auto cRect = QRect(cx, cy, checkSize, checkSize);
							if (selected) {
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
						}
					}, row->lifetime());
				}
				return true;
			};

			const auto hasChannels = addPeerGroup(
				Tr::Get(QString::fromUtf8("Каналы"), u"Channels"_q),
				state->channels,
				!channelsOnly);
			if (!channelsOnly) {
				if (hasChannels && !state->groups.empty()) {
					Ui::AddSkip(container, 4);
					Ui::AddDivider(container);
					Ui::AddSkip(container, 4);
				}
				addPeerGroup(
					Tr::Get(QString::fromUtf8("Группы"), u"Groups"_q),
					state->groups,
					true);
			}

			if (totalShown == 0) {
				container->add(
					object_ptr<Ui::FlatLabel>(
						container,
						Tr::Value(
							QString::fromUtf8("Ничего не найдено."),
							u"Nothing found."_q),
						st::boxDividerLabel),
					style::margins(
						st::boxRowPadding.left(),
						16,
						st::boxRowPadding.right(),
						16));
			}
			container->resizeToWidth(box->width());
		};

		searchField->changes() | rpl::on_next([=] {
			rebuild();
		}, box->lifetime());
		rebuild();

		if (maxSelect > 1) {
			box->addButton(tr::lng_settings_save(), [=] {
				if (onApplied) {
					onApplied(state->selected);
				}
				box->closeBox();
			});
			box->addButton(tr::lng_cancel(), [=] {
				box->closeBox();
			});
		} else {
			box->addButton(tr::lng_cancel(), [=] {
				box->closeBox();
			});
		}
	}));
}

[[nodiscard]] QImage ReadCrispDocumentThumb(
		const std::shared_ptr<Data::DocumentMedia> &mv,
		bool allowInlineFallback) {
	if (!mv) {
		return QImage();
	}
	mv->goodThumbnailWanted();
	if (const auto gt = mv->goodThumbnail()) {
		return gt->pix().toImage();
	}
	if (const auto t = mv->thumbnail()) {
		return t->pix().toImage();
	}
	if (allowInlineFallback) {
		if (const auto it = mv->thumbnailInline()) {
			return it->pix().toImage();
		}
	}
	return QImage();
}

struct VideoMatchResult {
	not_null<PeerData*> peer;
	MsgId msgId = 0;
	int64 dateUnix = 0;
	QSize dimensions;
	crl::time durationMs = 0;
	int visualScore = -1;
	bool exactSizeMatch = false;
	QImage thumb;
	std::shared_ptr<Data::DocumentMedia> mediaView;
};

struct PendingVisualCandidate {
	not_null<PeerData*> peer;
	not_null<DocumentData*> doc;
	FullMsgId fullId;
	std::shared_ptr<Data::DocumentMedia> mediaView;
	int64 dateUnix = 0;
	QSize dimensions;
	crl::time durationMs = 0;
	bool exactResolution = false;
	crl::time queuedAt = 0;
};

struct VideoSearchSession;

void OpenVideoSearchResultsBox(
	not_null<Window::SessionController*> controller,
	const std::shared_ptr<VideoSearchSession> &sessionState);

struct ActiveVideoSearchHolder {
	std::shared_ptr<VideoSearchSession> session;
};

ActiveVideoSearchHolder &ActiveVideoSearch();
void DestroyVideoSearchFloatingPill();
void SyncVideoSearchFloatingPill(
	const std::shared_ptr<VideoSearchSession> &sessionState);

struct VideoSearchSession : std::enable_shared_from_this<VideoSearchSession> {
	VideoSearchSession(
		not_null<Window::SessionController*> ctrl,
		ReferenceVideoInfo refInfo,
		std::vector<not_null<PeerData*>> targetPeers,
		int32 minTs,
		int32 maxTs,
		bool allowDiffRes)
	: session(&ctrl->session())
	, accountId(ctrl->session().userId().bare)
	, accountName(ctrl->session().user()->rawName().trimmed())
	, api(&ctrl->session().mtp())
	, ref(std::move(refInfo))
	, peers(std::move(targetPeers))
	, minDate(minTs)
	, maxDate(maxTs)
	, allowDifferentResolution(allowDiffRes) {
		session->downloaderTaskFinished(
		) | rpl::on_next([=] {
			processPendingVisual();
			if (onThumbUpdated) {
				onThumbUpdated();
			}
		}, sessionLifetime);

		nextTimer.setCallback([=] {
			stepSearch();
		});
		visualTimer.setCallback([=] {
			processPendingVisual();
		});
	}

	~VideoSearchSession() {
		stopAll();
	}

	void stopAll() {
		cancelled = true;
		running = false;
		nextTimer.cancel();
		visualTimer.cancel();
		if (activeReqId) {
			api.request(std::exchange(activeReqId, 0)).cancel();
		}
		pendingVisual.clear();
		sessionLifetime.destroy();
	}

	void stopByUser() {
		cancelled = true;
		running = false;
		nextTimer.cancel();
		visualTimer.cancel();
		if (activeReqId) {
			api.request(std::exchange(activeReqId, 0)).cancel();
		}
		pendingVisual.clear();
		notifyStatus();
		if (results.empty() && onResultsChanged) {
			onResultsChanged();
		}
	}

	void skipCurrentPeer() {
		if (cancelled || !running || currentPeerIdx >= int(peers.size())) {
			return;
		}
		nextTimer.cancel();
		if (activeReqId) {
			api.request(std::exchange(activeReqId, 0)).cancel();
		}
		++currentPeerIdx;
		currentFilterPass = 0;
		peerStartOffsetResolved = false;
		peerStartOffsetId = 0;
		offsetId = 0;
		if (currentPeerIdx >= int(peers.size())) {
			running = false;
			notifyStatus();
			if (pendingVisual.empty() && results.empty() && onResultsChanged) {
				onResultsChanged();
			}
			return;
		}
		notifyStatus();
		stepSearch();
	}

	void start() {
		const auto weakSelf = std::weak_ptr<VideoSearchSession>(shared_from_this());
		session->lifetime().add([weakSelf] {
			if (const auto self = weakSelf.lock()) {
				self->minimized = false;
				self->stopAll();
				DestroyVideoSearchFloatingPill();
				if (ActiveVideoSearch().session == self) {
					ActiveVideoSearch().session.reset();
				}
			}
		});
		stepSearch();
	}

	[[nodiscard]] QString statusText() const {
		QString line1;
		if (cancelled) {
			line1 = Tr::Get(
				QString::fromUtf8("Поиск остановлен"),
				u"Search stopped"_q);
		} else if (!running && pendingVisual.empty()) {
			line1 = Tr::Get(
				QString::fromUtf8("Поиск завершён"),
				u"Search finished"_q);
		} else if (currentPeerIdx < int(peers.size())) {
			line1 = Tr::Get(
				QString::fromUtf8("Поиск: %1 (%2/%3)")
					.arg(peers[currentPeerIdx]->rawName())
					.arg(currentPeerIdx + 1)
					.arg(peers.size()),
				u"Searching: %1 (%2/%3)"_q
					.arg(peers[currentPeerIdx]->rawName())
					.arg(currentPeerIdx + 1)
					.arg(peers.size()));
		} else {
			line1 = Tr::Get(
				QString::fromUtf8("Проверка кадров (%1)...")
					.arg(pendingVisual.size()),
				u"Verifying frames (%1)..."_q
					.arg(pendingVisual.size()));
		}
		const auto line2 = Tr::Get(
			QString::fromUtf8("Проверено видео: %1   Найдено: %2")
				.arg(scannedVideos)
				.arg(results.size()),
			u"Checked videos: %1   Found: %2"_q
				.arg(scannedVideos)
				.arg(results.size()));
		return line1 + '\n' + line2;
	}

	void notifyStatus() {
		if (onStatusChanged) {
			onStatusChanged();
		}
		if (minimized) {
			SyncVideoSearchFloatingPill(shared_from_this());
		}
	}

	void addMatch(VideoMatchResult match) {
		const auto key = (match.peer->id.value << 24) ^ uint64(match.msgId.bare);
		if (seenKeys.contains(key)) {
			return;
		}
		seenKeys.insert(key);
		results.push_back(std::move(match));
		notifyStatus();
		if (onResultsChanged) {
			onResultsChanged();
		}
	}

	void processPendingVisual() {
		if (pendingVisual.empty()) {
			return;
		}
		const auto now = crl::now();
		bool changed = false;
		std::vector<VideoMatchResult> readyMatches;
		for (auto it = pendingVisual.begin(); it != pendingVisual.end(); ) {
			const auto &cand = *it;
			const auto mv = cand.mediaView;
			const auto fullThumb = mv ? mv->thumbnail() : nullptr;
			const auto inlineThumb = mv ? mv->thumbnailInline() : nullptr;
			const auto timedOut = (now - cand.queuedAt > 8000);
			if (!fullThumb && !timedOut) {
				++it;
				continue;
			}
			const auto chosenThumb = fullThumb ? fullThumb : inlineThumb;
			QImage thumbImg;
			int score = -1;
			if (chosenThumb) {
				thumbImg = chosenThumb->pix().toImage();
				const auto fp = ComputeFingerprint(thumbImg);
				score = BestFingerprintSimilarity(ref.fingerprints, fp);
			}
			const auto minScore = cand.exactResolution ? 74 : 76;
			if (score >= minScore) {
				if (mv) {
					mv->goodThumbnailWanted();
				}
				readyMatches.push_back(VideoMatchResult{
					.peer = cand.peer,
					.msgId = cand.fullId.msg,
					.dateUnix = cand.dateUnix,
					.dimensions = cand.dimensions,
					.durationMs = cand.durationMs,
					.visualScore = score,
					.exactSizeMatch = false,
					.thumb = fullThumb ? thumbImg : QImage(),
					.mediaView = cand.mediaView,
				});
			}
			it = pendingVisual.erase(it);
			changed = true;
		}
		for (auto &m : readyMatches) {
			addMatch(std::move(m));
		}
		if (changed) {
			notifyStatus();
			if (!running && pendingVisual.empty() && results.empty() && onResultsChanged) {
				onResultsChanged();
			}
		}
		if (!pendingVisual.empty() && !cancelled) {
			visualTimer.callOnce(350);
		}
	}

	void advancePassOrPeer() {
		const auto maxPasses = ref.hasAudio ? 2 : 3;
		++currentFilterPass;
		if (currentFilterPass < maxPasses) {
			offsetId = peerStartOffsetId;
		} else {
			++currentPeerIdx;
			currentFilterPass = 0;
			peerStartOffsetResolved = false;
			peerStartOffsetId = 0;
			offsetId = 0;
		}
	}

	void stepSearch() {
		if (cancelled || !running) {
			return;
		}
		if (currentPeerIdx >= int(peers.size())) {
			running = false;
			notifyStatus();
			if (pendingVisual.empty() && results.empty() && onResultsChanged) {
				onResultsChanged();
			}
			return;
		}
		const auto peer = peers[currentPeerIdx];
		notifyStatus();

		const auto weakSelf = std::weak_ptr<VideoSearchSession>(shared_from_this());

		if (!peerStartOffsetResolved) {
			peerStartOffsetResolved = true;
			if (maxDate > 0) {
				activeReqId = api.request(MTPmessages_GetHistory(
					peer->input(),
					MTP_int(0),
					MTP_int(maxDate + 1),
					MTP_int(0),
					MTP_int(1),
					MTP_int(0),
					MTP_int(0),
					MTP_long(0)
				)).done([weakSelf](const MTPmessages_Messages &result) {
					const auto self = weakSelf.lock();
					if (!self) {
						return;
					}
					self->activeReqId = 0;
					if (self->cancelled) {
						return;
					}
					const QVector<MTPMessage> *messages = nullptr;
					switch (result.type()) {
					case mtpc_messages_messages:
						messages = &result.c_messages_messages().vmessages().v;
						break;
					case mtpc_messages_messagesSlice:
						messages = &result.c_messages_messagesSlice().vmessages().v;
						break;
					case mtpc_messages_channelMessages:
						messages = &result.c_messages_channelMessages().vmessages().v;
						break;
					default:
						break;
					}
					MsgId resolvedId = 0;
					if (messages && !messages->isEmpty()) {
						messages->front().match([&](const MTPDmessage &d) {
							resolvedId = MsgId(d.vid().v);
						}, [&](const MTPDmessageService &d) {
							resolvedId = MsgId(d.vid().v);
						}, [&](const MTPDmessageEmpty &) {
						});
					}
					if (resolvedId > 0) {
						self->peerStartOffsetId = MsgId(resolvedId.bare + 10);
						self->offsetId = self->peerStartOffsetId;
						self->nextTimer.callOnce(kRequestDelayMs);
					} else {
						++self->currentPeerIdx;
						self->currentFilterPass = 0;
						self->peerStartOffsetResolved = false;
						self->peerStartOffsetId = 0;
						self->offsetId = 0;
						self->notifyStatus();
						self->nextTimer.callOnce(kRequestDelayMs);
					}
				}).fail([weakSelf] {
					const auto self = weakSelf.lock();
					if (!self) {
						return;
					}
					self->activeReqId = 0;
					if (self->cancelled) {
						return;
					}
					self->peerStartOffsetId = 0;
					self->offsetId = 0;
					self->nextTimer.callOnce(kRequestDelayMs);
				}).send();
				return;
			}
		}

		const auto filter = (currentFilterPass == 0)
			? MTP_inputMessagesFilterVideo()
			: (currentFilterPass == 1)
			? MTP_inputMessagesFilterDocument()
			: MTP_inputMessagesFilterGif();

		const auto mtpOffsetId = int(std::clamp(
			offsetId.bare,
			int64(0),
			int64(0x3FFFFFFF)));
		activeReqId = api.request(MTPmessages_Search(
			MTP_flags(0),
			peer->input(),
			MTP_string(QString()),
			MTP_inputPeerEmpty(),
			MTPInputPeer(),
			MTPVector<MTPReaction>(),
			MTP_int(0),
			filter,
			MTP_int(0),
			MTP_int(0),
			MTP_int(mtpOffsetId),
			MTP_int(0),
			MTP_int(kVideoSearchPageLimit),
			MTP_int(0),
			MTP_int(0),
			MTP_long(0)
		)).done([weakSelf, peer](const MTPmessages_Messages &result) {
			const auto self = weakSelf.lock();
			if (!self) {
				return;
			}
			self->activeReqId = 0;
			if (self->cancelled) {
				return;
			}
			const QVector<MTPMessage> *messages = nullptr;
			bool passExhausted = false;
			switch (result.type()) {
			case mtpc_messages_messages: {
				const auto &d = result.c_messages_messages();
				self->session->data().processUsers(d.vusers());
				self->session->data().processChats(d.vchats());
				peer->processTopics(d.vtopics());
				messages = &d.vmessages().v;
				passExhausted = true;
			} break;
			case mtpc_messages_messagesSlice: {
				const auto &d = result.c_messages_messagesSlice();
				self->session->data().processUsers(d.vusers());
				self->session->data().processChats(d.vchats());
				peer->processTopics(d.vtopics());
				messages = &d.vmessages().v;
			} break;
			case mtpc_messages_channelMessages: {
				const auto &d = result.c_messages_channelMessages();
				self->session->data().processUsers(d.vusers());
				self->session->data().processChats(d.vchats());
				peer->processTopics(d.vtopics());
				messages = &d.vmessages().v;
			} break;
			case mtpc_messages_messagesNotModified:
				passExhausted = true;
				break;
			}

			auto minId = self->offsetId;
			const auto refDurSec = int(std::lround(self->ref.durationMs / 1000.0));
			const auto refW = self->ref.dimensions.width();
			const auto refH = self->ref.dimensions.height();
			const auto refAspect = (refH > 0) ? (double(refW) / double(refH)) : 1.0;
			const auto useVisual = !self->ref.fingerprints.empty();

			if (!messages || messages->isEmpty()) {
				passExhausted = true;
			} else {
				for (const auto &msg : *messages) {
					const auto item = self->session->data().addNewMessage(
						msg,
						MessageFlags(),
						NewMessageType::Existing);
					if (!item) {
						continue;
					}
					if (!minId || item->id < minId) {
						minId = item->id;
					}
					const auto ts = int64(item->date());
					if (self->minDate > 0 && ts < int64(self->minDate)) {
						passExhausted = true;
						continue;
					}
					if (self->maxDate > 0 && ts > int64(self->maxDate)) {
						continue;
					}
					const auto scanKey = (peer->id.value << 24) ^ uint64(item->id.bare);
					if (self->scannedKeys.contains(scanKey)) {
						continue;
					}
					const auto media = item->media();
					const auto doc = media ? media->document() : nullptr;
					if (!doc) {
						continue;
					}
					const auto fname = doc->filename().toLower();
					const auto isVideoDoc = doc->isVideoFile()
						|| doc->isAnimation()
						|| doc->mimeString().startsWith(u"video/"_q, Qt::CaseInsensitive)
						|| fname.endsWith(u".mp4"_q)
						|| fname.endsWith(u".mov"_q)
						|| fname.endsWith(u".mkv"_q)
						|| fname.endsWith(u".webm"_q)
						|| fname.endsWith(u".avi"_q)
						|| fname.endsWith(u".m4v"_q);
					if (!isVideoDoc) {
						continue;
					}
					self->scannedKeys.insert(scanKey);
					++self->scannedVideos;

					const auto docDurMs = doc->duration();
					const auto docDims = doc->dimensions;
					const auto exactSize = (self->ref.fileSize > 10240)
						&& (doc->size == self->ref.fileSize);

					if (exactSize) {
						auto mv = doc->createMediaView();
						QImage crispThumb;
						if (mv) {
							mv->goodThumbnailWanted();
							if (!mv->thumbnail() && doc->hasThumbnail()) {
								mv->thumbnailWanted(Data::FileOrigin(item->fullId()));
							}
							crispThumb = ReadCrispDocumentThumb(mv, false);
						}
						self->addMatch(VideoMatchResult{
							.peer = peer,
							.msgId = item->id,
							.dateUnix = ts,
							.dimensions = docDims.isEmpty() ? self->ref.dimensions : docDims,
							.durationMs = (docDurMs > 0) ? docDurMs : self->ref.durationMs,
							.visualScore = 100,
							.exactSizeMatch = true,
							.thumb = crispThumb,
							.mediaView = std::move(mv),
						});
						continue;
					}

					if (docDurMs > 0) {
						const auto docDurSec = int(std::lround(docDurMs / 1000.0));
						const auto durMatch = (std::abs(docDurSec - refDurSec) <= 1)
							|| (std::abs(docDurMs - self->ref.durationMs) <= 1500);
						if (!durMatch) {
							continue;
						}
					} else if (!self->allowDifferentResolution || !doc->hasThumbnail()) {
						continue;
					}

					const auto exactRes = !docDims.isEmpty()
						&& ((docDims.width() == refW && docDims.height() == refH)
							|| (docDims.width() == refH && docDims.height() == refW));
					if (!exactRes) {
						if (!self->allowDifferentResolution || !useVisual) {
							continue;
						}
						if (!docDims.isEmpty()) {
							const auto docAspect = double(docDims.width()) / double(std::max(1, docDims.height()));
							const auto invAspect = double(docDims.height()) / double(std::max(1, docDims.width()));
							const auto diff1 = std::abs(docAspect - refAspect) / std::max(0.1, refAspect);
							const auto diff2 = std::abs(invAspect - refAspect) / std::max(0.1, refAspect);
							if (std::min(diff1, diff2) > 0.25) {
								continue;
							}
						}
					}

					if (!useVisual) {
						auto mv = doc->createMediaView();
						QImage crispThumb;
						if (mv) {
							if (const auto t = mv->thumbnail()) {
								crispThumb = t->pix().toImage();
							} else if (doc->hasThumbnail()) {
								mv->thumbnailWanted(Data::FileOrigin(item->fullId()));
							}
							mv->goodThumbnailWanted();
						}
						self->addMatch(VideoMatchResult{
							.peer = peer,
							.msgId = item->id,
							.dateUnix = ts,
							.dimensions = docDims,
							.durationMs = (docDurMs > 0) ? docDurMs : self->ref.durationMs,
							.visualScore = -1,
							.exactSizeMatch = false,
							.thumb = crispThumb,
							.mediaView = std::move(mv),
						});
						continue;
					}

					auto mv = doc->createMediaView();
					if (mv && mv->thumbnail()) {
						const auto img = mv->thumbnail()->pix().toImage();
						const auto fp = ComputeFingerprint(img);
						const auto score = BestFingerprintSimilarity(self->ref.fingerprints, fp);
						const auto minScore = exactRes ? 74 : 76;
						if (score >= minScore) {
							mv->goodThumbnailWanted();
							self->addMatch(VideoMatchResult{
								.peer = peer,
								.msgId = item->id,
								.dateUnix = ts,
								.dimensions = docDims,
								.durationMs = (docDurMs > 0) ? docDurMs : self->ref.durationMs,
								.visualScore = score,
								.exactSizeMatch = false,
								.thumb = img,
								.mediaView = std::move(mv),
							});
						}
					} else if (mv && doc->hasThumbnail()) {
						mv->thumbnailWanted(Data::FileOrigin(item->fullId()));
						self->pendingVisual.push_back(PendingVisualCandidate{
							.peer = peer,
							.doc = doc,
							.fullId = item->fullId(),
							.mediaView = std::move(mv),
							.dateUnix = ts,
							.dimensions = docDims,
							.durationMs = (docDurMs > 0) ? docDurMs : self->ref.durationMs,
							.exactResolution = exactRes,
							.queuedAt = crl::now(),
						});
						if (!self->visualTimer.isActive()) {
							self->visualTimer.callOnce(350);
						}
					}
				}
				if (minId == self->offsetId || int(messages->size()) < kVideoSearchPageLimit) {
					passExhausted = true;
				} else {
					self->offsetId = minId;
				}
			}

			if (passExhausted) {
				self->advancePassOrPeer();
			}
			self->notifyStatus();
			self->nextTimer.callOnce(kRequestDelayMs);
		}).fail([weakSelf](const MTP::Error &error) {
			const auto self = weakSelf.lock();
			if (!self) {
				return;
			}
			self->activeReqId = 0;
			if (self->cancelled) {
				return;
			}
			const auto errType = error.type();
			if (errType.startsWith(u"FLOOD_WAIT_"_q)) {
				bool ok = false;
				const auto waitSec = errType.mid(11).toInt(&ok);
				if (ok && waitSec > 0 && waitSec <= 60) {
					self->notifyStatus();
					self->nextTimer.callOnce((waitSec + 1) * 1000);
					return;
				}
			}
			self->advancePassOrPeer();
			self->notifyStatus();
			self->nextTimer.callOnce(kRequestDelayMs);
		}).send();
	}

	not_null<Main::Session*> session;
	uint64 accountId = 0;
	QString accountName;
	MTP::Sender api;
	mtpRequestId activeReqId = 0;
	ReferenceVideoInfo ref;
	std::vector<not_null<PeerData*>> peers;
	int32 minDate = 0;
	int32 maxDate = 0;
	bool allowDifferentResolution = false;
	int currentPeerIdx = 0;
	int currentFilterPass = 0;
	bool peerStartOffsetResolved = false;
	MsgId peerStartOffsetId = 0;
	MsgId offsetId = 0;
	int scannedVideos = 0;
	bool running = true;
	bool cancelled = false;
	bool minimized = false;
	std::vector<VideoMatchResult> results;
	QSet<uint64> seenKeys;
	QSet<uint64> scannedKeys;
	std::vector<PendingVisualCandidate> pendingVisual;
	base::Timer nextTimer;
	base::Timer visualTimer;
	rpl::lifetime sessionLifetime;

	Fn<void()> onStatusChanged;
	Fn<void()> onResultsChanged;
	Fn<void()> onThumbUpdated;
};

ActiveVideoSearchHolder &ActiveVideoSearch() {
	static ActiveVideoSearchHolder holder;
	static bool quitHooked = false;
	if (!quitHooked) {
		quitHooked = true;
		if (const auto app = QCoreApplication::instance()) {
			QObject::connect(app, &QCoreApplication::aboutToQuit, [] {
				DestroyVideoSearchFloatingPill();
				if (ActiveVideoSearch().session) {
					ActiveVideoSearch().session->stopAll();
					ActiveVideoSearch().session.reset();
				}
			});
		}
	}
	return holder;
}

void DestroyVideoSearchFloatingPill() {
	RemoveBgTaskPill(u"video"_q);
}

void SyncVideoSearchFloatingPill(
		const std::shared_ptr<VideoSearchSession> &sessionState) {
	if (!sessionState || !sessionState->minimized) {
		DestroyVideoSearchFloatingPill();
		return;
	}
	const auto found = int(sessionState->results.size());
	const auto isRunning = sessionState->running || !sessionState->pendingVisual.empty();
	const auto weakSession = std::weak_ptr<VideoSearchSession>(sessionState);
	UpsertBgTaskPill({
		.key = u"video"_q,
		.accountId = sessionState->accountId,
		.accountName = sessionState->accountName,
		.title = isRunning
			? Tr::Get(QString::fromUtf8("Поиск видео"), u"Video search"_q)
			: Tr::Get(QString::fromUtf8("Результаты поиска"), u"Search results"_q),
		.subtitle = isRunning
			? Tr::Get(QString::fromUtf8("Найдено: %1...").arg(found), u"Found: %1..."_q.arg(found))
			: Tr::Get(QString::fromUtf8("Найдено: %1").arg(found), u"Found: %1"_q.arg(found)),
		.preview = sessionState->ref.preview,
		.icon = &st::infoIconMediaVideo,
		.running = isRunning,
		.hasMatches = (found > 0),
		.onReopen = [weakSession](not_null<Window::SessionController*> ctrl) {
			if (const auto s = weakSession.lock()) {
				s->minimized = false;
				OpenVideoSearchResultsBox(ctrl, s);
			}
		},
		.onDismiss = [weakSession] {
			if (const auto s = weakSession.lock()) {
				s->minimized = false;
				s->stopAll();
				if (ActiveVideoSearch().session == s) {
					ActiveVideoSearch().session.reset();
				}
			}
		},
	});
}

void OpenVideoSearchResultsBox(
		not_null<Window::SessionController*> controller,
		const std::shared_ptr<VideoSearchSession> &state) {
	state->minimized = false;
	DestroyVideoSearchFloatingPill();

	controller->show(Box([=](not_null<Ui::GenericBox*> box) {
		box->setWidth(style::ConvertScale(640));
		box->setMaxHeight(style::ConvertScale(680));
		box->setTitle(Tr::Value(
			QString::fromUtf8("Результаты поиска"),
			u"Search Results"_q));

		const auto weakBox = QPointer<Ui::GenericBox>(box.get());
		const auto weakController = base::make_weak(controller);

		const auto statusLabel = box->addRow(
			object_ptr<Ui::FlatLabel>(
				box,
				rpl::single(state->statusText()),
				st::boxLabel),
			style::margins(
				st::boxRowPadding.left(),
				style::ConvertScale(4),
				st::boxRowPadding.right(),
				style::ConvertScale(6)));
		const auto weakStatus = QPointer<Ui::FlatLabel>(statusLabel);

		const auto refSummary = Tr::Get(
			QString::fromUtf8("Поиск по файлу: %1 (%2x%3, %4)")
				.arg(state->ref.fileName)
				.arg(state->ref.dimensions.width())
				.arg(state->ref.dimensions.height())
				.arg(FormatDurationMs(state->ref.durationMs)),
			u"Searching for file: %1 (%2x%3, %4)"_q
				.arg(state->ref.fileName)
				.arg(state->ref.dimensions.width())
				.arg(state->ref.dimensions.height())
				.arg(FormatDurationMs(state->ref.durationMs)));
		box->addRow(
			object_ptr<Ui::FlatLabel>(
				box,
				rpl::single(refSummary),
				st::boxDividerLabel),
			style::margins(
				st::boxRowPadding.left(),
				0,
				st::boxRowPadding.right(),
				style::ConvertScale(14)));

		const auto resultsContainer = box->addRow(
			object_ptr<Ui::VerticalLayout>(box),
			QMargins());
		const auto weakResults = QPointer<Ui::VerticalLayout>(resultsContainer);
		SubscribeUserpicRepaint(state->session, resultsContainer, box->lifetime());

		const auto leftStripPtr = std::make_shared<QPointer<LeftButtonsStrip>>();
		const auto stopBtnPtr = std::make_shared<QPointer<Ui::RoundButton>>();
		const auto skipBtnPtr = std::make_shared<QPointer<Ui::RoundButton>>();

		const auto syncLeftButtonsLayout = [=] {
			const auto strip = leftStripPtr->data();
			const auto sb = stopBtnPtr->data();
			const auto sk = skipBtnPtr->data();
			if (!strip || !sb || !sk) {
				return;
			}
			const auto showStop = state->running || !state->pendingVisual.empty();
			const auto showSkip = state->running && (state->currentPeerIdx < int(state->peers.size()));
			sb->setVisible(showStop);
			sk->setVisible(showSkip);
			if (!showStop && !showSkip) {
				strip->hide();
				return;
			}
			strip->show();
			const auto gap = style::ConvertScale(8);
			auto totalW = 0;
			auto maxH = 0;
			if (showStop) {
				sb->moveToLeft(0, 0);
				totalW += sb->width();
				maxH = std::max(maxH, sb->height());
			}
			if (showSkip) {
				if (totalW > 0) {
					totalW += gap;
				}
				sk->moveToLeft(totalW, 0);
				totalW += sk->width();
				maxH = std::max(maxH, sk->height());
			}
			strip->resize(totalW, maxH);
		};

		const auto refreshStatusUi = [=] {
			if (const auto lbl = weakStatus.data()) {
				lbl->setText(state->statusText());
			}
			syncLeftButtonsLayout();
		};

		const auto userpics = std::make_shared<QHash<quint64, Ui::PeerUserpicView>>();
		const auto rebuildResults = [=] {
			const auto container = weakResults.data();
			if (!container) {
				return;
			}
			const auto b = weakBox.data();
			const auto savedScroll = b ? b->scrollTop() : 0;
			container->setUpdatesEnabled(false);
			container->clear();
			if (state->results.empty()) {
				container->add(
					object_ptr<Ui::FlatLabel>(
						container,
						(state->running || !state->pendingVisual.empty())
							? Tr::Value(
								QString::fromUtf8("Идёт поиск совпадений..."),
								u"Searching for matches..."_q)
							: Tr::Value(
								QString::fromUtf8("Совпадений не найдено."),
								u"No matches found."_q),
						st::boxDividerLabel),
					style::margins(
						st::boxRowPadding.left(),
						16,
						st::boxRowPadding.right(),
						16));
				if (b) {
					container->resizeToWidth(b->width());
				}
				container->setUpdatesEnabled(true);
				return;
			}

			struct PeerGroup {
				not_null<PeerData*> peer;
				QString title;
				std::vector<const VideoMatchResult*> items;
			};
			QHash<quint64, int> groupIdxByPeer;
			std::vector<PeerGroup> groups;
			for (const auto &res : state->results) {
				const auto key = res.peer->id.value;
				auto it = groupIdxByPeer.constFind(key);
				if (it == groupIdxByPeer.constEnd()) {
					groupIdxByPeer.insert(key, int(groups.size()));
					groups.push_back({
						.peer = res.peer,
						.title = res.peer->rawName().trimmed(),
					});
					groups.back().items.push_back(&res);
				} else {
					groups[it.value()].items.push_back(&res);
				}
			}
			std::sort(groups.begin(), groups.end(), [](const PeerGroup &a, const PeerGroup &b) {
				return QString::localeAwareCompare(a.title.toLower(), b.title.toLower()) < 0;
			});

			for (auto &group : groups) {
				Ui::AddDivider(container);
				const auto header = container->add(
					object_ptr<Ui::RpWidget>(container),
					QMargins());
				header->resize(header->width(), style::ConvertScale(52));
				const auto gPeer = group.peer;
				const auto gPeerKey = gPeer->id.value;
				if (!userpics->contains(gPeerKey)) {
					userpics->insert(gPeerKey, gPeer->createUserpicView());
				}
				const auto gTitle = group.title;
				const auto gCount = int(group.items.size());

				header->paintRequest() | rpl::on_next([=] {
					auto p = QPainter(header);
					auto hq = PainterHighQualityEnabler(p);
					const auto w = header->width();
					const auto h = header->height();
					const auto padL = st::boxRowPadding.left();
					const auto padR = st::boxRowPadding.right();
					const auto avSize = style::ConvertScale(36);
					auto &uv = (*userpics)[gPeerKey];
					gPeer->paintUserpic(p, uv, padL, (h - avSize) / 2, avSize);

					const auto countText = Tr::Get(
						QString::fromUtf8("Найдено: %1").arg(gCount),
						u"Found: %1"_q.arg(gCount));
					const auto badgeFont = st::normalFont;
					const auto badgeW = badgeFont->width(countText);
					p.setFont(badgeFont);
					p.setPen(st::windowSubTextFg);
					p.drawText(
						w - padR - badgeW,
						(h - badgeFont->height) / 2 + badgeFont->ascent,
						countText);

					const auto titleLeft = padL + avSize + style::ConvertScale(10);
					const auto titleW = std::max(40, w - padR - badgeW - titleLeft - style::ConvertScale(10));
					const auto titleFont = st::semiboldFont;
					p.setFont(titleFont);
					p.setPen(st::windowFg);
					p.drawText(
						titleLeft,
						(h - titleFont->height) / 2 + titleFont->ascent,
						titleFont->elided(gTitle, titleW));
				}, header->lifetime());

				std::map<int, std::vector<const VideoMatchResult*>, std::greater<int>> byMonth;
				for (const auto *item : group.items) {
					byMonth[MonthSortKey(item->dateUnix)].push_back(item);
				}

				for (auto &[monthKey, monthItems] : byMonth) {
					Q_UNUSED(monthKey);
					std::sort(monthItems.begin(), monthItems.end(), [](const VideoMatchResult *a, const VideoMatchResult *b) {
						return a->dateUnix > b->dateUnix;
					});

					const auto monthTitle = FormatMonthYear(monthItems.front()->dateUnix);
					container->add(
						object_ptr<Ui::FlatLabel>(
							container,
							rpl::single(monthTitle),
							st::boxDividerLabel),
						style::margins(
							st::boxRowPadding.left(),
							4,
							st::boxRowPadding.right(),
							4));

					for (const auto *item : monthItems) {
						const auto rowPeer = item->peer;
						const auto rowMsgId = item->msgId;
						const auto rowThumb = item->thumb;
						const auto rowMv = item->mediaView;
						const auto dateText = FormatDateTimeShort(item->dateUnix);
						const auto durText = Tr::Get(
							QString::fromUtf8("Длительность: "),
							u"Duration: "_q)
							+ FormatDurationMs(item->durationMs);

						QString matchText;
						bool strongMatch = false;
						if (item->exactSizeMatch) {
							matchText = Tr::Get(
								QString::fromUtf8("Точное совпадение (100%)"),
								u"Exact match (100%)"_q);
							strongMatch = true;
						} else if (item->visualScore >= 0) {
							matchText = Tr::Get(
								QString::fromUtf8("Совпадение кадра: %1%").arg(item->visualScore),
								u"Frame match: %1%"_q.arg(item->visualScore));
							strongMatch = (item->visualScore >= 76);
						} else {
							matchText = Tr::Get(
								QString::fromUtf8("Совпадение по метаданным"),
								u"Metadata match"_q);
						}

						const auto card = container->add(
							object_ptr<Ui::RpWidget>(container),
							style::margins(
								st::boxRowPadding.left(),
								3,
								st::boxRowPadding.right(),
								3));
						card->resize(card->width(), style::ConvertScale(70));

						const auto viewBtn = Ui::CreateChild<Ui::RoundButton>(
							card,
							Tr::Value(
								QString::fromUtf8("Посмотреть в чате"),
								u"View in chat"_q),
							st::defaultBoxButton);
						viewBtn->show();
						viewBtn->setClickedCallback([=] {
							crl::on_main(weakController, [=] {
								if (const auto strong = weakController.get()) {
									OpenPostInSeparateWindow(strong, rowPeer, rowMsgId);
								}
							});
						});

						card->sizeValue() | rpl::on_next([=](QSize sz) {
							viewBtn->moveToRight(
								style::ConvertScale(8),
								(sz.height() - viewBtn->height()) / 2,
								sz.width());
						}, card->lifetime());

						card->paintRequest() | rpl::on_next([=] {
							auto p = QPainter(card);
							auto hq = PainterHighQualityEnabler(p);
							const auto w = card->width();
							const auto h = card->height();

							QPainterPath bgPath;
							bgPath.addRoundedRect(QRect(0, 0, w, h), 8, 8);
							p.fillPath(bgPath, st::windowBgOver);

							const auto thumbW = style::ConvertScale(74);
							const auto thumbH = style::ConvertScale(54);
							const auto thumbRect = QRect(
								style::ConvertScale(8),
								(h - thumbH) / 2,
								thumbW,
								thumbH);
							p.save();
							QPainterPath tPath;
							tPath.addRoundedRect(thumbRect, 6, 6);
							p.setClipPath(tPath);
							p.fillRect(thumbRect, st::windowBgRipple);
							QImage paintThumb = ReadCrispDocumentThumb(rowMv, false);
							if (paintThumb.isNull() && !rowThumb.isNull()) {
								paintThumb = rowThumb;
							}
							if (paintThumb.isNull()) {
								paintThumb = ReadCrispDocumentThumb(rowMv, true);
							}
							if (!paintThumb.isNull()) {
								DrawCoverThumb(p, thumbRect, paintThumb);
							}
							p.restore();

							const auto textLeft = thumbRect.right() + style::ConvertScale(10);
							const auto btnX = (viewBtn->x() > textLeft)
								? viewBtn->x()
								: (w - viewBtn->width() - style::ConvertScale(8));
							const auto textRight = btnX - style::ConvertScale(8);
							const auto textW = std::max(40, textRight - textLeft);

							const auto line1Font = st::semiboldFont;
							const auto line2Font = st::normalFont;
							const auto totalH = line1Font->height + line2Font->height * 2 + 4;
							const auto topY = std::max(4, (h - totalH) / 2);

							p.setFont(line1Font);
							p.setPen(st::windowFg);
							p.drawText(
								textLeft,
								topY + line1Font->ascent,
								line1Font->elided(dateText, textW));

							p.setFont(line2Font);
							p.setPen(strongMatch ? st::windowActiveTextFg : st::windowSubTextFg);
							p.drawText(
								textLeft,
								topY + line1Font->height + 2 + line2Font->ascent,
								line2Font->elided(matchText, textW));

							p.setPen(st::windowSubTextFg);
							p.drawText(
								textLeft,
								topY + line1Font->height + line2Font->height + 4 + line2Font->ascent,
								line2Font->elided(durText, textW));
						}, card->lifetime());
					}
				}
			}

			if (b) {
				container->resizeToWidth(b->width());
				if (savedScroll > 0) {
					b->scrollToY(savedScroll);
				}
			}
			container->setUpdatesEnabled(true);
		};

		state->onStatusChanged = crl::guard(box, [=] {
			refreshStatusUi();
		});
		state->onResultsChanged = crl::guard(box, [=] {
			rebuildResults();
		});
		state->onThumbUpdated = crl::guard(box, [=] {
			RepaintChildWidgets(weakResults.data());
		});

		const auto explicitlyDismissed = std::make_shared<bool>(false);

		auto leftStrip = object_ptr<LeftButtonsStrip>(box);
		const auto rawStrip = leftStrip.data();
		*leftStripPtr = rawStrip;

		const auto stopBtn = Ui::CreateChild<Ui::RoundButton>(
			rawStrip,
			Tr::Value(QString::fromUtf8("Остановить"), u"Stop"_q),
			st::defaultBoxButton);
		stopBtn->setClickedCallback([=] {
			state->stopByUser();
			syncLeftButtonsLayout();
		});
		*stopBtnPtr = stopBtn;

		const auto skipBtn = Ui::CreateChild<Ui::RoundButton>(
			rawStrip,
			Tr::Value(
				QString::fromUtf8("Пропустить этот канал"),
				u"Skip this channel"_q),
			st::defaultBoxButton);
		skipBtn->setClickedCallback([=] {
			state->skipCurrentPeer();
			syncLeftButtonsLayout();
		});
		*skipBtnPtr = skipBtn;

		box->addLeftButton(std::move(leftStrip));
		syncLeftButtonsLayout();

		box->addButton(
			Tr::Value(QString::fromUtf8("Свернуть"), u"Minimize"_q),
			[=] {
				state->minimized = true;
				box->closeBox();
			});

		box->lifetime().add([=] {
			state->onStatusChanged = nullptr;
			state->onResultsChanged = nullptr;
			state->onThumbUpdated = nullptr;
			if (!(*explicitlyDismissed)) {
				state->minimized = true;
				crl::on_main(state->session, [=] {
					if (ActiveVideoSearch().session == state && state->minimized) {
						SyncVideoSearchFloatingPill(state);
					}
				});
			}
		});

		refreshStatusUi();
		rebuildResults();
	}));
}

struct ReactionMatchResult {
	MsgId msgId = 0;
	int64 dateUnix = 0;
	int count = 0;
	Data::ReactionId reactionId;
	QString snippet;
	bool hasMedia = false;
	std::shared_ptr<Data::PhotoMedia> photoView;
	std::shared_ptr<Data::DocumentMedia> docView;
};

[[nodiscard]] QImage ExtractPostThumb(const ReactionMatchResult &res) {
	if (res.photoView) {
		if (const auto img = res.photoView->image(Data::PhotoSize::Small)) {
			return img->pix().toImage();
		}
		if (const auto img = res.photoView->image(Data::PhotoSize::Thumbnail)) {
			return img->pix().toImage();
		}
		if (const auto img = res.photoView->image(Data::PhotoSize::Large)) {
			return img->pix().toImage();
		}
	}
	if (res.docView) {
		return ReadCrispDocumentThumb(res.docView, true);
	}
	return QImage();
}

struct ReactionSearchSession;
void SyncReactionSearchFloatingPill(const std::shared_ptr<ReactionSearchSession> &state);
void OpenReactionSearchResultsBox(
	not_null<Window::SessionController*> controller,
	const std::shared_ptr<ReactionSearchSession> &state);

struct ActiveReactionSearchHolder {
	std::shared_ptr<ReactionSearchSession> session;
};

ActiveReactionSearchHolder &ActiveReactionSearch();

struct ReactionSearchSession : std::enable_shared_from_this<ReactionSearchSession> {
	ReactionSearchSession(
		not_null<Main::Session*> s,
		not_null<PeerData*> p,
		Data::ReactionId target,
		bool any,
		int minCnt,
		int32 minDt)
	: session(s)
	, accountId(s->userId().bare)
	, accountName(s->user()->rawName().trimmed())
	, peer(p)
	, targetReaction(std::move(target))
	, targetEmojiKey(targetReaction.emoji().isEmpty()
		? QString()
		: NormalizeEmojiKey(targetReaction.emoji()))
	, anyReaction(any)
	, minCount(minCnt)
	, minDate(minDt)
	, api(&s->mtp()) {
	}

	not_null<Main::Session*> session;
	uint64 accountId = 0;
	QString accountName;
	not_null<PeerData*> peer;
	Data::ReactionId targetReaction;
	QString targetEmojiKey;
	bool anyReaction = false;
	int minCount = 1;
	int32 minDate = 0;
	MTP::Sender api;
	mtpRequestId activeReqId = 0;
	MsgId offsetId = 0;
	int scanned = 0;
	bool running = true;
	bool stoppedByUser = false;
	bool cancelled = false;
	bool minimized = false;
	std::vector<ReactionMatchResult> results;
	QSet<int64> seenMsgIds;
	base::Timer nextTimer;
	Fn<void()> onStatusChanged;
	Fn<void()> onListChanged;

	void notifyUi(bool rebuild) {
		if (onStatusChanged) {
			onStatusChanged();
		}
		if (rebuild && onListChanged) {
			onListChanged();
		}
		if (minimized) {
			SyncReactionSearchFloatingPill(shared_from_this());
		}
	}

	void stopScanByUser() {
		if (!running) {
			return;
		}
		stoppedByUser = true;
		running = false;
		nextTimer.cancel();
		if (activeReqId) {
			api.request(std::exchange(activeReqId, 0)).cancel();
		}
		notifyUi(true);
	}

	void stopAll() {
		cancelled = true;
		running = false;
		nextTimer.cancel();
		nextTimer.setCallback(nullptr);
		if (activeReqId) {
			api.request(std::exchange(activeReqId, 0)).cancel();
		}
		onStatusChanged = nullptr;
		onListChanged = nullptr;
	}

	void start() {
		const auto weak = weak_from_this();
		nextTimer.setCallback([weak] {
			if (const auto self = weak.lock()) {
				self->stepHistory();
			}
		});
		stepHistory();
	}

	void stepHistory() {
		if (cancelled || !running) {
			return;
		}
		const auto weak = weak_from_this();
		const auto mtpOffsetId = int(std::clamp(
			offsetId.bare,
			int64(0),
			int64(0x3FFFFFFF)));
		activeReqId = api.request(MTPmessages_GetHistory(
			peer->input(),
			MTP_int(mtpOffsetId),
			MTP_int(0),
			MTP_int(0),
			MTP_int(kReactionSearchPageLimit),
			MTP_int(0),
			MTP_int(0),
			MTP_long(0)
		)).done([weak](const MTPmessages_Messages &result) {
			const auto self = weak.lock();
			if (!self) {
				return;
			}
			self->activeReqId = 0;
			if (self->cancelled || !self->running) {
				return;
			}
			const QVector<MTPMessage> *messages = nullptr;
			bool finished = false;
			switch (result.type()) {
			case mtpc_messages_messages: {
				const auto &d = result.c_messages_messages();
				self->session->data().processUsers(d.vusers());
				self->session->data().processChats(d.vchats());
				messages = &d.vmessages().v;
				finished = true;
			} break;
			case mtpc_messages_messagesSlice: {
				const auto &d = result.c_messages_messagesSlice();
				self->session->data().processUsers(d.vusers());
				self->session->data().processChats(d.vchats());
				messages = &d.vmessages().v;
			} break;
			case mtpc_messages_channelMessages: {
				const auto &d = result.c_messages_channelMessages();
				self->session->data().processUsers(d.vusers());
				self->session->data().processChats(d.vchats());
				messages = &d.vmessages().v;
			} break;
			case mtpc_messages_messagesNotModified:
				finished = true;
				break;
			}

			auto minId = self->offsetId;
			bool addedAny = false;
			if (!messages || messages->isEmpty()) {
				finished = true;
			} else {
				for (const auto &msg : *messages) {
					const auto item = self->session->data().addNewMessage(
						msg,
						MessageFlags(),
						NewMessageType::Existing);
					if (!item) {
						continue;
					}
					if (!minId || item->id < minId) {
						minId = item->id;
					}
					const auto ts = int64(item->date());
					if (self->minDate > 0 && ts < int64(self->minDate)) {
						finished = true;
						continue;
					}
					if (self->seenMsgIds.contains(item->id.bare)) {
						continue;
					}
					self->seenMsgIds.insert(item->id.bare);
					++self->scanned;

					const auto &reactions = item->reactions();
					if (reactions.empty()) {
						continue;
					}

					int matchedCount = 0;
					Data::ReactionId matchedId = self->targetReaction;
					if (self->anyReaction) {
						int bestSingle = -1;
						for (const auto &r : reactions) {
							matchedCount += r.count;
							if (r.count > bestSingle) {
								bestSingle = r.count;
								matchedId = r.id;
							}
						}
					} else {
						for (const auto &r : reactions) {
							if (self->targetReaction.paid() && r.id.paid()) {
								matchedCount += r.count;
							} else if (self->targetReaction.custom() && r.id.custom() == self->targetReaction.custom()) {
								matchedCount += r.count;
							} else if (!self->targetEmojiKey.isEmpty()
								&& !r.id.emoji().isEmpty()
								&& NormalizeEmojiKey(r.id.emoji()) == self->targetEmojiKey) {
								matchedCount += r.count;
							}
						}
					}

					if (matchedCount >= self->minCount) {
						auto text = item->originalText().text.simplified();
						std::shared_ptr<Data::PhotoMedia> photoView;
						std::shared_ptr<Data::DocumentMedia> docView;
						bool hasMedia = false;

						if (const auto media = item->media()) {
							if (const auto photo = media->photo()) {
								hasMedia = true;
								photoView = photo->createMediaView();
								if (photoView && !photoView->image(Data::PhotoSize::Small)) {
									photoView->wanted(Data::PhotoSize::Small, Data::FileOrigin(item->fullId()));
								}
								if (text.isEmpty()) {
									text = Tr::Get(QString::fromUtf8("[Фото]"), u"[Photo]"_q);
								}
							} else if (const auto doc = media->document()) {
								if (doc->isVideoFile() || doc->isAnimation() || doc->hasThumbnail()) {
									hasMedia = true;
									docView = doc->createMediaView();
									if (docView) {
										if (!docView->thumbnail() && doc->hasThumbnail()) {
											docView->thumbnailWanted(Data::FileOrigin(item->fullId()));
										}
										docView->goodThumbnailWanted();
									}
								}
								if (text.isEmpty()) {
									if (doc->isVideoFile()) {
										text = Tr::Get(QString::fromUtf8("[Видео]"), u"[Video]"_q);
									} else if (doc->isAnimation()) {
										text = u"[GIF]"_q;
									} else {
										text = Tr::Get(QString::fromUtf8("[Файл]"), u"[File]"_q);
									}
								}
							} else if (text.isEmpty()) {
								text = Tr::Get(QString::fromUtf8("[Медиа]"), u"[Media]"_q);
							}
						}

						self->results.push_back(ReactionMatchResult{
							.msgId = item->id,
							.dateUnix = ts,
							.count = matchedCount,
							.reactionId = matchedId,
							.snippet = text,
							.hasMedia = hasMedia,
							.photoView = std::move(photoView),
							.docView = std::move(docView),
						});
						addedAny = true;
					}
				}
				if (minId == self->offsetId || int(messages->size()) < kReactionSearchPageLimit) {
					finished = true;
				} else {
					self->offsetId = minId;
				}
			}

			if (finished) {
				self->running = false;
			}
			self->notifyUi(addedAny || finished);
			if (!finished && !self->cancelled && self->running) {
				self->nextTimer.callOnce(kRequestDelayMs);
			}
		}).fail([weak](const MTP::Error &error) {
			const auto self = weak.lock();
			if (!self) {
				return;
			}
			self->activeReqId = 0;
			if (self->cancelled || !self->running) {
				return;
			}
			const auto errType = error.type();
			if (errType.startsWith(u"FLOOD_WAIT_"_q)) {
				bool ok = false;
				const auto waitSec = errType.mid(11).toInt(&ok);
				if (ok && waitSec > 0 && waitSec <= 60) {
					self->nextTimer.callOnce((waitSec + 1) * 1000);
					return;
				}
			}
			self->running = false;
			self->notifyUi(self->results.empty());
		}).send();
	}
};

ActiveReactionSearchHolder &ActiveReactionSearch() {
	static ActiveReactionSearchHolder holder;
	static bool quitHooked = false;
	if (!quitHooked) {
		quitHooked = true;
		if (const auto app = QCoreApplication::instance()) {
			QObject::connect(app, &QCoreApplication::aboutToQuit, [] {
				RemoveBgTaskPill(u"reaction_search"_q);
				if (ActiveReactionSearch().session) {
					ActiveReactionSearch().session->stopAll();
					ActiveReactionSearch().session.reset();
				}
			});
		}
	}
	return holder;
}

void SyncReactionSearchFloatingPill(const std::shared_ptr<ReactionSearchSession> &state) {
	if (!state || !state->minimized || state->cancelled) {
		RemoveBgTaskPill(u"reaction_search"_q);
		return;
	}
	const auto found = int(state->results.size());
	const auto weak = std::weak_ptr<ReactionSearchSession>(state);
	UpsertBgTaskPill({
		.key = u"reaction_search"_q,
		.accountId = state->accountId,
		.accountName = state->accountName,
		.title = Tr::Get(QString::fromUtf8("Поиск по реакциям"), u"Reaction search"_q),
		.subtitle = state->running
			? Tr::Get(
				QString::fromUtf8("Постов: %1 | Найдено: %2...").arg(state->scanned).arg(found),
				u"Posts: %1 | Found: %2..."_q.arg(state->scanned).arg(found))
			: Tr::Get(
				QString::fromUtf8("Найдено постов: %1").arg(found),
				u"Posts found: %1"_q.arg(found)),
		.icon = &st::menuIconReactions,
		.running = state->running,
		.hasMatches = (found > 0),
		.onReopen = [weak](not_null<Window::SessionController*> ctrl) {
			if (const auto s = weak.lock()) {
				s->minimized = false;
				OpenReactionSearchResultsBox(ctrl, s);
			}
		},
		.onDismiss = [weak] {
			if (const auto s = weak.lock()) {
				s->minimized = false;
				s->stopAll();
				if (ActiveReactionSearch().session == s) {
					ActiveReactionSearch().session.reset();
				}
			}
		},
	});
}

void OpenReactionSearchResultsBox(
		not_null<Window::SessionController*> controller,
		const std::shared_ptr<ReactionSearchSession> &state) {
	state->minimized = false;
	RemoveBgTaskPill(u"reaction_search"_q);

	controller->show(Box([=](not_null<Ui::GenericBox*> box) {
		box->setWidth(style::ConvertScale(640));
		box->setMaxHeight(style::ConvertScale(680));
		box->setTitle(Tr::Value(
			QString::fromUtf8("Результаты поиска по реакциям"),
			u"Reaction Search Results"_q));

		const auto session = &controller->session();
		const auto peer = state->peer;
		const auto weakBox = QPointer<Ui::GenericBox>(box.get());
		const auto weakController = base::make_weak(controller);

		const auto reactionDesc = state->anyReaction
			? Tr::Get(QString::fromUtf8("Любая реакция"), u"Any reaction"_q)
			: state->targetReaction.paid()
			? u"⭐"_q
			: !state->targetReaction.emoji().isEmpty()
			? state->targetReaction.emoji()
			: Tr::Get(QString::fromUtf8("Кастомная реакция"), u"Custom reaction"_q);
		const auto criteriaText = Tr::Get(
			QString::fromUtf8("Канал: %1 | %2 >= %3")
				.arg(peer->rawName())
				.arg(reactionDesc)
				.arg(state->minCount),
			u"Channel: %1 | %2 >= %3"_q
				.arg(peer->rawName())
				.arg(reactionDesc)
				.arg(state->minCount));

		box->addRow(
			object_ptr<Ui::FlatLabel>(
				box,
				rpl::single(criteriaText),
				st::boxDividerLabel),
			style::margins(
				st::boxRowPadding.left(),
				2,
				st::boxRowPadding.right(),
				4));

		const auto statusLabel = box->addRow(
			object_ptr<Ui::FlatLabel>(
				box,
				Tr::Value(
					QString::fromUtf8("Сканирование постов..."),
					u"Scanning posts..."_q),
				st::boxLabel),
			style::margins(
				st::boxRowPadding.left(),
				0,
				st::boxRowPadding.right(),
				8));
		const auto weakStatus = QPointer<Ui::FlatLabel>(statusLabel);

		const auto listContainer = box->addRow(
			object_ptr<Ui::VerticalLayout>(box),
			QMargins());
		const auto weakList = QPointer<Ui::VerticalLayout>(listContainer);
		const auto stopBtnPtr = std::make_shared<QPointer<Ui::RoundButton>>();

		const auto updateStatus = [=] {
			if (const auto lbl = weakStatus.data()) {
				if (state->stoppedByUser) {
					lbl->setText(Tr::Get(
						QString::fromUtf8("Поиск остановлен. Проверено постов: %1 | Найдено: %2")
							.arg(state->scanned)
							.arg(state->results.size()),
						u"Search stopped. Scanned posts: %1 | Found: %2"_q
							.arg(state->scanned)
							.arg(state->results.size())));
				} else if (!state->running) {
					lbl->setText(Tr::Get(
						QString::fromUtf8("Поиск завершён. Проверено постов: %1 | Найдено: %2")
							.arg(state->scanned)
							.arg(state->results.size()),
						u"Search finished. Scanned posts: %1 | Found: %2"_q
							.arg(state->scanned)
							.arg(state->results.size())));
				} else {
					lbl->setText(Tr::Get(
						QString::fromUtf8("Проверено постов: %1 | Найдено: %2")
							.arg(state->scanned)
							.arg(state->results.size()),
						u"Scanned posts: %1 | Found: %2"_q
							.arg(state->scanned)
							.arg(state->results.size())));
				}
			}
			if (const auto sb = stopBtnPtr->data()) {
				sb->setVisible(state->running);
			}
		};

		const auto rebuildList = [=] {
			const auto container = weakList.data();
			if (!container) {
				return;
			}
			const auto b = weakBox.data();
			const auto savedScroll = b ? b->scrollTop() : 0;
			container->setUpdatesEnabled(false);
			container->clear();
			if (state->results.empty()) {
				container->add(
					object_ptr<Ui::FlatLabel>(
						container,
						state->running
							? Tr::Value(
								QString::fromUtf8("Идёт поиск постов..."),
								u"Searching posts..."_q)
							: Tr::Value(
								QString::fromUtf8("Постов с таким количеством реакций не найдено."),
								u"No posts matching the reaction threshold found."_q),
						st::boxDividerLabel),
					style::margins(
						st::boxRowPadding.left(),
						16,
						st::boxRowPadding.right(),
						16));
				if (b) {
					container->resizeToWidth(b->width());
				}
				container->setUpdatesEnabled(true);
				return;
			}

			auto sorted = state->results;
			std::sort(sorted.begin(), sorted.end(), [](const ReactionMatchResult &a, const ReactionMatchResult &b) {
				if (a.count != b.count) {
					return a.count > b.count;
				}
				return a.dateUnix > b.dateUnix;
			});

			struct CardCustomEmoji {
				std::unique_ptr<Ui::Text::CustomEmoji> custom;
			};

			for (const auto &res : sorted) {
				const auto itemCopy = res;
				const auto msgId = res.msgId;
				const auto countStr = FormatCountSpaced(res.count);
				const auto dateText = FormatDateTimeShort(res.dateUnix);
				const auto snippet = res.snippet;

				const auto card = container->add(
					object_ptr<Ui::RpWidget>(container),
					style::margins(
						st::boxRowPadding.left(),
						3,
						st::boxRowPadding.right(),
						3));
				card->resize(card->width(), style::ConvertScale(68));

				const auto ceState = card->lifetime().make_state<CardCustomEmoji>();
				if (const auto customId = res.reactionId.custom()) {
					ceState->custom = session->data().customEmojiManager().create(
						customId,
						crl::guard(card, [=] { card->update(); }),
						Data::CustomEmojiManager::SizeTag::Normal);
				}

				const auto viewBtn = Ui::CreateChild<Ui::RoundButton>(
					card,
					Tr::Value(
						QString::fromUtf8("Посмотреть в чате"),
						u"View in chat"_q),
					st::defaultBoxButton);
				viewBtn->show();
				viewBtn->setClickedCallback([=] {
					crl::on_main(weakController, [=] {
						if (const auto strong = weakController.get()) {
							OpenPostInSeparateWindow(strong, peer, msgId);
						}
					});
				});

				card->sizeValue() | rpl::on_next([=](QSize sz) {
					viewBtn->moveToRight(
						style::ConvertScale(8),
						(sz.height() - viewBtn->height()) / 2,
						sz.width());
				}, card->lifetime());

				card->paintRequest() | rpl::on_next([=] {
					auto p = QPainter(card);
					auto hq = PainterHighQualityEnabler(p);
					const auto w = card->width();
					const auto h = card->height();

					QPainterPath bgPath;
					bgPath.addRoundedRect(QRect(0, 0, w, h), 8, 8);
					p.fillPath(bgPath, st::windowBgOver);

					auto textLeft = style::ConvertScale(12);
					if (itemCopy.hasMedia) {
						const auto thumbW = style::ConvertScale(64);
						const auto thumbH = style::ConvertScale(52);
						const auto thumbRect = QRect(
							style::ConvertScale(8),
							(h - thumbH) / 2,
							thumbW,
							thumbH);
						p.save();
						QPainterPath tPath;
						tPath.addRoundedRect(thumbRect, 6, 6);
						p.setClipPath(tPath);
						p.fillRect(thumbRect, st::windowBgRipple);
						const auto thumbImg = ExtractPostThumb(itemCopy);
						if (!thumbImg.isNull()) {
							DrawCoverThumb(p, thumbRect, thumbImg);
						}
						p.restore();
						textLeft = thumbRect.right() + style::ConvertScale(10);
					}

					const auto btnX = (viewBtn->x() > textLeft)
						? viewBtn->x()
						: (w - viewBtn->width() - style::ConvertScale(8));
					const auto textRight = btnX - style::ConvertScale(10);
					const auto textW = std::max(40, textRight - textLeft);

					const auto topFont = st::semiboldFont;
					const auto subFont = st::normalFont;
					const auto totalH = topFont->height + subFont->height + 6;
					const auto topY = (h - totalH) / 2;

					auto curX = textLeft;
					const auto iconBox = style::ConvertScale(20);
					const auto iconY = topY + (topFont->height - iconBox) / 2;
					if (ceState->custom) {
						const auto frameSz = Data::FrameSizeFromTag(Data::CustomEmojiManager::SizeTag::Normal)
							/ style::DevicePixelRatio();
						ceState->custom->paint(p, {
							.textColor = st::windowFg->c,
							.now = crl::now(),
							.position = QPoint(
								curX + (iconBox - frameSz) / 2,
								iconY + (iconBox - frameSz) / 2),
							.paused = true,
						});
						curX += iconBox + style::ConvertScale(5);
					} else {
						const auto emStr = itemCopy.reactionId.paid()
							? u"⭐"_q
							: itemCopy.reactionId.emoji();
						if (!emStr.isEmpty()) {
							if (const auto emoji = Ui::Emoji::Find(emStr)) {
								const auto sz = Ui::Emoji::GetSizeNormal();
								const auto vis = sz / style::DevicePixelRatio();
								Ui::Emoji::Draw(
									p,
									emoji,
									sz,
									curX + (iconBox - vis) / 2,
									iconY + (iconBox - vis) / 2);
								curX += iconBox + style::ConvertScale(5);
							}
						}
					}

					const auto badgeW = topFont->width(countStr);
					p.setFont(topFont);
					p.setPen(st::windowActiveTextFg);
					p.drawText(curX, topY + topFont->ascent, countStr);
					curX += badgeW + style::ConvertScale(10);

					if (textRight > curX + style::ConvertScale(16)) {
						p.setFont(subFont);
						p.setPen(st::windowSubTextFg);
						p.drawText(
							curX,
							topY + topFont->ascent,
							subFont->elided(dateText, textRight - curX));
					}

					p.setPen(st::windowFg);
					p.drawText(
						textLeft,
						topY + topFont->height + 6 + subFont->ascent,
						subFont->elided(snippet, textW));
				}, card->lifetime());
			}

			if (b) {
				container->resizeToWidth(b->width());
				if (savedScroll > 0) {
					b->scrollToY(savedScroll);
				}
			}
			container->setUpdatesEnabled(true);
		};

		session->downloaderTaskFinished(
		) | rpl::on_next([=] {
			RepaintChildWidgets(weakList.data());
		}, box->lifetime());

		*stopBtnPtr = box->addLeftButton(
			Tr::Value(QString::fromUtf8("Остановить"), u"Stop"_q),
			[=] {
				state->stopScanByUser();
			});
		if (const auto sb = stopBtnPtr->data()) {
			sb->setVisible(state->running);
		}

		box->addButton(
			Tr::Value(QString::fromUtf8("Свернуть"), u"Minimize"_q),
			[=] {
				state->minimized = true;
				box->closeBox();
			});

		state->onStatusChanged = crl::guard(box, [=] {
			updateStatus();
		});
		state->onListChanged = crl::guard(box, [=] {
			rebuildList();
		});

		box->lifetime().add([=] {
			state->onStatusChanged = nullptr;
			state->onListChanged = nullptr;
			if (ActiveReactionSearch().session == state && !state->cancelled) {
				state->minimized = true;
				crl::on_main(state->session, [=] {
					if (ActiveReactionSearch().session == state && state->minimized) {
						SyncReactionSearchFloatingPill(state);
					}
				});
			}
		});

		updateStatus();
		rebuildList();
	}));
}

void ShowReactionSearchResultsBox(
		not_null<Window::SessionController*> controller,
		not_null<PeerData*> peer,
		Data::ReactionId targetReaction,
		bool anyReaction,
		int minCount,
		int32 minDate) {
	if (const auto prev = ActiveReactionSearch().session) {
		prev->minimized = false;
		prev->stopAll();
		RemoveBgTaskPill(u"reaction_search"_q);
		ActiveReactionSearch().session.reset();
	}
	const auto state = std::make_shared<ReactionSearchSession>(
		&controller->session(),
		peer,
		std::move(targetReaction),
		anyReaction,
		minCount,
		minDate);
	ActiveReactionSearch().session = state;
	const auto weak = std::weak_ptr<ReactionSearchSession>(state);
	controller->session().lifetime().add([weak] {
		if (const auto s = weak.lock()) {
			s->stopAll();
			if (ActiveReactionSearch().session == s) {
				RemoveBgTaskPill(u"reaction_search"_q);
				ActiveReactionSearch().session.reset();
			}
		}
	});
	state->start();
	OpenReactionSearchResultsBox(controller, state);
}

[[nodiscard]] std::vector<Data::ReactionId> ResolveChannelReactions(
		not_null<Main::Session*> session,
		not_null<PeerData*> peer) {
	std::vector<Data::ReactionId> list;
	const auto pushUnique = [&](const Data::ReactionId &id) {
		if (!id) {
			return;
		}
		if (std::find(list.begin(), list.end(), id) == list.end()) {
			list.push_back(id);
		}
	};

	const auto ch = peer->asChannel();
	const auto &allowed = ch ? ch->allowedReactions() : Data::AllowedReactions{};
	if (ch && allowed.type == Data::AllowedReactionsType::Some) {
		for (const auto &r : allowed.some) {
			pushUnique(r);
		}
		if (allowed.paidEnabled) {
			pushUnique(Data::ReactionId::Paid());
		}
		return list;
	}

	const auto &active = session->data().reactions().list(Data::Reactions::Type::Active);
	for (const auto &r : active) {
		if (r.id) {
			pushUnique(r.id);
		}
	}
	if (list.empty()) {
		static const QStringList kFallback = {
			QString::fromUtf8("👍"), QString::fromUtf8("👎"), QString::fromUtf8("❤️"),
			QString::fromUtf8("🔥"), QString::fromUtf8("🥰"), QString::fromUtf8("👏"),
			QString::fromUtf8("😁"), QString::fromUtf8("🤔"), QString::fromUtf8("🤯"),
			QString::fromUtf8("😱"), QString::fromUtf8("🤬"), QString::fromUtf8("😢"),
			QString::fromUtf8("🎉"), QString::fromUtf8("🤩"), QString::fromUtf8("🤮"),
			QString::fromUtf8("💩"), QString::fromUtf8("🙏"), QString::fromUtf8("👌"),
			QString::fromUtf8("🤡"), QString::fromUtf8("😍"), QString::fromUtf8("❤️‍🔥"),
			QString::fromUtf8("💯"), QString::fromUtf8("🤣"), QString::fromUtf8("⚡"),
			QString::fromUtf8("🏆"), QString::fromUtf8("💔"), QString::fromUtf8("🤨"),
			QString::fromUtf8("😭"), QString::fromUtf8("👀"), QString::fromUtf8("😈"),
			QString::fromUtf8("🫡"), QString::fromUtf8("🤝"), QString::fromUtf8("🗿"),
			QString::fromUtf8("😎"), QString::fromUtf8("😡"),
		};
		for (const auto &em : kFallback) {
			pushUnique(Data::ReactionId{ em });
		}
	}
	if (ch && allowed.paidEnabled) {
		pushUnique(Data::ReactionId::Paid());
	}
	return list;
}

} // namespace

void ShowVideoMetadataSearchBox(not_null<Window::SessionController*> controller) {
	if (const auto existing = ActiveVideoSearch().session) {
		if (existing->accountId != controller->session().userId().bare) {
			ShowWrongAccountToast(controller, existing->accountName);
			return;
		}
		if (existing->running || !existing->pendingVisual.empty()) {
			OpenVideoSearchResultsBox(controller, existing);
			return;
		}
	}
	controller->show(Box([=](not_null<Ui::GenericBox*> box) {
		box->setWidth(style::ConvertScale(560));
		box->setMaxHeight(style::ConvertScale(690));
		box->setTitle(Tr::Value(
			QString::fromUtf8("Поиск похожих видео"),
			u"Find Similar Videos"_q));

		struct SetupState {
			ReferenceVideoInfo refInfo;
			bool probing = false;
			std::vector<not_null<PeerData*>> selectedPeers;
			QDate fromDate;
			QDate toDate;
		};
		const auto state = std::make_shared<SetupState>();
		const auto weakBox = QPointer<Ui::GenericBox>(box.get());
		const auto weakController = base::make_weak(controller);

		const auto content = box->verticalLayout();

		content->add(
			object_ptr<Ui::FlatLabel>(
				content,
				Tr::Value(
					QString::fromUtf8("Выберите видеофайл и до 30 каналов и чатов. Поиск проверит метаданные видео и сравнит кадры по миниатюрам без скачивания самих видео."),
					u"Choose a video file and up to 30 channels and chats. The search checks video metadata and compares frame thumbnails without downloading the videos."_q),
				st::boxDividerLabel),
			style::margins(
				st::boxRowPadding.left(),
				4,
				st::boxRowPadding.right(),
				8));

		const auto videoInfoWrap = content->add(
			object_ptr<Ui::VerticalLayout>(content),
			QMargins());
		const auto weakVideoInfo = QPointer<Ui::VerticalLayout>(videoInfoWrap);

		const auto rebuildVideoInfo = [=] {
			const auto wrap = weakVideoInfo.data();
			if (!wrap) {
				return;
			}
			wrap->clear();
			if (state->probing) {
				wrap->add(
					object_ptr<Ui::FlatLabel>(
						wrap,
						Tr::Value(
							QString::fromUtf8("Анализ видео и извлечение отпечатков кадров..."),
							u"Analyzing video and extracting frame fingerprints..."_q),
						st::boxDividerLabel),
					style::margins(
						st::boxRowPadding.left(),
						4,
						st::boxRowPadding.right(),
						8));
			} else if (state->refInfo.valid) {
				const auto card = wrap->add(
					object_ptr<Ui::RpWidget>(wrap),
					style::margins(
						st::boxRowPadding.left(),
						4,
						st::boxRowPadding.right(),
						8));
				card->resize(card->width(), style::ConvertScale(66));
				const auto info = state->refInfo;
				card->paintRequest() | rpl::on_next([=] {
					auto p = QPainter(card);
					auto hq = PainterHighQualityEnabler(p);
					const auto w = card->width();
					const auto h = card->height();

					QPainterPath bg;
					bg.addRoundedRect(QRect(0, 0, w, h), 8, 8);
					p.fillPath(bg, st::windowBgOver);

					const auto tw = style::ConvertScale(72);
					const auto th = style::ConvertScale(50);
					const auto tr = QRect(style::ConvertScale(8), (h - th) / 2, tw, th);
					p.save();
					QPainterPath tp;
					tp.addRoundedRect(tr, 6, 6);
					p.setClipPath(tp);
					p.fillRect(tr, st::windowBgRipple);
					if (!info.preview.isNull()) {
						DrawCoverThumb(p, tr, info.preview);
					}
					p.restore();

					const auto tx = tr.right() + style::ConvertScale(10);
					const auto twText = std::max(40, w - tx - style::ConvertScale(10));
					const auto f1 = st::semiboldFont;
					const auto f2 = st::normalFont;
					const auto tot = f1->height + f2->height * 2 + 4;
					const auto y0 = std::max(4, (h - tot) / 2);

					p.setFont(f1);
					p.setPen(st::windowFg);
					p.drawText(tx, y0 + f1->ascent, f1->elided(info.fileName, twText));

					const auto meta = QString::fromLatin1("%1x%2 - %3 - %4")
						.arg(info.dimensions.width())
						.arg(info.dimensions.height())
						.arg(FormatDurationMs(info.durationMs))
						.arg(FormatFileSizeShort(info.fileSize));
					p.setFont(f2);
					p.setPen(st::windowSubTextFg);
					p.drawText(tx, y0 + f1->height + 2 + f2->ascent, f2->elided(meta, twText));

					const auto fpText = !info.fingerprints.empty()
						? Tr::Get(
							QString::fromUtf8("Отпечатков кадров готово: %1").arg(info.fingerprints.size()),
							u"Frame fingerprints ready: %1"_q.arg(info.fingerprints.size()))
						: Tr::Get(
							QString::fromUtf8("Только поиск по метаданным"),
							u"Metadata search only"_q);
					p.setPen(st::windowActiveTextFg);
					p.drawText(tx, y0 + f1->height + f2->height + 4 + f2->ascent, f2->elided(fpText, twText));
				}, card->lifetime());
			}
			if (const auto b = weakBox.data()) {
				wrap->resizeToWidth(b->width());
			}
		};

		::Settings::AddButtonWithIcon(
			content,
			Tr::Value(
				QString::fromUtf8("Выбрать видеофайл с компьютера"),
				u"Choose video file from computer"_q),
			st::settingsButton,
			{ &st::infoIconMediaVideo }
		)->setClickedCallback([=] {
			const auto filter = QString::fromUtf8("Видеофайлы (*.mp4 *.mov *.mkv *.webm *.avi *.m4v);;Все файлы (*.*)");
			FileDialog::GetOpenPath(
				box.get(),
				Tr::Get(
					QString::fromUtf8("Выберите видео для поиска"),
					u"Choose video to search"_q),
				filter,
				crl::guard(box, [=](const FileDialog::OpenResult &result) {
					if (result.paths.isEmpty()) {
						return;
					}
					const auto path = result.paths.front();
					state->probing = true;
					state->refInfo = {};
					rebuildVideoInfo();
					crl::async([=] {
						auto probed = ExtractReferenceVideoInfo(path);
						crl::on_main([=] {
							if (!weakBox.data()) {
								return;
							}
							state->probing = false;
							state->refInfo = std::move(probed);
							if (!state->refInfo.valid) {
								if (const auto strong = weakController.get()) {
									strong->showToast(Tr::Get(
										QString::fromUtf8("Не удалось прочитать метаданные видео"),
										u"Failed to read video metadata"_q));
								}
							}
							rebuildVideoInfo();
						});
					});
				}));
		});

		Ui::AddSkip(content, 6);
		Ui::AddDivider(content);
		Ui::AddSkip(content, 6);

		const auto peersWrap = content->add(
			object_ptr<Ui::VerticalLayout>(content),
			QMargins());
		const auto weakPeersWrap = QPointer<Ui::VerticalLayout>(peersWrap);
		SubscribeUserpicRepaint(&controller->session(), peersWrap, box->lifetime());

		const auto rebuildPeers = std::make_shared<Fn<void()>>();
		*rebuildPeers = [=] {
			const auto wrap = weakPeersWrap.data();
			if (!wrap) {
				return;
			}
			wrap->clear();

			::Settings::AddButtonWithIcon(
				wrap,
				Tr::Value(
					QString::fromUtf8("Выбрать каналы и чаты (%1/%2)")
						.arg(state->selectedPeers.size())
						.arg(kMaxVideoSearchPeers),
					u"Select channels and chats (%1/%2)"_q
						.arg(state->selectedPeers.size())
						.arg(kMaxVideoSearchPeers)),
				st::settingsButton,
				{ &st::menuIconChannel }
			)->setClickedCallback([=] {
				ShowMultiPeerPickerBox(
					controller,
					state->selectedPeers,
					kMaxVideoSearchPeers,
					false,
					[=](std::vector<not_null<PeerData*>> picked) {
						state->selectedPeers = std::move(picked);
						(*rebuildPeers)();
					});
			});

			struct MiniAvatar {
				Ui::PeerUserpicView userpic;
			};
			for (int i = 0; i < int(state->selectedPeers.size()); ++i) {
				const auto peer = state->selectedPeers[i];
				const auto row = wrap->add(
					object_ptr<Ui::RpWidget>(wrap),
					style::margins(
						st::boxRowPadding.left(),
						2,
						st::boxRowPadding.right(),
						2));
				row->resize(row->width(), style::ConvertScale(38));
				const auto av = row->lifetime().make_state<MiniAvatar>();
				av->userpic = peer->createUserpicView();

				const auto rmBtn = Ui::CreateChild<Ui::IconButton>(row, st::boxTitleClose);
				rmBtn->show();
				rmBtn->setClickedCallback([=] {
					state->selectedPeers.erase(
						std::remove_if(
							state->selectedPeers.begin(),
							state->selectedPeers.end(),
							[&](not_null<PeerData*> p) { return p->id == peer->id; }),
						state->selectedPeers.end());
					(*rebuildPeers)();
				});
				row->sizeValue() | rpl::on_next([=](QSize sz) {
					rmBtn->moveToRight(0, (sz.height() - rmBtn->height()) / 2, sz.width());
				}, row->lifetime());

				row->paintRequest() | rpl::on_next([=] {
					auto p = QPainter(row);
					auto hq = PainterHighQualityEnabler(p);
					const auto avSize = style::ConvertScale(28);
					peer->paintUserpic(p, av->userpic, 4, (row->height() - avSize) / 2, avSize);
					const auto tx = 4 + avSize + style::ConvertScale(8);
					const auto tw = std::max(40, rmBtn->x() - tx - 4);
					p.setFont(st::normalFont);
					p.setPen(st::windowFg);
					p.drawText(
						tx,
						(row->height() - st::normalFont->height) / 2 + st::normalFont->ascent,
						st::normalFont->elided(peer->rawName(), tw));
				}, row->lifetime());
			}
			if (const auto b = weakBox.data()) {
				wrap->resizeToWidth(b->width());
			}
		};
		(*rebuildPeers)();

		Ui::AddSkip(content, 6);
		Ui::AddDivider(content);
		Ui::AddSkip(content, 6);

		Ui::AddSubsectionTitle(
			content,
			Tr::Value(
				QString::fromUtf8("Период поиска"),
				u"Date Range"_q));

		const auto datesRow = content->add(
			object_ptr<Ui::RpWidget>(content),
			style::margins(
				st::boxRowPadding.left(),
				4,
				st::boxRowPadding.right(),
				8));
		datesRow->resize(datesRow->width(), style::ConvertScale(44));
		datesRow->setCursor(style::cur_pointer);
		datesRow->setMouseTracking(true);

		struct DatesRowState {
			int hoveredSide = -1;
		};
		const auto drs = datesRow->lifetime().make_state<DatesRowState>();

		const auto dateHalfRects = [](QSize sz) -> std::pair<QRect, QRect> {
			const auto gap = style::ConvertScale(10);
			const auto halfW = std::max(40, (sz.width() - gap) / 2);
			return {
				QRect(0, 0, halfW, sz.height()),
				QRect(halfW + gap, 0, sz.width() - halfW - gap, sz.height()),
			};
		};

		const auto weakDatesRow = QPointer<Ui::RpWidget>(datesRow);
		base::install_event_filter(datesRow, [=](not_null<QEvent*> e) {
			if (e->type() == QEvent::MouseMove) {
				const auto me = static_cast<QMouseEvent*>(e.get());
				const auto [r1, r2] = dateHalfRects(datesRow->size());
				const auto side = r1.contains(me->pos()) ? 0 : (r2.contains(me->pos()) ? 1 : -1);
				if (side != drs->hoveredSide) {
					drs->hoveredSide = side;
					datesRow->update();
				}
			} else if (e->type() == QEvent::Leave) {
				if (drs->hoveredSide != -1) {
					drs->hoveredSide = -1;
					datesRow->update();
				}
			} else if (e->type() == QEvent::MouseButtonRelease) {
				const auto me = static_cast<QMouseEvent*>(e.get());
				if (me->button() == Qt::LeftButton) {
					const auto [r1, r2] = dateHalfRects(datesRow->size());
					if (r1.contains(me->pos())) {
						ShowDateCalendarPicker(controller, state->fromDate, [=](QDate chosen) {
							state->fromDate = chosen;
							if (const auto r = weakDatesRow.data()) {
								r->update();
							}
						});
						return base::EventFilterResult::Cancel;
					}
					if (r2.contains(me->pos())) {
						ShowDateCalendarPicker(controller, state->toDate, [=](QDate chosen) {
							state->toDate = chosen;
							if (const auto r = weakDatesRow.data()) {
								r->update();
							}
						});
						return base::EventFilterResult::Cancel;
					}
				}
			}
			return base::EventFilterResult::Continue;
		});

		datesRow->paintRequest() | rpl::on_next([=] {
			auto p = QPainter(datesRow);
			auto hq = PainterHighQualityEnabler(p);
			const auto [r1, r2] = dateHalfRects(datesRow->size());

			const auto paintHalf = [&](QRect rect, bool hovered, const QString &label, QDate val) {
				QPainterPath path;
				path.addRoundedRect(rect, 8, 8);
				p.fillPath(path, hovered ? st::windowBgRipple : st::windowBgOver);
				const auto text = val.isValid()
					? (label + u": "_q + val.toString(u"dd.MM.yyyy"_q))
					: (label + Tr::Get(QString::fromUtf8(": выбрать"), u": select"_q));
				p.setFont(val.isValid() ? st::semiboldFont : st::normalFont);
				p.setPen(val.isValid() ? st::windowFg : st::windowSubTextFg);
				p.drawText(rect.adjusted(style::ConvertScale(10), 0, -style::ConvertScale(10), 0), Qt::AlignVCenter | Qt::AlignLeft, text);
			};

			paintHalf(
				r1,
				drs->hoveredSide == 0,
				Tr::Get(QString::fromUtf8("С даты"), u"From"_q),
				state->fromDate);
			paintHalf(
				r2,
				drs->hoveredSide == 1,
				Tr::Get(QString::fromUtf8("По дату"), u"To"_q),
				state->toDate);
		}, datesRow->lifetime());

		const auto relaxResCb = content->add(
			object_ptr<Ui::Checkbox>(
				content,
				Tr::Get(
					QString::fromUtf8("Учитывать перезаливы с изменённым разрешением"),
					u"Include re-uploads with changed resolution"_q),
				true,
				st::defaultBoxCheckbox),
			style::margins(
				st::boxRowPadding.left(),
				style::ConvertScale(12),
				st::boxRowPadding.right(),
				style::ConvertScale(10)));

		const auto rememberPeersCb = content->add(
			object_ptr<Ui::Checkbox>(
				content,
				Tr::Get(
					QString::fromUtf8("Запоминать выбранные каналы для поиска"),
					u"Remember selected channels for search"_q),
				LoadRememberVideoSearchPeers(),
				st::defaultBoxCheckbox),
			style::margins(
				st::boxRowPadding.left(),
				0,
				st::boxRowPadding.right(),
				style::ConvertScale(12)));
		rememberPeersCb->checkedChanges() | rpl::on_next([](bool checked) {
			SaveRememberVideoSearchPeers(checked);
		}, box->lifetime());

		box->addButton(
			Tr::Value(QString::fromUtf8("Начать поиск"), u"Start Search"_q),
			[=] {
				if (state->probing) {
					controller->showToast(Tr::Get(
						QString::fromUtf8("Дождитесь завершения анализа видео"),
						u"Wait for video analysis to finish"_q));
					return;
				}
				if (!state->refInfo.valid) {
					controller->showToast(Tr::Get(
						QString::fromUtf8("Сначала выберите видеофайл"),
						u"Please select a video file first"_q));
					return;
				}
				if (state->selectedPeers.empty()) {
					controller->showToast(Tr::Get(
						QString::fromUtf8("Выберите хотя бы один канал или чат"),
						u"Select at least one channel or chat"_q));
					return;
				}
				if (!state->fromDate.isValid() || !state->toDate.isValid()) {
					controller->showToast(Tr::Get(
						QString::fromUtf8("Выберите начальную и конечную дату поиска"),
						u"Please select both start and end dates"_q));
					return;
				}
				if (state->fromDate > state->toDate) {
					controller->showToast(Tr::Get(
						QString::fromUtf8("Начальная дата позже конечной"),
						u"Start date is after end date"_q));
					return;
				}
				if (state->fromDate.daysTo(state->toDate) > kMaxDateRangeDays) {
					controller->showToast(Tr::Get(
						QString::fromUtf8("Выбран слишком большой промежуток дат. Максимальный радиус поиска - 2 года"),
						u"Selected date range is too large. Maximum search range is 2 years"_q));
					return;
				}
				const auto minTs = DateToUnixTs(state->fromDate, false);
				const auto maxTs = DateToUnixTs(state->toDate, true);
				const auto refCopy = state->refInfo;
				const auto peersCopy = state->selectedPeers;
				const auto relaxRes = relaxResCb->checked();
				if (rememberPeersCb->checked()) {
					SaveLastVideoSearchPeers(controller->session().userId().bare, peersCopy);
				}
				box->closeBox();

				DestroyVideoSearchFloatingPill();
				if (ActiveVideoSearch().session) {
					ActiveVideoSearch().session->stopAll();
					ActiveVideoSearch().session.reset();
				}
				auto searchSession = std::make_shared<VideoSearchSession>(
					controller,
					refCopy,
					peersCopy,
					minTs,
					maxTs,
					relaxRes);
				ActiveVideoSearch().session = searchSession;
				OpenVideoSearchResultsBox(controller, searchSession);
				searchSession->start();
			});

		box->addButton(tr::lng_cancel(), [=] {
			box->closeBox();
		});
	}));
}

void ShowReactionSearchBox(not_null<Window::SessionController*> controller) {
	if (const auto existing = ActiveReactionSearch().session) {
		if (!existing->cancelled) {
			if (existing->accountId != controller->session().userId().bare) {
				ShowWrongAccountToast(controller, existing->accountName);
				return;
			}
			if (existing->running || existing->minimized) {
				OpenReactionSearchResultsBox(controller, existing);
				return;
			}
		}
	}
	controller->show(Box([=](not_null<Ui::GenericBox*> box) {
		box->setWidth(style::ConvertScale(560));
		box->setMaxHeight(style::ConvertScale(690));
		box->setTitle(Tr::Value(
			QString::fromUtf8("Поиск постов по реакциям"),
			u"Search Posts by Reactions"_q));

		const auto session = &controller->session();
		session->data().reactions().refreshDefault();

		struct SetupState {
			PeerData *selectedChannel = nullptr;
			std::vector<Data::ReactionId> channelReactions;
			Data::ReactionId selectedReaction;
			bool anyReaction = false;
			QDate fromDate;
			rpl::lifetime peerSubLifetime;
		};
		const auto state = std::make_shared<SetupState>();
		const auto weakBox = QPointer<Ui::GenericBox>(box.get());
		const auto content = box->verticalLayout();

		const auto channelWrap = content->add(
			object_ptr<Ui::VerticalLayout>(content),
			QMargins());
		const auto weakChannelWrap = QPointer<Ui::VerticalLayout>(channelWrap);

		const auto reactionSectionWrap = content->add(
			object_ptr<Ui::VerticalLayout>(content),
			QMargins());
		const auto weakReactionWrap = QPointer<Ui::VerticalLayout>(reactionSectionWrap);

		const auto rebuildReactionSection = std::make_shared<Fn<void()>>();
		*rebuildReactionSection = [=] {
			const auto wrap = weakReactionWrap.data();
			if (!wrap) {
				return;
			}
			wrap->clear();
			if (!state->selectedChannel) {
				if (const auto b = weakBox.data()) {
					wrap->resizeToWidth(b->width());
				}
				return;
			}

			state->channelReactions = ResolveChannelReactions(session, state->selectedChannel);
			if (!state->channelReactions.empty()) {
				const auto exists = std::find(
					state->channelReactions.begin(),
					state->channelReactions.end(),
					state->selectedReaction) != state->channelReactions.end();
				if (!exists) {
					state->selectedReaction = state->channelReactions.front();
				}
			} else {
				state->selectedReaction = {};
			}

			Ui::AddSkip(wrap, 6);
			Ui::AddDivider(wrap);
			Ui::AddSkip(wrap, 6);

			Ui::AddSubsectionTitle(
				wrap,
				Tr::Value(
					QString::fromUtf8("Выберите реакцию канала"),
					u"Choose Channel Reaction"_q));

			const auto anyCb = wrap->add(
				object_ptr<Ui::Checkbox>(
					wrap,
					Tr::Get(
						QString::fromUtf8("Любая реакция (сумма всех реакций на посте)"),
						u"Any reaction (total sum on post)"_q),
					state->anyReaction,
					st::defaultBoxCheckbox),
				style::margins(
					st::boxRowPadding.left(),
					4,
					st::boxRowPadding.right(),
					8));

			if (state->channelReactions.empty()) {
				wrap->add(
					object_ptr<Ui::FlatLabel>(
						wrap,
						Tr::Value(
							QString::fromUtf8("В этом канале реакции отключены или ещё загружаются. Вы можете искать по опции \"Любая реакция\"."),
							u"Reactions are disabled or loading for this channel. You can still search with \"Any reaction\"."_q),
						st::boxDividerLabel),
					style::margins(
						st::boxRowPadding.left(),
						2,
						st::boxRowPadding.right(),
						8));
			} else {
				const auto grid = wrap->add(
					object_ptr<Ui::RpWidget>(wrap),
					style::margins(
						st::boxRowPadding.left(),
						2,
						st::boxRowPadding.right(),
						8));
				constexpr auto kCols = 9;
				const auto cellSize = style::ConvertScale(46);
				const auto cellGap = style::ConvertScale(6);
				const auto count = int(state->channelReactions.size());
				const auto rows = (count + kCols - 1) / kCols;
				grid->resize(grid->width(), rows * cellSize + std::max(0, rows - 1) * cellGap);
				grid->setCursor(style::cur_pointer);

				struct GridEmojiCache {
					std::vector<std::unique_ptr<Ui::Text::CustomEmoji>> customs;
				};
				const auto cache = grid->lifetime().make_state<GridEmojiCache>();
				cache->customs.resize(count);
				for (int i = 0; i < count; ++i) {
					if (const auto cid = state->channelReactions[i].custom()) {
						cache->customs[i] = session->data().customEmojiManager().create(
							cid,
							crl::guard(grid, [=] { grid->update(); }),
							Data::CustomEmojiManager::SizeTag::Large);
					}
				}

				const auto idxAt = [=](QPoint pos) -> int {
					for (int i = 0; i < count; ++i) {
						const auto r = i / kCols;
						const auto c = i % kCols;
						const auto rect = QRect(
							c * (cellSize + cellGap),
							r * (cellSize + cellGap),
							cellSize,
							cellSize);
						if (rect.contains(pos)) {
							return i;
						}
					}
					return -1;
				};

				base::install_event_filter(grid, [=](not_null<QEvent*> e) {
					if (e->type() == QEvent::MouseButtonRelease) {
						const auto me = static_cast<QMouseEvent*>(e.get());
						if (me->button() == Qt::LeftButton) {
							const auto idx = idxAt(me->pos());
							if (idx >= 0 && idx < int(state->channelReactions.size())) {
								state->selectedReaction = state->channelReactions[idx];
								state->anyReaction = false;
								anyCb->setChecked(false);
								grid->update();
								return base::EventFilterResult::Cancel;
							}
						}
					}
					return base::EventFilterResult::Continue;
				});

				grid->paintRequest() | rpl::on_next([=] {
					auto p = QPainter(grid);
					auto hq = PainterHighQualityEnabler(p);
					const auto customFrameSize = Data::FrameSizeFromTag(
						Data::CustomEmojiManager::SizeTag::Large)
						/ style::DevicePixelRatio();
					for (int i = 0; i < count; ++i) {
						const auto r = i / kCols;
						const auto c = i % kCols;
						const auto rect = QRect(
							c * (cellSize + cellGap),
							r * (cellSize + cellGap),
							cellSize,
							cellSize);
						const auto &rid = state->channelReactions[i];
						const auto selected = !state->anyReaction
							&& (rid == state->selectedReaction);
						QPainterPath path;
						path.addRoundedRect(rect, 10, 10);
						p.fillPath(path, selected ? st::windowBgActive : st::windowBgOver);
						if (cache->customs[i]) {
							cache->customs[i]->paint(p, {
								.textColor = (selected ? st::activeButtonFg : st::windowFg)->c,
								.now = crl::now(),
								.position = QPoint(
									rect.x() + (rect.width() - customFrameSize) / 2,
									rect.y() + (rect.height() - customFrameSize) / 2),
								.paused = true,
							});
						} else {
							const auto em = rid.paid() ? u"⭐"_q : rid.emoji();
							p.setPen(selected ? st::activeButtonFg : st::windowFg);
							DrawNativeEmojiCentered(p, rect, em);
						}
					}
				}, grid->lifetime());

				anyCb->checkedChanges() | rpl::on_next([=](bool checked) {
					state->anyReaction = checked;
					grid->update();
				}, grid->lifetime());
			}

			if (const auto b = weakBox.data()) {
				wrap->resizeToWidth(b->width());
			}
		};

		const auto rebuildChannel = std::make_shared<Fn<void()>>();
		*rebuildChannel = [=] {
			const auto wrap = weakChannelWrap.data();
			if (!wrap) {
				return;
			}
			wrap->clear();
			::Settings::AddButtonWithIcon(
				wrap,
				state->selectedChannel
					? Tr::Value(
						QString::fromUtf8("Канал: ") + state->selectedChannel->rawName(),
						u"Channel: "_q + state->selectedChannel->rawName())
					: Tr::Value(
						QString::fromUtf8("Выбрать канал"),
						u"Select Channel"_q),
				st::settingsButton,
				{ &st::menuIconChannel }
			)->setClickedCallback([=] {
				std::vector<not_null<PeerData*>> cur;
				if (state->selectedChannel) {
					cur.push_back(state->selectedChannel);
				}
				ShowMultiPeerPickerBox(
					controller,
					cur,
					1,
					true,
					[=](std::vector<not_null<PeerData*>> picked) {
						if (picked.empty()) {
							return;
						}
						const auto peer = picked.front();
						state->selectedChannel = peer.get();
						state->peerSubLifetime.destroy();
						session->api().requestFullPeer(peer);
						session->changes().peerUpdates(
							peer,
							Data::PeerUpdate::Flag::Reactions | Data::PeerUpdate::Flag::FullInfo
						) | rpl::on_next([=] {
							(*rebuildReactionSection)();
						}, state->peerSubLifetime);
						(*rebuildChannel)();
						(*rebuildReactionSection)();
					});
			});
			if (const auto b = weakBox.data()) {
				wrap->resizeToWidth(b->width());
			}
		};
		(*rebuildChannel)();

		Ui::AddSkip(content, 4);
		Ui::AddDivider(content);
		Ui::AddSkip(content, 6);

		const auto minCountField = content->add(
			object_ptr<Ui::InputField>(
				content,
				st::defaultInputField,
				Tr::Value(
					QString::fromUtf8("Минимальное количество реакций"),
					u"Minimum reaction count"_q),
				u"10"_q),
			style::margins(
				st::boxRowPadding.left(),
				4,
				st::boxRowPadding.right(),
				8));

		const auto dateWrap = content->add(
			object_ptr<Ui::VerticalLayout>(content),
			QMargins());
		const auto weakDateWrap = QPointer<Ui::VerticalLayout>(dateWrap);

		const auto rebuildDate = std::make_shared<Fn<void()>>();
		*rebuildDate = [=] {
			const auto wrap = weakDateWrap.data();
			if (!wrap) {
				return;
			}
			wrap->clear();
			const auto row = wrap->add(
				object_ptr<Ui::RpWidget>(wrap),
				QMargins());
			row->resize(row->width(), style::ConvertScale(46));

			const auto label = state->fromDate.isValid()
				? (Tr::Get(QString::fromUtf8("Искать с даты: "), u"Search from date: "_q)
					+ state->fromDate.toString(u"dd.MM.yyyy"_q))
				: Tr::Get(
					QString::fromUtf8("Искать с даты: за всё время"),
					u"Search from date: all time"_q);
			const auto btn = Ui::CreateChild<Ui::SettingsButton>(
				row,
				rpl::single(label),
				st::settingsButton);
			btn->show();
			btn->setClickedCallback([=] {
				ShowDateCalendarPicker(controller, state->fromDate, [=](QDate chosen) {
					state->fromDate = chosen;
					(*rebuildDate)();
				});
			});

			Ui::IconButton *clearBtn = nullptr;
			if (state->fromDate.isValid()) {
				clearBtn = Ui::CreateChild<Ui::IconButton>(row, st::boxTitleClose);
				clearBtn->show();
				clearBtn->setClickedCallback([=] {
					state->fromDate = QDate();
					(*rebuildDate)();
				});
			}
			const auto weakClear = QPointer<Ui::IconButton>(clearBtn);
			row->sizeValue() | rpl::on_next([=](QSize sz) {
				const auto clearW = weakClear ? weakClear->width() : 0;
				btn->setGeometry(0, 0, std::max(40, sz.width() - clearW), sz.height());
				if (const auto cb = weakClear.data()) {
					cb->moveToRight(
						style::ConvertScale(4),
						(sz.height() - cb->height()) / 2,
						sz.width());
				}
			}, row->lifetime());

			if (const auto b = weakBox.data()) {
				wrap->resizeToWidth(b->width());
			}
		};
		(*rebuildDate)();

		Ui::AddSkip(content, 8);

		box->addButton(
			Tr::Value(QString::fromUtf8("Найти посты"), u"Search Posts"_q),
			[=] {
				if (!state->selectedChannel) {
					controller->showToast(Tr::Get(
						QString::fromUtf8("Сначала выберите канал"),
						u"Please select a channel first"_q));
					return;
				}
				bool ok = false;
				const auto minCount = minCountField->getLastText().trimmed().toInt(&ok);
				if (!ok || minCount < 1) {
					minCountField->showError();
					controller->showToast(Tr::Get(
						QString::fromUtf8("Введите число от 1 и выше"),
						u"Enter a number of 1 or higher"_q));
					return;
				}
				const auto any = state->anyReaction;
				const auto reaction = state->selectedReaction;
				if (!any && !reaction) {
					controller->showToast(Tr::Get(
						QString::fromUtf8("Выберите реакцию"),
						u"Please select a reaction"_q));
					return;
				}
				const auto minTs = DateToUnixTs(state->fromDate, false);
				const auto peer = not_null<PeerData*>(state->selectedChannel);
				box->closeBox();
				ShowReactionSearchResultsBox(
					controller,
					peer,
					reaction,
					any,
					minCount,
					minTs);
			});

		box->addButton(tr::lng_cancel(), [=] {
			box->closeBox();
		});

		box->lifetime().add([=] {
			state->peerSubLifetime.destroy();
		});
	}));
}

void ShowAdminPeersBox(not_null<Window::SessionController*> controller) {
	controller->show(Box([=](not_null<Ui::GenericBox*> box) {
		box->setWidth(style::ConvertScale(560));
		box->setMaxHeight(style::ConvertScale(680));
		box->setTitle(Tr::Value(
			QString::fromUtf8("Мои группы и каналы"),
			u"My Groups & Channels"_q));

		const auto session = &controller->session();
		const auto weakBox = QPointer<Ui::GenericBox>(box.get());
		const auto weakController = base::make_weak(controller);

		struct State {
			explicit State(not_null<Main::Session*> s)
			: api(&s->mtp()) {
			}
			MTP::Sender api;
			mtpRequestId activeReqId = 0;
			QSet<quint64> creatorIds;
			QSet<quint64> adminIds;
			std::vector<not_null<PeerData*>> creators;
			std::vector<not_null<PeerData*>> admins;
			QHash<quint64, Ui::PeerUserpicView> userpics;
			int folderId = 0;
			int32 offsetDate = 0;
			MsgId offsetId = 0;
			PeerData *offsetPeer = nullptr;
			bool scanning = true;
			bool cancelled = false;
			base::Timer nextTimer;
		};
		const auto state = std::make_shared<State>(session);

		const auto statusLabel = box->addRow(
			object_ptr<Ui::FlatLabel>(
				box,
				Tr::Value(
					QString::fromUtf8("Сканирование каналов и чатов..."),
					u"Scanning channels and chats..."_q),
				st::boxDividerLabel),
			style::margins(
				st::boxRowPadding.left(),
				2,
				st::boxRowPadding.right(),
				8));
		const auto weakStatus = QPointer<Ui::FlatLabel>(statusLabel);

		const auto listContainer = box->addRow(
			object_ptr<Ui::VerticalLayout>(box),
			QMargins());
		const auto weakList = QPointer<Ui::VerticalLayout>(listContainer);
		SubscribeUserpicRepaint(session, listContainer, box->lifetime());

		const auto classifyPeer = [=](not_null<PeerData*> peer) -> bool {
			bool isCreator = false;
			bool isAdmin = false;
			if (const auto ch = peer->asChannel()) {
				if (!ch->amIn()) {
					return false;
				}
				if (ch->amCreator()) {
					isCreator = true;
				} else if (ch->hasAdminRights()) {
					isAdmin = true;
				}
			} else if (const auto chat = peer->asChat()) {
				if (!chat->amIn()) {
					return false;
				}
				if (chat->amCreator()) {
					isCreator = true;
				} else if (chat->hasAdminRights()) {
					isAdmin = true;
				}
			} else {
				return false;
			}

			if (isCreator) {
				if (state->creatorIds.contains(peer->id.value)) {
					return false;
				}
				state->creatorIds.insert(peer->id.value);
				state->creators.push_back(peer);
				if (state->adminIds.remove(peer->id.value)) {
					state->admins.erase(
						std::remove_if(
							state->admins.begin(),
							state->admins.end(),
							[&](not_null<PeerData*> p) { return p->id == peer->id; }),
						state->admins.end());
				}
				return true;
			}
			if (isAdmin) {
				if (state->creatorIds.contains(peer->id.value)
					|| state->adminIds.contains(peer->id.value)) {
					return false;
				}
				state->adminIds.insert(peer->id.value);
				state->admins.push_back(peer);
				return true;
			}
			return false;
		};

		const auto collectLoadedList = [=](not_null<Dialogs::MainList*> list) {
			for (const auto &row : list->indexed()->all()) {
				if (const auto h = row->history()) {
					classifyPeer(h->peer);
				}
			}
		};
		collectLoadedList(session->data().chatsList());
		if (const auto archive = session->data().folderLoaded(Data::Folder::kId)) {
			collectLoadedList(archive->chatsList());
		}

		const auto updateStatus = [=] {
			if (const auto lbl = weakStatus.data()) {
				if (state->scanning) {
					lbl->setText(Tr::Get(
						QString::fromUtf8("Сканирование каналов и чатов... Создатель: %1 | Администратор: %2")
							.arg(state->creators.size())
							.arg(state->admins.size()),
						u"Scanning channels and chats... Creator: %1 | Administrator: %2"_q
							.arg(state->creators.size())
							.arg(state->admins.size())));
				} else {
					lbl->setText(Tr::Get(
						QString::fromUtf8("Готово. Создатель: %1 | Администратор: %2")
							.arg(state->creators.size())
							.arg(state->admins.size()),
						u"Done. Creator: %1 | Administrator: %2"_q
							.arg(state->creators.size())
							.arg(state->admins.size())));
				}
			}
		};

		const auto rebuildList = [=] {
			const auto container = weakList.data();
			if (!container) {
				return;
			}
			const auto b = weakBox.data();
			const auto savedScroll = b ? b->scrollTop() : 0;
			container->setUpdatesEnabled(false);
			container->clear();

			struct RowState {
				bool hovered = false;
			};

			const auto addCategory = [&](
					const QString &title,
					std::vector<not_null<PeerData*>> peers) {
				std::sort(peers.begin(), peers.end(), [](not_null<PeerData*> a, not_null<PeerData*> b) {
					return QString::localeAwareCompare(
						a->rawName().toLower(),
						b->rawName().toLower()) < 0;
				});

				Ui::AddSubsectionTitle(
					container,
					rpl::single(QString::fromLatin1("%1 (%2)").arg(title).arg(peers.size())));

				if (peers.empty()) {
					container->add(
						object_ptr<Ui::FlatLabel>(
							container,
							Tr::Value(
								QString::fromUtf8("Пока ничего нет."),
								u"None found."_q),
							st::boxDividerLabel),
						style::margins(
							st::boxRowPadding.left(),
							4,
							st::boxRowPadding.right(),
							10));
					return;
				}

				for (const auto peer : peers) {
					const auto peerIdVal = peer->id.value;
					const auto row = container->add(
						object_ptr<Ui::RpWidget>(container),
						QMargins());
					row->resize(row->width(), style::ConvertScale(58));
					row->setCursor(style::cur_pointer);
					const auto rs = row->lifetime().make_state<RowState>();

					base::install_event_filter(row, [=](not_null<QEvent*> e) {
						if (e->type() == QEvent::Enter) {
							rs->hovered = true;
							row->update();
						} else if (e->type() == QEvent::Leave) {
							rs->hovered = false;
							row->update();
						} else if (e->type() == QEvent::MouseButtonRelease) {
							const auto me = static_cast<QMouseEvent*>(e.get());
							if (me->button() == Qt::LeftButton) {
								const auto targetPeerId = peer->id;
								crl::on_main(weakController, [=] {
									if (const auto strong = weakController.get()) {
										strong->window().hideSettingsAndLayer();
										strong->showPeerHistory(targetPeerId);
									}
								});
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
						if (rs->hovered) {
							p.fillRect(0, 0, w, h, st::windowBgOver);
						}
						const auto padL = st::boxRowPadding.left();
						const auto padR = st::boxRowPadding.right();
						const auto avSize = style::ConvertScale(40);
						auto it = state->userpics.find(peerIdVal);
						if (it == state->userpics.end()) {
							it = state->userpics.insert(peerIdVal, peer->createUserpicView());
						}
						peer->paintUserpic(p, it.value(), padL, (h - avSize) / 2, avSize);

						const auto tx = padL + avSize + style::ConvertScale(12);
						const auto tw = std::max(40, w - padR - tx);
						const auto f1 = st::semiboldFont;
						const auto f2 = st::normalFont;
						const auto tot = f1->height + f2->height + 2;
						const auto y0 = (h - tot) / 2;

						p.setFont(f1);
						p.setPen(st::windowFg);
						p.drawText(tx, y0 + f1->ascent, f1->elided(peer->rawName(), tw));

						auto sub = peer->isBroadcast()
							? Tr::Get(QString::fromUtf8("Канал"), u"Channel"_q)
							: Tr::Get(QString::fromUtf8("Группа"), u"Group"_q);
						const auto members = PeerMembersCount(peer);
						const auto uname = peer->rawUsername().trimmed();
						if (!uname.isEmpty()) {
							sub += u" @"_q + uname;
						}
						if (members > 0) {
							sub += u" ("_q + FormatCountSpaced(members) + ')';
						}
						p.setFont(f2);
						p.setPen(st::windowSubTextFg);
						p.drawText(tx, y0 + f1->height + 2 + f2->ascent, f2->elided(sub, tw));
					}, row->lifetime());
				}
			};

			addCategory(
				Tr::Get(QString::fromUtf8("Создатель"), u"Creator"_q),
				state->creators);
			Ui::AddSkip(container, 6);
			Ui::AddDivider(container);
			Ui::AddSkip(container, 6);
			addCategory(
				Tr::Get(QString::fromUtf8("Администратор"), u"Administrator"_q),
				state->admins);

			if (b) {
				container->resizeToWidth(b->width());
				if (savedScroll > 0) {
					b->scrollToY(savedScroll);
				}
			}
			container->setUpdatesEnabled(true);
		};

		const auto stepDialogs = std::make_shared<Fn<void()>>();
		*stepDialogs = [=] {
			if (state->cancelled || !state->scanning) {
				return;
			}
			const auto flags = MTPmessages_GetDialogs::Flag::f_folder_id;
			state->activeReqId = state->api.request(MTPmessages_GetDialogs(
				MTP_flags(flags),
				MTP_int(state->folderId),
				MTP_int(state->offsetDate),
				MTP_int(int(std::clamp(state->offsetId.bare, int64(0), int64(0x3FFFFFFF)))),
				state->offsetPeer ? state->offsetPeer->input() : MTP_inputPeerEmpty(),
				MTP_int(kDialogsPageLimit),
				MTP_long(0)
			)).done([=](const MTPmessages_Dialogs &result) {
				state->activeReqId = 0;
				if (state->cancelled) {
					return;
				}
				const QVector<MTPDialog> *dialogs = nullptr;
				const QVector<MTPMessage> *messages = nullptr;
				bool folderDone = false;

				result.match([&](const MTPDmessages_dialogsNotModified &) {
					folderDone = true;
				}, [&](const MTPDmessages_dialogs &data) {
					session->data().processUsers(data.vusers());
					session->data().processChats(data.vchats());
					dialogs = &data.vdialogs().v;
					messages = &data.vmessages().v;
					folderDone = true;
				}, [&](const MTPDmessages_dialogsSlice &data) {
					session->data().processUsers(data.vusers());
					session->data().processChats(data.vchats());
					dialogs = &data.vdialogs().v;
					messages = &data.vmessages().v;
				});

				bool foundNew = false;
				if (dialogs && !dialogs->isEmpty()) {
					QHash<quint64, QHash<int64, int32>> msgDates;
					if (messages) {
						for (const auto &m : *messages) {
							m.match([&](const MTPDmessage &d) {
								const auto pid = peerFromMTP(d.vpeer_id()).value;
								msgDates[pid][d.vid().v] = d.vdate().v;
							}, [&](const MTPDmessageService &d) {
								const auto pid = peerFromMTP(d.vpeer_id()).value;
								msgDates[pid][d.vid().v] = d.vdate().v;
							}, [&](const MTPDmessageEmpty &) {
							});
						}
					}

					int32 lastDate = state->offsetDate;
					MsgId lastId = state->offsetId;
					PeerData *lastPeer = state->offsetPeer;

					for (const auto &dlg : *dialogs) {
						if (dlg.type() == mtpc_dialog) {
							const auto &d = dlg.c_dialog();
							const auto pid = peerFromMTP(d.vpeer());
							if (const auto peer = session->data().peerLoaded(pid)) {
								foundNew |= classifyPeer(peer);
								const auto topMsg = MsgId(d.vtop_message().v);
								const auto dDate = msgDates.value(pid.value).value(topMsg.bare, 0);
								if (dDate > 0) {
									lastDate = dDate;
									lastId = topMsg;
									lastPeer = peer;
								}
							}
						}
					}

					if (int(dialogs->size()) < kDialogsPageLimit
						|| (lastDate == state->offsetDate && lastId == state->offsetId && lastPeer == state->offsetPeer)) {
						folderDone = true;
					} else {
						state->offsetDate = lastDate;
						state->offsetId = lastId;
						state->offsetPeer = lastPeer;
					}
				} else {
					folderDone = true;
				}

				if (folderDone) {
					if (state->folderId == 0) {
						state->folderId = 1;
						state->offsetDate = 0;
						state->offsetId = 0;
						state->offsetPeer = nullptr;
					} else {
						state->scanning = false;
					}
				}

				updateStatus();
				if (foundNew || !state->scanning) {
					rebuildList();
				}
				if (state->scanning && !state->cancelled) {
					state->nextTimer.callOnce(kRequestDelayMs);
				}
			}).fail([=](const MTP::Error &error) {
				state->activeReqId = 0;
				if (state->cancelled) {
					return;
				}
				const auto errType = error.type();
				if (errType.startsWith(u"FLOOD_WAIT_"_q)) {
					bool ok = false;
					const auto waitSec = errType.mid(11).toInt(&ok);
					if (ok && waitSec > 0 && waitSec <= 60) {
						state->nextTimer.callOnce((waitSec + 1) * 1000);
						return;
					}
				}
				if (state->folderId == 0) {
					state->folderId = 1;
					state->offsetDate = 0;
					state->offsetId = 0;
					state->offsetPeer = nullptr;
					state->nextTimer.callOnce(kRequestDelayMs);
				} else {
					state->scanning = false;
					updateStatus();
					rebuildList();
				}
			}).send();
		};

		state->nextTimer.setCallback([=] {
			(*stepDialogs)();
		});

		box->addButton(tr::lng_close(), [=] {
			box->closeBox();
		});

		box->lifetime().add([=] {
			state->cancelled = true;
			state->scanning = false;
			state->nextTimer.cancel();
			state->nextTimer.setCallback(nullptr);
			if (state->activeReqId) {
				state->api.request(std::exchange(state->activeReqId, 0)).cancel();
			}
		});

		updateStatus();
		rebuildList();
		(*stepDialogs)();
	}));
}

namespace {

struct ReferencePhotoInfo {
	QString filePath;
	QString fileName;
	QSize dimensions;
	int64 fileSize = 0;
	QImage preview;
	std::vector<FrameFingerprint> fingerprints;
	bool valid = false;
};

[[nodiscard]] ReferencePhotoInfo ExtractReferencePhotoInfo(const QString &filePath) {
	ReferencePhotoInfo out;
	out.filePath = filePath;
	const auto fi = QFileInfo(filePath);
	out.fileName = fi.fileName();
	out.fileSize = fi.size();
	QImage img(filePath);
	if (img.isNull() || img.width() <= 0 || img.height() <= 0) {
		return out;
	}
	out.dimensions = img.size();
	out.preview = (img.width() > 320 || img.height() > 320)
		? img.scaled(320, 320, Qt::KeepAspectRatio, Qt::SmoothTransformation)
		: img;
	const auto fpMain = ComputeFingerprint(out.preview);
	if (fpMain.valid) {
		out.fingerprints.push_back(fpMain);
	}
	if (out.preview.width() >= 40 && out.preview.height() >= 40) {
		const auto dx = std::max(1, out.preview.width() / 25);
		const auto dy = std::max(1, out.preview.height() / 25);
		const auto trimmed = out.preview.copy(
			dx,
			dy,
			out.preview.width() - dx * 2,
			out.preview.height() - dy * 2);
		const auto fpTrim = ComputeFingerprint(trimmed);
		if (fpTrim.valid) {
			out.fingerprints.push_back(fpTrim);
		}
	}
	out.valid = !out.fingerprints.empty();
	return out;
}

[[nodiscard]] QImage ReadCrispPhotoThumb(
		const std::shared_ptr<Data::PhotoMedia> &pv,
		bool allowInlineFallback) {
	if (!pv) {
		return QImage();
	}
	if (const auto img = pv->image(Data::PhotoSize::Small)) {
		return img->pix().toImage();
	}
	if (const auto img = pv->image(Data::PhotoSize::Thumbnail)) {
		return img->pix().toImage();
	}
	if (const auto img = pv->image(Data::PhotoSize::Large)) {
		return img->pix().toImage();
	}
	if (allowInlineFallback) {
		if (const auto it = pv->thumbnailInline()) {
			return it->pix().toImage();
		}
	}
	return QImage();
}

struct PhotoMatchResult {
	not_null<PeerData*> peer;
	MsgId msgId = 0;
	int64 dateUnix = 0;
	int visualScore = -1;
	bool exactSizeMatch = false;
	QImage thumb;
	std::shared_ptr<Data::PhotoMedia> photoView;
	std::shared_ptr<Data::DocumentMedia> docView;
};

struct PendingPhotoCandidate {
	not_null<PeerData*> peer;
	FullMsgId fullId;
	std::shared_ptr<Data::PhotoMedia> photoView;
	std::shared_ptr<Data::DocumentMedia> docView;
	int64 dateUnix = 0;
	bool exactResolution = false;
	crl::time queuedAt = 0;
};

struct PhotoSearchSession;

void OpenPhotoSearchResultsBox(
	not_null<Window::SessionController*> controller,
	const std::shared_ptr<PhotoSearchSession> &sessionState);

struct ActivePhotoSearchHolder {
	std::shared_ptr<PhotoSearchSession> session;
};

ActivePhotoSearchHolder &ActivePhotoSearch();
void DestroyPhotoSearchFloatingPill();
void SyncPhotoSearchFloatingPill(
	const std::shared_ptr<PhotoSearchSession> &sessionState);

struct PhotoSearchSession : std::enable_shared_from_this<PhotoSearchSession> {
	PhotoSearchSession(
		not_null<Window::SessionController*> ctrl,
		ReferencePhotoInfo refInfo,
		std::vector<not_null<PeerData*>> targetPeers,
		int32 minTs,
		int32 maxTs,
		bool allowDiffRes)
	: session(&ctrl->session())
	, accountId(ctrl->session().userId().bare)
	, accountName(ctrl->session().user()->rawName().trimmed())
	, api(&ctrl->session().mtp())
	, ref(std::move(refInfo))
	, peers(std::move(targetPeers))
	, minDate(minTs)
	, maxDate(maxTs)
	, allowDifferentResolution(allowDiffRes) {
		session->downloaderTaskFinished(
		) | rpl::on_next([=] {
			processPendingVisual();
			if (onThumbUpdated) {
				onThumbUpdated();
			}
		}, sessionLifetime);

		nextTimer.setCallback([=] {
			stepSearch();
		});
		visualTimer.setCallback([=] {
			processPendingVisual();
		});
	}

	~PhotoSearchSession() {
		stopAll();
	}

	void stopAll() {
		cancelled = true;
		running = false;
		nextTimer.cancel();
		visualTimer.cancel();
		if (activeReqId) {
			api.request(std::exchange(activeReqId, 0)).cancel();
		}
		pendingVisual.clear();
		sessionLifetime.destroy();
	}

	void stopByUser() {
		cancelled = true;
		running = false;
		nextTimer.cancel();
		visualTimer.cancel();
		if (activeReqId) {
			api.request(std::exchange(activeReqId, 0)).cancel();
		}
		pendingVisual.clear();
		notifyStatus();
		if (results.empty() && onResultsChanged) {
			onResultsChanged();
		}
	}

	void skipCurrentPeer() {
		if (cancelled || !running || currentPeerIdx >= int(peers.size())) {
			return;
		}
		nextTimer.cancel();
		if (activeReqId) {
			api.request(std::exchange(activeReqId, 0)).cancel();
		}
		++currentPeerIdx;
		currentFilterPass = 0;
		peerStartOffsetResolved = false;
		peerStartOffsetId = 0;
		offsetId = 0;
		if (currentPeerIdx >= int(peers.size())) {
			running = false;
			notifyStatus();
			if (pendingVisual.empty() && results.empty() && onResultsChanged) {
				onResultsChanged();
			}
			return;
		}
		notifyStatus();
		stepSearch();
	}

	void start() {
		const auto weakSelf = std::weak_ptr<PhotoSearchSession>(shared_from_this());
		session->lifetime().add([weakSelf] {
			if (const auto self = weakSelf.lock()) {
				self->minimized = false;
				self->stopAll();
				DestroyPhotoSearchFloatingPill();
				if (ActivePhotoSearch().session == self) {
					ActivePhotoSearch().session.reset();
				}
			}
		});
		stepSearch();
	}

	[[nodiscard]] QString statusText() const {
		QString line1;
		if (cancelled) {
			line1 = Tr::Get(
				QString::fromUtf8("Поиск остановлен"),
				u"Search stopped"_q);
		} else if (!running && pendingVisual.empty()) {
			line1 = Tr::Get(
				QString::fromUtf8("Поиск завершён"),
				u"Search finished"_q);
		} else if (currentPeerIdx < int(peers.size())) {
			line1 = Tr::Get(
				QString::fromUtf8("Поиск: %1 (%2/%3)")
					.arg(peers[currentPeerIdx]->rawName())
					.arg(currentPeerIdx + 1)
					.arg(peers.size()),
				u"Searching: %1 (%2/%3)"_q
					.arg(peers[currentPeerIdx]->rawName())
					.arg(currentPeerIdx + 1)
					.arg(peers.size()));
		} else {
			line1 = Tr::Get(
				QString::fromUtf8("Сравнение изображений (%1)...")
					.arg(pendingVisual.size()),
				u"Comparing images (%1)..."_q
					.arg(pendingVisual.size()));
		}
		const auto line2 = Tr::Get(
			QString::fromUtf8("Проверено фото: %1   Найдено: %2")
				.arg(scannedPhotos)
				.arg(results.size()),
			u"Checked photos: %1   Found: %2"_q
				.arg(scannedPhotos)
				.arg(results.size()));
		return line1 + '\n' + line2;
	}

	void notifyStatus() {
		if (onStatusChanged) {
			onStatusChanged();
		}
		if (minimized) {
			SyncPhotoSearchFloatingPill(shared_from_this());
		}
	}

	void addMatch(PhotoMatchResult match) {
		const auto key = (match.peer->id.value << 24) ^ uint64(match.msgId.bare);
		if (seenKeys.contains(key)) {
			return;
		}
		seenKeys.insert(key);
		results.push_back(std::move(match));
		notifyStatus();
		if (onResultsChanged) {
			onResultsChanged();
		}
	}

	void processPendingVisual() {
		if (pendingVisual.empty()) {
			return;
		}
		const auto now = crl::now();
		bool changed = false;
		std::vector<PhotoMatchResult> readyMatches;
		for (auto it = pendingVisual.begin(); it != pendingVisual.end(); ) {
			const auto &cand = *it;
			QImage thumbImg;
			bool hasFull = false;
			if (cand.photoView) {
				thumbImg = ReadCrispPhotoThumb(cand.photoView, false);
				hasFull = !thumbImg.isNull();
			} else if (cand.docView) {
				if (const auto t = cand.docView->thumbnail()) {
					thumbImg = t->pix().toImage();
					hasFull = !thumbImg.isNull();
				}
			}
			const auto timedOut = (now - cand.queuedAt > 8000);
			if (!hasFull && !timedOut) {
				++it;
				continue;
			}
			if (!hasFull) {
				if (cand.photoView) {
					thumbImg = ReadCrispPhotoThumb(cand.photoView, true);
				} else if (cand.docView) {
					thumbImg = ReadCrispDocumentThumb(cand.docView, true);
				}
			}
			int score = -1;
			if (!thumbImg.isNull()) {
				const auto fp = ComputeFingerprint(thumbImg);
				score = BestFingerprintSimilarity(ref.fingerprints, fp);
			}
			const auto minScore = cand.exactResolution ? 74 : 76;
			if (score >= minScore) {
				if (cand.docView) {
					cand.docView->goodThumbnailWanted();
				}
				readyMatches.push_back(PhotoMatchResult{
					.peer = cand.peer,
					.msgId = cand.fullId.msg,
					.dateUnix = cand.dateUnix,
					.visualScore = score,
					.exactSizeMatch = false,
					.thumb = hasFull ? thumbImg : QImage(),
					.photoView = cand.photoView,
					.docView = cand.docView,
				});
			}
			it = pendingVisual.erase(it);
			changed = true;
		}
		for (auto &m : readyMatches) {
			addMatch(std::move(m));
		}
		if (changed) {
			notifyStatus();
			if (!running && pendingVisual.empty() && results.empty() && onResultsChanged) {
				onResultsChanged();
			}
		}
		if (!pendingVisual.empty() && !cancelled) {
			visualTimer.callOnce(350);
		}
	}

	void advancePassOrPeer() {
		++currentFilterPass;
		if (currentFilterPass < 2) {
			offsetId = peerStartOffsetId;
		} else {
			++currentPeerIdx;
			currentFilterPass = 0;
			peerStartOffsetResolved = false;
			peerStartOffsetId = 0;
			offsetId = 0;
		}
	}

	void stepSearch() {
		if (cancelled || !running) {
			return;
		}
		if (currentPeerIdx >= int(peers.size())) {
			running = false;
			notifyStatus();
			if (pendingVisual.empty() && results.empty() && onResultsChanged) {
				onResultsChanged();
			}
			return;
		}
		const auto peer = peers[currentPeerIdx];
		notifyStatus();

		const auto weakSelf = std::weak_ptr<PhotoSearchSession>(shared_from_this());

		if (!peerStartOffsetResolved) {
			peerStartOffsetResolved = true;
			if (maxDate > 0) {
				activeReqId = api.request(MTPmessages_GetHistory(
					peer->input(),
					MTP_int(0),
					MTP_int(maxDate + 1),
					MTP_int(0),
					MTP_int(1),
					MTP_int(0),
					MTP_int(0),
					MTP_long(0)
				)).done([weakSelf](const MTPmessages_Messages &result) {
					const auto self = weakSelf.lock();
					if (!self) {
						return;
					}
					self->activeReqId = 0;
					if (self->cancelled) {
						return;
					}
					const QVector<MTPMessage> *messages = nullptr;
					switch (result.type()) {
					case mtpc_messages_messages:
						messages = &result.c_messages_messages().vmessages().v;
						break;
					case mtpc_messages_messagesSlice:
						messages = &result.c_messages_messagesSlice().vmessages().v;
						break;
					case mtpc_messages_channelMessages:
						messages = &result.c_messages_channelMessages().vmessages().v;
						break;
					default:
						break;
					}
					MsgId resolvedId = 0;
					if (messages && !messages->isEmpty()) {
						messages->front().match([&](const MTPDmessage &d) {
							resolvedId = MsgId(d.vid().v);
						}, [&](const MTPDmessageService &d) {
							resolvedId = MsgId(d.vid().v);
						}, [&](const MTPDmessageEmpty &) {
						});
					}
					if (resolvedId > 0) {
						self->peerStartOffsetId = MsgId(resolvedId.bare + 10);
						self->offsetId = self->peerStartOffsetId;
						self->nextTimer.callOnce(kRequestDelayMs);
					} else {
						++self->currentPeerIdx;
						self->currentFilterPass = 0;
						self->peerStartOffsetResolved = false;
						self->peerStartOffsetId = 0;
						self->offsetId = 0;
						self->notifyStatus();
						self->nextTimer.callOnce(kRequestDelayMs);
					}
				}).fail([weakSelf] {
					const auto self = weakSelf.lock();
					if (!self) {
						return;
					}
					self->activeReqId = 0;
					if (self->cancelled) {
						return;
					}
					self->peerStartOffsetId = 0;
					self->offsetId = 0;
					self->nextTimer.callOnce(kRequestDelayMs);
				}).send();
				return;
			}
		}

		const auto filter = (currentFilterPass == 0)
			? MTP_inputMessagesFilterPhotos()
			: MTP_inputMessagesFilterDocument();

		const auto mtpOffsetId = int(std::clamp(
			offsetId.bare,
			int64(0),
			int64(0x3FFFFFFF)));
		activeReqId = api.request(MTPmessages_Search(
			MTP_flags(0),
			peer->input(),
			MTP_string(QString()),
			MTP_inputPeerEmpty(),
			MTPInputPeer(),
			MTPVector<MTPReaction>(),
			MTP_int(0),
			filter,
			MTP_int(0),
			MTP_int(0),
			MTP_int(mtpOffsetId),
			MTP_int(0),
			MTP_int(kVideoSearchPageLimit),
			MTP_int(0),
			MTP_int(0),
			MTP_long(0)
		)).done([weakSelf, peer](const MTPmessages_Messages &result) {
			const auto self = weakSelf.lock();
			if (!self) {
				return;
			}
			self->activeReqId = 0;
			if (self->cancelled) {
				return;
			}
			const QVector<MTPMessage> *messages = nullptr;
			bool passExhausted = false;
			switch (result.type()) {
			case mtpc_messages_messages: {
				const auto &d = result.c_messages_messages();
				self->session->data().processUsers(d.vusers());
				self->session->data().processChats(d.vchats());
				peer->processTopics(d.vtopics());
				messages = &d.vmessages().v;
				passExhausted = true;
			} break;
			case mtpc_messages_messagesSlice: {
				const auto &d = result.c_messages_messagesSlice();
				self->session->data().processUsers(d.vusers());
				self->session->data().processChats(d.vchats());
				peer->processTopics(d.vtopics());
				messages = &d.vmessages().v;
			} break;
			case mtpc_messages_channelMessages: {
				const auto &d = result.c_messages_channelMessages();
				self->session->data().processUsers(d.vusers());
				self->session->data().processChats(d.vchats());
				peer->processTopics(d.vtopics());
				messages = &d.vmessages().v;
			} break;
			case mtpc_messages_messagesNotModified:
				passExhausted = true;
				break;
			}

			auto minId = self->offsetId;
			const auto refW = self->ref.dimensions.width();
			const auto refH = self->ref.dimensions.height();
			const auto refAspect = (refH > 0) ? (double(refW) / double(refH)) : 1.0;

			if (!messages || messages->isEmpty()) {
				passExhausted = true;
			} else {
				for (const auto &msg : *messages) {
					const auto item = self->session->data().addNewMessage(
						msg,
						MessageFlags(),
						NewMessageType::Existing);
					if (!item) {
						continue;
					}
					if (!minId || item->id < minId) {
						minId = item->id;
					}
					const auto ts = int64(item->date());
					if (self->minDate > 0 && ts < int64(self->minDate)) {
						passExhausted = true;
						continue;
					}
					if (self->maxDate > 0 && ts > int64(self->maxDate)) {
						continue;
					}
					const auto scanKey = (peer->id.value << 24) ^ uint64(item->id.bare);
					if (self->scannedKeys.contains(scanKey)) {
						continue;
					}
					const auto media = item->media();
					if (!media) {
						continue;
					}
					if (const auto photo = media->photo()) {
						self->scannedKeys.insert(scanKey);
						++self->scannedPhotos;

						auto pv = photo->createMediaView();
						if (!pv) {
							continue;
						}
						auto dims = pv->size(Data::PhotoSize::Large);
						if (dims.isEmpty()) {
							dims = pv->size(Data::PhotoSize::Small);
						}
						if (dims.isEmpty()) {
							dims = pv->size(Data::PhotoSize::Thumbnail);
						}
						const auto exactRes = !dims.isEmpty()
							&& ((dims.width() == refW && dims.height() == refH)
								|| (dims.width() == refH && dims.height() == refW));
						if (!exactRes) {
							if (!self->allowDifferentResolution) {
								continue;
							}
							if (!dims.isEmpty()) {
								const auto docAspect = double(dims.width()) / double(std::max(1, dims.height()));
								const auto invAspect = double(dims.height()) / double(std::max(1, dims.width()));
								const auto diff1 = std::abs(docAspect - refAspect) / std::max(0.1, refAspect);
								const auto diff2 = std::abs(invAspect - refAspect) / std::max(0.1, refAspect);
								if (std::min(diff1, diff2) > 0.25) {
									continue;
								}
							}
						}
						const auto loaded = ReadCrispPhotoThumb(pv, false);
						if (!loaded.isNull()) {
							const auto fp = ComputeFingerprint(loaded);
							const auto score = BestFingerprintSimilarity(self->ref.fingerprints, fp);
							const auto minScore = exactRes ? 74 : 76;
							if (score >= minScore) {
								self->addMatch(PhotoMatchResult{
									.peer = peer,
									.msgId = item->id,
									.dateUnix = ts,
									.visualScore = score,
									.exactSizeMatch = false,
									.thumb = loaded,
									.photoView = std::move(pv),
								});
							}
						} else {
							pv->wanted(Data::PhotoSize::Small, Data::FileOrigin(item->fullId()));
							self->pendingVisual.push_back(PendingPhotoCandidate{
								.peer = peer,
								.fullId = item->fullId(),
								.photoView = std::move(pv),
								.dateUnix = ts,
								.exactResolution = exactRes,
								.queuedAt = crl::now(),
							});
							if (!self->visualTimer.isActive()) {
								self->visualTimer.callOnce(350);
							}
						}
					} else if (const auto doc = media->document()) {
						const auto fname = doc->filename().toLower();
						const auto isImageDoc = doc->isImage()
							|| doc->mimeString().startsWith(u"image/"_q, Qt::CaseInsensitive)
							|| fname.endsWith(u".png"_q)
							|| fname.endsWith(u".jpg"_q)
							|| fname.endsWith(u".jpeg"_q)
							|| fname.endsWith(u".webp"_q)
							|| fname.endsWith(u".bmp"_q);
						if (!isImageDoc || doc->sticker()) {
							continue;
						}
						self->scannedKeys.insert(scanKey);
						++self->scannedPhotos;

						const auto exactSize = (self->ref.fileSize > 4096)
							&& (doc->size == self->ref.fileSize);
						if (exactSize) {
							auto mv = doc->createMediaView();
							QImage crispThumb;
							if (mv) {
								mv->goodThumbnailWanted();
								if (!mv->thumbnail() && doc->hasThumbnail()) {
									mv->thumbnailWanted(Data::FileOrigin(item->fullId()));
								}
								crispThumb = ReadCrispDocumentThumb(mv, false);
							}
							self->addMatch(PhotoMatchResult{
								.peer = peer,
								.msgId = item->id,
								.dateUnix = ts,
								.visualScore = 100,
								.exactSizeMatch = true,
								.thumb = crispThumb,
								.docView = std::move(mv),
							});
							continue;
						}

						const auto dims = doc->dimensions;
						const auto exactRes = !dims.isEmpty()
							&& ((dims.width() == refW && dims.height() == refH)
								|| (dims.width() == refH && dims.height() == refW));
						if (!exactRes) {
							if (!self->allowDifferentResolution) {
								continue;
							}
							if (!dims.isEmpty()) {
								const auto docAspect = double(dims.width()) / double(std::max(1, dims.height()));
								const auto invAspect = double(dims.height()) / double(std::max(1, dims.width()));
								const auto diff1 = std::abs(docAspect - refAspect) / std::max(0.1, refAspect);
								const auto diff2 = std::abs(invAspect - refAspect) / std::max(0.1, refAspect);
								if (std::min(diff1, diff2) > 0.25) {
									continue;
								}
							}
						}

						auto mv = doc->createMediaView();
						if (mv && mv->thumbnail()) {
							const auto img = mv->thumbnail()->pix().toImage();
							const auto fp = ComputeFingerprint(img);
							const auto score = BestFingerprintSimilarity(self->ref.fingerprints, fp);
							const auto minScore = exactRes ? 74 : 76;
							if (score >= minScore) {
								mv->goodThumbnailWanted();
								self->addMatch(PhotoMatchResult{
									.peer = peer,
									.msgId = item->id,
									.dateUnix = ts,
									.visualScore = score,
									.exactSizeMatch = false,
									.thumb = img,
									.docView = std::move(mv),
								});
							}
						} else if (mv && doc->hasThumbnail()) {
							mv->thumbnailWanted(Data::FileOrigin(item->fullId()));
							self->pendingVisual.push_back(PendingPhotoCandidate{
								.peer = peer,
								.fullId = item->fullId(),
								.docView = std::move(mv),
								.dateUnix = ts,
								.exactResolution = exactRes,
								.queuedAt = crl::now(),
							});
							if (!self->visualTimer.isActive()) {
								self->visualTimer.callOnce(350);
							}
						}
					}
				}
				if (minId == self->offsetId || int(messages->size()) < kVideoSearchPageLimit) {
					passExhausted = true;
				} else {
					self->offsetId = minId;
				}
			}

			if (passExhausted) {
				self->advancePassOrPeer();
			}
			self->notifyStatus();
			self->nextTimer.callOnce(kRequestDelayMs);
		}).fail([weakSelf](const MTP::Error &error) {
			const auto self = weakSelf.lock();
			if (!self) {
				return;
			}
			self->activeReqId = 0;
			if (self->cancelled) {
				return;
			}
			const auto errType = error.type();
			if (errType.startsWith(u"FLOOD_WAIT_"_q)) {
				bool ok = false;
				const auto waitSec = errType.mid(11).toInt(&ok);
				if (ok && waitSec > 0 && waitSec <= 60) {
					self->notifyStatus();
					self->nextTimer.callOnce((waitSec + 1) * 1000);
					return;
				}
			}
			self->advancePassOrPeer();
			self->notifyStatus();
			self->nextTimer.callOnce(kRequestDelayMs);
		}).send();
	}

	not_null<Main::Session*> session;
	uint64 accountId = 0;
	QString accountName;
	MTP::Sender api;
	mtpRequestId activeReqId = 0;
	ReferencePhotoInfo ref;
	std::vector<not_null<PeerData*>> peers;
	int32 minDate = 0;
	int32 maxDate = 0;
	bool allowDifferentResolution = true;
	int currentPeerIdx = 0;
	int currentFilterPass = 0;
	bool peerStartOffsetResolved = false;
	MsgId peerStartOffsetId = 0;
	MsgId offsetId = 0;
	int scannedPhotos = 0;
	bool running = true;
	bool cancelled = false;
	bool minimized = false;
	std::vector<PhotoMatchResult> results;
	QSet<uint64> seenKeys;
	QSet<uint64> scannedKeys;
	std::vector<PendingPhotoCandidate> pendingVisual;
	base::Timer nextTimer;
	base::Timer visualTimer;
	rpl::lifetime sessionLifetime;

	Fn<void()> onStatusChanged;
	Fn<void()> onResultsChanged;
	Fn<void()> onThumbUpdated;
};

ActivePhotoSearchHolder &ActivePhotoSearch() {
	static ActivePhotoSearchHolder holder;
	static bool quitHooked = false;
	if (!quitHooked) {
		quitHooked = true;
		if (const auto app = QCoreApplication::instance()) {
			QObject::connect(app, &QCoreApplication::aboutToQuit, [] {
				DestroyPhotoSearchFloatingPill();
				if (ActivePhotoSearch().session) {
					ActivePhotoSearch().session->stopAll();
					ActivePhotoSearch().session.reset();
				}
			});
		}
	}
	return holder;
}

void DestroyPhotoSearchFloatingPill() {
	RemoveBgTaskPill(u"photo"_q);
}

void SyncPhotoSearchFloatingPill(
		const std::shared_ptr<PhotoSearchSession> &sessionState) {
	if (!sessionState || !sessionState->minimized) {
		DestroyPhotoSearchFloatingPill();
		return;
	}
	const auto found = int(sessionState->results.size());
	const auto isRunning = sessionState->running || !sessionState->pendingVisual.empty();
	const auto weakSession = std::weak_ptr<PhotoSearchSession>(sessionState);
	UpsertBgTaskPill({
		.key = u"photo"_q,
		.accountId = sessionState->accountId,
		.accountName = sessionState->accountName,
		.title = isRunning
			? Tr::Get(QString::fromUtf8("Поиск фото"), u"Photo search"_q)
			: Tr::Get(QString::fromUtf8("Результаты поиска"), u"Search results"_q),
		.subtitle = isRunning
			? Tr::Get(QString::fromUtf8("Найдено: %1...").arg(found), u"Found: %1..."_q.arg(found))
			: Tr::Get(QString::fromUtf8("Найдено: %1").arg(found), u"Found: %1"_q.arg(found)),
		.preview = sessionState->ref.preview,
		.icon = &st::infoIconMediaPhoto,
		.running = isRunning,
		.hasMatches = (found > 0),
		.onReopen = [weakSession](not_null<Window::SessionController*> ctrl) {
			if (const auto s = weakSession.lock()) {
				s->minimized = false;
				OpenPhotoSearchResultsBox(ctrl, s);
			}
		},
		.onDismiss = [weakSession] {
			if (const auto s = weakSession.lock()) {
				s->minimized = false;
				s->stopAll();
				if (ActivePhotoSearch().session == s) {
					ActivePhotoSearch().session.reset();
				}
			}
		},
	});
}

void OpenPhotoSearchResultsBox(
		not_null<Window::SessionController*> controller,
		const std::shared_ptr<PhotoSearchSession> &state) {
	state->minimized = false;
	DestroyPhotoSearchFloatingPill();

	controller->show(Box([=](not_null<Ui::GenericBox*> box) {
		box->setWidth(style::ConvertScale(640));
		box->setMaxHeight(style::ConvertScale(680));
		box->setTitle(Tr::Value(
			QString::fromUtf8("Результаты поиска"),
			u"Search Results"_q));

		const auto weakBox = QPointer<Ui::GenericBox>(box.get());
		const auto weakController = base::make_weak(controller);

		const auto statusLabel = box->addRow(
			object_ptr<Ui::FlatLabel>(
				box,
				rpl::single(state->statusText()),
				st::boxLabel),
			style::margins(
				st::boxRowPadding.left(),
				style::ConvertScale(4),
				st::boxRowPadding.right(),
				style::ConvertScale(6)));
		const auto weakStatus = QPointer<Ui::FlatLabel>(statusLabel);

		const auto refSummary = Tr::Get(
			QString::fromUtf8("Поиск по файлу: %1 (%2x%3)")
				.arg(state->ref.fileName)
				.arg(state->ref.dimensions.width())
				.arg(state->ref.dimensions.height()),
			u"Searching for file: %1 (%2x%3)"_q
				.arg(state->ref.fileName)
				.arg(state->ref.dimensions.width())
				.arg(state->ref.dimensions.height()));
		box->addRow(
			object_ptr<Ui::FlatLabel>(
				box,
				rpl::single(refSummary),
				st::boxDividerLabel),
			style::margins(
				st::boxRowPadding.left(),
				0,
				st::boxRowPadding.right(),
				style::ConvertScale(14)));

		const auto resultsContainer = box->addRow(
			object_ptr<Ui::VerticalLayout>(box),
			QMargins());
		const auto weakResults = QPointer<Ui::VerticalLayout>(resultsContainer);
		SubscribeUserpicRepaint(state->session, resultsContainer, box->lifetime());

		const auto leftStripPtr = std::make_shared<QPointer<LeftButtonsStrip>>();
		const auto stopBtnPtr = std::make_shared<QPointer<Ui::RoundButton>>();
		const auto skipBtnPtr = std::make_shared<QPointer<Ui::RoundButton>>();

		const auto syncLeftButtonsLayout = [=] {
			const auto strip = leftStripPtr->data();
			const auto sb = stopBtnPtr->data();
			const auto sk = skipBtnPtr->data();
			if (!strip || !sb || !sk) {
				return;
			}
			const auto showStop = state->running || !state->pendingVisual.empty();
			const auto showSkip = state->running && (state->currentPeerIdx < int(state->peers.size()));
			sb->setVisible(showStop);
			sk->setVisible(showSkip);
			if (!showStop && !showSkip) {
				strip->hide();
				return;
			}
			strip->show();
			const auto gap = style::ConvertScale(8);
			auto totalW = 0;
			auto maxH = 0;
			if (showStop) {
				sb->moveToLeft(0, 0);
				totalW += sb->width();
				maxH = std::max(maxH, sb->height());
			}
			if (showSkip) {
				if (totalW > 0) {
					totalW += gap;
				}
				sk->moveToLeft(totalW, 0);
				totalW += sk->width();
				maxH = std::max(maxH, sk->height());
			}
			strip->resize(totalW, maxH);
		};

		const auto refreshStatusUi = [=] {
			if (const auto lbl = weakStatus.data()) {
				lbl->setText(state->statusText());
			}
			syncLeftButtonsLayout();
		};

		const auto userpics = std::make_shared<QHash<quint64, Ui::PeerUserpicView>>();
		const auto rebuildResults = [=] {
			const auto container = weakResults.data();
			if (!container) {
				return;
			}
			const auto b = weakBox.data();
			const auto savedScroll = b ? b->scrollTop() : 0;
			container->setUpdatesEnabled(false);
			container->clear();
			if (state->results.empty()) {
				container->add(
					object_ptr<Ui::FlatLabel>(
						container,
						(state->running || !state->pendingVisual.empty())
							? Tr::Value(
								QString::fromUtf8("Идёт поиск совпадений..."),
								u"Searching for matches..."_q)
							: Tr::Value(
								QString::fromUtf8("Совпадений не найдено."),
								u"No matches found."_q),
						st::boxDividerLabel),
					style::margins(
						st::boxRowPadding.left(),
						16,
						st::boxRowPadding.right(),
						16));
				if (b) {
					container->resizeToWidth(b->width());
				}
				container->setUpdatesEnabled(true);
				return;
			}

			struct PeerGroup {
				not_null<PeerData*> peer;
				QString title;
				std::vector<const PhotoMatchResult*> items;
			};
			QHash<quint64, int> groupIdxByPeer;
			std::vector<PeerGroup> groups;
			for (const auto &res : state->results) {
				const auto key = res.peer->id.value;
				auto it = groupIdxByPeer.constFind(key);
				if (it == groupIdxByPeer.constEnd()) {
					groupIdxByPeer.insert(key, int(groups.size()));
					groups.push_back({
						.peer = res.peer,
						.title = res.peer->rawName().trimmed(),
					});
					groups.back().items.push_back(&res);
				} else {
					groups[it.value()].items.push_back(&res);
				}
			}
			std::sort(groups.begin(), groups.end(), [](const PeerGroup &a, const PeerGroup &b) {
				return QString::localeAwareCompare(a.title.toLower(), b.title.toLower()) < 0;
			});

			for (auto &group : groups) {
				Ui::AddDivider(container);
				const auto header = container->add(
					object_ptr<Ui::RpWidget>(container),
					QMargins());
				header->resize(header->width(), style::ConvertScale(52));
				const auto gPeer = group.peer;
				const auto gPeerKey = gPeer->id.value;
				if (!userpics->contains(gPeerKey)) {
					userpics->insert(gPeerKey, gPeer->createUserpicView());
				}
				const auto gTitle = group.title;
				const auto gCount = int(group.items.size());

				header->paintRequest() | rpl::on_next([=] {
					auto p = QPainter(header);
					auto hq = PainterHighQualityEnabler(p);
					const auto w = header->width();
					const auto h = header->height();
					const auto padL = st::boxRowPadding.left();
					const auto padR = st::boxRowPadding.right();
					const auto avSize = style::ConvertScale(36);
					auto &uv = (*userpics)[gPeerKey];
					gPeer->paintUserpic(p, uv, padL, (h - avSize) / 2, avSize);

					const auto countText = Tr::Get(
						QString::fromUtf8("Найдено: %1").arg(gCount),
						u"Found: %1"_q.arg(gCount));
					const auto badgeFont = st::normalFont;
					const auto badgeW = badgeFont->width(countText);
					p.setFont(badgeFont);
					p.setPen(st::windowSubTextFg);
					p.drawText(
						w - padR - badgeW,
						(h - badgeFont->height) / 2 + badgeFont->ascent,
						countText);

					const auto titleLeft = padL + avSize + style::ConvertScale(10);
					const auto titleW = std::max(40, w - padR - badgeW - titleLeft - style::ConvertScale(10));
					const auto titleFont = st::semiboldFont;
					p.setFont(titleFont);
					p.setPen(st::windowFg);
					p.drawText(
						titleLeft,
						(h - titleFont->height) / 2 + titleFont->ascent,
						titleFont->elided(gTitle, titleW));
				}, header->lifetime());

				std::map<int, std::vector<const PhotoMatchResult*>, std::greater<int>> byMonth;
				for (const auto *item : group.items) {
					byMonth[MonthSortKey(item->dateUnix)].push_back(item);
				}

				for (auto &[monthKey, monthItems] : byMonth) {
					Q_UNUSED(monthKey);
					std::sort(monthItems.begin(), monthItems.end(), [](const PhotoMatchResult *a, const PhotoMatchResult *b) {
						return a->dateUnix > b->dateUnix;
					});

					const auto monthTitle = FormatMonthYear(monthItems.front()->dateUnix);
					container->add(
						object_ptr<Ui::FlatLabel>(
							container,
							rpl::single(monthTitle),
							st::boxDividerLabel),
						style::margins(
							st::boxRowPadding.left(),
							4,
							st::boxRowPadding.right(),
							4));

					for (const auto *item : monthItems) {
						const auto rowPeer = item->peer;
						const auto rowMsgId = item->msgId;
						const auto rowThumb = item->thumb;
						const auto rowPv = item->photoView;
						const auto rowDv = item->docView;
						const auto dateText = FormatDateTimeShort(item->dateUnix);

						QString matchText;
						bool strongMatch = false;
						if (item->exactSizeMatch) {
							matchText = Tr::Get(
								QString::fromUtf8("Точное совпадение (100%)"),
								u"Exact match (100%)"_q);
							strongMatch = true;
						} else if (item->visualScore >= 0) {
							matchText = Tr::Get(
								QString::fromUtf8("Совпадение изображения: %1%").arg(item->visualScore),
								u"Image match: %1%"_q.arg(item->visualScore));
							strongMatch = (item->visualScore >= 76);
						} else {
							matchText = Tr::Get(
								QString::fromUtf8("Совпадение по метаданным"),
								u"Metadata match"_q);
						}

						const auto card = container->add(
							object_ptr<Ui::RpWidget>(container),
							style::margins(
								st::boxRowPadding.left(),
								3,
								st::boxRowPadding.right(),
								3));
						card->resize(card->width(), style::ConvertScale(66));

						const auto viewBtn = Ui::CreateChild<Ui::RoundButton>(
							card,
							Tr::Value(
								QString::fromUtf8("Посмотреть в чате"),
								u"View in chat"_q),
							st::defaultBoxButton);
						viewBtn->show();
						viewBtn->setClickedCallback([=] {
							crl::on_main(weakController, [=] {
								if (const auto strong = weakController.get()) {
									OpenPostInSeparateWindow(strong, rowPeer, rowMsgId);
								}
							});
						});

						card->sizeValue() | rpl::on_next([=](QSize sz) {
							viewBtn->moveToRight(
								style::ConvertScale(8),
								(sz.height() - viewBtn->height()) / 2,
								sz.width());
						}, card->lifetime());

						card->paintRequest() | rpl::on_next([=] {
							auto p = QPainter(card);
							auto hq = PainterHighQualityEnabler(p);
							const auto w = card->width();
							const auto h = card->height();

							QPainterPath bgPath;
							bgPath.addRoundedRect(QRect(0, 0, w, h), 8, 8);
							p.fillPath(bgPath, st::windowBgOver);

							const auto thumbW = style::ConvertScale(70);
							const auto thumbH = style::ConvertScale(52);
							const auto thumbRect = QRect(
								style::ConvertScale(8),
								(h - thumbH) / 2,
								thumbW,
								thumbH);
							p.save();
							QPainterPath tPath;
							tPath.addRoundedRect(thumbRect, 6, 6);
							p.setClipPath(tPath);
							p.fillRect(thumbRect, st::windowBgRipple);
							QImage paintThumb;
							if (rowPv) {
								paintThumb = ReadCrispPhotoThumb(rowPv, false);
							} else if (rowDv) {
								paintThumb = ReadCrispDocumentThumb(rowDv, false);
							}
							if (paintThumb.isNull() && !rowThumb.isNull()) {
								paintThumb = rowThumb;
							}
							if (paintThumb.isNull()) {
								if (rowPv) {
									paintThumb = ReadCrispPhotoThumb(rowPv, true);
								} else if (rowDv) {
									paintThumb = ReadCrispDocumentThumb(rowDv, true);
								}
							}
							if (!paintThumb.isNull()) {
								DrawCoverThumb(p, thumbRect, paintThumb);
							}
							p.restore();

							const auto textLeft = thumbRect.right() + style::ConvertScale(10);
							const auto btnX = (viewBtn->x() > textLeft)
								? viewBtn->x()
								: (w - viewBtn->width() - style::ConvertScale(8));
							const auto textRight = btnX - style::ConvertScale(8);
							const auto textW = std::max(40, textRight - textLeft);

							const auto line1Font = st::semiboldFont;
							const auto line2Font = st::normalFont;
							const auto totalH = line1Font->height + line2Font->height + 4;
							const auto topY = std::max(4, (h - totalH) / 2);

							p.setFont(line1Font);
							p.setPen(st::windowFg);
							p.drawText(
								textLeft,
								topY + line1Font->ascent,
								line1Font->elided(dateText, textW));

							p.setFont(line2Font);
							p.setPen(strongMatch ? st::windowActiveTextFg : st::windowSubTextFg);
							p.drawText(
								textLeft,
								topY + line1Font->height + 4 + line2Font->ascent,
								line2Font->elided(matchText, textW));
						}, card->lifetime());
					}
				}
			}

			if (b) {
				container->resizeToWidth(b->width());
				if (savedScroll > 0) {
					b->scrollToY(savedScroll);
				}
			}
			container->setUpdatesEnabled(true);
		};

		state->onStatusChanged = crl::guard(box, [=] {
			refreshStatusUi();
		});
		state->onResultsChanged = crl::guard(box, [=] {
			rebuildResults();
		});
		state->onThumbUpdated = crl::guard(box, [=] {
			RepaintChildWidgets(weakResults.data());
		});

		auto leftStrip = object_ptr<LeftButtonsStrip>(box);
		const auto rawStrip = leftStrip.data();
		*leftStripPtr = rawStrip;

		const auto stopBtn = Ui::CreateChild<Ui::RoundButton>(
			rawStrip,
			Tr::Value(QString::fromUtf8("Остановить"), u"Stop"_q),
			st::defaultBoxButton);
		stopBtn->setClickedCallback([=] {
			state->stopByUser();
			syncLeftButtonsLayout();
		});
		*stopBtnPtr = stopBtn;

		const auto skipBtn = Ui::CreateChild<Ui::RoundButton>(
			rawStrip,
			Tr::Value(
				QString::fromUtf8("Пропустить этот канал"),
				u"Skip this channel"_q),
			st::defaultBoxButton);
		skipBtn->setClickedCallback([=] {
			state->skipCurrentPeer();
			syncLeftButtonsLayout();
		});
		*skipBtnPtr = skipBtn;

		box->addLeftButton(std::move(leftStrip));
		syncLeftButtonsLayout();

		box->addButton(
			Tr::Value(QString::fromUtf8("Свернуть"), u"Minimize"_q),
			[=] {
				state->minimized = true;
				box->closeBox();
			});

		box->lifetime().add([=] {
			state->onStatusChanged = nullptr;
			state->onResultsChanged = nullptr;
			state->onThumbUpdated = nullptr;
			state->minimized = true;
			crl::on_main(state->session, [=] {
				if (ActivePhotoSearch().session == state && state->minimized) {
					SyncPhotoSearchFloatingPill(state);
				}
			});
		});

		refreshStatusUi();
		rebuildResults();
	}));
}

struct ForwardCommentMatchResult {
	MsgId msgId = 0;
	int64 dateUnix = 0;
	int count = 0;
	QString snippet;
	bool hasMedia = false;
	std::shared_ptr<Data::PhotoMedia> photoView;
	std::shared_ptr<Data::DocumentMedia> docView;
};

[[nodiscard]] QImage ExtractForwardCommentThumb(const ForwardCommentMatchResult &res) {
	if (res.photoView) {
		return ReadCrispPhotoThumb(res.photoView, true);
	}
	if (res.docView) {
		return ReadCrispDocumentThumb(res.docView, true);
	}
	return QImage();
}

struct ForwardCommentSearchSession;
void SyncForwardCommentSearchFloatingPill(const std::shared_ptr<ForwardCommentSearchSession> &state);
void OpenForwardCommentSearchResultsBox(
	not_null<Window::SessionController*> controller,
	const std::shared_ptr<ForwardCommentSearchSession> &state);

struct ActiveForwardCommentSearchHolder {
	std::shared_ptr<ForwardCommentSearchSession> session;
};

ActiveForwardCommentSearchHolder &ActiveForwardCommentSearch();

struct ForwardCommentSearchSession : std::enable_shared_from_this<ForwardCommentSearchSession> {
	ForwardCommentSearchSession(
		not_null<Main::Session*> s,
		not_null<PeerData*> p,
		bool comments,
		int minCnt,
		int32 minDt)
	: session(s)
	, accountId(s->userId().bare)
	, accountName(s->user()->rawName().trimmed())
	, peer(p)
	, searchComments(comments)
	, minCount(minCnt)
	, minDate(minDt)
	, api(&s->mtp()) {
	}

	not_null<Main::Session*> session;
	uint64 accountId = 0;
	QString accountName;
	not_null<PeerData*> peer;
	bool searchComments = false;
	int minCount = 1;
	int32 minDate = 0;
	MTP::Sender api;
	mtpRequestId activeReqId = 0;
	MsgId offsetId = 0;
	int scanned = 0;
	bool running = true;
	bool stoppedByUser = false;
	bool cancelled = false;
	bool minimized = false;
	std::vector<ForwardCommentMatchResult> results;
	QSet<int64> seenMsgIds;
	base::Timer nextTimer;
	Fn<void()> onStatusChanged;
	Fn<void()> onListChanged;

	void notifyUi(bool rebuild) {
		if (onStatusChanged) {
			onStatusChanged();
		}
		if (rebuild && onListChanged) {
			onListChanged();
		}
		if (minimized) {
			SyncForwardCommentSearchFloatingPill(shared_from_this());
		}
	}

	void stopScanByUser() {
		if (!running) {
			return;
		}
		stoppedByUser = true;
		running = false;
		nextTimer.cancel();
		if (activeReqId) {
			api.request(std::exchange(activeReqId, 0)).cancel();
		}
		notifyUi(true);
	}

	void stopAll() {
		cancelled = true;
		running = false;
		nextTimer.cancel();
		nextTimer.setCallback(nullptr);
		if (activeReqId) {
			api.request(std::exchange(activeReqId, 0)).cancel();
		}
		onStatusChanged = nullptr;
		onListChanged = nullptr;
	}

	void start() {
		const auto weak = weak_from_this();
		nextTimer.setCallback([weak] {
			if (const auto self = weak.lock()) {
				self->stepHistory();
			}
		});
		stepHistory();
	}

	void stepHistory() {
		if (cancelled || !running) {
			return;
		}
		const auto weak = weak_from_this();
		const auto mtpOffsetId = int(std::clamp(
			offsetId.bare,
			int64(0),
			int64(0x3FFFFFFF)));
		activeReqId = api.request(MTPmessages_GetHistory(
			peer->input(),
			MTP_int(mtpOffsetId),
			MTP_int(0),
			MTP_int(0),
			MTP_int(kReactionSearchPageLimit),
			MTP_int(0),
			MTP_int(0),
			MTP_long(0)
		)).done([weak](const MTPmessages_Messages &result) {
			const auto self = weak.lock();
			if (!self) {
				return;
			}
			self->activeReqId = 0;
			if (self->cancelled || !self->running) {
				return;
			}
			const QVector<MTPMessage> *messages = nullptr;
			bool finished = false;
			switch (result.type()) {
			case mtpc_messages_messages: {
				const auto &d = result.c_messages_messages();
				self->session->data().processUsers(d.vusers());
				self->session->data().processChats(d.vchats());
				messages = &d.vmessages().v;
				finished = true;
			} break;
			case mtpc_messages_messagesSlice: {
				const auto &d = result.c_messages_messagesSlice();
				self->session->data().processUsers(d.vusers());
				self->session->data().processChats(d.vchats());
				messages = &d.vmessages().v;
			} break;
			case mtpc_messages_channelMessages: {
				const auto &d = result.c_messages_channelMessages();
				self->session->data().processUsers(d.vusers());
				self->session->data().processChats(d.vchats());
				messages = &d.vmessages().v;
			} break;
			case mtpc_messages_messagesNotModified:
				finished = true;
				break;
			}

			auto minId = self->offsetId;
			bool addedAny = false;
			if (!messages || messages->isEmpty()) {
				finished = true;
			} else {
				for (const auto &msg : *messages) {
					int rawForwards = 0;
					int rawReplies = 0;
					if (msg.type() == mtpc_message) {
						const auto &d = msg.c_message();
						if (const auto f = d.vforwards()) {
							rawForwards = f->v;
						}
						if (const auto r = d.vreplies()) {
							rawReplies = r->c_messageReplies().vreplies().v;
						}
					}
					const auto item = self->session->data().addNewMessage(
						msg,
						MessageFlags(),
						NewMessageType::Existing);
					if (!item) {
						continue;
					}
					if (!minId || item->id < minId) {
						minId = item->id;
					}
					const auto ts = int64(item->date());
					if (self->minDate > 0 && ts < int64(self->minDate)) {
						finished = true;
						continue;
					}
					if (self->seenMsgIds.contains(item->id.bare)) {
						continue;
					}
					self->seenMsgIds.insert(item->id.bare);
					++self->scanned;

					const auto metricCount = self->searchComments
						? std::max(rawReplies, item->repliesCount())
						: rawForwards;
					if (metricCount >= self->minCount) {
						auto text = item->originalText().text.simplified();
						std::shared_ptr<Data::PhotoMedia> photoView;
						std::shared_ptr<Data::DocumentMedia> docView;
						bool hasMedia = false;

						if (const auto media = item->media()) {
							if (const auto photo = media->photo()) {
								hasMedia = true;
								photoView = photo->createMediaView();
								if (photoView && !photoView->image(Data::PhotoSize::Small)) {
									photoView->wanted(Data::PhotoSize::Small, Data::FileOrigin(item->fullId()));
								}
								if (text.isEmpty()) {
									text = Tr::Get(QString::fromUtf8("[Фото]"), u"[Photo]"_q);
								}
							} else if (const auto doc = media->document()) {
								if (doc->isVideoFile() || doc->isAnimation() || doc->hasThumbnail()) {
									hasMedia = true;
									docView = doc->createMediaView();
									if (docView) {
										if (!docView->thumbnail() && doc->hasThumbnail()) {
											docView->thumbnailWanted(Data::FileOrigin(item->fullId()));
										}
										docView->goodThumbnailWanted();
									}
								}
								if (text.isEmpty()) {
									if (doc->isVideoFile()) {
										text = Tr::Get(QString::fromUtf8("[Видео]"), u"[Video]"_q);
									} else if (doc->isAnimation()) {
										text = u"[GIF]"_q;
									} else {
										text = Tr::Get(QString::fromUtf8("[Файл]"), u"[File]"_q);
									}
								}
							} else if (text.isEmpty()) {
								text = Tr::Get(QString::fromUtf8("[Медиа]"), u"[Media]"_q);
							}
						}

						self->results.push_back(ForwardCommentMatchResult{
							.msgId = item->id,
							.dateUnix = ts,
							.count = metricCount,
							.snippet = text,
							.hasMedia = hasMedia,
							.photoView = std::move(photoView),
							.docView = std::move(docView),
						});
						addedAny = true;
					}
				}
				if (minId == self->offsetId || int(messages->size()) < kReactionSearchPageLimit) {
					finished = true;
				} else {
					self->offsetId = minId;
				}
			}

			if (finished) {
				self->running = false;
			}
			self->notifyUi(addedAny || finished);
			if (!finished && !self->cancelled && self->running) {
				self->nextTimer.callOnce(kRequestDelayMs);
			}
		}).fail([weak](const MTP::Error &error) {
			const auto self = weak.lock();
			if (!self) {
				return;
			}
			self->activeReqId = 0;
			if (self->cancelled || !self->running) {
				return;
			}
			const auto errType = error.type();
			if (errType.startsWith(u"FLOOD_WAIT_"_q)) {
				bool ok = false;
				const auto waitSec = errType.mid(11).toInt(&ok);
				if (ok && waitSec > 0 && waitSec <= 60) {
					self->nextTimer.callOnce((waitSec + 1) * 1000);
					return;
				}
			}
			self->running = false;
			self->notifyUi(self->results.empty());
		}).send();
	}
};

ActiveForwardCommentSearchHolder &ActiveForwardCommentSearch() {
	static ActiveForwardCommentSearchHolder holder;
	static bool quitHooked = false;
	if (!quitHooked) {
		quitHooked = true;
		if (const auto app = QCoreApplication::instance()) {
			QObject::connect(app, &QCoreApplication::aboutToQuit, [] {
				RemoveBgTaskPill(u"forward_comment_search"_q);
				if (ActiveForwardCommentSearch().session) {
					ActiveForwardCommentSearch().session->stopAll();
					ActiveForwardCommentSearch().session.reset();
				}
			});
		}
	}
	return holder;
}

void SyncForwardCommentSearchFloatingPill(const std::shared_ptr<ForwardCommentSearchSession> &state) {
	if (!state || !state->minimized || state->cancelled) {
		RemoveBgTaskPill(u"forward_comment_search"_q);
		return;
	}
	const auto found = int(state->results.size());
	const auto weak = std::weak_ptr<ForwardCommentSearchSession>(state);
	UpsertBgTaskPill({
		.key = u"forward_comment_search"_q,
		.accountId = state->accountId,
		.accountName = state->accountName,
		.title = state->searchComments
			? Tr::Get(QString::fromUtf8("Поиск по комментариям"), u"Comment search"_q)
			: Tr::Get(QString::fromUtf8("Поиск по пересылкам"), u"Forward search"_q),
		.subtitle = state->running
			? Tr::Get(
				QString::fromUtf8("Постов: %1 | Найдено: %2...").arg(state->scanned).arg(found),
				u"Posts: %1 | Found: %2..."_q.arg(state->scanned).arg(found))
			: Tr::Get(
				QString::fromUtf8("Найдено постов: %1").arg(found),
				u"Posts found: %1"_q.arg(found)),
		.icon = &st::menuIconForward,
		.running = state->running,
		.hasMatches = (found > 0),
		.onReopen = [weak](not_null<Window::SessionController*> ctrl) {
			if (const auto s = weak.lock()) {
				s->minimized = false;
				OpenForwardCommentSearchResultsBox(ctrl, s);
			}
		},
		.onDismiss = [weak] {
			if (const auto s = weak.lock()) {
				s->minimized = false;
				s->stopAll();
				if (ActiveForwardCommentSearch().session == s) {
					ActiveForwardCommentSearch().session.reset();
				}
			}
		},
	});
}

void OpenForwardCommentSearchResultsBox(
		not_null<Window::SessionController*> controller,
		const std::shared_ptr<ForwardCommentSearchSession> &state) {
	state->minimized = false;
	RemoveBgTaskPill(u"forward_comment_search"_q);

	controller->show(Box([=](not_null<Ui::GenericBox*> box) {
		box->setWidth(style::ConvertScale(640));
		box->setMaxHeight(style::ConvertScale(680));
		box->setTitle(state->searchComments
			? Tr::Value(
				QString::fromUtf8("Результаты поиска по комментариям"),
				u"Comment Search Results"_q)
			: Tr::Value(
				QString::fromUtf8("Результаты поиска по пересылкам"),
				u"Forward Search Results"_q));

		const auto session = &controller->session();
		const auto peer = state->peer;
		const auto searchComments = state->searchComments;
		const auto weakBox = QPointer<Ui::GenericBox>(box.get());
		const auto weakController = base::make_weak(controller);

		const auto modeLabel = searchComments
			? Tr::Get(QString::fromUtf8("Комментарии"), u"Comments"_q)
			: Tr::Get(QString::fromUtf8("Пересылки"), u"Forwards"_q);
		const auto criteriaText = Tr::Get(
			QString::fromUtf8("Канал: %1 | %2 >= %3")
				.arg(peer->rawName())
				.arg(modeLabel)
				.arg(state->minCount),
			u"Channel: %1 | %2 >= %3"_q
				.arg(peer->rawName())
				.arg(modeLabel)
				.arg(state->minCount));

		box->addRow(
			object_ptr<Ui::FlatLabel>(
				box,
				rpl::single(criteriaText),
				st::boxDividerLabel),
			style::margins(
				st::boxRowPadding.left(),
				2,
				st::boxRowPadding.right(),
				4));

		const auto statusLabel = box->addRow(
			object_ptr<Ui::FlatLabel>(
				box,
				Tr::Value(
					QString::fromUtf8("Сканирование постов..."),
					u"Scanning posts..."_q),
				st::boxLabel),
			style::margins(
				st::boxRowPadding.left(),
				0,
				st::boxRowPadding.right(),
				style::ConvertScale(12)));
		const auto weakStatus = QPointer<Ui::FlatLabel>(statusLabel);

		const auto listContainer = box->addRow(
			object_ptr<Ui::VerticalLayout>(box),
			QMargins());
		const auto weakList = QPointer<Ui::VerticalLayout>(listContainer);
		const auto stopBtnPtr = std::make_shared<QPointer<Ui::RoundButton>>();

		const auto updateStatus = [=] {
			if (const auto lbl = weakStatus.data()) {
				if (state->stoppedByUser) {
					lbl->setText(Tr::Get(
						QString::fromUtf8("Поиск остановлен. Проверено постов: %1 | Найдено: %2")
							.arg(state->scanned)
							.arg(state->results.size()),
						u"Search stopped. Scanned posts: %1 | Found: %2"_q
							.arg(state->scanned)
							.arg(state->results.size())));
				} else if (!state->running) {
					lbl->setText(Tr::Get(
						QString::fromUtf8("Поиск завершён. Проверено постов: %1 | Найдено: %2")
							.arg(state->scanned)
							.arg(state->results.size()),
						u"Search finished. Scanned posts: %1 | Found: %2"_q
							.arg(state->scanned)
							.arg(state->results.size())));
				} else {
					lbl->setText(Tr::Get(
						QString::fromUtf8("Проверено постов: %1 | Найдено: %2")
							.arg(state->scanned)
							.arg(state->results.size()),
						u"Scanned posts: %1 | Found: %2"_q
							.arg(state->scanned)
							.arg(state->results.size())));
				}
			}
			if (const auto sb = stopBtnPtr->data()) {
				sb->setVisible(state->running);
			}
		};

		const auto rebuildList = [=] {
			const auto container = weakList.data();
			if (!container) {
				return;
			}
			const auto b = weakBox.data();
			const auto savedScroll = b ? b->scrollTop() : 0;
			container->setUpdatesEnabled(false);
			container->clear();
			if (state->results.empty()) {
				container->add(
					object_ptr<Ui::FlatLabel>(
						container,
						state->running
							? Tr::Value(
								QString::fromUtf8("Идёт поиск постов..."),
								u"Searching posts..."_q)
							: Tr::Value(
								QString::fromUtf8("Подходящих постов не найдено."),
								u"No matching posts found."_q),
						st::boxDividerLabel),
					style::margins(
						st::boxRowPadding.left(),
						16,
						st::boxRowPadding.right(),
						16));
				if (b) {
					container->resizeToWidth(b->width());
				}
				container->setUpdatesEnabled(true);
				return;
			}

			auto sorted = state->results;
			std::sort(sorted.begin(), sorted.end(), [](const ForwardCommentMatchResult &a, const ForwardCommentMatchResult &b) {
				if (a.count != b.count) {
					return a.count > b.count;
				}
				return a.dateUnix > b.dateUnix;
			});

			for (const auto &res : sorted) {
				const auto itemCopy = res;
				const auto msgId = res.msgId;
				const auto badgeStr = (searchComments
					? Tr::Get(QString::fromUtf8("Комментариев: "), u"Comments: "_q)
					: Tr::Get(QString::fromUtf8("Пересылок: "), u"Forwards: "_q))
					+ FormatCountSpaced(res.count);
				const auto dateText = FormatDateTimeShort(res.dateUnix);
				const auto snippet = res.snippet;

				const auto card = container->add(
					object_ptr<Ui::RpWidget>(container),
					style::margins(
						st::boxRowPadding.left(),
						3,
						st::boxRowPadding.right(),
						3));
				card->resize(card->width(), style::ConvertScale(68));

				const auto viewBtn = Ui::CreateChild<Ui::RoundButton>(
					card,
					Tr::Value(
						QString::fromUtf8("Посмотреть в чате"),
						u"View in chat"_q),
					st::defaultBoxButton);
				viewBtn->show();
				viewBtn->setClickedCallback([=] {
					crl::on_main(weakController, [=] {
						if (const auto strong = weakController.get()) {
							OpenPostInSeparateWindow(strong, peer, msgId);
						}
					});
				});

				card->sizeValue() | rpl::on_next([=](QSize sz) {
					viewBtn->moveToRight(
						style::ConvertScale(8),
						(sz.height() - viewBtn->height()) / 2,
						sz.width());
				}, card->lifetime());

				card->paintRequest() | rpl::on_next([=] {
					auto p = QPainter(card);
					auto hq = PainterHighQualityEnabler(p);
					const auto w = card->width();
					const auto h = card->height();

					QPainterPath bgPath;
					bgPath.addRoundedRect(QRect(0, 0, w, h), 8, 8);
					p.fillPath(bgPath, st::windowBgOver);

					auto textLeft = style::ConvertScale(12);
					if (itemCopy.hasMedia) {
						const auto thumbW = style::ConvertScale(64);
						const auto thumbH = style::ConvertScale(52);
						const auto thumbRect = QRect(
							style::ConvertScale(8),
							(h - thumbH) / 2,
							thumbW,
							thumbH);
						p.save();
						QPainterPath tPath;
						tPath.addRoundedRect(thumbRect, 6, 6);
						p.setClipPath(tPath);
						p.fillRect(thumbRect, st::windowBgRipple);
						const auto thumbImg = ExtractForwardCommentThumb(itemCopy);
						if (!thumbImg.isNull()) {
							DrawCoverThumb(p, thumbRect, thumbImg);
						}
						p.restore();
						textLeft = thumbRect.right() + style::ConvertScale(10);
					}

					const auto btnX = (viewBtn->x() > textLeft)
						? viewBtn->x()
						: (w - viewBtn->width() - style::ConvertScale(8));
					const auto textRight = btnX - style::ConvertScale(10);
					const auto textW = std::max(40, textRight - textLeft);

					const auto topFont = st::semiboldFont;
					const auto subFont = st::normalFont;
					const auto totalH = topFont->height + subFont->height + 6;
					const auto topY = (h - totalH) / 2;

					const auto badgeW = topFont->width(badgeStr);
					p.setFont(topFont);
					p.setPen(st::windowActiveTextFg);
					p.drawText(
						textLeft,
						topY + topFont->ascent,
						topFont->elided(badgeStr, textW));

					const auto dateX = textLeft + badgeW + style::ConvertScale(10);
					if (textRight > dateX + style::ConvertScale(16)) {
						p.setFont(subFont);
						p.setPen(st::windowSubTextFg);
						p.drawText(
							dateX,
							topY + topFont->ascent,
							subFont->elided(dateText, textRight - dateX));
					}

					p.setFont(subFont);
					p.setPen(st::windowFg);
					p.drawText(
						textLeft,
						topY + topFont->height + 6 + subFont->ascent,
						subFont->elided(snippet, textW));
				}, card->lifetime());
			}

			if (b) {
				container->resizeToWidth(b->width());
				if (savedScroll > 0) {
					b->scrollToY(savedScroll);
				}
			}
			container->setUpdatesEnabled(true);
		};

		session->downloaderTaskFinished(
		) | rpl::on_next([=] {
			RepaintChildWidgets(weakList.data());
		}, box->lifetime());

		*stopBtnPtr = box->addLeftButton(
			Tr::Value(QString::fromUtf8("Остановить"), u"Stop"_q),
			[=] {
				state->stopScanByUser();
			});
		if (const auto sb = stopBtnPtr->data()) {
			sb->setVisible(state->running);
		}

		box->addButton(
			Tr::Value(QString::fromUtf8("Свернуть"), u"Minimize"_q),
			[=] {
				state->minimized = true;
				box->closeBox();
			});

		state->onStatusChanged = crl::guard(box, [=] {
			updateStatus();
		});
		state->onListChanged = crl::guard(box, [=] {
			rebuildList();
		});

		box->lifetime().add([=] {
			state->onStatusChanged = nullptr;
			state->onListChanged = nullptr;
			if (ActiveForwardCommentSearch().session == state && !state->cancelled) {
				state->minimized = true;
				crl::on_main(state->session, [=] {
					if (ActiveForwardCommentSearch().session == state && state->minimized) {
						SyncForwardCommentSearchFloatingPill(state);
					}
				});
			}
		});

		updateStatus();
		rebuildList();
	}));
}

void ShowForwardCommentSearchResultsBox(
		not_null<Window::SessionController*> controller,
		not_null<PeerData*> peer,
		bool searchComments,
		int minCount,
		int32 minDate) {
	if (const auto prev = ActiveForwardCommentSearch().session) {
		prev->minimized = false;
		prev->stopAll();
		RemoveBgTaskPill(u"forward_comment_search"_q);
		ActiveForwardCommentSearch().session.reset();
	}
	const auto state = std::make_shared<ForwardCommentSearchSession>(
		&controller->session(),
		peer,
		searchComments,
		minCount,
		minDate);
	ActiveForwardCommentSearch().session = state;
	const auto weak = std::weak_ptr<ForwardCommentSearchSession>(state);
	controller->session().lifetime().add([weak] {
		if (const auto s = weak.lock()) {
			s->stopAll();
			if (ActiveForwardCommentSearch().session == s) {
				RemoveBgTaskPill(u"forward_comment_search"_q);
				ActiveForwardCommentSearch().session.reset();
			}
		}
	});
	state->start();
	OpenForwardCommentSearchResultsBox(controller, state);
}

} // namespace

void ShowPhotoMetadataSearchBox(not_null<Window::SessionController*> controller) {
	if (const auto existing = ActivePhotoSearch().session) {
		if (existing->accountId != controller->session().userId().bare) {
			ShowWrongAccountToast(controller, existing->accountName);
			return;
		}
		if (existing->running || !existing->pendingVisual.empty()) {
			OpenPhotoSearchResultsBox(controller, existing);
			return;
		}
	}
	controller->show(Box([=](not_null<Ui::GenericBox*> box) {
		box->setWidth(style::ConvertScale(560));
		box->setMaxHeight(style::ConvertScale(690));
		box->setTitle(Tr::Value(
			QString::fromUtf8("Поиск похожих фото"),
			u"Find Similar Photos"_q));

		struct SetupState {
			ReferencePhotoInfo refInfo;
			bool probing = false;
			std::vector<not_null<PeerData*>> selectedPeers;
			QDate fromDate;
			QDate toDate;
		};
		const auto state = std::make_shared<SetupState>();
		const auto weakBox = QPointer<Ui::GenericBox>(box.get());
		const auto weakController = base::make_weak(controller);

		const auto content = box->verticalLayout();

		content->add(
			object_ptr<Ui::FlatLabel>(
				content,
				Tr::Value(
					QString::fromUtf8("Выберите изображение и до 30 каналов и чатов. Поиск проверит метаданные и сравнит изображения по миниатюрам без скачивания оригиналов."),
					u"Choose an image and up to 30 channels and chats. The search checks metadata and compares image thumbnails without downloading full originals."_q),
				st::boxDividerLabel),
			style::margins(
				st::boxRowPadding.left(),
				4,
				st::boxRowPadding.right(),
				8));

		const auto photoInfoWrap = content->add(
			object_ptr<Ui::VerticalLayout>(content),
			QMargins());
		const auto weakPhotoInfo = QPointer<Ui::VerticalLayout>(photoInfoWrap);

		const auto rebuildPhotoInfo = [=] {
			const auto wrap = weakPhotoInfo.data();
			if (!wrap) {
				return;
			}
			wrap->clear();
			if (state->probing) {
				wrap->add(
					object_ptr<Ui::FlatLabel>(
						wrap,
						Tr::Value(
							QString::fromUtf8("Анализ изображения и создание отпечатков..."),
							u"Analyzing image and extracting fingerprints..."_q),
						st::boxDividerLabel),
					style::margins(
						st::boxRowPadding.left(),
						4,
						st::boxRowPadding.right(),
						8));
			} else if (state->refInfo.valid) {
				const auto card = wrap->add(
					object_ptr<Ui::RpWidget>(wrap),
					style::margins(
						st::boxRowPadding.left(),
						4,
						st::boxRowPadding.right(),
						8));
				card->resize(card->width(), style::ConvertScale(66));
				const auto info = state->refInfo;
				card->paintRequest() | rpl::on_next([=] {
					auto p = QPainter(card);
					auto hq = PainterHighQualityEnabler(p);
					const auto w = card->width();
					const auto h = card->height();

					QPainterPath bg;
					bg.addRoundedRect(QRect(0, 0, w, h), 8, 8);
					p.fillPath(bg, st::windowBgOver);

					const auto tw = style::ConvertScale(72);
					const auto th = style::ConvertScale(50);
					const auto tr = QRect(style::ConvertScale(8), (h - th) / 2, tw, th);
					p.save();
					QPainterPath tp;
					tp.addRoundedRect(tr, 6, 6);
					p.setClipPath(tp);
					p.fillRect(tr, st::windowBgRipple);
					if (!info.preview.isNull()) {
						DrawCoverThumb(p, tr, info.preview);
					}
					p.restore();

					const auto tx = tr.right() + style::ConvertScale(10);
					const auto twText = std::max(40, w - tx - style::ConvertScale(10));
					const auto f1 = st::semiboldFont;
					const auto f2 = st::normalFont;
					const auto tot = f1->height + f2->height * 2 + 4;
					const auto y0 = std::max(4, (h - tot) / 2);

					p.setFont(f1);
					p.setPen(st::windowFg);
					p.drawText(tx, y0 + f1->ascent, f1->elided(info.fileName, twText));

					const auto meta = QString::fromLatin1("%1x%2 - %3")
						.arg(info.dimensions.width())
						.arg(info.dimensions.height())
						.arg(FormatFileSizeShort(info.fileSize));
					p.setFont(f2);
					p.setPen(st::windowSubTextFg);
					p.drawText(tx, y0 + f1->height + 2 + f2->ascent, f2->elided(meta, twText));

					const auto fpText = Tr::Get(
						QString::fromUtf8("Отпечаток изображения готов"),
						u"Image fingerprint ready"_q);
					p.setPen(st::windowActiveTextFg);
					p.drawText(tx, y0 + f1->height + f2->height + 4 + f2->ascent, f2->elided(fpText, twText));
				}, card->lifetime());
			}
			if (const auto b = weakBox.data()) {
				wrap->resizeToWidth(b->width());
			}
		};

		::Settings::AddButtonWithIcon(
			content,
			Tr::Value(
				QString::fromUtf8("Выбрать изображение с компьютера"),
				u"Choose image file from computer"_q),
			st::settingsButton,
			{ &st::infoIconMediaPhoto }
		)->setClickedCallback([=] {
			const auto filter = QString::fromUtf8("Изображения (*.png *.jpg *.jpeg *.webp *.bmp);;Все файлы (*.*)");
			FileDialog::GetOpenPath(
				box.get(),
				Tr::Get(
					QString::fromUtf8("Выберите изображение для поиска"),
					u"Choose image to search"_q),
				filter,
				crl::guard(box, [=](const FileDialog::OpenResult &result) {
					if (result.paths.isEmpty()) {
						return;
					}
					const auto path = result.paths.front();
					state->probing = true;
					state->refInfo = {};
					rebuildPhotoInfo();
					crl::async([=] {
						auto probed = ExtractReferencePhotoInfo(path);
						crl::on_main([=] {
							if (!weakBox.data()) {
								return;
							}
							state->probing = false;
							state->refInfo = std::move(probed);
							if (!state->refInfo.valid) {
								if (const auto strong = weakController.get()) {
									strong->showToast(Tr::Get(
										QString::fromUtf8("Не удалось прочитать изображение"),
										u"Failed to read image file"_q));
								}
							}
							rebuildPhotoInfo();
						});
					});
				}));
		});

		Ui::AddSkip(content, 6);
		Ui::AddDivider(content);
		Ui::AddSkip(content, 6);

		const auto peersWrap = content->add(
			object_ptr<Ui::VerticalLayout>(content),
			QMargins());
		const auto weakPeersWrap = QPointer<Ui::VerticalLayout>(peersWrap);
		SubscribeUserpicRepaint(&controller->session(), peersWrap, box->lifetime());

		const auto rebuildPeers = std::make_shared<Fn<void()>>();
		*rebuildPeers = [=] {
			const auto wrap = weakPeersWrap.data();
			if (!wrap) {
				return;
			}
			wrap->clear();

			::Settings::AddButtonWithIcon(
				wrap,
				Tr::Value(
					QString::fromUtf8("Выбрать каналы и чаты (%1/%2)")
						.arg(state->selectedPeers.size())
						.arg(kMaxVideoSearchPeers),
					u"Select channels and chats (%1/%2)"_q
						.arg(state->selectedPeers.size())
						.arg(kMaxVideoSearchPeers)),
				st::settingsButton,
				{ &st::menuIconChannel }
			)->setClickedCallback([=] {
				ShowMultiPeerPickerBox(
					controller,
					state->selectedPeers,
					kMaxVideoSearchPeers,
					false,
					[=](std::vector<not_null<PeerData*>> picked) {
						state->selectedPeers = std::move(picked);
						(*rebuildPeers)();
					});
			});

			struct MiniAvatar {
				Ui::PeerUserpicView userpic;
			};
			for (int i = 0; i < int(state->selectedPeers.size()); ++i) {
				const auto peer = state->selectedPeers[i];
				const auto row = wrap->add(
					object_ptr<Ui::RpWidget>(wrap),
					style::margins(
						st::boxRowPadding.left(),
						2,
						st::boxRowPadding.right(),
						2));
				row->resize(row->width(), style::ConvertScale(38));
				const auto av = row->lifetime().make_state<MiniAvatar>();
				av->userpic = peer->createUserpicView();

				const auto rmBtn = Ui::CreateChild<Ui::IconButton>(row, st::boxTitleClose);
				rmBtn->show();
				rmBtn->setClickedCallback([=] {
					state->selectedPeers.erase(
						std::remove_if(
							state->selectedPeers.begin(),
							state->selectedPeers.end(),
							[&](not_null<PeerData*> p) { return p->id == peer->id; }),
						state->selectedPeers.end());
					(*rebuildPeers)();
				});
				row->sizeValue() | rpl::on_next([=](QSize sz) {
					rmBtn->moveToRight(0, (sz.height() - rmBtn->height()) / 2, sz.width());
				}, row->lifetime());

				row->paintRequest() | rpl::on_next([=] {
					auto p = QPainter(row);
					auto hq = PainterHighQualityEnabler(p);
					const auto avSize = style::ConvertScale(28);
					peer->paintUserpic(p, av->userpic, 4, (row->height() - avSize) / 2, avSize);
					const auto tx = 4 + avSize + style::ConvertScale(8);
					const auto tw = std::max(40, rmBtn->x() - tx - 4);
					p.setFont(st::normalFont);
					p.setPen(st::windowFg);
					p.drawText(
						tx,
						(row->height() - st::normalFont->height) / 2 + st::normalFont->ascent,
						st::normalFont->elided(peer->rawName(), tw));
				}, row->lifetime());
			}
			if (const auto b = weakBox.data()) {
				wrap->resizeToWidth(b->width());
			}
		};
		(*rebuildPeers)();

		Ui::AddSkip(content, 6);
		Ui::AddDivider(content);
		Ui::AddSkip(content, 6);

		Ui::AddSubsectionTitle(
			content,
			Tr::Value(
				QString::fromUtf8("Период поиска"),
				u"Date Range"_q));

		const auto datesRow = content->add(
			object_ptr<Ui::RpWidget>(content),
			style::margins(
				st::boxRowPadding.left(),
				4,
				st::boxRowPadding.right(),
				8));
		datesRow->resize(datesRow->width(), style::ConvertScale(44));
		datesRow->setCursor(style::cur_pointer);
		datesRow->setMouseTracking(true);

		struct DatesRowState {
			int hoveredSide = -1;
		};
		const auto drs = datesRow->lifetime().make_state<DatesRowState>();

		const auto dateHalfRects = [](QSize sz) -> std::pair<QRect, QRect> {
			const auto gap = style::ConvertScale(10);
			const auto halfW = std::max(40, (sz.width() - gap) / 2);
			return {
				QRect(0, 0, halfW, sz.height()),
				QRect(halfW + gap, 0, sz.width() - halfW - gap, sz.height()),
			};
		};

		const auto weakDatesRow = QPointer<Ui::RpWidget>(datesRow);
		base::install_event_filter(datesRow, [=](not_null<QEvent*> e) {
			if (e->type() == QEvent::MouseMove) {
				const auto me = static_cast<QMouseEvent*>(e.get());
				const auto [r1, r2] = dateHalfRects(datesRow->size());
				const auto side = r1.contains(me->pos()) ? 0 : (r2.contains(me->pos()) ? 1 : -1);
				if (side != drs->hoveredSide) {
					drs->hoveredSide = side;
					datesRow->update();
				}
			} else if (e->type() == QEvent::Leave) {
				if (drs->hoveredSide != -1) {
					drs->hoveredSide = -1;
					datesRow->update();
				}
			} else if (e->type() == QEvent::MouseButtonRelease) {
				const auto me = static_cast<QMouseEvent*>(e.get());
				if (me->button() == Qt::LeftButton) {
					const auto [r1, r2] = dateHalfRects(datesRow->size());
					if (r1.contains(me->pos())) {
						ShowDateCalendarPicker(controller, state->fromDate, [=](QDate chosen) {
							state->fromDate = chosen;
							if (const auto r = weakDatesRow.data()) {
								r->update();
							}
						});
						return base::EventFilterResult::Cancel;
					}
					if (r2.contains(me->pos())) {
						ShowDateCalendarPicker(controller, state->toDate, [=](QDate chosen) {
							state->toDate = chosen;
							if (const auto r = weakDatesRow.data()) {
								r->update();
							}
						});
						return base::EventFilterResult::Cancel;
					}
				}
			}
			return base::EventFilterResult::Continue;
		});

		datesRow->paintRequest() | rpl::on_next([=] {
			auto p = QPainter(datesRow);
			auto hq = PainterHighQualityEnabler(p);
			const auto [r1, r2] = dateHalfRects(datesRow->size());

			const auto paintHalf = [&](QRect rect, bool hovered, const QString &label, QDate val) {
				QPainterPath path;
				path.addRoundedRect(rect, 8, 8);
				p.fillPath(path, hovered ? st::windowBgRipple : st::windowBgOver);
				const auto text = val.isValid()
					? (label + u": "_q + val.toString(u"dd.MM.yyyy"_q))
					: (label + Tr::Get(QString::fromUtf8(": выбрать"), u": select"_q));
				p.setFont(val.isValid() ? st::semiboldFont : st::normalFont);
				p.setPen(val.isValid() ? st::windowFg : st::windowSubTextFg);
				p.drawText(rect.adjusted(style::ConvertScale(10), 0, -style::ConvertScale(10), 0), Qt::AlignVCenter | Qt::AlignLeft, text);
			};

			paintHalf(
				r1,
				drs->hoveredSide == 0,
				Tr::Get(QString::fromUtf8("С даты"), u"From"_q),
				state->fromDate);
			paintHalf(
				r2,
				drs->hoveredSide == 1,
				Tr::Get(QString::fromUtf8("По дату"), u"To"_q),
				state->toDate);
		}, datesRow->lifetime());

		const auto relaxResCb = content->add(
			object_ptr<Ui::Checkbox>(
				content,
				Tr::Get(
					QString::fromUtf8("Учитывать перезаливы с изменённым разрешением"),
					u"Include re-uploads with changed resolution"_q),
				true,
				st::defaultBoxCheckbox),
			style::margins(
				st::boxRowPadding.left(),
				style::ConvertScale(12),
				st::boxRowPadding.right(),
				style::ConvertScale(10)));

		const auto rememberPeersCb = content->add(
			object_ptr<Ui::Checkbox>(
				content,
				Tr::Get(
					QString::fromUtf8("Запоминать выбранные каналы для поиска"),
					u"Remember selected channels for search"_q),
				LoadRememberVideoSearchPeers(),
				st::defaultBoxCheckbox),
			style::margins(
				st::boxRowPadding.left(),
				0,
				st::boxRowPadding.right(),
				style::ConvertScale(12)));
		rememberPeersCb->checkedChanges() | rpl::on_next([](bool checked) {
			SaveRememberVideoSearchPeers(checked);
		}, box->lifetime());

		box->addButton(
			Tr::Value(QString::fromUtf8("Начать поиск"), u"Start Search"_q),
			[=] {
				if (state->probing) {
					controller->showToast(Tr::Get(
						QString::fromUtf8("Дождитесь завершения анализа изображения"),
						u"Wait for image analysis to finish"_q));
					return;
				}
				if (!state->refInfo.valid) {
					controller->showToast(Tr::Get(
						QString::fromUtf8("Сначала выберите изображение"),
						u"Please select an image first"_q));
					return;
				}
				if (state->selectedPeers.empty()) {
					controller->showToast(Tr::Get(
						QString::fromUtf8("Выберите хотя бы один канал или чат"),
						u"Select at least one channel or chat"_q));
					return;
				}
				if (!state->fromDate.isValid() || !state->toDate.isValid()) {
					controller->showToast(Tr::Get(
						QString::fromUtf8("Выберите начальную и конечную дату поиска"),
						u"Please select both start and end dates"_q));
					return;
				}
				if (state->fromDate > state->toDate) {
					controller->showToast(Tr::Get(
						QString::fromUtf8("Начальная дата позже конечной"),
						u"Start date is after end date"_q));
					return;
				}
				if (state->fromDate.daysTo(state->toDate) > kMaxDateRangeDays) {
					controller->showToast(Tr::Get(
						QString::fromUtf8("Выбран слишком большой промежуток дат. Максимальный радиус поиска - 2 года"),
						u"Selected date range is too large. Maximum search range is 2 years"_q));
					return;
				}
				const auto minTs = DateToUnixTs(state->fromDate, false);
				const auto maxTs = DateToUnixTs(state->toDate, true);
				const auto refCopy = state->refInfo;
				const auto peersCopy = state->selectedPeers;
				const auto relaxRes = relaxResCb->checked();
				if (rememberPeersCb->checked()) {
					SaveLastVideoSearchPeers(controller->session().userId().bare, peersCopy);
				}
				box->closeBox();

				DestroyPhotoSearchFloatingPill();
				if (ActivePhotoSearch().session) {
					ActivePhotoSearch().session->stopAll();
					ActivePhotoSearch().session.reset();
				}
				auto searchSession = std::make_shared<PhotoSearchSession>(
					controller,
					refCopy,
					peersCopy,
					minTs,
					maxTs,
					relaxRes);
				ActivePhotoSearch().session = searchSession;
				OpenPhotoSearchResultsBox(controller, searchSession);
				searchSession->start();
			});

		box->addButton(tr::lng_cancel(), [=] {
			box->closeBox();
		});
	}));
}

void ShowForwardCommentSearchBox(not_null<Window::SessionController*> controller) {
	if (const auto existing = ActiveForwardCommentSearch().session) {
		if (!existing->cancelled) {
			if (existing->accountId != controller->session().userId().bare) {
				ShowWrongAccountToast(controller, existing->accountName);
				return;
			}
			if (existing->running || existing->minimized) {
				OpenForwardCommentSearchResultsBox(controller, existing);
				return;
			}
		}
	}
	controller->show(Box([=](not_null<Ui::GenericBox*> box) {
		box->setWidth(style::ConvertScale(560));
		box->setMaxHeight(style::ConvertScale(690));
		box->setTitle(Tr::Value(
			QString::fromUtf8("Поиск по пересылкам и комментариям"),
			u"Search by Forwards & Comments"_q));

		struct SetupState {
			PeerData *selectedChannel = nullptr;
			bool searchComments = false;
			QDate fromDate;
		};
		const auto state = std::make_shared<SetupState>();
		const auto weakBox = QPointer<Ui::GenericBox>(box.get());
		const auto content = box->verticalLayout();

		const auto channelWrap = content->add(
			object_ptr<Ui::VerticalLayout>(content),
			QMargins());
		const auto weakChannelWrap = QPointer<Ui::VerticalLayout>(channelWrap);

		const auto rebuildChannel = std::make_shared<Fn<void()>>();
		*rebuildChannel = [=] {
			const auto wrap = weakChannelWrap.data();
			if (!wrap) {
				return;
			}
			wrap->clear();
			::Settings::AddButtonWithIcon(
				wrap,
				state->selectedChannel
					? Tr::Value(
						QString::fromUtf8("Канал: ") + state->selectedChannel->rawName(),
						u"Channel: "_q + state->selectedChannel->rawName())
					: Tr::Value(
						QString::fromUtf8("Выбрать канал"),
						u"Select Channel"_q),
				st::settingsButton,
				{ &st::menuIconChannel }
			)->setClickedCallback([=] {
				std::vector<not_null<PeerData*>> cur;
				if (state->selectedChannel) {
					cur.push_back(state->selectedChannel);
				}
				ShowMultiPeerPickerBox(
					controller,
					cur,
					1,
					true,
					[=](std::vector<not_null<PeerData*>> picked) {
						if (picked.empty()) {
							return;
						}
						state->selectedChannel = picked.front().get();
						(*rebuildChannel)();
					});
			});
			if (const auto b = weakBox.data()) {
				wrap->resizeToWidth(b->width());
			}
		};
		(*rebuildChannel)();

		Ui::AddSkip(content, 6);
		Ui::AddDivider(content);
		Ui::AddSkip(content, 6);

		Ui::AddSubsectionTitle(
			content,
			Tr::Value(
				QString::fromUtf8("Что искать"),
				u"Search Criterion"_q));

		const auto modeRow = content->add(
			object_ptr<Ui::RpWidget>(content),
			style::margins(
				st::boxRowPadding.left(),
				4,
				st::boxRowPadding.right(),
				8));
		modeRow->resize(modeRow->width(), style::ConvertScale(42));
		modeRow->setCursor(style::cur_pointer);

		const auto modeHalfRects = [](QSize sz) -> std::pair<QRect, QRect> {
			const auto gap = style::ConvertScale(10);
			const auto halfW = std::max(40, (sz.width() - gap) / 2);
			return {
				QRect(0, 0, halfW, sz.height()),
				QRect(halfW + gap, 0, sz.width() - halfW - gap, sz.height()),
			};
		};

		base::install_event_filter(modeRow, [=](not_null<QEvent*> e) {
			if (e->type() == QEvent::MouseButtonRelease) {
				const auto me = static_cast<QMouseEvent*>(e.get());
				if (me->button() == Qt::LeftButton) {
					const auto [r1, r2] = modeHalfRects(modeRow->size());
					if (r1.contains(me->pos())) {
						state->searchComments = false;
						modeRow->update();
						return base::EventFilterResult::Cancel;
					}
					if (r2.contains(me->pos())) {
						state->searchComments = true;
						modeRow->update();
						return base::EventFilterResult::Cancel;
					}
				}
			}
			return base::EventFilterResult::Continue;
		});

		modeRow->paintRequest() | rpl::on_next([=] {
			auto p = QPainter(modeRow);
			auto hq = PainterHighQualityEnabler(p);
			const auto [r1, r2] = modeHalfRects(modeRow->size());
			const auto drawOpt = [&](QRect r, bool active, const QString &txt) {
				QPainterPath path;
				path.addRoundedRect(r, 8, 8);
				p.fillPath(path, active ? st::windowBgActive : st::windowBgOver);
				p.setFont(active ? st::semiboldFont : st::normalFont);
				p.setPen(active ? st::activeButtonFg : st::windowFg);
				p.drawText(r, Qt::AlignCenter, txt);
			};
			drawOpt(
				r1,
				!state->searchComments,
				Tr::Get(QString::fromUtf8("По пересылкам"), u"By forwards"_q));
			drawOpt(
				r2,
				state->searchComments,
				Tr::Get(QString::fromUtf8("По комментариям"), u"By comments"_q));
		}, modeRow->lifetime());

		const auto minCountField = content->add(
			object_ptr<Ui::InputField>(
				content,
				st::defaultInputField,
				Tr::Value(
					QString::fromUtf8("Минимальное количество"),
					u"Minimum count"_q),
				u"10"_q),
			style::margins(
				st::boxRowPadding.left(),
				4,
				st::boxRowPadding.right(),
				8));

		const auto dateWrap = content->add(
			object_ptr<Ui::VerticalLayout>(content),
			QMargins());
		const auto weakDateWrap = QPointer<Ui::VerticalLayout>(dateWrap);

		const auto rebuildDate = std::make_shared<Fn<void()>>();
		*rebuildDate = [=] {
			const auto wrap = weakDateWrap.data();
			if (!wrap) {
				return;
			}
			wrap->clear();
			const auto row = wrap->add(
				object_ptr<Ui::RpWidget>(wrap),
				QMargins());
			row->resize(row->width(), style::ConvertScale(46));

			const auto label = state->fromDate.isValid()
				? (Tr::Get(QString::fromUtf8("Искать с даты: "), u"Search from date: "_q)
					+ state->fromDate.toString(u"dd.MM.yyyy"_q))
				: Tr::Get(
					QString::fromUtf8("Искать с даты: за всё время"),
					u"Search from date: all time"_q);
			const auto btn = Ui::CreateChild<Ui::SettingsButton>(
				row,
				rpl::single(label),
				st::settingsButton);
			btn->show();
			btn->setClickedCallback([=] {
				ShowDateCalendarPicker(controller, state->fromDate, [=](QDate chosen) {
					state->fromDate = chosen;
					(*rebuildDate)();
				});
			});

			Ui::IconButton *clearBtn = nullptr;
			if (state->fromDate.isValid()) {
				clearBtn = Ui::CreateChild<Ui::IconButton>(row, st::boxTitleClose);
				clearBtn->show();
				clearBtn->setClickedCallback([=] {
					state->fromDate = QDate();
					(*rebuildDate)();
				});
			}
			const auto weakClear = QPointer<Ui::IconButton>(clearBtn);
			row->sizeValue() | rpl::on_next([=](QSize sz) {
				const auto clearW = weakClear ? weakClear->width() : 0;
				btn->setGeometry(0, 0, std::max(40, sz.width() - clearW), sz.height());
				if (const auto cb = weakClear.data()) {
					cb->moveToRight(
						style::ConvertScale(4),
						(sz.height() - cb->height()) / 2,
						sz.width());
				}
			}, row->lifetime());

			if (const auto b = weakBox.data()) {
				wrap->resizeToWidth(b->width());
			}
		};
		(*rebuildDate)();

		Ui::AddSkip(content, 8);

		box->addButton(
			Tr::Value(QString::fromUtf8("Найти посты"), u"Search Posts"_q),
			[=] {
				if (!state->selectedChannel) {
					controller->showToast(Tr::Get(
						QString::fromUtf8("Сначала выберите канал"),
						u"Please select a channel first"_q));
					return;
				}
				bool ok = false;
				const auto minCount = minCountField->getLastText().trimmed().toInt(&ok);
				if (!ok || minCount < 1) {
					minCountField->showError();
					controller->showToast(Tr::Get(
						QString::fromUtf8("Введите число от 1 и выше"),
						u"Enter a number of 1 or higher"_q));
					return;
				}
				const auto minTs = DateToUnixTs(state->fromDate, false);
				const auto peer = not_null<PeerData*>(state->selectedChannel);
				const auto byComments = state->searchComments;
				box->closeBox();
				ShowForwardCommentSearchResultsBox(
					controller,
					peer,
					byComments,
					minCount,
					minTs);
			});

		box->addButton(tr::lng_cancel(), [=] {
			box->closeBox();
		});
	}));
}

struct DeadChannelEntry {
	not_null<ChannelData*> channel;
	int64 lastPostDate = 0;
	int unreadCount = 0;
	MsgId readInboxMaxId = 0;
	int64 firstUnreadDate = 0;
	bool unreadChecked = false;
};

struct MatchedDeadChannel {
	not_null<const DeadChannelEntry*> entry;
	QString reason;
	int64 ageSec = 0;
};

struct DeadChannelsSession;
void SyncDeadChannelsFloatingPill(const std::shared_ptr<DeadChannelsSession> &state);
void OpenDeadChannelsBox(
	not_null<Window::SessionController*> controller,
	const std::shared_ptr<DeadChannelsSession> &state);

struct ActiveDeadChannelsHolder {
	std::shared_ptr<DeadChannelsSession> session;
};

ActiveDeadChannelsHolder &ActiveDeadChannels();

struct DeadChannelsSession : std::enable_shared_from_this<DeadChannelsSession> {
	explicit DeadChannelsSession(not_null<Main::Session*> s)
	: session(s)
	, accountId(s->userId().bare)
	, accountName(s->user()->rawName().trimmed())
	, api(&s->mtp()) {
	}

	not_null<Main::Session*> session;
	uint64 accountId = 0;
	QString accountName;
	MTP::Sender api;
	mtpRequestId activeReqId = 0;
	int periodMonths = 3;
	int filterMode = 0;
	QString searchQuery;
	int folderId = 0;
	int32 offsetDate = 0;
	MsgId offsetId = 0;
	PeerData *offsetPeer = nullptr;
	bool scanningDialogs = true;
	bool scanningUnread = false;
	bool stoppedByUser = false;
	bool leaving = false;
	bool cancelled = false;
	bool minimized = false;
	bool finishedAction = false;
	std::vector<DeadChannelEntry> allChannels;
	QSet<quint64> seenIds;
	QSet<quint64> uncheckedIds;
	QHash<quint64, Ui::PeerUserpicView> userpics;
	int unreadCheckIdx = 0;
	base::Timer nextTimer;
	std::vector<not_null<ChannelData*>> leaveQueue;
	int leaveIdx = 0;
	int leaveDoneCount = 0;
	base::Timer leaveTimer;
	Fn<void()> onStatusChanged;
	Fn<void()> onListChanged;
	Fn<void()> onLeaveFinished;

	[[nodiscard]] std::vector<MatchedDeadChannel> collectMatching() const {
		const auto nowSec = QDateTime::currentSecsSinceEpoch();
		const auto thresholdSec = int64(periodMonths) * 30LL * 86400LL;
		std::vector<MatchedDeadChannel> out;
		for (const auto &entry : allChannels) {
			const auto deadAge = (entry.lastPostDate > 0)
				? (nowSec - entry.lastPostDate)
				: int64(0);
			const auto unreadAge = (entry.unreadCount > 0 && entry.firstUnreadDate > 0)
				? (nowSec - entry.firstUnreadDate)
				: int64(0);
			const auto isAbandoned = (deadAge >= thresholdSec);
			const auto isForgotten = (unreadAge >= thresholdSec);
			if (filterMode == 1) {
				if (!isAbandoned && isForgotten) {
					const auto months = std::max(1, int(unreadAge / (30LL * 86400LL)));
					out.push_back({
						.entry = &entry,
						.reason = Tr::Get(
							QString::fromUtf8("Не читали %1 мес.").arg(months),
							u"Unread for %1 mo"_q.arg(months)),
						.ageSec = unreadAge,
					});
				}
			} else if (filterMode == 2) {
				if (isAbandoned) {
					const auto months = std::max(1, int(deadAge / (30LL * 86400LL)));
					out.push_back({
						.entry = &entry,
						.reason = Tr::Get(
							QString::fromUtf8("Нет постов %1 мес.").arg(months),
							u"No posts for %1 mo"_q.arg(months)),
						.ageSec = deadAge,
					});
				}
			} else if (isAbandoned) {
				const auto months = std::max(1, int(deadAge / (30LL * 86400LL)));
				out.push_back({
					.entry = &entry,
					.reason = Tr::Get(
						QString::fromUtf8("Нет постов %1 мес.").arg(months),
						u"No posts for %1 mo"_q.arg(months)),
					.ageSec = std::max(deadAge, unreadAge),
				});
			} else if (isForgotten) {
				const auto months = std::max(1, int(unreadAge / (30LL * 86400LL)));
				out.push_back({
					.entry = &entry,
					.reason = Tr::Get(
						QString::fromUtf8("Не читали %1 мес.").arg(months),
						u"Unread for %1 mo"_q.arg(months)),
					.ageSec = unreadAge,
				});
			}
		}
		std::sort(out.begin(), out.end(), [](const MatchedDeadChannel &a, const MatchedDeadChannel &b) {
			if (a.ageSec != b.ageSec) {
				return a.ageSec > b.ageSec;
			}
			return QString::localeAwareCompare(
				a.entry->channel->rawName().toLower(),
				b.entry->channel->rawName().toLower()) < 0;
		});
		return out;
	}

	void notifyUi(bool rebuild) {
		if (onStatusChanged) {
			onStatusChanged();
		}
		if (rebuild && onListChanged) {
			onListChanged();
		}
		if (minimized) {
			SyncDeadChannelsFloatingPill(shared_from_this());
		}
	}

	void stopScanByUser() {
		if (!scanningDialogs && !scanningUnread) {
			return;
		}
		stoppedByUser = true;
		scanningDialogs = false;
		scanningUnread = false;
		nextTimer.cancel();
		if (activeReqId) {
			api.request(std::exchange(activeReqId, 0)).cancel();
		}
		notifyUi(true);
	}

	void stopAll() {
		cancelled = true;
		scanningDialogs = false;
		scanningUnread = false;
		leaving = false;
		nextTimer.cancel();
		nextTimer.setCallback(nullptr);
		leaveTimer.cancel();
		leaveTimer.setCallback(nullptr);
		if (activeReqId) {
			api.request(std::exchange(activeReqId, 0)).cancel();
		}
		onStatusChanged = nullptr;
		onListChanged = nullptr;
		onLeaveFinished = nullptr;
	}

	void startScan() {
		const auto weak = weak_from_this();
		nextTimer.setCallback([weak] {
			if (const auto self = weak.lock()) {
				if (self->scanningDialogs) {
					self->stepDialogs();
				} else if (self->scanningUnread) {
					self->stepUnread();
				}
			}
		});
		stepDialogs();
	}

	void stepUnread() {
		if (cancelled || !scanningUnread) {
			return;
		}
		const auto nowSec = QDateTime::currentSecsSinceEpoch();
		const auto maxThresholdSec = int64(6) * 30LL * 86400LL;
		while (unreadCheckIdx < int(allChannels.size())) {
			auto &entry = allChannels[unreadCheckIdx];
			const auto alreadyDeadMax = (entry.lastPostDate > 0)
				&& ((nowSec - entry.lastPostDate) >= maxThresholdSec);
			if (entry.unreadCount <= 0 || alreadyDeadMax || entry.unreadChecked) {
				entry.unreadChecked = true;
				++unreadCheckIdx;
				continue;
			}
			break;
		}
		if (unreadCheckIdx >= int(allChannels.size())) {
			scanningUnread = false;
			notifyUi(true);
			return;
		}
		notifyUi(false);
		const auto idx = unreadCheckIdx;
		const auto &entry = allChannels[idx];
		const auto targetOffsetId = (entry.readInboxMaxId > 0)
			? int(std::clamp(entry.readInboxMaxId.bare + 1, int64(1), int64(0x3FFFFFFF)))
			: 1;
		const auto weak = weak_from_this();
		activeReqId = api.request(MTPmessages_GetHistory(
			entry.channel->input(),
			MTP_int(targetOffsetId),
			MTP_int(0),
			MTP_int(-1),
			MTP_int(1),
			MTP_int(0),
			MTP_int(0),
			MTP_long(0)
		)).done([weak, idx](const MTPmessages_Messages &result) {
			const auto self = weak.lock();
			if (!self) {
				return;
			}
			self->activeReqId = 0;
			if (self->cancelled) {
				return;
			}
			const QVector<MTPMessage> *messages = nullptr;
			switch (result.type()) {
			case mtpc_messages_messages:
				messages = &result.c_messages_messages().vmessages().v;
				break;
			case mtpc_messages_messagesSlice:
				messages = &result.c_messages_messagesSlice().vmessages().v;
				break;
			case mtpc_messages_channelMessages:
				messages = &result.c_messages_channelMessages().vmessages().v;
				break;
			default:
				break;
			}
			int64 foundDate = 0;
			if (messages && !messages->isEmpty()) {
				messages->front().match([&](const MTPDmessage &d) {
					foundDate = int64(d.vdate().v);
				}, [&](const MTPDmessageService &d) {
					foundDate = int64(d.vdate().v);
				}, [&](const MTPDmessageEmpty &) {
				});
			}
			if (idx < int(self->allChannels.size())) {
				self->allChannels[idx].firstUnreadDate = foundDate;
				self->allChannels[idx].unreadChecked = true;
			}
			++self->unreadCheckIdx;
			const auto thresholdSec = int64(self->periodMonths) * 30LL * 86400LL;
			const auto hit = (foundDate > 0)
				&& ((QDateTime::currentSecsSinceEpoch() - foundDate) >= thresholdSec);
			self->notifyUi(hit);
			if (!self->cancelled) {
				self->nextTimer.callOnce(kRequestDelayMs);
			}
		}).fail([weak, idx](const MTP::Error &error) {
			const auto self = weak.lock();
			if (!self) {
				return;
			}
			self->activeReqId = 0;
			if (self->cancelled) {
				return;
			}
			const auto errType = error.type();
			if (errType.startsWith(u"FLOOD_WAIT_"_q)) {
				bool ok = false;
				const auto waitSec = errType.mid(11).toInt(&ok);
				if (ok && waitSec > 0 && waitSec <= 60) {
					self->nextTimer.callOnce((waitSec + 1) * 1000);
					return;
				}
			}
			if (idx < int(self->allChannels.size())) {
				self->allChannels[idx].unreadChecked = true;
			}
			++self->unreadCheckIdx;
			self->nextTimer.callOnce(kRequestDelayMs);
		}).send();
	}

	void stepDialogs() {
		if (cancelled || !scanningDialogs) {
			return;
		}
		const auto weak = weak_from_this();
		const auto flags = MTPmessages_GetDialogs::Flag::f_folder_id;
		activeReqId = api.request(MTPmessages_GetDialogs(
			MTP_flags(flags),
			MTP_int(folderId),
			MTP_int(offsetDate),
			MTP_int(int(std::clamp(offsetId.bare, int64(0), int64(0x3FFFFFFF)))),
			offsetPeer ? offsetPeer->input() : MTP_inputPeerEmpty(),
			MTP_int(kDialogsPageLimit),
			MTP_long(0)
		)).done([weak](const MTPmessages_Dialogs &result) {
			const auto self = weak.lock();
			if (!self) {
				return;
			}
			self->activeReqId = 0;
			if (self->cancelled) {
				return;
			}
			const QVector<MTPDialog> *dialogs = nullptr;
			const QVector<MTPMessage> *messages = nullptr;
			bool folderDone = false;

			result.match([&](const MTPDmessages_dialogsNotModified &) {
				folderDone = true;
			}, [&](const MTPDmessages_dialogs &data) {
				self->session->data().processUsers(data.vusers());
				self->session->data().processChats(data.vchats());
				dialogs = &data.vdialogs().v;
				messages = &data.vmessages().v;
				folderDone = true;
			}, [&](const MTPDmessages_dialogsSlice &data) {
				self->session->data().processUsers(data.vusers());
				self->session->data().processChats(data.vchats());
				dialogs = &data.vdialogs().v;
				messages = &data.vmessages().v;
			});

			bool foundNew = false;
			if (dialogs && !dialogs->isEmpty()) {
				QHash<quint64, QHash<int64, int32>> msgDates;
				if (messages) {
					for (const auto &m : *messages) {
						m.match([&](const MTPDmessage &d) {
							const auto pid = peerFromMTP(d.vpeer_id()).value;
							msgDates[pid][d.vid().v] = d.vdate().v;
						}, [&](const MTPDmessageService &d) {
							const auto pid = peerFromMTP(d.vpeer_id()).value;
							msgDates[pid][d.vid().v] = d.vdate().v;
						}, [&](const MTPDmessageEmpty &) {
						});
					}
				}

				int32 lastDate = self->offsetDate;
				MsgId lastId = self->offsetId;
				PeerData *lastPeer = self->offsetPeer;

				for (const auto &dlg : *dialogs) {
					if (dlg.type() == mtpc_dialog) {
						const auto &d = dlg.c_dialog();
						const auto pid = peerFromMTP(d.vpeer());
						if (const auto peer = self->session->data().peerLoaded(pid)) {
							const auto topMsg = MsgId(d.vtop_message().v);
							const auto dDate = msgDates.value(pid.value).value(topMsg.bare, 0);
							if (dDate > 0) {
								lastDate = dDate;
								lastId = topMsg;
								lastPeer = peer;
							}
							if (const auto ch = peer->asChannel()) {
								if (ch->isBroadcast() && ch->amIn() && !ch->amCreator() && !self->seenIds.contains(pid.value)) {
									self->seenIds.insert(pid.value);
									self->allChannels.push_back(DeadChannelEntry{
										.channel = ch,
										.lastPostDate = int64(dDate),
										.unreadCount = d.vunread_count().v,
										.readInboxMaxId = MsgId(d.vread_inbox_max_id().v),
									});
									foundNew = true;
								}
							}
						}
					}
				}

				if (int(dialogs->size()) < kDialogsPageLimit
					|| (lastDate == self->offsetDate && lastId == self->offsetId && lastPeer == self->offsetPeer)) {
					folderDone = true;
				} else {
					self->offsetDate = lastDate;
					self->offsetId = lastId;
					self->offsetPeer = lastPeer;
				}
			} else {
				folderDone = true;
			}

			if (folderDone) {
				if (self->folderId == 0) {
					self->folderId = 1;
					self->offsetDate = 0;
					self->offsetId = 0;
					self->offsetPeer = nullptr;
				} else {
					self->scanningDialogs = false;
					self->scanningUnread = true;
					self->unreadCheckIdx = 0;
				}
			}

			self->notifyUi(foundNew || !self->scanningDialogs);
			if (!self->cancelled) {
				self->nextTimer.callOnce(kRequestDelayMs);
			}
		}).fail([weak](const MTP::Error &error) {
			const auto self = weak.lock();
			if (!self) {
				return;
			}
			self->activeReqId = 0;
			if (self->cancelled) {
				return;
			}
			const auto errType = error.type();
			if (errType.startsWith(u"FLOOD_WAIT_"_q)) {
				bool ok = false;
				const auto waitSec = errType.mid(11).toInt(&ok);
				if (ok && waitSec > 0 && waitSec <= 60) {
					self->nextTimer.callOnce((waitSec + 1) * 1000);
					return;
				}
			}
			if (self->folderId == 0) {
				self->folderId = 1;
				self->offsetDate = 0;
				self->offsetId = 0;
				self->offsetPeer = nullptr;
				self->nextTimer.callOnce(kRequestDelayMs);
			} else {
				self->scanningDialogs = false;
				self->scanningUnread = true;
				self->unreadCheckIdx = 0;
				self->notifyUi(false);
				self->nextTimer.callOnce(kRequestDelayMs);
			}
		}).send();
	}

	void startLeave(std::vector<not_null<ChannelData*>> toLeave) {
		if (leaving || toLeave.empty()) {
			return;
		}
		scanningDialogs = false;
		scanningUnread = false;
		nextTimer.cancel();
		if (activeReqId) {
			api.request(std::exchange(activeReqId, 0)).cancel();
		}
		leaving = true;
		leaveQueue = std::move(toLeave);
		leaveIdx = 0;
		leaveDoneCount = 0;
		const auto weak = weak_from_this();
		leaveTimer.setCallback([weak] {
			if (const auto self = weak.lock()) {
				self->stepLeave();
			}
		});
		stepLeave();
	}

	void stepLeave() {
		if (cancelled || !leaving) {
			return;
		}
		if (leaveIdx >= int(leaveQueue.size())) {
			leaveTimer.cancel();
			leaveTimer.setCallback(nullptr);
			leaving = false;
			finishedAction = true;
			minimized = false;
			RemoveBgTaskPill(u"dead_channels"_q);
			if (const auto ctrl = ResolveActiveSessionController()) {
				if (ctrl->session().userId().bare == accountId) {
					ctrl->showToast(Tr::Get(
						QString::fromUtf8("Вы отписались от %1 каналов").arg(leaveDoneCount),
						u"Left %1 channels"_q.arg(leaveDoneCount)));
				}
			}
			const auto cb = std::exchange(onLeaveFinished, nullptr);
			if (ActiveDeadChannels().session.get() == this) {
				ActiveDeadChannels().session.reset();
			}
			if (cb) {
				cb();
			}
			return;
		}
		const auto ch = leaveQueue[leaveIdx];
		++leaveIdx;
		notifyUi(false);
		const auto weak = weak_from_this();
		session->api().leaveChannel(
			ch,
			[weak] {
				if (const auto self = weak.lock(); self && !self->cancelled) {
					++self->leaveDoneCount;
					self->leaveTimer.callOnce(220);
				}
			},
			[weak](const MTP::Error &) {
				if (const auto self = weak.lock(); self && !self->cancelled) {
					self->leaveTimer.callOnce(350);
				}
			});
	}
};

ActiveDeadChannelsHolder &ActiveDeadChannels() {
	static ActiveDeadChannelsHolder holder;
	static bool quitHooked = false;
	if (!quitHooked) {
		quitHooked = true;
		if (const auto app = QCoreApplication::instance()) {
			QObject::connect(app, &QCoreApplication::aboutToQuit, [] {
				RemoveBgTaskPill(u"dead_channels"_q);
				if (ActiveDeadChannels().session) {
					ActiveDeadChannels().session->stopAll();
					ActiveDeadChannels().session.reset();
				}
			});
		}
	}
	return holder;
}

void SyncDeadChannelsFloatingPill(const std::shared_ptr<DeadChannelsSession> &state) {
	if (!state || !state->minimized || state->cancelled || state->finishedAction) {
		RemoveBgTaskPill(u"dead_channels"_q);
		return;
	}
	const auto matchedCount = int(state->collectMatching().size());
	const auto isRunning = state->scanningDialogs || state->scanningUnread || state->leaving;
	QString subtitle;
	if (state->leaving) {
		subtitle = Tr::Get(
			QString::fromUtf8("Отписка: %1/%2...").arg(state->leaveIdx).arg(state->leaveQueue.size()),
			u"Leaving: %1/%2..."_q.arg(state->leaveIdx).arg(state->leaveQueue.size()));
	} else if (state->scanningDialogs) {
		subtitle = Tr::Get(
			QString::fromUtf8("Проверено: %1...").arg(state->allChannels.size()),
			u"Checked: %1..."_q.arg(state->allChannels.size()));
	} else if (state->scanningUnread) {
		subtitle = Tr::Get(
			QString::fromUtf8("Проверка: %1/%2...").arg(state->unreadCheckIdx).arg(state->allChannels.size()),
			u"Checking: %1/%2..."_q.arg(state->unreadCheckIdx).arg(state->allChannels.size()));
	} else {
		subtitle = Tr::Get(
			QString::fromUtf8("Найдено: %1").arg(matchedCount),
			u"Found: %1"_q.arg(matchedCount));
	}
	const auto weak = std::weak_ptr<DeadChannelsSession>(state);
	UpsertBgTaskPill({
		.key = u"dead_channels"_q,
		.accountId = state->accountId,
		.accountName = state->accountName,
		.title = state->leaving
			? Tr::Get(QString::fromUtf8("Отписка от каналов"), u"Leaving channels"_q)
			: Tr::Get(QString::fromUtf8("Заброшенные каналы"), u"Abandoned channels"_q),
		.subtitle = subtitle,
		.icon = &st::menuIconLeave,
		.running = isRunning,
		.hasMatches = (matchedCount > 0),
		.onReopen = [weak](not_null<Window::SessionController*> ctrl) {
			if (const auto s = weak.lock()) {
				s->minimized = false;
				OpenDeadChannelsBox(ctrl, s);
			}
		},
		.onDismiss = [weak] {
			if (const auto s = weak.lock()) {
				s->minimized = false;
				s->stopAll();
				if (ActiveDeadChannels().session == s) {
					ActiveDeadChannels().session.reset();
				}
			}
		},
	});
}

void OpenDeadChannelsBox(
		not_null<Window::SessionController*> controller,
		const std::shared_ptr<DeadChannelsSession> &state) {
	state->minimized = false;
	RemoveBgTaskPill(u"dead_channels"_q);

	controller->show(Box([=](not_null<Ui::GenericBox*> box) {
		box->setWidth(style::ConvertScale(560));
		box->setMaxHeight(style::ConvertScale(680));
		box->setTitle(Tr::Value(
			QString::fromUtf8("Заброшенные и забытые каналы"),
			u"Abandoned & Forgotten Channels"_q));

		const auto session = &controller->session();
		const auto weakBox = QPointer<Ui::GenericBox>(box.get());
		const auto weakController = base::make_weak(controller);

		struct ViewState {
			std::vector<std::pair<quint64, QString>> lastRendered;
			QString lastRenderedQuery;
			int lastRenderedPeriod = -1;
			int lastRenderedFilterMode = -1;
			bool lastRenderedScanning = true;
			bool hasRendered = false;
			bool leaveButtonsApplied = false;
			base::unique_qptr<Ui::PopupMenu> contextMenu;
		};
		const auto view = box->lifetime().make_state<ViewState>();
		const auto leaveProgressText = box->lifetime().make_state<rpl::variable<QString>>(QString());

		auto pinnedTop = object_ptr<Ui::VerticalLayout>(box);

		const auto periodRow = pinnedTop->add(
			object_ptr<Ui::RpWidget>(pinnedTop),
			style::margins(
				st::boxRowPadding.left(),
				4,
				st::boxRowPadding.right(),
				8));
		periodRow->resize(periodRow->width(), style::ConvertScale(36));
		periodRow->setCursor(state->leaving ? style::cur_default : style::cur_pointer);

		const auto filterRow = pinnedTop->add(
			object_ptr<Ui::RpWidget>(pinnedTop),
			style::margins(
				st::boxRowPadding.left(),
				0,
				st::boxRowPadding.right(),
				8));
		filterRow->resize(filterRow->width(), style::ConvertScale(34));
		filterRow->setCursor(state->leaving ? style::cur_default : style::cur_pointer);

		const auto periodRects = [](QSize sz) -> std::array<QRect, 3> {
			const auto gap = style::ConvertScale(8);
			const auto w = std::max(40, (sz.width() - gap * 2) / 3);
			return {
				QRect(0, 0, w, sz.height()),
				QRect(w + gap, 0, w, sz.height()),
				QRect((w + gap) * 2, 0, sz.width() - (w + gap) * 2, sz.height()),
			};
		};

		const auto statusLabel = pinnedTop->add(
			object_ptr<Ui::FlatLabel>(
				pinnedTop,
				Tr::Value(
					QString::fromUtf8("Сканирование подписок..."),
					u"Scanning subscriptions..."_q),
				st::boxDividerLabel),
			style::margins(
				st::boxRowPadding.left(),
				0,
				st::boxRowPadding.right(),
				6));
		const auto weakStatus = QPointer<Ui::FlatLabel>(statusLabel);

		const auto searchField = pinnedTop->add(
			object_ptr<Ui::InputField>(
				pinnedTop,
				st::defaultInputField,
				Tr::Value(
					QString::fromUtf8("Поиск среди найденных каналов..."),
					u"Search found channels..."_q),
				state->searchQuery),
			style::margins(
				st::boxRowPadding.left(),
				0,
				st::boxRowPadding.right(),
				8));
		if (state->leaving) {
			searchField->setEnabled(false);
		}
		box->setFocusCallback([=] {
			if (!state->leaving) {
				searchField->setFocusFast();
			}
		});

		const auto countLabel = pinnedTop->add(
			object_ptr<Ui::FlatLabel>(
				pinnedTop,
				QString(),
				st::boxDividerLabel),
			style::margins(
				st::boxRowPadding.left(),
				0,
				st::boxRowPadding.right(),
				8));
		const auto weakCount = QPointer<Ui::FlatLabel>(countLabel);

		Ui::AddDivider(pinnedTop);
		box->setPinnedToTopContent(std::move(pinnedTop));

		const auto listContainer = box->addRow(
			object_ptr<Ui::VerticalLayout>(box),
			QMargins());
		const auto weakList = QPointer<Ui::VerticalLayout>(listContainer);
		SubscribeUserpicRepaint(session, listContainer, box->lifetime());

		const auto updateCount = [=] {
			const auto matched = state->collectMatching();
			int selectedCount = 0;
			for (const auto &m : matched) {
				if (!state->uncheckedIds.contains(m.entry->channel->id.value)) {
					++selectedCount;
				}
			}
			if (const auto lbl = weakCount.data()) {
				lbl->setText(Tr::Get(
					QString::fromUtf8("Выбрано для отписки: %1 из %2")
						.arg(selectedCount)
						.arg(matched.size()),
					u"Selected to leave: %1 of %2"_q
						.arg(selectedCount)
						.arg(matched.size())));
			}
		};

		const auto applyLeavingUi = [=] {
			if (!state->leaving) {
				return;
			}
			*leaveProgressText = Tr::Get(
				QString::fromUtf8("Идёт отписка от каналов... (%1/%2)")
					.arg(state->leaveIdx)
					.arg(state->leaveQueue.size()),
				u"Leaving channels... (%1/%2)"_q
					.arg(state->leaveIdx)
					.arg(state->leaveQueue.size()));
			if (!view->leaveButtonsApplied) {
				view->leaveButtonsApplied = true;
				view->contextMenu = nullptr;
				searchField->setEnabled(false);
				periodRow->setCursor(style::cur_default);
				periodRow->update();
				filterRow->setCursor(style::cur_default);
				filterRow->update();
				if (const auto lc = weakList.data()) {
					lc->setAttribute(Qt::WA_TransparentForMouseEvents, true);
					RepaintChildWidgets(lc);
				}
				if (const auto b = weakBox.data()) {
					b->clearButtons();
					b->addLeftButton(
						Tr::Value(QString::fromUtf8("Свернуть"), u"Minimize"_q),
						[=] {
							state->minimized = true;
							b->closeBox();
						});
					const auto progressBtn = b->addButton(
						leaveProgressText->value(),
						nullptr);
					if (progressBtn) {
						progressBtn->setDisabled(true);
						progressBtn->setAttribute(Qt::WA_TransparentForMouseEvents, true);
						progressBtn->setCursor(style::cur_default);
					}
					b->getDelegate()->updateButtonsPositions();
				}
			}
		};

		const auto syncLeftButtons = std::make_shared<Fn<void(bool)>>();

		const auto updateStatus = [=] {
			if (const auto lbl = weakStatus.data()) {
				if (state->scanningDialogs) {
					lbl->setText(Tr::Get(
						QString::fromUtf8("Сканирование подписок... проверено каналов: %1")
							.arg(state->allChannels.size()),
						u"Scanning subscriptions... checked channels: %1"_q
							.arg(state->allChannels.size())));
				} else if (state->scanningUnread) {
					lbl->setText(Tr::Get(
						QString::fromUtf8("Проверка непрочитанных каналов (%1/%2)...")
							.arg(state->unreadCheckIdx)
							.arg(state->allChannels.size()),
						u"Checking unread channels (%1/%2)..."_q
							.arg(state->unreadCheckIdx)
							.arg(state->allChannels.size())));
				} else if (state->stoppedByUser) {
					lbl->setText(Tr::Get(
						QString::fromUtf8("Поиск остановлен. Проверено каналов: %1")
							.arg(state->allChannels.size()),
						u"Search stopped. Channels checked: %1"_q
							.arg(state->allChannels.size())));
				} else {
					lbl->setText(Tr::Get(
						QString::fromUtf8("Готово. Всего проверено каналов: %1")
							.arg(state->allChannels.size()),
						u"Done. Total channels checked: %1"_q
							.arg(state->allChannels.size())));
				}
			}
			if (*syncLeftButtons && !state->leaving) {
				(*syncLeftButtons)(state->scanningDialogs || state->scanningUnread);
			}
			applyLeavingUi();
		};

		leaveProgressText->changes() | rpl::on_next([=](const QString &) {
			if (const auto b = weakBox.data()) {
				b->getDelegate()->updateButtonsPositions();
			}
		}, box->lifetime());

		const auto rebuildList = std::make_shared<Fn<void()>>();
		*rebuildList = [=] {
			const auto container = weakList.data();
			if (!container) {
				return;
			}
			state->searchQuery = searchField->getLastText();
			const auto query = state->searchQuery.trimmed().toLower();
			const auto matched = state->collectMatching();
			updateCount();

			std::vector<MatchedDeadChannel> filtered;
			filtered.reserve(matched.size());
			std::vector<std::pair<quint64, QString>> signature;
			signature.reserve(matched.size());
			for (const auto &m : matched) {
				const auto peer = m.entry->channel;
				const auto name = peer->rawName().trimmed();
				const auto uname = peer->rawUsername().trimmed();
				if (!query.isEmpty()) {
					if (!name.toLower().contains(query)
						&& !uname.toLower().contains(query)) {
						continue;
					}
				}
				filtered.push_back(m);
				signature.push_back({ peer->id.value, m.reason });
			}

			const auto scanningNow = state->scanningDialogs || state->scanningUnread;
			if (view->hasRendered
				&& signature == view->lastRendered
				&& query == view->lastRenderedQuery
				&& state->periodMonths == view->lastRenderedPeriod
				&& state->filterMode == view->lastRenderedFilterMode
				&& (!filtered.empty() || scanningNow == view->lastRenderedScanning)) {
				return;
			}

			const auto sameFilter = view->hasRendered
				&& (query == view->lastRenderedQuery)
				&& (state->periodMonths == view->lastRenderedPeriod)
				&& (state->filterMode == view->lastRenderedFilterMode);
			const auto b = weakBox.data();
			const auto savedScroll = (sameFilter && b) ? b->scrollTop() : 0;

			view->hasRendered = true;
			view->lastRendered = std::move(signature);
			view->lastRenderedQuery = query;
			view->lastRenderedPeriod = state->periodMonths;
			view->lastRenderedFilterMode = state->filterMode;
			view->lastRenderedScanning = scanningNow;

			container->setUpdatesEnabled(false);
			container->clear();

			struct RowState {
				bool hovered = false;
			};

			for (const auto &m : filtered) {
				const auto peer = m.entry->channel;
				const auto reason = m.reason;
				const auto name = peer->rawName().trimmed();
				const auto uname = peer->rawUsername().trimmed();
				const auto members = PeerMembersCount(peer);
				const auto peerIdVal = peer->id.value;

				const auto row = container->add(
					object_ptr<Ui::RpWidget>(container),
					QMargins());
				row->resize(row->width(), style::ConvertScale(58));
				row->setCursor(style::cur_pointer);
				const auto rs = row->lifetime().make_state<RowState>();

				base::install_event_filter(row, [=](not_null<QEvent*> e) {
					if (e->type() == QEvent::Enter) {
						if (!state->leaving) {
							rs->hovered = true;
							row->update();
						}
					} else if (e->type() == QEvent::Leave) {
						if (rs->hovered) {
							rs->hovered = false;
							row->update();
						}
					} else if (e->type() == QEvent::ContextMenu) {
						if (state->leaving) {
							return base::EventFilterResult::Cancel;
						}
						const auto ce = static_cast<QContextMenuEvent*>(e.get());
						view->contextMenu = base::make_unique_q<Ui::PopupMenu>(
							row,
							st::popupMenuWithIcons);
						view->contextMenu->addAction(
							Tr::Get(QString::fromUtf8("Открыть канал"), u"Open channel"_q),
							[=] {
								crl::on_main(weakController, [=] {
									if (const auto strong = weakController.get()) {
										OpenPostInSeparateWindow(strong, peer, MsgId(0));
									}
								});
							},
							&st::menuIconNewWindow);
						view->contextMenu->popup(ce->globalPos());
						return base::EventFilterResult::Cancel;
					} else if (e->type() == QEvent::MouseButtonRelease) {
						const auto me = static_cast<QMouseEvent*>(e.get());
						if (me->button() == Qt::LeftButton && !state->leaving) {
							if (me->modifiers().testFlag(Qt::ControlModifier)) {
								crl::on_main(weakController, [=] {
									if (const auto strong = weakController.get()) {
										OpenPostInSeparateWindow(strong, peer, MsgId(0));
									}
								});
								return base::EventFilterResult::Cancel;
							}
							if (state->uncheckedIds.contains(peerIdVal)) {
								state->uncheckedIds.remove(peerIdVal);
							} else {
								state->uncheckedIds.insert(peerIdVal);
							}
							updateCount();
							row->update();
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
					if (state->leaving) {
						p.setOpacity(0.55);
					} else if (rs->hovered) {
						p.fillRect(0, 0, w, h, st::windowBgOver);
					}
					const auto padL = st::boxRowPadding.left();
					const auto padR = st::boxRowPadding.right();
					const auto avSize = style::ConvertScale(40);
					const auto avY = (h - avSize) / 2;
					auto it = state->userpics.find(peerIdVal);
					if (it == state->userpics.end()) {
						it = state->userpics.insert(peerIdVal, peer->createUserpicView());
					}
					peer->paintUserpic(p, it.value(), padL, avY, avSize);

					const auto checkSize = style::ConvertScale(22);
					const auto textLeft = padL + avSize + style::ConvertScale(12);
					const auto textRight = w - padR - checkSize - style::ConvertScale(12);
					const auto textW = std::max(40, textRight - textLeft);

					const auto titleFont = st::semiboldFont;
					const auto subFont = st::normalFont;
					const auto totalH = titleFont->height + subFont->height + 2;
					const auto topY = (h - totalH) / 2;

					p.setFont(titleFont);
					p.setPen(st::windowFg);
					p.drawText(
						textLeft,
						topY + titleFont->ascent,
						titleFont->elided(name, textW));

					auto sub = Tr::Get(QString::fromUtf8("Канал"), u"Channel"_q);
					if (!uname.isEmpty()) {
						sub += u" @"_q + uname;
					}
					if (members > 0) {
						sub += u" ("_q + FormatCountSpaced(members) + ')';
					}
					sub += u" - "_q + reason;
					p.setFont(subFont);
					p.setPen(st::windowSubTextFg);
					p.drawText(
						textLeft,
						topY + titleFont->height + 2 + subFont->ascent,
						subFont->elided(sub, textW));

					const auto selected = !state->uncheckedIds.contains(peerIdVal);
					const auto cx = w - padR - checkSize;
					const auto cy = (h - checkSize) / 2;
					const auto cRect = QRect(cx, cy, checkSize, checkSize);
					if (selected) {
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

			if (filtered.empty()) {
				container->add(
					object_ptr<Ui::FlatLabel>(
						container,
						scanningNow
							? Tr::Value(
								QString::fromUtf8("Идёт поиск неактивных каналов..."),
								u"Searching for inactive channels..."_q)
							: Tr::Value(
								QString::fromUtf8("За этот период заброшенных и забытых каналов не найдено."),
								u"No abandoned or forgotten channels found for this period."_q),
						st::boxDividerLabel),
					style::margins(
						st::boxRowPadding.left(),
						16,
						st::boxRowPadding.right(),
						16));
			}
			if (b) {
				container->resizeToWidth(b->width());
				b->scrollToY(savedScroll);
			}
			container->setUpdatesEnabled(true);
			if (state->leaving) {
				container->setAttribute(Qt::WA_TransparentForMouseEvents, true);
			}
		};

		base::install_event_filter(periodRow, [=](not_null<QEvent*> e) {
			if (e->type() == QEvent::MouseButtonRelease) {
				const auto me = static_cast<QMouseEvent*>(e.get());
				if (me->button() == Qt::LeftButton && !state->leaving) {
					const auto rects = periodRects(periodRow->size());
					constexpr int kPeriods[3] = { 1, 3, 6 };
					for (int i = 0; i < 3; ++i) {
						if (rects[i].contains(me->pos())) {
							if (state->periodMonths != kPeriods[i]) {
								state->periodMonths = kPeriods[i];
								periodRow->update();
								(*rebuildList)();
							}
							return base::EventFilterResult::Cancel;
						}
					}
				}
			}
			return base::EventFilterResult::Continue;
		});

		periodRow->paintRequest() | rpl::on_next([=] {
			auto p = QPainter(periodRow);
			auto hq = PainterHighQualityEnabler(p);
			if (state->leaving) {
				p.setOpacity(0.5);
			}
			const auto rects = periodRects(periodRow->size());
			constexpr int kPeriods[3] = { 1, 3, 6 };
			for (int i = 0; i < 3; ++i) {
				const auto active = (state->periodMonths == kPeriods[i]);
				QPainterPath path;
				path.addRoundedRect(rects[i], 8, 8);
				p.fillPath(path, active ? st::windowBgActive : st::windowBgOver);
				p.setFont(active ? st::semiboldFont : st::normalFont);
				p.setPen(active ? st::activeButtonFg : st::windowFg);
				const auto label = (kPeriods[i] == 1)
					? Tr::Get(QString::fromUtf8("1 месяц"), u"1 month"_q)
					: (kPeriods[i] == 3)
					? Tr::Get(QString::fromUtf8("3 месяца"), u"3 months"_q)
					: Tr::Get(QString::fromUtf8("6 месяцев"), u"6 months"_q);
				p.drawText(rects[i], Qt::AlignCenter, label);
			}
		}, periodRow->lifetime());

		base::install_event_filter(filterRow, [=](not_null<QEvent*> e) {
			if (e->type() == QEvent::MouseButtonRelease) {
				const auto me = static_cast<QMouseEvent*>(e.get());
				if (me->button() == Qt::LeftButton && !state->leaving) {
					const auto rects = periodRects(filterRow->size());
					for (int i = 0; i < 3; ++i) {
						if (rects[i].contains(me->pos())) {
							if (state->filterMode != i) {
								state->filterMode = i;
								filterRow->update();
								(*rebuildList)();
							}
							return base::EventFilterResult::Cancel;
						}
					}
				}
			}
			return base::EventFilterResult::Continue;
		});

		filterRow->paintRequest() | rpl::on_next([=] {
			auto p = QPainter(filterRow);
			auto hq = PainterHighQualityEnabler(p);
			if (state->leaving) {
				p.setOpacity(0.5);
			}
			const auto rects = periodRects(filterRow->size());
			for (int i = 0; i < 3; ++i) {
				const auto active = (state->filterMode == i);
				QPainterPath path;
				path.addRoundedRect(rects[i], 8, 8);
				p.fillPath(path, active ? st::windowBgActive : st::windowBgOver);
				p.setFont(active ? st::semiboldFont : st::normalFont);
				p.setPen(active ? st::activeButtonFg : st::windowFg);
				const auto label = (i == 0)
					? Tr::Get(QString::fromUtf8("Все каналы"), u"All channels"_q)
					: (i == 1)
					? Tr::Get(QString::fromUtf8("Только забытые"), u"Only forgotten"_q)
					: Tr::Get(QString::fromUtf8("Только заброшенные"), u"Only abandoned"_q);
				p.drawText(rects[i], Qt::AlignCenter, label);
			}
		}, filterRow->lifetime());

		searchField->changes() | rpl::on_next([=] {
			(*rebuildList)();
		}, box->lifetime());

		*syncLeftButtons = AddStopAndMinimizeLeftButtons(
			box,
			[=] {
				state->stopScanByUser();
			},
			[=] {
				state->minimized = true;
				box->closeBox();
			},
			(state->scanningDialogs || state->scanningUnread) && !state->leaving);

		box->addButton(
			Tr::Value(QString::fromUtf8("Отписаться"), u"Unsubscribe"_q),
			[=] {
				if (state->leaving) {
					return;
				}
				const auto matched = state->collectMatching();
				std::vector<not_null<ChannelData*>> toLeave;
				for (const auto &m : matched) {
					if (!state->uncheckedIds.contains(m.entry->channel->id.value)) {
						toLeave.push_back(m.entry->channel);
					}
				}
				if (toLeave.empty()) {
					controller->showToast(Tr::Get(
						QString::fromUtf8("Не выбрано ни одного канала"),
						u"No channels selected"_q));
					return;
				}
				state->startLeave(std::move(toLeave));
				applyLeavingUi();
			});

		state->onStatusChanged = crl::guard(box, [=] {
			updateStatus();
		});
		state->onListChanged = crl::guard(box, [=] {
			(*rebuildList)();
		});
		state->onLeaveFinished = crl::guard(box, [=] {
			if (const auto b = weakBox.data()) {
				b->closeBox();
			}
		});

		box->lifetime().add([=] {
			state->onStatusChanged = nullptr;
			state->onListChanged = nullptr;
			state->onLeaveFinished = nullptr;
			view->contextMenu = nullptr;
			if (ActiveDeadChannels().session == state
				&& !state->cancelled
				&& !state->finishedAction) {
				state->minimized = true;
				crl::on_main(state->session, [=] {
					if (ActiveDeadChannels().session == state && state->minimized) {
						SyncDeadChannelsFloatingPill(state);
					}
				});
			}
		});

		updateStatus();
		(*rebuildList)();
	}));
}

void ShowDeadChannelsBox(not_null<Window::SessionController*> controller) {
	if (const auto existing = ActiveDeadChannels().session) {
		if (!existing->cancelled && !existing->finishedAction) {
			if (existing->accountId != controller->session().userId().bare) {
				ShowWrongAccountToast(controller, existing->accountName);
				return;
			}
			OpenDeadChannelsBox(controller, existing);
			return;
		}
		ActiveDeadChannels().session.reset();
	}
	const auto state = std::make_shared<DeadChannelsSession>(&controller->session());
	ActiveDeadChannels().session = state;
	const auto weak = std::weak_ptr<DeadChannelsSession>(state);
	controller->session().lifetime().add([weak] {
		if (const auto s = weak.lock()) {
			s->stopAll();
			if (ActiveDeadChannels().session == s) {
				RemoveBgTaskPill(u"dead_channels"_q);
				ActiveDeadChannels().session.reset();
			}
		}
	});
	state->startScan();
	OpenDeadChannelsBox(controller, state);
}

[[nodiscard]] QString FormatShortMtpMessageLine(
		const MTPDmessage &d,
		bool isBot) {
	const auto senderPrefix = d.is_out()
		? Tr::Get(QString::fromUtf8("Вы: "), u"You: "_q)
		: (isBot
			? Tr::Get(QString::fromUtf8("Бот: "), u"Bot: "_q)
			: Tr::Get(QString::fromUtf8("Собеседник: "), u"User: "_q));
	auto body = qs(d.vmessage()).simplified();
	if (body.isEmpty() && d.vmedia()) {
		const auto &media = *d.vmedia();
		switch (media.type()) {
		case mtpc_messageMediaPhoto:
			body = Tr::Get(QString::fromUtf8("[Фото]"), u"[Photo]"_q);
			break;
		case mtpc_messageMediaDocument: {
			const auto &md = media.c_messageMediaDocument();
			QString tag = Tr::Get(QString::fromUtf8("[Файл]"), u"[File]"_q);
			if (md.vdocument() && md.vdocument()->type() == mtpc_document) {
				const auto &doc = md.vdocument()->c_document();
				for (const auto &attr : doc.vattributes().v) {
					if (attr.type() == mtpc_documentAttributeSticker) {
						tag = Tr::Get(QString::fromUtf8("[Стикер]"), u"[Sticker]"_q);
						break;
					} else if (attr.type() == mtpc_documentAttributeAnimated) {
						tag = u"[GIF]"_q;
						break;
					} else if (attr.type() == mtpc_documentAttributeVideo) {
						tag = attr.c_documentAttributeVideo().is_round_message()
							? Tr::Get(QString::fromUtf8("[Видеосообщение]"), u"[Video message]"_q)
							: Tr::Get(QString::fromUtf8("[Видео]"), u"[Video]"_q);
						break;
					} else if (attr.type() == mtpc_documentAttributeAudio) {
						tag = attr.c_documentAttributeAudio().is_voice()
							? Tr::Get(QString::fromUtf8("[Голосовое]"), u"[Voice]"_q)
							: Tr::Get(QString::fromUtf8("[Аудио]"), u"[Audio]"_q);
						break;
					}
				}
			}
			body = tag;
		} break;
		case mtpc_messageMediaPoll:
			body = Tr::Get(QString::fromUtf8("[Опрос]"), u"[Poll]"_q);
			break;
		case mtpc_messageMediaGeo:
		case mtpc_messageMediaGeoLive:
			body = Tr::Get(QString::fromUtf8("[Геопозиция]"), u"[Location]"_q);
			break;
		case mtpc_messageMediaContact:
			body = Tr::Get(QString::fromUtf8("[Контакт]"), u"[Contact]"_q);
			break;
		default:
			body = Tr::Get(QString::fromUtf8("[Медиа]"), u"[Media]"_q);
			break;
		}
	}
	if (body.isEmpty()) {
		body = Tr::Get(QString::fromUtf8("[Сообщение]"), u"[Message]"_q);
	}
	const auto dateStr = QDateTime::fromSecsSinceEpoch(int64(d.vdate().v)).toString(u"dd.MM.yy"_q);
	return u"[%1] %2%3"_q.arg(dateStr, senderPrefix, body);
}

struct SpamBotDialogEntry {
	not_null<UserData*> user;
	bool isBot = false;
	int64 lastMsgDate = 0;
	int unreadCount = 0;
	MsgId readInboxMaxId = 0;
	int64 oldestUnreadDate = 0;
	bool hasRealUserReply = false;
	bool historyChecked = false;
	std::vector<QString> lastThreeMessages;
};

struct SpamBotsSession;
void SyncSpamBotsFloatingPill(const std::shared_ptr<SpamBotsSession> &state);
void OpenSpamBotsAndDeletedBox(
	not_null<Window::SessionController*> controller,
	const std::shared_ptr<SpamBotsSession> &state);

struct ActiveSpamBotsHolder {
	std::shared_ptr<SpamBotsSession> session;
};

ActiveSpamBotsHolder &ActiveSpamBots();

struct SpamBotsSession : std::enable_shared_from_this<SpamBotsSession> {
	explicit SpamBotsSession(not_null<Main::Session*> s)
	: session(s)
	, accountId(s->userId().bare)
	, accountName(s->user()->rawName().trimmed())
	, api(&s->mtp()) {
	}

	not_null<Main::Session*> session;
	uint64 accountId = 0;
	QString accountName;
	MTP::Sender api;
	mtpRequestId activeReqId = 0;
	int periodMonths = 3;
	QString searchQuery;
	int folderId = 0;
	int32 offsetDate = 0;
	MsgId offsetId = 0;
	PeerData *offsetPeer = nullptr;
	bool scanningDialogs = true;
	bool scanningHistory = false;
	bool stoppedByUser = false;
	bool deleting = false;
	bool cancelled = false;
	bool minimized = false;
	bool finishedAction = false;
	std::vector<SpamBotDialogEntry> allEntries;
	QSet<quint64> seenIds;
	QSet<quint64> uncheckedIds;
	QHash<quint64, Ui::PeerUserpicView> userpics;
	int historyCheckIdx = 0;
	base::Timer nextTimer;
	std::vector<not_null<UserData*>> deleteQueue;
	int deleteIdx = 0;
	int deleteDoneCount = 0;
	base::Timer deleteTimer;
	Fn<void()> onStatusChanged;
	Fn<void()> onListChanged;
	Fn<void()> onDeleteFinished;

	[[nodiscard]] std::pair<
			std::vector<std::pair<const SpamBotDialogEntry*, QString>>,
			std::vector<std::pair<const SpamBotDialogEntry*, QString>>> collectMatching() const {
		const auto nowSec = QDateTime::currentSecsSinceEpoch();
		const auto thresholdSec = int64(periodMonths) * 30LL * 86400LL;
		std::vector<std::pair<const SpamBotDialogEntry*, QString>> bots;
		std::vector<std::pair<const SpamBotDialogEntry*, QString>> deleted;

		for (const auto &e : allEntries) {
			if (!e.historyChecked) {
				continue;
			}
			if (e.isBot && e.unreadCount <= 0 && e.hasRealUserReply) {
				continue;
			}
			const auto inactiveAge = (e.lastMsgDate > 0) ? (nowSec - e.lastMsgDate) : -1;
			const auto unreadAge = (e.unreadCount > 0 && e.oldestUnreadDate > 0)
				? (nowSec - e.oldestUnreadDate)
				: -1;
			const auto emptyChat = (e.lastMsgDate <= 0);
			const auto matchInactive = (inactiveAge >= thresholdSec);
			const auto matchUnread = (unreadAge >= thresholdSec);
			if (!emptyChat && !matchInactive && !matchUnread) {
				continue;
			}

			QString reason;
			if (e.isBot) {
				if (e.unreadCount > 0 && !e.hasRealUserReply) {
					reason = Tr::Get(
						QString::fromUtf8("Непрочитано: %1, без ответов").arg(e.unreadCount),
						u"Unread: %1, no replies"_q.arg(e.unreadCount));
				} else if (e.unreadCount > 0) {
					reason = Tr::Get(
						QString::fromUtf8("Непрочитано: %1").arg(e.unreadCount),
						u"Unread: %1"_q.arg(e.unreadCount));
				} else {
					reason = Tr::Get(
						QString::fromUtf8("Без вашей переписки"),
						u"No outgoing replies"_q);
				}
				if (inactiveAge >= thresholdSec) {
					const auto months = std::max(1, int(inactiveAge / (30LL * 86400LL)));
					reason += Tr::Get(
						QString::fromUtf8(" (%1 мес.)").arg(months),
						u" (%1 mo.)"_q.arg(months));
				} else if (unreadAge >= thresholdSec) {
					const auto months = std::max(1, int(unreadAge / (30LL * 86400LL)));
					reason += Tr::Get(
						QString::fromUtf8(" (%1 мес.)").arg(months),
						u" (%1 mo.)"_q.arg(months));
				}
				bots.push_back({ &e, reason });
			} else {
				if (emptyChat) {
					reason = Tr::Get(
						QString::fromUtf8("Удалённый аккаунт (пустой чат)"),
						u"Deleted account (empty chat)"_q);
				} else {
					const auto age = std::max(inactiveAge, unreadAge);
					const auto months = std::max(1, int(age / (30LL * 86400LL)));
					reason = Tr::Get(
						QString::fromUtf8("Неактивен %1 мес.").arg(months),
						u"Inactive %1 mo."_q.arg(months));
				}
				deleted.push_back({ &e, reason });
			}
		}

		const auto sortOldest = [](const auto &a, const auto &b) {
			return a.first->lastMsgDate < b.first->lastMsgDate;
		};
		std::sort(bots.begin(), bots.end(), sortOldest);
		std::sort(deleted.begin(), deleted.end(), sortOldest);
		return { std::move(bots), std::move(deleted) };
	}

	void notifyUi(bool rebuild) {
		if (onStatusChanged) {
			onStatusChanged();
		}
		if (rebuild && onListChanged) {
			onListChanged();
		}
		if (minimized) {
			SyncSpamBotsFloatingPill(shared_from_this());
		}
	}

	void stopScanByUser() {
		if (!scanningDialogs && !scanningHistory) {
			return;
		}
		stoppedByUser = true;
		scanningDialogs = false;
		scanningHistory = false;
		nextTimer.cancel();
		if (activeReqId) {
			api.request(std::exchange(activeReqId, 0)).cancel();
		}
		notifyUi(true);
	}

	void stopAll() {
		cancelled = true;
		scanningDialogs = false;
		scanningHistory = false;
		deleting = false;
		nextTimer.cancel();
		nextTimer.setCallback(nullptr);
		deleteTimer.cancel();
		deleteTimer.setCallback(nullptr);
		if (activeReqId) {
			api.request(std::exchange(activeReqId, 0)).cancel();
		}
		onStatusChanged = nullptr;
		onListChanged = nullptr;
		onDeleteFinished = nullptr;
	}

	void startScan() {
		const auto weak = weak_from_this();
		nextTimer.setCallback([weak] {
			if (const auto self = weak.lock()) {
				if (self->scanningDialogs) {
					self->stepDialogs();
				} else if (self->scanningHistory) {
					self->stepHistory();
				}
			}
		});
		stepDialogs();
	}

	void stepHistory() {
		if (cancelled || !scanningHistory) {
			return;
		}
		while (historyCheckIdx < int(allEntries.size())
			&& allEntries[historyCheckIdx].historyChecked) {
			++historyCheckIdx;
		}
		if (historyCheckIdx >= int(allEntries.size())) {
			scanningHistory = false;
			notifyUi(true);
			return;
		}
		const auto idx = historyCheckIdx;
		const auto user = allEntries[idx].user;
		const auto weak = weak_from_this();
		activeReqId = api.request(MTPmessages_GetHistory(
			user->input(),
			MTP_int(0),
			MTP_int(0),
			MTP_int(0),
			MTP_int(20),
			MTP_int(0),
			MTP_int(0),
			MTP_long(0)
		)).done([weak, idx](const MTPmessages_Messages &result) {
			const auto self = weak.lock();
			if (!self) {
				return;
			}
			self->activeReqId = 0;
			if (self->cancelled) {
				return;
			}
			const QVector<MTPMessage> *messages = nullptr;
			switch (result.type()) {
			case mtpc_messages_messages:
				messages = &result.c_messages_messages().vmessages().v;
				break;
			case mtpc_messages_messagesSlice:
				messages = &result.c_messages_messagesSlice().vmessages().v;
				break;
			case mtpc_messages_channelMessages:
				messages = &result.c_messages_channelMessages().vmessages().v;
				break;
			case mtpc_messages_messagesNotModified:
				break;
			}
			auto &entry = self->allEntries[idx];
			entry.historyChecked = true;
			entry.lastThreeMessages.clear();
			bool hasRealReply = false;
			int64 oldestUnread = 0;
			if (messages) {
				for (const auto &m : *messages) {
					if (m.type() == mtpc_message) {
						const auto &d = m.c_message();
						const auto dt = int64(d.vdate().v);
						if (entry.lastMsgDate <= 0 && dt > 0) {
							entry.lastMsgDate = dt;
						}
						if (d.is_out()) {
							const auto txt = qs(d.vmessage()).trimmed();
							const auto onlyStart = (txt == u"/start"_q) || txt.startsWith(u"/start "_q);
							if (!onlyStart || d.vmedia()) {
								hasRealReply = true;
							}
						} else if (entry.unreadCount > 0 && MsgId(d.vid().v) > entry.readInboxMaxId && dt > 0) {
							if (oldestUnread == 0 || dt < oldestUnread) {
								oldestUnread = dt;
							}
						}
						if (int(entry.lastThreeMessages.size()) < 3) {
							entry.lastThreeMessages.push_back(FormatShortMtpMessageLine(d, entry.isBot));
						}
					}
				}
				std::reverse(entry.lastThreeMessages.begin(), entry.lastThreeMessages.end());
			}
			entry.hasRealUserReply = hasRealReply;
			entry.oldestUnreadDate = oldestUnread;
			++self->historyCheckIdx;
			self->notifyUi(true);
			if (!self->cancelled) {
				self->nextTimer.callOnce(kRequestDelayMs);
			}
		}).fail([weak, idx](const MTP::Error &error) {
			const auto self = weak.lock();
			if (!self) {
				return;
			}
			self->activeReqId = 0;
			if (self->cancelled) {
				return;
			}
			const auto errType = error.type();
			if (errType.startsWith(u"FLOOD_WAIT_"_q)) {
				const auto waitSec = std::clamp(errType.mid(11).toInt(), 2, 60);
				self->nextTimer.callOnce(waitSec * 1000 + 300);
				return;
			}
			self->allEntries[idx].historyChecked = true;
			++self->historyCheckIdx;
			self->notifyUi(false);
			if (!self->cancelled) {
				self->nextTimer.callOnce(kRequestDelayMs);
			}
		}).send();
	}

	void stepDialogs() {
		if (cancelled || !scanningDialogs) {
			return;
		}
		const auto weak = weak_from_this();
		const auto flags = MTPmessages_GetDialogs::Flag::f_folder_id;
		activeReqId = api.request(MTPmessages_GetDialogs(
			MTP_flags(flags),
			MTP_int(folderId),
			MTP_int(offsetDate),
			MTP_int(int(std::clamp(offsetId.bare, int64(0), int64(0x3FFFFFFF)))),
			offsetPeer ? offsetPeer->input() : MTP_inputPeerEmpty(),
			MTP_int(kDialogsPageLimit),
			MTP_long(0)
		)).done([weak](const MTPmessages_Dialogs &result) {
			const auto self = weak.lock();
			if (!self) {
				return;
			}
			self->activeReqId = 0;
			if (self->cancelled) {
				return;
			}
			const QVector<MTPDialog> *dialogs = nullptr;
			const QVector<MTPMessage> *messages = nullptr;
			bool folderDone = false;

			result.match([&](const MTPDmessages_dialogsNotModified &) {
				folderDone = true;
			}, [&](const MTPDmessages_dialogs &data) {
				self->session->data().processUsers(data.vusers());
				self->session->data().processChats(data.vchats());
				dialogs = &data.vdialogs().v;
				messages = &data.vmessages().v;
				folderDone = true;
			}, [&](const MTPDmessages_dialogsSlice &data) {
				self->session->data().processUsers(data.vusers());
				self->session->data().processChats(data.vchats());
				dialogs = &data.vdialogs().v;
				messages = &data.vmessages().v;
			});

			if (dialogs && !dialogs->isEmpty()) {
				QHash<quint64, QHash<int64, int32>> msgDates;
				if (messages) {
					for (const auto &m : *messages) {
						m.match([&](const MTPDmessage &d) {
							const auto pid = peerFromMTP(d.vpeer_id()).value;
							msgDates[pid][d.vid().v] = d.vdate().v;
						}, [&](const MTPDmessageService &d) {
							const auto pid = peerFromMTP(d.vpeer_id()).value;
							msgDates[pid][d.vid().v] = d.vdate().v;
						}, [&](const MTPDmessageEmpty &) {
						});
					}
				}

				int32 lastDate = self->offsetDate;
				MsgId lastId = self->offsetId;
				PeerData *lastPeer = self->offsetPeer;

				for (const auto &dlg : *dialogs) {
					if (dlg.type() == mtpc_dialog) {
						const auto &d = dlg.c_dialog();
						const auto pid = peerFromMTP(d.vpeer());
						if (const auto peer = self->session->data().peerLoaded(pid)) {
							const auto topMsg = MsgId(d.vtop_message().v);
							const auto dDate = msgDates.value(pid.value).value(topMsg.bare, 0);
							if (dDate > 0) {
								lastDate = dDate;
								lastId = topMsg;
								lastPeer = peer;
							}
							if (const auto user = peer->asUser()) {
								if (!user->isSelf() && !user->isServiceUser() && !self->seenIds.contains(pid.value)) {
									const auto isBot = user->isBot();
									const auto isDeleted = user->isInaccessible();
									if (isBot || isDeleted) {
										self->seenIds.insert(pid.value);
										self->allEntries.push_back(SpamBotDialogEntry{
											.user = user,
											.isBot = isBot,
											.lastMsgDate = int64(dDate),
											.unreadCount = d.vunread_count().v,
											.readInboxMaxId = MsgId(d.vread_inbox_max_id().v),
										});
									}
								}
							}
						}
					}
				}

				if (int(dialogs->size()) < kDialogsPageLimit
					|| (lastDate == self->offsetDate && lastId == self->offsetId && lastPeer == self->offsetPeer)) {
					folderDone = true;
				} else {
					self->offsetDate = lastDate;
					self->offsetId = lastId;
					self->offsetPeer = lastPeer;
				}
			} else {
				folderDone = true;
			}

			if (folderDone) {
				if (self->folderId == 0) {
					self->folderId = 1;
					self->offsetDate = 0;
					self->offsetId = 0;
					self->offsetPeer = nullptr;
				} else {
					self->scanningDialogs = false;
					self->scanningHistory = true;
					self->historyCheckIdx = 0;
				}
			}

			self->notifyUi(false);
			if (!self->cancelled) {
				self->nextTimer.callOnce(kRequestDelayMs);
			}
		}).fail([weak](const MTP::Error &error) {
			const auto self = weak.lock();
			if (!self) {
				return;
			}
			self->activeReqId = 0;
			if (self->cancelled) {
				return;
			}
			const auto errType = error.type();
			if (errType.startsWith(u"FLOOD_WAIT_"_q)) {
				bool ok = false;
				const auto waitSec = errType.mid(11).toInt(&ok);
				if (ok && waitSec > 0 && waitSec <= 60) {
					self->nextTimer.callOnce((waitSec + 1) * 1000);
					return;
				}
			}
			if (self->folderId == 0) {
				self->folderId = 1;
				self->offsetDate = 0;
				self->offsetId = 0;
				self->offsetPeer = nullptr;
				self->nextTimer.callOnce(kRequestDelayMs);
			} else {
				self->scanningDialogs = false;
				self->scanningHistory = true;
				self->historyCheckIdx = 0;
				self->notifyUi(false);
				self->nextTimer.callOnce(kRequestDelayMs);
			}
		}).send();
	}

	void startDelete(std::vector<not_null<UserData*>> toDelete) {
		if (deleting || toDelete.empty()) {
			return;
		}
		scanningDialogs = false;
		scanningHistory = false;
		nextTimer.cancel();
		if (activeReqId) {
			api.request(std::exchange(activeReqId, 0)).cancel();
		}
		deleting = true;
		deleteQueue = std::move(toDelete);
		deleteIdx = 0;
		deleteDoneCount = 0;
		const auto weak = weak_from_this();
		deleteTimer.setCallback([weak] {
			if (const auto self = weak.lock()) {
				self->stepDelete();
			}
		});
		stepDelete();
	}

	void stepDelete() {
		if (cancelled || !deleting) {
			return;
		}
		if (deleteIdx >= int(deleteQueue.size())) {
			deleteTimer.cancel();
			deleteTimer.setCallback(nullptr);
			deleting = false;
			finishedAction = true;
			minimized = false;
			RemoveBgTaskPill(u"spam_bots"_q);
			if (const auto ctrl = ResolveActiveSessionController()) {
				if (ctrl->session().userId().bare == accountId) {
					ctrl->showToast(Tr::Get(
						QString::fromUtf8("Удалено переписок: %1").arg(deleteDoneCount),
						u"Deleted %1 chats"_q.arg(deleteDoneCount)));
				}
			}
			const auto cb = std::exchange(onDeleteFinished, nullptr);
			if (ActiveSpamBots().session.get() == this) {
				ActiveSpamBots().session.reset();
			}
			if (cb) {
				cb();
			}
			return;
		}
		const auto user = deleteQueue[deleteIdx];
		++deleteIdx;
		notifyUi(false);
		session->api().deleteConversation(user, false);
		++deleteDoneCount;
		deleteTimer.callOnce(220);
	}
};

ActiveSpamBotsHolder &ActiveSpamBots() {
	static ActiveSpamBotsHolder holder;
	static bool quitHooked = false;
	if (!quitHooked) {
		quitHooked = true;
		if (const auto app = QCoreApplication::instance()) {
			QObject::connect(app, &QCoreApplication::aboutToQuit, [] {
				RemoveBgTaskPill(u"spam_bots"_q);
				if (ActiveSpamBots().session) {
					ActiveSpamBots().session->stopAll();
					ActiveSpamBots().session.reset();
				}
			});
		}
	}
	return holder;
}

void SyncSpamBotsFloatingPill(const std::shared_ptr<SpamBotsSession> &state) {
	if (!state || !state->minimized || state->cancelled || state->finishedAction) {
		RemoveBgTaskPill(u"spam_bots"_q);
		return;
	}
	const auto [bots, deleted] = state->collectMatching();
	const auto totalFound = int(bots.size() + deleted.size());
	const auto isRunning = state->scanningDialogs || state->scanningHistory || state->deleting;
	QString subtitle;
	if (state->deleting) {
		subtitle = Tr::Get(
			QString::fromUtf8("Удалено: %1/%2...").arg(state->deleteIdx).arg(state->deleteQueue.size()),
			u"Deleted: %1/%2..."_q.arg(state->deleteIdx).arg(state->deleteQueue.size()));
	} else if (state->scanningDialogs) {
		subtitle = Tr::Get(
			QString::fromUtf8("Кандидатов: %1...").arg(state->allEntries.size()),
			u"Candidates: %1..."_q.arg(state->allEntries.size()));
	} else if (state->scanningHistory) {
		subtitle = Tr::Get(
			QString::fromUtf8("Проверка: %1/%2...").arg(state->historyCheckIdx).arg(state->allEntries.size()),
			u"Checking: %1/%2..."_q.arg(state->historyCheckIdx).arg(state->allEntries.size()));
	} else {
		subtitle = Tr::Get(
			QString::fromUtf8("Найдено: %1").arg(totalFound),
			u"Found: %1"_q.arg(totalFound));
	}
	const auto weak = std::weak_ptr<SpamBotsSession>(state);
	UpsertBgTaskPill({
		.key = u"spam_bots"_q,
		.accountId = state->accountId,
		.accountName = state->accountName,
		.title = state->deleting
			? Tr::Get(QString::fromUtf8("Удаление чатов"), u"Deleting chats"_q)
			: Tr::Get(QString::fromUtf8("Спам-боты и удалённые"), u"Spam bots & deleted"_q),
		.subtitle = subtitle,
		.icon = &st::menuIconBot,
		.running = isRunning,
		.hasMatches = (totalFound > 0),
		.onReopen = [weak](not_null<Window::SessionController*> ctrl) {
			if (const auto s = weak.lock()) {
				s->minimized = false;
				OpenSpamBotsAndDeletedBox(ctrl, s);
			}
		},
		.onDismiss = [weak] {
			if (const auto s = weak.lock()) {
				s->minimized = false;
				s->stopAll();
				if (ActiveSpamBots().session == s) {
					ActiveSpamBots().session.reset();
				}
			}
		},
	});
}

void OpenSpamBotsAndDeletedBox(
		not_null<Window::SessionController*> controller,
		const std::shared_ptr<SpamBotsSession> &state) {
	state->minimized = false;
	RemoveBgTaskPill(u"spam_bots"_q);

	controller->show(Box([=](not_null<Ui::GenericBox*> box) {
		box->setWidth(style::ConvertScale(600));
		box->setMaxHeight(style::ConvertScale(700));
		box->setTitle(Tr::Value(
			QString::fromUtf8("Спам-боты и удалённые аккаунты"),
			u"Spam Bots & Deleted Accounts"_q));

		const auto session = &controller->session();
		const auto weakController = base::make_weak(controller);
		const auto weakBox = QPointer<Ui::GenericBox>(box.get());

		struct ViewState {
			std::vector<std::pair<quint64, QString>> lastRendered;
			int lastRenderedBotsCount = -1;
			QString lastRenderedQuery;
			int lastRenderedPeriod = -1;
			bool lastRenderedScanning = true;
			bool hasRendered = false;
			bool deleteButtonsApplied = false;
			base::unique_qptr<Ui::PopupMenu> contextMenu;
		};
		const auto view = box->lifetime().make_state<ViewState>();
		const auto deleteProgressText = box->lifetime().make_state<rpl::variable<QString>>(QString());

		auto pinnedTop = object_ptr<Ui::VerticalLayout>(box);

		const auto periodRow = pinnedTop->add(
			object_ptr<Ui::RpWidget>(pinnedTop),
			style::margins(
				st::boxRowPadding.left(),
				4,
				st::boxRowPadding.right(),
				8));
		periodRow->resize(periodRow->width(), style::ConvertScale(36));
		periodRow->setCursor(state->deleting ? style::cur_default : style::cur_pointer);

		const auto periodRects = [](QSize sz) -> std::array<QRect, 3> {
			const auto gap = style::ConvertScale(8);
			const auto w = std::max(40, (sz.width() - gap * 2) / 3);
			return {
				QRect(0, 0, w, sz.height()),
				QRect(w + gap, 0, w, sz.height()),
				QRect((w + gap) * 2, 0, sz.width() - (w + gap) * 2, sz.height()),
			};
		};

		const auto statusLabel = pinnedTop->add(
			object_ptr<Ui::FlatLabel>(
				pinnedTop,
				Tr::Value(
					QString::fromUtf8("Сканирование диалогов..."),
					u"Scanning dialogs..."_q),
				st::boxDividerLabel),
			style::margins(
				st::boxRowPadding.left(),
				0,
				st::boxRowPadding.right(),
				6));
		const auto weakStatus = QPointer<Ui::FlatLabel>(statusLabel);

		const auto searchField = pinnedTop->add(
			object_ptr<Ui::InputField>(
				pinnedTop,
				st::defaultInputField,
				Tr::Value(
					QString::fromUtf8("Поиск среди найденных чатов..."),
					u"Search found chats..."_q),
				state->searchQuery),
			style::margins(
				st::boxRowPadding.left(),
				0,
				st::boxRowPadding.right(),
				8));
		if (state->deleting) {
			searchField->setEnabled(false);
		}
		box->setFocusCallback([=] {
			if (!state->deleting) {
				searchField->setFocusFast();
			}
		});

		const auto countLabel = pinnedTop->add(
			object_ptr<Ui::FlatLabel>(
				pinnedTop,
				QString(),
				st::boxDividerLabel),
			style::margins(
				st::boxRowPadding.left(),
				0,
				st::boxRowPadding.right(),
				8));
		const auto weakCount = QPointer<Ui::FlatLabel>(countLabel);

		Ui::AddDivider(pinnedTop);
		box->setPinnedToTopContent(std::move(pinnedTop));

		const auto listContainer = box->addRow(
			object_ptr<Ui::VerticalLayout>(box),
			QMargins());
		const auto weakList = QPointer<Ui::VerticalLayout>(listContainer);
		SubscribeUserpicRepaint(session, listContainer, box->lifetime());

		const auto applyDeletingUi = [=] {
			if (!state->deleting) {
				return;
			}
			*deleteProgressText = Tr::Get(
				QString::fromUtf8("Идёт удаление... (%1/%2)")
					.arg(state->deleteIdx)
					.arg(state->deleteQueue.size()),
				u"Deleting... (%1/%2)"_q
					.arg(state->deleteIdx)
					.arg(state->deleteQueue.size()));
			if (!view->deleteButtonsApplied) {
				view->deleteButtonsApplied = true;
				view->contextMenu = nullptr;
				searchField->setEnabled(false);
				periodRow->setCursor(style::cur_default);
				periodRow->update();
				if (const auto lc = weakList.data()) {
					lc->setAttribute(Qt::WA_TransparentForMouseEvents, true);
					RepaintChildWidgets(lc);
				}
				if (const auto b = weakBox.data()) {
					b->clearButtons();
					b->addLeftButton(
						Tr::Value(QString::fromUtf8("Свернуть"), u"Minimize"_q),
						[=] {
							state->minimized = true;
							b->closeBox();
						});
					const auto progressBtn = b->addButton(
						deleteProgressText->value(),
						nullptr);
					if (progressBtn) {
						progressBtn->setDisabled(true);
						progressBtn->setAttribute(Qt::WA_TransparentForMouseEvents, true);
						progressBtn->setCursor(style::cur_default);
					}
					b->getDelegate()->updateButtonsPositions();
				}
			}
		};

		const auto syncLeftButtons = std::make_shared<Fn<void(bool)>>();

		const auto updateStatus = [=] {
			const auto [bots, deleted] = state->collectMatching();
			const auto totalFound = int(bots.size() + deleted.size());
			int selectedCount = 0;
			for (const auto &[e, r] : bots) {
				Q_UNUSED(r);
				if (!state->uncheckedIds.contains(e->user->id.value)) {
					++selectedCount;
				}
			}
			for (const auto &[e, r] : deleted) {
				Q_UNUSED(r);
				if (!state->uncheckedIds.contains(e->user->id.value)) {
					++selectedCount;
				}
			}
			if (const auto lbl = weakCount.data()) {
				lbl->setText(Tr::Get(
					QString::fromUtf8("Выбрано для удаления: %1 из %2").arg(selectedCount).arg(totalFound),
					u"Selected to delete: %1 of %2"_q.arg(selectedCount).arg(totalFound)));
			}
			if (const auto sl = weakStatus.data()) {
				if (state->scanningDialogs) {
					sl->setText(Tr::Get(
						QString::fromUtf8("Сканирование диалогов... Найдено кандидатов: %1").arg(state->allEntries.size()),
						u"Scanning dialogs... Candidates found: %1"_q.arg(state->allEntries.size())));
				} else if (state->scanningHistory) {
					sl->setText(Tr::Get(
						QString::fromUtf8("Проверка переписок: %1 из %2 | Подходящих: %3")
							.arg(state->historyCheckIdx)
							.arg(state->allEntries.size())
							.arg(totalFound),
						u"Checking histories: %1 of %2 | Matched: %3"_q
							.arg(state->historyCheckIdx)
							.arg(state->allEntries.size())
							.arg(totalFound)));
				} else if (state->stoppedByUser) {
					sl->setText(Tr::Get(
						QString::fromUtf8("Поиск остановлен. Ботов: %1, удалённых аккаунтов: %2")
							.arg(bots.size())
							.arg(deleted.size()),
						u"Search stopped. Bots: %1, deleted accounts: %2"_q
							.arg(bots.size())
							.arg(deleted.size())));
				} else {
					sl->setText(Tr::Get(
						QString::fromUtf8("Готово. Ботов: %1, удалённых аккаунтов: %2")
							.arg(bots.size())
							.arg(deleted.size()),
						u"Done. Bots: %1, deleted accounts: %2"_q
							.arg(bots.size())
							.arg(deleted.size())));
				}
			}
			if (*syncLeftButtons && !state->deleting) {
				(*syncLeftButtons)(state->scanningDialogs || state->scanningHistory);
			}
			applyDeletingUi();
		};

		deleteProgressText->changes() | rpl::on_next([=](const QString &) {
			if (const auto b = weakBox.data()) {
				b->getDelegate()->updateButtonsPositions();
			}
		}, box->lifetime());

		const auto rebuildList = std::make_shared<Fn<void()>>();
		*rebuildList = [=] {
			const auto container = weakList.data();
			if (!container) {
				return;
			}
			const auto [bots, deleted] = state->collectMatching();
			state->searchQuery = searchField->getLastText();
			const auto query = state->searchQuery.trimmed().toLower();
			updateStatus();

			const auto filterItems = [&](const std::vector<std::pair<const SpamBotDialogEntry*, QString>> &items) {
				std::vector<std::pair<const SpamBotDialogEntry*, QString>> filtered;
				filtered.reserve(items.size());
				for (const auto &[entry, reason] : items) {
					const auto name = entry->user->isInaccessible()
						? Tr::Get(QString::fromUtf8("Удалённый аккаунт"), u"Deleted Account"_q)
						: entry->user->rawName().trimmed();
					const auto uname = entry->user->rawUsername().trimmed();
					if (!query.isEmpty()) {
						bool msgMatch = false;
						for (const auto &line : entry->lastThreeMessages) {
							if (line.toLower().contains(query)) {
								msgMatch = true;
								break;
							}
						}
						if (!name.toLower().contains(query)
							&& !uname.toLower().contains(query)
							&& !msgMatch) {
							continue;
						}
					}
					filtered.push_back({ entry, reason });
				}
				return filtered;
			};

			const auto filteredBots = filterItems(bots);
			const auto filteredDeleted = filterItems(deleted);

			std::vector<std::pair<quint64, QString>> signature;
			signature.reserve(filteredBots.size() + filteredDeleted.size());
			for (const auto &[entry, reason] : filteredBots) {
				signature.push_back({ entry->user->id.value, reason });
			}
			for (const auto &[entry, reason] : filteredDeleted) {
				signature.push_back({ entry->user->id.value, reason });
			}

			const auto scanningNow = state->scanningDialogs || state->scanningHistory;
			const auto totalShownNow = int(filteredBots.size() + filteredDeleted.size());
			if (view->hasRendered
				&& signature == view->lastRendered
				&& int(filteredBots.size()) == view->lastRenderedBotsCount
				&& query == view->lastRenderedQuery
				&& state->periodMonths == view->lastRenderedPeriod
				&& (totalShownNow > 0 || scanningNow == view->lastRenderedScanning)) {
				return;
			}

			const auto sameFilter = view->hasRendered
				&& (query == view->lastRenderedQuery)
				&& (state->periodMonths == view->lastRenderedPeriod);
			const auto b = weakBox.data();
			const auto savedScroll = (sameFilter && b) ? b->scrollTop() : 0;

			view->hasRendered = true;
			view->lastRendered = std::move(signature);
			view->lastRenderedBotsCount = int(filteredBots.size());
			view->lastRenderedQuery = query;
			view->lastRenderedPeriod = state->periodMonths;
			view->lastRenderedScanning = scanningNow;

			container->setUpdatesEnabled(false);
			container->clear();

			struct RowState {
				bool hovered = false;
			};

			const auto addCategory = [&](
					const QString &sectionTitle,
					const std::vector<std::pair<const SpamBotDialogEntry*, QString>> &filtered) {
				if (filtered.empty()) {
					return;
				}
				Ui::AddSubsectionTitle(
					container,
					rpl::single(u"%1 (%2)"_q.arg(sectionTitle).arg(filtered.size())));

				for (const auto &[entry, reason] : filtered) {
					const auto user = entry->user;
					const auto pidVal = user->id.value;
					const auto titleText = user->isInaccessible()
						? Tr::Get(QString::fromUtf8("Удалённый аккаунт"), u"Deleted Account"_q)
						: user->rawName().trimmed();
					const auto uname = user->rawUsername().trimmed();
					const auto reasonCopy = reason;
					const auto msgsCopy = entry->lastThreeMessages;

					const auto msgLines = std::max(1, int(msgsCopy.size()));
					const auto lineH = st::normalFont->height + 2;
					const auto rowH = style::ConvertScale(46) + msgLines * lineH + style::ConvertScale(8);

					const auto row = container->add(
						object_ptr<Ui::RpWidget>(container),
						QMargins());
					row->resize(row->width(), rowH);
					row->setCursor(style::cur_pointer);

					const auto rs = row->lifetime().make_state<RowState>();

					base::install_event_filter(row, [=](not_null<QEvent*> e) {
						if (e->type() == QEvent::Enter) {
							if (!state->deleting) {
								rs->hovered = true;
								row->update();
							}
						} else if (e->type() == QEvent::Leave) {
							if (rs->hovered) {
								rs->hovered = false;
								row->update();
							}
						} else if (e->type() == QEvent::ContextMenu) {
							if (state->deleting) {
								return base::EventFilterResult::Cancel;
							}
							const auto ce = static_cast<QContextMenuEvent*>(e.get());
							view->contextMenu = base::make_unique_q<Ui::PopupMenu>(
								row,
								st::popupMenuWithIcons);
							view->contextMenu->addAction(
								Tr::Get(QString::fromUtf8("Открыть чат"), u"Open chat"_q),
								[=] {
									crl::on_main(weakController, [=] {
										if (const auto strong = weakController.get()) {
											OpenPostInSeparateWindow(strong, user, MsgId(0));
										}
									});
								},
								&st::menuIconNewWindow);
							view->contextMenu->popup(ce->globalPos());
							return base::EventFilterResult::Cancel;
						} else if (e->type() == QEvent::MouseButtonRelease) {
							const auto me = static_cast<QMouseEvent*>(e.get());
							if (me->button() == Qt::LeftButton && !state->deleting) {
								if (me->modifiers().testFlag(Qt::ControlModifier)) {
									crl::on_main(weakController, [=] {
										if (const auto strong = weakController.get()) {
											OpenPostInSeparateWindow(strong, user, MsgId(0));
										}
									});
									return base::EventFilterResult::Cancel;
								}
								if (state->uncheckedIds.contains(pidVal)) {
									state->uncheckedIds.remove(pidVal);
								} else {
									state->uncheckedIds.insert(pidVal);
								}
								updateStatus();
								row->update();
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
						if (state->deleting) {
							p.setOpacity(0.55);
						} else if (rs->hovered) {
							p.fillRect(0, 0, w, h, st::windowBgOver);
						}
						const auto padL = st::boxRowPadding.left();
						const auto padR = st::boxRowPadding.right();
						const auto avSize = style::ConvertScale(38);
						const auto topPad = style::ConvertScale(8);
						auto it = state->userpics.find(pidVal);
						if (it == state->userpics.end()) {
							it = state->userpics.insert(pidVal, user->createUserpicView());
						}
						user->paintUserpic(p, it.value(), padL, topPad, avSize);

						const auto checkSize = style::ConvertScale(22);
						const auto textLeft = padL + avSize + style::ConvertScale(12);
						const auto textRight = w - padR - checkSize - style::ConvertScale(12);
						const auto textW = std::max(40, textRight - textLeft);

						const auto f1 = st::semiboldFont;
						const auto f2 = st::normalFont;
						auto headerText = titleText;
						if (!uname.isEmpty()) {
							headerText += u" @"_q + uname;
						}
						p.setFont(f1);
						p.setPen(st::windowFg);
						p.drawText(textLeft, topPad + f1->ascent, f1->elided(headerText, textW));

						p.setFont(f2);
						p.setPen(st::windowActiveTextFg);
						p.drawText(textLeft, topPad + f1->height + 2 + f2->ascent, f2->elided(reasonCopy, textW));

						int msgY = topPad + f1->height + f2->height + style::ConvertScale(7);
						p.setFont(f2);
						p.setPen(st::windowSubTextFg);
						if (msgsCopy.empty()) {
							p.drawText(
								textLeft,
								msgY + f2->ascent,
								f2->elided(Tr::Get(QString::fromUtf8("Нет сообщений"), u"No messages"_q), textW));
						} else {
							for (const auto &line : msgsCopy) {
								p.drawText(textLeft, msgY + f2->ascent, f2->elided(line, textW));
								msgY += f2->height + 2;
							}
						}

						p.fillRect(textLeft, h - 1, std::max(0, w - padR - textLeft), 1, st::shadowFg);

						const auto checked = !state->uncheckedIds.contains(pidVal);
						const auto cx = w - padR - checkSize;
						const auto cy = topPad + (avSize - checkSize) / 2;
						const auto cRect = QRect(cx, cy, checkSize, checkSize);
						if (checked) {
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
			};

			addCategory(Tr::Get(QString::fromUtf8("Боты"), u"Bots"_q), filteredBots);
			if (!filteredBots.empty() && !filteredDeleted.empty()) {
				Ui::AddSkip(container, 4);
				Ui::AddDivider(container);
				Ui::AddSkip(container, 4);
			}
			addCategory(Tr::Get(QString::fromUtf8("Удалённые аккаунты"), u"Deleted Accounts"_q), filteredDeleted);

			if (totalShownNow == 0) {
				container->add(
					object_ptr<Ui::FlatLabel>(
						container,
						scanningNow
							? Tr::Value(
								QString::fromUtf8("Идёт сканирование диалогов..."),
								u"Scanning dialogs..."_q)
							: Tr::Value(
								QString::fromUtf8("За этот период подходящих спам-ботов и удалённых аккаунтов не найдено."),
								u"No matching spam bots or deleted accounts found for this period."_q),
						st::boxDividerLabel),
					style::margins(
						st::boxRowPadding.left(),
						16,
						st::boxRowPadding.right(),
						16));
			}
			if (b) {
				container->resizeToWidth(b->width());
				b->scrollToY(savedScroll);
			}
			container->setUpdatesEnabled(true);
			if (state->deleting) {
				container->setAttribute(Qt::WA_TransparentForMouseEvents, true);
			}
		};

		base::install_event_filter(periodRow, [=](not_null<QEvent*> e) {
			if (e->type() == QEvent::MouseButtonRelease) {
				const auto me = static_cast<QMouseEvent*>(e.get());
				if (me->button() == Qt::LeftButton && !state->deleting) {
					const auto rects = periodRects(periodRow->size());
					constexpr int kPeriods[3] = { 1, 3, 12 };
					for (int i = 0; i < 3; ++i) {
						if (rects[i].contains(me->pos())) {
							if (state->periodMonths != kPeriods[i]) {
								state->periodMonths = kPeriods[i];
								periodRow->update();
								(*rebuildList)();
							}
							return base::EventFilterResult::Cancel;
						}
					}
				}
			}
			return base::EventFilterResult::Continue;
		});

		periodRow->paintRequest() | rpl::on_next([=] {
			auto p = QPainter(periodRow);
			auto hq = PainterHighQualityEnabler(p);
			if (state->deleting) {
				p.setOpacity(0.5);
			}
			const auto rects = periodRects(periodRow->size());
			constexpr int kPeriods[3] = { 1, 3, 12 };
			for (int i = 0; i < 3; ++i) {
				const auto active = (state->periodMonths == kPeriods[i]);
				QPainterPath path;
				path.addRoundedRect(rects[i], 8, 8);
				p.fillPath(path, active ? st::windowBgActive : st::windowBgOver);
				p.setFont(active ? st::semiboldFont : st::normalFont);
				p.setPen(active ? st::activeButtonFg : st::windowFg);
				const auto label = (kPeriods[i] == 1)
					? Tr::Get(QString::fromUtf8("1 месяц"), u"1 month"_q)
					: (kPeriods[i] == 3)
					? Tr::Get(QString::fromUtf8("3 месяца"), u"3 months"_q)
					: Tr::Get(QString::fromUtf8("12 месяцев"), u"12 months"_q);
				p.drawText(rects[i], Qt::AlignCenter, label);
			}
		}, periodRow->lifetime());

		searchField->changes() | rpl::on_next([=] {
			(*rebuildList)();
		}, box->lifetime());

		*syncLeftButtons = AddStopAndMinimizeLeftButtons(
			box,
			[=] {
				state->stopScanByUser();
			},
			[=] {
				state->minimized = true;
				box->closeBox();
			},
			(state->scanningDialogs || state->scanningHistory) && !state->deleting);

		box->addButton(
			Tr::Value(QString::fromUtf8("Удалить выбранные"), u"Delete selected"_q),
			[=] {
				if (state->deleting) {
					return;
				}
				const auto [bots, deleted] = state->collectMatching();
				std::vector<not_null<UserData*>> toDelete;
				for (const auto &[e, r] : bots) {
					Q_UNUSED(r);
					if (!state->uncheckedIds.contains(e->user->id.value)) {
						toDelete.push_back(e->user);
					}
				}
				for (const auto &[e, r] : deleted) {
					Q_UNUSED(r);
					if (!state->uncheckedIds.contains(e->user->id.value)) {
						toDelete.push_back(e->user);
					}
				}
				if (toDelete.empty()) {
					controller->showToast(Tr::Get(
						QString::fromUtf8("Не выбрано ни одной переписки"),
						u"No chats selected"_q));
					return;
				}
				state->startDelete(std::move(toDelete));
				applyDeletingUi();
			});

		state->onStatusChanged = crl::guard(box, [=] {
			updateStatus();
		});
		state->onListChanged = crl::guard(box, [=] {
			(*rebuildList)();
		});
		state->onDeleteFinished = crl::guard(box, [=] {
			if (const auto b = weakBox.data()) {
				b->closeBox();
			}
		});

		box->lifetime().add([=] {
			state->onStatusChanged = nullptr;
			state->onListChanged = nullptr;
			state->onDeleteFinished = nullptr;
			view->contextMenu = nullptr;
			if (ActiveSpamBots().session == state
				&& !state->cancelled
				&& !state->finishedAction) {
				state->minimized = true;
				crl::on_main(state->session, [=] {
					if (ActiveSpamBots().session == state && state->minimized) {
						SyncSpamBotsFloatingPill(state);
					}
				});
			}
		});

		updateStatus();
		(*rebuildList)();
	}));
}

void ShowSpamBotsAndDeletedBox(not_null<Window::SessionController*> controller) {
	if (const auto existing = ActiveSpamBots().session) {
		if (!existing->cancelled && !existing->finishedAction) {
			if (existing->accountId != controller->session().userId().bare) {
				ShowWrongAccountToast(controller, existing->accountName);
				return;
			}
			OpenSpamBotsAndDeletedBox(controller, existing);
			return;
		}
		ActiveSpamBots().session.reset();
	}
	const auto state = std::make_shared<SpamBotsSession>(&controller->session());
	ActiveSpamBots().session = state;
	const auto weak = std::weak_ptr<SpamBotsSession>(state);
	controller->session().lifetime().add([weak] {
		if (const auto s = weak.lock()) {
			s->stopAll();
			if (ActiveSpamBots().session == s) {
				RemoveBgTaskPill(u"spam_bots"_q);
				ActiveSpamBots().session.reset();
			}
		}
	});
	state->startScan();
	OpenSpamBotsAndDeletedBox(controller, state);
}

struct EmptyChatEntry {
	not_null<UserData*> user;
	int64 lastMsgDate = 0;
	int regularMsgCount = 0;
	bool historyChecked = false;
	bool matches = false;
	std::vector<QString> messages;
};

struct EmptyChatsSession;
void SyncEmptyChatsFloatingPill(const std::shared_ptr<EmptyChatsSession> &state);
void OpenEmptyChatsBox(
	not_null<Window::SessionController*> controller,
	const std::shared_ptr<EmptyChatsSession> &state);

struct ActiveEmptyChatsHolder {
	std::shared_ptr<EmptyChatsSession> session;
};

ActiveEmptyChatsHolder &ActiveEmptyChats();

struct EmptyChatsSession : std::enable_shared_from_this<EmptyChatsSession> {
	explicit EmptyChatsSession(not_null<Main::Session*> s)
	: session(s)
	, accountId(s->userId().bare)
	, accountName(s->user()->rawName().trimmed())
	, api(&s->mtp()) {
	}

	not_null<Main::Session*> session;
	uint64 accountId = 0;
	QString accountName;
	MTP::Sender api;
	mtpRequestId activeReqId = 0;
	int maxMessagesFilter = 3;
	int folderId = 0;
	int32 offsetDate = 0;
	MsgId offsetId = 0;
	PeerData *offsetPeer = nullptr;
	bool scanningDialogs = true;
	bool scanningHistory = false;
	bool stoppedByUser = false;
	bool deleting = false;
	bool deleteRevoke = false;
	bool cancelled = false;
	bool minimized = false;
	bool finishedAction = false;
	std::vector<EmptyChatEntry> allEntries;
	QSet<quint64> seenIds;
	QSet<quint64> uncheckedIds;
	QHash<quint64, Ui::PeerUserpicView> userpics;
	int historyCheckIdx = 0;
	base::Timer nextTimer;
	std::vector<not_null<UserData*>> deleteQueue;
	int deleteIdx = 0;
	int deleteDoneCount = 0;
	base::Timer deleteTimer;
	Fn<void()> onStatusChanged;
	Fn<void()> onListChanged;
	Fn<void()> onDeleteFinished;

	[[nodiscard]] std::vector<const EmptyChatEntry*> collectMatching() const {
		std::vector<const EmptyChatEntry*> matched;
		for (const auto &e : allEntries) {
			if (e.historyChecked && e.matches && (e.regularMsgCount <= maxMessagesFilter)) {
				matched.push_back(&e);
			}
		}
		std::sort(matched.begin(), matched.end(), [](const EmptyChatEntry *a, const EmptyChatEntry *b) {
			if (a->regularMsgCount != b->regularMsgCount) {
				return a->regularMsgCount < b->regularMsgCount;
			}
			if (a->lastMsgDate != b->lastMsgDate) {
				return a->lastMsgDate < b->lastMsgDate;
			}
			return QString::localeAwareCompare(
				a->user->rawName().toLower(),
				b->user->rawName().toLower()) < 0;
		});
		return matched;
	}

	void notifyUi(bool rebuild) {
		if (onStatusChanged) {
			onStatusChanged();
		}
		if (rebuild && onListChanged) {
			onListChanged();
		}
		if (minimized) {
			SyncEmptyChatsFloatingPill(shared_from_this());
		}
	}

	void stopScanByUser() {
		if (!scanningDialogs && !scanningHistory) {
			return;
		}
		stoppedByUser = true;
		scanningDialogs = false;
		scanningHistory = false;
		nextTimer.cancel();
		if (activeReqId) {
			api.request(std::exchange(activeReqId, 0)).cancel();
		}
		notifyUi(true);
	}

	void stopAll() {
		cancelled = true;
		scanningDialogs = false;
		scanningHistory = false;
		deleting = false;
		nextTimer.cancel();
		nextTimer.setCallback(nullptr);
		deleteTimer.cancel();
		deleteTimer.setCallback(nullptr);
		if (activeReqId) {
			api.request(std::exchange(activeReqId, 0)).cancel();
		}
		onStatusChanged = nullptr;
		onListChanged = nullptr;
		onDeleteFinished = nullptr;
	}

	void startScan() {
		const auto weak = weak_from_this();
		nextTimer.setCallback([weak] {
			if (const auto self = weak.lock()) {
				if (self->scanningDialogs) {
					self->stepDialogs();
				} else if (self->scanningHistory) {
					self->stepHistory();
				}
			}
		});
		stepDialogs();
	}

	void stepHistory() {
		if (cancelled || !scanningHistory) {
			return;
		}
		while (historyCheckIdx < int(allEntries.size())
			&& allEntries[historyCheckIdx].historyChecked) {
			++historyCheckIdx;
		}
		if (historyCheckIdx >= int(allEntries.size())) {
			scanningHistory = false;
			notifyUi(true);
			return;
		}
		const auto idx = historyCheckIdx;
		const auto user = allEntries[idx].user;
		constexpr auto kEmptyCheckLimit = 20;
		const auto weak = weak_from_this();
		activeReqId = api.request(MTPmessages_GetHistory(
			user->input(),
			MTP_int(0),
			MTP_int(0),
			MTP_int(0),
			MTP_int(kEmptyCheckLimit),
			MTP_int(0),
			MTP_int(0),
			MTP_long(0)
		)).done([weak, idx](const MTPmessages_Messages &result) {
			const auto self = weak.lock();
			if (!self) {
				return;
			}
			self->activeReqId = 0;
			if (self->cancelled) {
				return;
			}
			const QVector<MTPMessage> *messages = nullptr;
			bool isSlice = false;
			int sliceCount = 0;
			switch (result.type()) {
			case mtpc_messages_messages:
				messages = &result.c_messages_messages().vmessages().v;
				break;
			case mtpc_messages_messagesSlice:
				messages = &result.c_messages_messagesSlice().vmessages().v;
				isSlice = true;
				sliceCount = result.c_messages_messagesSlice().vcount().v;
				break;
			case mtpc_messages_channelMessages:
				messages = &result.c_messages_channelMessages().vmessages().v;
				break;
			case mtpc_messages_messagesNotModified:
				break;
			}
			auto &entry = self->allEntries[idx];
			entry.historyChecked = true;
			entry.messages.clear();
			int regularCount = 0;
			if (messages) {
				for (const auto &m : *messages) {
					if (m.type() == mtpc_message) {
						const auto &d = m.c_message();
						const auto dt = int64(d.vdate().v);
						if (entry.lastMsgDate <= 0 && dt > 0) {
							entry.lastMsgDate = dt;
						}
						++regularCount;
						if (int(entry.messages.size()) < 3) {
							entry.messages.push_back(FormatShortMtpMessageLine(d, false));
						}
					}
				}
				std::reverse(entry.messages.begin(), entry.messages.end());
			}
			const auto hasMore = isSlice
				&& messages
				&& (int(messages->size()) >= kEmptyCheckLimit)
				&& (sliceCount > int(messages->size()));
			entry.regularMsgCount = regularCount;
			entry.matches = !hasMore && (regularCount <= 3);
			++self->historyCheckIdx;
			self->notifyUi(entry.matches);
			if (!self->cancelled) {
				self->nextTimer.callOnce(kRequestDelayMs);
			}
		}).fail([weak, idx](const MTP::Error &error) {
			const auto self = weak.lock();
			if (!self) {
				return;
			}
			self->activeReqId = 0;
			if (self->cancelled) {
				return;
			}
			const auto errType = error.type();
			if (errType.startsWith(u"FLOOD_WAIT_"_q)) {
				const auto waitSec = std::clamp(errType.mid(11).toInt(), 2, 60);
				self->nextTimer.callOnce(waitSec * 1000 + 300);
				return;
			}
			self->allEntries[idx].historyChecked = true;
			self->allEntries[idx].matches = false;
			++self->historyCheckIdx;
			self->notifyUi(false);
			if (!self->cancelled) {
				self->nextTimer.callOnce(kRequestDelayMs);
			}
		}).send();
	}

	void stepDialogs() {
		if (cancelled || !scanningDialogs) {
			return;
		}
		const auto weak = weak_from_this();
		const auto flags = MTPmessages_GetDialogs::Flag::f_folder_id;
		activeReqId = api.request(MTPmessages_GetDialogs(
			MTP_flags(flags),
			MTP_int(folderId),
			MTP_int(offsetDate),
			MTP_int(int(std::clamp(offsetId.bare, int64(0), int64(0x3FFFFFFF)))),
			offsetPeer ? offsetPeer->input() : MTP_inputPeerEmpty(),
			MTP_int(kDialogsPageLimit),
			MTP_long(0)
		)).done([weak](const MTPmessages_Dialogs &result) {
			const auto self = weak.lock();
			if (!self) {
				return;
			}
			self->activeReqId = 0;
			if (self->cancelled) {
				return;
			}
			const QVector<MTPDialog> *dialogs = nullptr;
			const QVector<MTPMessage> *messages = nullptr;
			bool folderDone = false;

			result.match([&](const MTPDmessages_dialogsNotModified &) {
				folderDone = true;
			}, [&](const MTPDmessages_dialogs &data) {
				self->session->data().processUsers(data.vusers());
				self->session->data().processChats(data.vchats());
				dialogs = &data.vdialogs().v;
				messages = &data.vmessages().v;
				folderDone = true;
			}, [&](const MTPDmessages_dialogsSlice &data) {
				self->session->data().processUsers(data.vusers());
				self->session->data().processChats(data.vchats());
				dialogs = &data.vdialogs().v;
				messages = &data.vmessages().v;
			});

			if (dialogs && !dialogs->isEmpty()) {
				QHash<quint64, QHash<int64, int32>> msgDates;
				if (messages) {
					for (const auto &m : *messages) {
						m.match([&](const MTPDmessage &d) {
							const auto pid = peerFromMTP(d.vpeer_id()).value;
							msgDates[pid][d.vid().v] = d.vdate().v;
						}, [&](const MTPDmessageService &d) {
							const auto pid = peerFromMTP(d.vpeer_id()).value;
							msgDates[pid][d.vid().v] = d.vdate().v;
						}, [&](const MTPDmessageEmpty &) {
						});
					}
				}

				int32 lastDate = self->offsetDate;
				MsgId lastId = self->offsetId;
				PeerData *lastPeer = self->offsetPeer;

				for (const auto &dlg : *dialogs) {
					if (dlg.type() == mtpc_dialog) {
						const auto &d = dlg.c_dialog();
						const auto pid = peerFromMTP(d.vpeer());
						if (const auto peer = self->session->data().peerLoaded(pid)) {
							const auto topMsg = MsgId(d.vtop_message().v);
							const auto dDate = msgDates.value(pid.value).value(topMsg.bare, 0);
							if (dDate > 0) {
								lastDate = dDate;
								lastId = topMsg;
								lastPeer = peer;
							}
							if (const auto user = peer->asUser()) {
								if (!user->isSelf()
									&& !user->isServiceUser()
									&& !user->isBot()
									&& !user->isInaccessible()
									&& !self->seenIds.contains(pid.value)) {
									self->seenIds.insert(pid.value);
									self->allEntries.push_back(EmptyChatEntry{
										.user = user,
										.lastMsgDate = int64(dDate),
									});
								}
							}
						}
					}
				}

				if (int(dialogs->size()) < kDialogsPageLimit
					|| (lastDate == self->offsetDate && lastId == self->offsetId && lastPeer == self->offsetPeer)) {
					folderDone = true;
				} else {
					self->offsetDate = lastDate;
					self->offsetId = lastId;
					self->offsetPeer = lastPeer;
				}
			} else {
				folderDone = true;
			}

			if (folderDone) {
				if (self->folderId == 0) {
					self->folderId = 1;
					self->offsetDate = 0;
					self->offsetId = 0;
					self->offsetPeer = nullptr;
				} else {
					self->scanningDialogs = false;
					self->scanningHistory = true;
					self->historyCheckIdx = 0;
				}
			}

			self->notifyUi(false);
			if (!self->cancelled) {
				self->nextTimer.callOnce(kRequestDelayMs);
			}
		}).fail([weak](const MTP::Error &error) {
			const auto self = weak.lock();
			if (!self) {
				return;
			}
			self->activeReqId = 0;
			if (self->cancelled) {
				return;
			}
			const auto errType = error.type();
			if (errType.startsWith(u"FLOOD_WAIT_"_q)) {
				bool ok = false;
				const auto waitSec = errType.mid(11).toInt(&ok);
				if (ok && waitSec > 0 && waitSec <= 60) {
					self->nextTimer.callOnce((waitSec + 1) * 1000);
					return;
				}
			}
			if (self->folderId == 0) {
				self->folderId = 1;
				self->offsetDate = 0;
				self->offsetId = 0;
				self->offsetPeer = nullptr;
				self->nextTimer.callOnce(kRequestDelayMs);
			} else {
				self->scanningDialogs = false;
				self->scanningHistory = true;
				self->historyCheckIdx = 0;
				self->notifyUi(false);
				self->nextTimer.callOnce(kRequestDelayMs);
			}
		}).send();
	}

	void startDelete(std::vector<not_null<UserData*>> toDelete, bool revoke) {
		if (deleting || toDelete.empty()) {
			return;
		}
		scanningDialogs = false;
		scanningHistory = false;
		nextTimer.cancel();
		if (activeReqId) {
			api.request(std::exchange(activeReqId, 0)).cancel();
		}
		deleting = true;
		deleteRevoke = revoke;
		deleteQueue = std::move(toDelete);
		deleteIdx = 0;
		deleteDoneCount = 0;
		const auto weak = weak_from_this();
		deleteTimer.setCallback([weak] {
			if (const auto self = weak.lock()) {
				self->stepDelete();
			}
		});
		stepDelete();
	}

	void stepDelete() {
		if (cancelled || !deleting) {
			return;
		}
		if (deleteIdx >= int(deleteQueue.size())) {
			deleteTimer.cancel();
			deleteTimer.setCallback(nullptr);
			deleting = false;
			finishedAction = true;
			minimized = false;
			RemoveBgTaskPill(u"empty_chats"_q);
			if (const auto ctrl = ResolveActiveSessionController()) {
				if (ctrl->session().userId().bare == accountId) {
					ctrl->showToast(deleteRevoke
						? Tr::Get(
							QString::fromUtf8("Удалено переписок у обоих: %1").arg(deleteDoneCount),
							u"Deleted %1 chats for both"_q.arg(deleteDoneCount))
						: Tr::Get(
							QString::fromUtf8("Удалено переписок: %1").arg(deleteDoneCount),
							u"Deleted %1 chats"_q.arg(deleteDoneCount)));
				}
			}
			const auto cb = std::exchange(onDeleteFinished, nullptr);
			if (ActiveEmptyChats().session.get() == this) {
				ActiveEmptyChats().session.reset();
			}
			if (cb) {
				cb();
			}
			return;
		}
		const auto user = deleteQueue[deleteIdx];
		++deleteIdx;
		notifyUi(false);
		session->api().deleteConversation(user, deleteRevoke);
		++deleteDoneCount;
		deleteTimer.callOnce(220);
	}
};

ActiveEmptyChatsHolder &ActiveEmptyChats() {
	static ActiveEmptyChatsHolder holder;
	static bool quitHooked = false;
	if (!quitHooked) {
		quitHooked = true;
		if (const auto app = QCoreApplication::instance()) {
			QObject::connect(app, &QCoreApplication::aboutToQuit, [] {
				RemoveBgTaskPill(u"empty_chats"_q);
				if (ActiveEmptyChats().session) {
					ActiveEmptyChats().session->stopAll();
					ActiveEmptyChats().session.reset();
				}
			});
		}
	}
	return holder;
}

void SyncEmptyChatsFloatingPill(const std::shared_ptr<EmptyChatsSession> &state) {
	if (!state || !state->minimized || state->cancelled || state->finishedAction) {
		RemoveBgTaskPill(u"empty_chats"_q);
		return;
	}
	const auto totalFound = int(state->collectMatching().size());
	const auto isRunning = state->scanningDialogs || state->scanningHistory || state->deleting;
	QString subtitle;
	if (state->deleting) {
		subtitle = Tr::Get(
			QString::fromUtf8("Удалено: %1/%2...").arg(state->deleteIdx).arg(state->deleteQueue.size()),
			u"Deleted: %1/%2..."_q.arg(state->deleteIdx).arg(state->deleteQueue.size()));
	} else if (state->scanningDialogs) {
		subtitle = Tr::Get(
			QString::fromUtf8("Чатов: %1...").arg(state->allEntries.size()),
			u"Chats: %1..."_q.arg(state->allEntries.size()));
	} else if (state->scanningHistory) {
		subtitle = Tr::Get(
			QString::fromUtf8("Проверка: %1/%2...").arg(state->historyCheckIdx).arg(state->allEntries.size()),
			u"Checking: %1/%2..."_q.arg(state->historyCheckIdx).arg(state->allEntries.size()));
	} else {
		subtitle = Tr::Get(
			QString::fromUtf8("Найдено: %1").arg(totalFound),
			u"Found: %1"_q.arg(totalFound));
	}
	const auto weak = std::weak_ptr<EmptyChatsSession>(state);
	UpsertBgTaskPill({
		.key = u"empty_chats"_q,
		.accountId = state->accountId,
		.accountName = state->accountName,
		.title = state->deleting
			? Tr::Get(QString::fromUtf8("Удаление чатов"), u"Deleting chats"_q)
			: Tr::Get(QString::fromUtf8("Пустые переписки"), u"Empty chats"_q),
		.subtitle = subtitle,
		.icon = &st::menuIconClear,
		.running = isRunning,
		.hasMatches = (totalFound > 0),
		.onReopen = [weak](not_null<Window::SessionController*> ctrl) {
			if (const auto s = weak.lock()) {
				s->minimized = false;
				OpenEmptyChatsBox(ctrl, s);
			}
		},
		.onDismiss = [weak] {
			if (const auto s = weak.lock()) {
				s->minimized = false;
				s->stopAll();
				if (ActiveEmptyChats().session == s) {
					ActiveEmptyChats().session.reset();
				}
			}
		},
	});
}

void OpenEmptyChatsBox(
		not_null<Window::SessionController*> controller,
		const std::shared_ptr<EmptyChatsSession> &state) {
	state->minimized = false;
	RemoveBgTaskPill(u"empty_chats"_q);

	controller->show(Box([=](not_null<Ui::GenericBox*> box) {
		box->setWidth(style::ConvertScale(680));
		box->setMaxHeight(style::ConvertScale(700));
		box->setTitle(Tr::Value(
			QString::fromUtf8("Пустые переписки"),
			u"Empty Chats"_q));

		const auto session = &controller->session();
		const auto weakController = base::make_weak(controller);
		const auto weakBox = QPointer<Ui::GenericBox>(box.get());

		struct ViewState {
			std::vector<std::pair<quint64, int>> lastRendered;
			int lastRenderedFilter = -1;
			bool lastRenderedScanning = true;
			bool hasRendered = false;
			bool deleteButtonsApplied = false;
			base::unique_qptr<Ui::PopupMenu> contextMenu;
		};
		const auto view = box->lifetime().make_state<ViewState>();
		const auto deleteProgressText = box->lifetime().make_state<rpl::variable<QString>>(QString());

		auto pinnedTop = object_ptr<Ui::VerticalLayout>(box);

		const auto filterRow = pinnedTop->add(
			object_ptr<Ui::RpWidget>(pinnedTop),
			style::margins(
				st::boxRowPadding.left(),
				4,
				st::boxRowPadding.right(),
				8));
		filterRow->resize(filterRow->width(), style::ConvertScale(36));
		filterRow->setCursor(state->deleting ? style::cur_default : style::cur_pointer);

		const auto filterRects = [](QSize sz) -> std::array<QRect, 2> {
			const auto gap = style::ConvertScale(8);
			const auto w = std::max(40, (sz.width() - gap) / 2);
			return {
				QRect(0, 0, w, sz.height()),
				QRect(w + gap, 0, sz.width() - (w + gap), sz.height()),
			};
		};

		const auto statusLabel = pinnedTop->add(
			object_ptr<Ui::FlatLabel>(
				pinnedTop,
				Tr::Value(
					QString::fromUtf8("Сканирование диалогов..."),
					u"Scanning dialogs..."_q),
				st::boxDividerLabel),
			style::margins(
				st::boxRowPadding.left(),
				0,
				st::boxRowPadding.right(),
				6));
		const auto weakStatus = QPointer<Ui::FlatLabel>(statusLabel);

		const auto countLabel = pinnedTop->add(
			object_ptr<Ui::FlatLabel>(
				pinnedTop,
				QString(),
				st::boxDividerLabel),
			style::margins(
				st::boxRowPadding.left(),
				0,
				st::boxRowPadding.right(),
				8));
		const auto weakCount = QPointer<Ui::FlatLabel>(countLabel);

		Ui::AddDivider(pinnedTop);
		box->setPinnedToTopContent(std::move(pinnedTop));

		const auto listContainer = box->addRow(
			object_ptr<Ui::VerticalLayout>(box),
			QMargins());
		const auto weakList = QPointer<Ui::VerticalLayout>(listContainer);
		SubscribeUserpicRepaint(session, listContainer, box->lifetime());

		const auto formatCountReason = [](int count) -> QString {
			if (count <= 0) {
				return Tr::Get(
					QString::fromUtf8("Пустой чат (0 сообщений)"),
					u"Empty chat (0 messages)"_q);
			}
			if (count == 1) {
				return Tr::Get(
					QString::fromUtf8("1 сообщение"),
					u"1 message"_q);
			}
			return Tr::Get(
				QString::fromUtf8("%1 сообщения").arg(count),
				u"%1 messages"_q.arg(count));
		};

		const auto applyDeletingUi = [=] {
			if (!state->deleting) {
				return;
			}
			*deleteProgressText = Tr::Get(
				QString::fromUtf8("Идёт удаление... (%1/%2)")
					.arg(state->deleteIdx)
					.arg(state->deleteQueue.size()),
				u"Deleting... (%1/%2)"_q
					.arg(state->deleteIdx)
					.arg(state->deleteQueue.size()));
			if (!view->deleteButtonsApplied) {
				view->deleteButtonsApplied = true;
				view->contextMenu = nullptr;
				filterRow->setCursor(style::cur_default);
				filterRow->update();
				if (const auto lc = weakList.data()) {
					lc->setAttribute(Qt::WA_TransparentForMouseEvents, true);
					RepaintChildWidgets(lc);
				}
				if (const auto b = weakBox.data()) {
					b->clearButtons();
					b->addLeftButton(
						Tr::Value(QString::fromUtf8("Свернуть"), u"Minimize"_q),
						[=] {
							state->minimized = true;
							b->closeBox();
						});
					const auto progressBtn = b->addButton(
						deleteProgressText->value(),
						nullptr);
					if (progressBtn) {
						progressBtn->setDisabled(true);
						progressBtn->setAttribute(Qt::WA_TransparentForMouseEvents, true);
						progressBtn->setCursor(style::cur_default);
					}
					b->getDelegate()->updateButtonsPositions();
				}
			}
		};

		const auto syncLeftButtons = std::make_shared<Fn<void(bool)>>();

		const auto updateStatus = [=] {
			const auto matched = state->collectMatching();
			const auto totalFound = int(matched.size());
			int selectedCount = 0;
			for (const auto *e : matched) {
				if (!state->uncheckedIds.contains(e->user->id.value)) {
					++selectedCount;
				}
			}
			if (const auto lbl = weakCount.data()) {
				lbl->setText(Tr::Get(
					QString::fromUtf8("Выбрано для удаления: %1 из %2").arg(selectedCount).arg(totalFound),
					u"Selected to delete: %1 of %2"_q.arg(selectedCount).arg(totalFound)));
			}
			if (const auto sl = weakStatus.data()) {
				if (state->scanningDialogs) {
					sl->setText(Tr::Get(
						QString::fromUtf8("Сканирование диалогов... Найдено личных чатов: %1").arg(state->allEntries.size()),
						u"Scanning dialogs... Private chats found: %1"_q.arg(state->allEntries.size())));
				} else if (state->scanningHistory) {
					sl->setText(Tr::Get(
						QString::fromUtf8("Проверка переписок: %1 из %2 | Найдено: %3")
							.arg(state->historyCheckIdx)
							.arg(state->allEntries.size())
							.arg(totalFound),
						u"Checking histories: %1 of %2 | Found: %3"_q
							.arg(state->historyCheckIdx)
							.arg(state->allEntries.size())
							.arg(totalFound)));
				} else if (state->stoppedByUser) {
					sl->setText(Tr::Get(
						QString::fromUtf8("Поиск остановлен. Проверено чатов: %1, пустых переписок: %2")
							.arg(state->historyCheckIdx)
							.arg(totalFound),
						u"Search stopped. Chats checked: %1, empty chats: %2"_q
							.arg(state->historyCheckIdx)
							.arg(totalFound)));
				} else {
					sl->setText(Tr::Get(
						QString::fromUtf8("Готово. Проверено чатов: %1, пустых переписок: %2")
							.arg(state->allEntries.size())
							.arg(totalFound),
						u"Done. Chats checked: %1, empty chats: %2"_q
							.arg(state->allEntries.size())
							.arg(totalFound)));
				}
			}
			if (*syncLeftButtons && !state->deleting) {
				(*syncLeftButtons)(state->scanningDialogs || state->scanningHistory);
			}
			applyDeletingUi();
		};

		deleteProgressText->changes() | rpl::on_next([=](const QString &) {
			if (const auto b = weakBox.data()) {
				b->getDelegate()->updateButtonsPositions();
			}
		}, box->lifetime());

		const auto rebuildList = std::make_shared<Fn<void()>>();
		*rebuildList = [=] {
			const auto container = weakList.data();
			if (!container) {
				return;
			}
			const auto matched = state->collectMatching();
			updateStatus();

			std::vector<std::pair<quint64, int>> signature;
			signature.reserve(matched.size());
			for (const auto *e : matched) {
				signature.push_back({ e->user->id.value, e->regularMsgCount });
			}

			const auto scanningNow = state->scanningDialogs || state->scanningHistory;
			if (view->hasRendered
				&& signature == view->lastRendered
				&& state->maxMessagesFilter == view->lastRenderedFilter
				&& (!matched.empty() || scanningNow == view->lastRenderedScanning)) {
				return;
			}

			const auto sameFilter = view->hasRendered
				&& (state->maxMessagesFilter == view->lastRenderedFilter);
			const auto b = weakBox.data();
			const auto savedScroll = (sameFilter && b) ? b->scrollTop() : 0;

			view->hasRendered = true;
			view->lastRendered = std::move(signature);
			view->lastRenderedFilter = state->maxMessagesFilter;
			view->lastRenderedScanning = scanningNow;

			container->setUpdatesEnabled(false);
			container->clear();

			struct RowState {
				bool hovered = false;
			};

			for (const auto *entry : matched) {
				const auto user = entry->user;
				const auto pidVal = user->id.value;
				const auto titleText = user->rawName().trimmed();
				const auto uname = user->rawUsername().trimmed();
				const auto reasonCopy = formatCountReason(entry->regularMsgCount);
				const auto msgsCopy = entry->messages;

				const auto msgLines = std::max(1, int(msgsCopy.size()));
				const auto lineH = st::normalFont->height + 2;
				const auto rowH = style::ConvertScale(46) + msgLines * lineH + style::ConvertScale(8);

				const auto row = container->add(
					object_ptr<Ui::RpWidget>(container),
					QMargins());
				row->resize(row->width(), rowH);
				row->setCursor(style::cur_pointer);

				const auto rs = row->lifetime().make_state<RowState>();

				base::install_event_filter(row, [=](not_null<QEvent*> e) {
					if (e->type() == QEvent::Enter) {
						if (!state->deleting) {
							rs->hovered = true;
							row->update();
						}
					} else if (e->type() == QEvent::Leave) {
						if (rs->hovered) {
							rs->hovered = false;
							row->update();
						}
					} else if (e->type() == QEvent::ContextMenu) {
						if (state->deleting) {
							return base::EventFilterResult::Cancel;
						}
						const auto ce = static_cast<QContextMenuEvent*>(e.get());
						view->contextMenu = base::make_unique_q<Ui::PopupMenu>(
							row,
							st::popupMenuWithIcons);
						view->contextMenu->addAction(
							Tr::Get(QString::fromUtf8("Открыть чат"), u"Open chat"_q),
							[=] {
								crl::on_main(weakController, [=] {
									if (const auto strong = weakController.get()) {
										OpenPostInSeparateWindow(strong, user, MsgId(0));
									}
								});
							},
							&st::menuIconNewWindow);
						view->contextMenu->popup(ce->globalPos());
						return base::EventFilterResult::Cancel;
					} else if (e->type() == QEvent::MouseButtonRelease) {
						const auto me = static_cast<QMouseEvent*>(e.get());
						if (me->button() == Qt::LeftButton && !state->deleting) {
							if (me->modifiers().testFlag(Qt::ControlModifier)) {
								crl::on_main(weakController, [=] {
									if (const auto strong = weakController.get()) {
										OpenPostInSeparateWindow(strong, user, MsgId(0));
									}
								});
								return base::EventFilterResult::Cancel;
							}
							if (state->uncheckedIds.contains(pidVal)) {
								state->uncheckedIds.remove(pidVal);
							} else {
								state->uncheckedIds.insert(pidVal);
							}
							updateStatus();
							row->update();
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
					if (state->deleting) {
						p.setOpacity(0.55);
					} else if (rs->hovered) {
						p.fillRect(0, 0, w, h, st::windowBgOver);
					}
					const auto padL = st::boxRowPadding.left();
					const auto padR = st::boxRowPadding.right();
					const auto avSize = style::ConvertScale(38);
					const auto topPad = style::ConvertScale(8);
					auto it = state->userpics.find(pidVal);
					if (it == state->userpics.end()) {
						it = state->userpics.insert(pidVal, user->createUserpicView());
					}
					user->paintUserpic(p, it.value(), padL, topPad, avSize);

					const auto checkSize = style::ConvertScale(22);
					const auto textLeft = padL + avSize + style::ConvertScale(12);
					const auto textRight = w - padR - checkSize - style::ConvertScale(12);
					const auto textW = std::max(40, textRight - textLeft);

					const auto f1 = st::semiboldFont;
					const auto f2 = st::normalFont;
					auto headerText = titleText;
					if (!uname.isEmpty()) {
						headerText += u" @"_q + uname;
					}
					p.setFont(f1);
					p.setPen(st::windowFg);
					p.drawText(textLeft, topPad + f1->ascent, f1->elided(headerText, textW));

					p.setFont(f2);
					p.setPen(st::windowActiveTextFg);
					p.drawText(textLeft, topPad + f1->height + 2 + f2->ascent, f2->elided(reasonCopy, textW));

					int msgY = topPad + f1->height + f2->height + style::ConvertScale(7);
					p.setFont(f2);
					p.setPen(st::windowSubTextFg);
					if (msgsCopy.empty()) {
						p.drawText(
							textLeft,
							msgY + f2->ascent,
							f2->elided(Tr::Get(QString::fromUtf8("Нет сообщений"), u"No messages"_q), textW));
					} else {
						for (const auto &line : msgsCopy) {
							p.drawText(textLeft, msgY + f2->ascent, f2->elided(line, textW));
							msgY += f2->height + 2;
						}
					}

					p.fillRect(textLeft, h - 1, std::max(0, w - padR - textLeft), 1, st::shadowFg);

					const auto checked = !state->uncheckedIds.contains(pidVal);
					const auto cx = w - padR - checkSize;
					const auto cy = topPad + (avSize - checkSize) / 2;
					const auto cRect = QRect(cx, cy, checkSize, checkSize);
					if (checked) {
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

			if (matched.empty()) {
				container->add(
					object_ptr<Ui::FlatLabel>(
						container,
						scanningNow
							? Tr::Value(
								QString::fromUtf8("Идёт сканирование личных переписок..."),
								u"Scanning private chats..."_q)
							: (state->maxMessagesFilter == 0)
							? Tr::Value(
								QString::fromUtf8("Пустых переписок (0 сообщений) не найдено."),
								u"No empty chats (0 messages) found."_q)
							: Tr::Value(
								QString::fromUtf8("Пустых переписок (до 3 сообщений) не найдено."),
								u"No empty chats (up to 3 messages) found."_q),
						st::boxDividerLabel),
					style::margins(
						st::boxRowPadding.left(),
						16,
						st::boxRowPadding.right(),
						16));
			}
			if (b) {
				container->resizeToWidth(b->width());
				b->scrollToY(savedScroll);
			}
			container->setUpdatesEnabled(true);
			if (state->deleting) {
				container->setAttribute(Qt::WA_TransparentForMouseEvents, true);
			}
		};

		base::install_event_filter(filterRow, [=](not_null<QEvent*> e) {
			if (e->type() == QEvent::MouseButtonRelease) {
				const auto me = static_cast<QMouseEvent*>(e.get());
				if (me->button() == Qt::LeftButton && !state->deleting) {
					const auto rects = filterRects(filterRow->size());
					constexpr int kFilters[2] = { 0, 3 };
					for (int i = 0; i < 2; ++i) {
						if (rects[i].contains(me->pos())) {
							if (state->maxMessagesFilter != kFilters[i]) {
								state->maxMessagesFilter = kFilters[i];
								filterRow->update();
								(*rebuildList)();
							}
							return base::EventFilterResult::Cancel;
						}
					}
				}
			}
			return base::EventFilterResult::Continue;
		});

		filterRow->paintRequest() | rpl::on_next([=] {
			auto p = QPainter(filterRow);
			auto hq = PainterHighQualityEnabler(p);
			if (state->deleting) {
				p.setOpacity(0.5);
			}
			const auto rects = filterRects(filterRow->size());
			constexpr int kFilters[2] = { 0, 3 };
			for (int i = 0; i < 2; ++i) {
				const auto active = (state->maxMessagesFilter == kFilters[i]);
				QPainterPath path;
				path.addRoundedRect(rects[i], 8, 8);
				p.fillPath(path, active ? st::windowBgActive : st::windowBgOver);
				p.setFont(active ? st::semiboldFont : st::normalFont);
				p.setPen(active ? st::activeButtonFg : st::windowFg);
				const auto label = (kFilters[i] == 0)
					? Tr::Get(QString::fromUtf8("0 сообщений"), u"0 messages"_q)
					: Tr::Get(QString::fromUtf8("До 3 сообщений"), u"Up to 3 messages"_q);
				p.drawText(rects[i], Qt::AlignCenter, label);
			}
		}, filterRow->lifetime());

		const auto runDelete = [=](bool revoke) {
			if (state->deleting) {
				return;
			}
			const auto matched = state->collectMatching();
			std::vector<not_null<UserData*>> toDelete;
			for (const auto *e : matched) {
				if (!state->uncheckedIds.contains(e->user->id.value)) {
					toDelete.push_back(e->user);
				}
			}
			if (toDelete.empty()) {
				controller->showToast(Tr::Get(
					QString::fromUtf8("Не выбрано ни одной переписки"),
					u"No chats selected"_q));
				return;
			}
			state->startDelete(std::move(toDelete), revoke);
			applyDeletingUi();
		};

		*syncLeftButtons = AddStopAndMinimizeLeftButtons(
			box,
			[=] {
				state->stopScanByUser();
			},
			[=] {
				state->minimized = true;
				box->closeBox();
			},
			(state->scanningDialogs || state->scanningHistory) && !state->deleting);

		box->addButton(
			Tr::Value(QString::fromUtf8("Удалить выбранные"), u"Delete selected"_q),
			[=] {
				runDelete(false);
			});

		box->addButton(
			Tr::Value(QString::fromUtf8("Удалить у обоих"), u"Delete for both"_q),
			[=] {
				runDelete(true);
			},
			st::attentionBoxButton);

		state->onStatusChanged = crl::guard(box, [=] {
			updateStatus();
		});
		state->onListChanged = crl::guard(box, [=] {
			(*rebuildList)();
		});
		state->onDeleteFinished = crl::guard(box, [=] {
			if (const auto b = weakBox.data()) {
				b->closeBox();
			}
		});

		box->lifetime().add([=] {
			state->onStatusChanged = nullptr;
			state->onListChanged = nullptr;
			state->onDeleteFinished = nullptr;
			view->contextMenu = nullptr;
			if (ActiveEmptyChats().session == state
				&& !state->cancelled
				&& !state->finishedAction) {
				state->minimized = true;
				crl::on_main(state->session, [=] {
					if (ActiveEmptyChats().session == state && state->minimized) {
						SyncEmptyChatsFloatingPill(state);
					}
				});
			}
		});

		updateStatus();
		(*rebuildList)();
	}));
}

void ShowEmptyChatsBox(not_null<Window::SessionController*> controller) {
	if (const auto existing = ActiveEmptyChats().session) {
		if (!existing->cancelled && !existing->finishedAction) {
			if (existing->accountId != controller->session().userId().bare) {
				ShowWrongAccountToast(controller, existing->accountName);
				return;
			}
			OpenEmptyChatsBox(controller, existing);
			return;
		}
		ActiveEmptyChats().session.reset();
	}
	const auto state = std::make_shared<EmptyChatsSession>(&controller->session());
	ActiveEmptyChats().session = state;
	const auto weak = std::weak_ptr<EmptyChatsSession>(state);
	controller->session().lifetime().add([weak] {
		if (const auto s = weak.lock()) {
			s->stopAll();
			if (ActiveEmptyChats().session == s) {
				RemoveBgTaskPill(u"empty_chats"_q);
				ActiveEmptyChats().session.reset();
			}
		}
	});
	state->startScan();
	OpenEmptyChatsBox(controller, state);
}

[[nodiscard]] QStringList ParseKeywordTags(const QString &raw) {
	QStringList out;
	QSet<QString> seen;
	for (const auto &part : raw.split(u',', Qt::SkipEmptyParts)) {
		const auto trimmed = part.trimmed();
		if (trimmed.isEmpty()) {
			continue;
		}
		const auto key = trimmed.toLower();
		if (!seen.contains(key)) {
			seen.insert(key);
			out.push_back(trimmed);
		}
	}
	return out;
}

struct KeywordChatMsg {
	MsgId msgId = 0;
	int64 date = 0;
	bool isOut = false;
	QString line;
};

struct KeywordChatEntry {
	not_null<UserData*> user;
	QSet<int> matchedTagsAll;
	QSet<int> matchedTagsIncoming;
	QSet<int64> seenMsgIds;
	std::vector<KeywordChatMsg> messages;
};

struct MatchedKeywordChat {
	not_null<const KeywordChatEntry*> entry;
	std::vector<QString> previewMessages;
	QStringList matchedTagNames;
	int matchCount = 0;
	int64 latestDate = 0;
	MsgId latestMsgId = 0;
};

struct KeywordChatsSession;
void SyncKeywordChatsFloatingPill(const std::shared_ptr<KeywordChatsSession> &state);
void OpenKeywordChatsSearchBox(
	not_null<Window::SessionController*> controller,
	const std::shared_ptr<KeywordChatsSession> &state);

struct ActiveKeywordChatsHolder {
	std::shared_ptr<KeywordChatsSession> session;
};

ActiveKeywordChatsHolder &ActiveKeywordChats();

struct KeywordChatsSession : std::enable_shared_from_this<KeywordChatsSession> {
	explicit KeywordChatsSession(not_null<Main::Session*> s)
	: session(s)
	, accountId(s->userId().bare)
	, accountName(s->user()->rawName().trimmed())
	, api(&s->mtp()) {
	}

	not_null<Main::Session*> session;
	uint64 accountId = 0;
	QString accountName;
	MTP::Sender api;
	mtpRequestId activeReqId = 0;
	QString rawQuery;
	QStringList tags;
	bool filterIncomingOnly = false;
	bool matchAllTags = true;
	bool revokeForBoth = false;
	bool hasSearched = false;
	bool scanning = false;
	bool deleting = false;
	bool cancelled = false;
	bool minimized = false;
	bool finishedAction = false;
	int currentTagIdx = 0;
	int currentPageInTag = 0;
	int32 nextRate = 0;
	MsgId offsetId = 0;
	PeerData *offsetPeer = nullptr;
	int totalScannedMessages = 0;
	std::vector<KeywordChatEntry> entries;
	QHash<quint64, int> entryIndexByUser;
	QSet<quint64> checkedIds;
	QHash<quint64, Ui::PeerUserpicView> userpics;
	base::Timer nextTimer;
	std::vector<not_null<UserData*>> deleteQueue;
	int deleteIdx = 0;
	int deleteDoneCount = 0;
	base::Timer deleteTimer;
	Fn<void()> onStatusChanged;
	Fn<void()> onListChanged;
	Fn<void()> onDeleteFinished;

	[[nodiscard]] std::vector<MatchedKeywordChat> collectMatching() const {
		std::vector<MatchedKeywordChat> out;
		if (tags.isEmpty()) {
			return out;
		}
		const auto requiredCount = (tags.size() <= 1 || !matchAllTags)
			? 1
			: int(tags.size());
		for (const auto &e : entries) {
			const auto &tagSet = filterIncomingOnly
				? e.matchedTagsIncoming
				: e.matchedTagsAll;
			if (tagSet.size() < requiredCount) {
				continue;
			}
			std::vector<const KeywordChatMsg*> filteredMsgs;
			filteredMsgs.reserve(e.messages.size());
			for (const auto &m : e.messages) {
				if (filterIncomingOnly && m.isOut) {
					continue;
				}
				filteredMsgs.push_back(&m);
			}
			if (filteredMsgs.empty()) {
				continue;
			}
			std::sort(filteredMsgs.begin(), filteredMsgs.end(), [](const KeywordChatMsg *a, const KeywordChatMsg *b) {
				if (a->date != b->date) {
					return a->date > b->date;
				}
				return a->msgId > b->msgId;
			});
			MatchedKeywordChat item{
				.entry = &e,
				.matchCount = int(filteredMsgs.size()),
				.latestDate = filteredMsgs.front()->date,
				.latestMsgId = filteredMsgs.front()->msgId,
			};
			const auto previewLimit = std::min(3, int(filteredMsgs.size()));
			for (int i = 0; i < previewLimit; ++i) {
				item.previewMessages.push_back(filteredMsgs[i]->line);
			}
			std::reverse(item.previewMessages.begin(), item.previewMessages.end());
			for (int ti = 0; ti < tags.size(); ++ti) {
				if (tagSet.contains(ti)) {
					item.matchedTagNames.push_back(tags[ti]);
				}
			}
			out.push_back(std::move(item));
		}
		std::sort(out.begin(), out.end(), [](const MatchedKeywordChat &a, const MatchedKeywordChat &b) {
			if (a.latestDate != b.latestDate) {
				return a.latestDate > b.latestDate;
			}
			return QString::localeAwareCompare(
				a.entry->user->rawName().toLower(),
				b.entry->user->rawName().toLower()) < 0;
		});
		return out;
	}

	void notifyUi(bool rebuild) {
		if (onStatusChanged) {
			onStatusChanged();
		}
		if (rebuild && onListChanged) {
			onListChanged();
		}
		if (minimized) {
			SyncKeywordChatsFloatingPill(shared_from_this());
		}
	}

	void stopScanOnly() {
		scanning = false;
		nextTimer.cancel();
		if (activeReqId) {
			api.request(std::exchange(activeReqId, 0)).cancel();
		}
		notifyUi(true);
	}

	void stopAll() {
		cancelled = true;
		scanning = false;
		deleting = false;
		nextTimer.cancel();
		nextTimer.setCallback(nullptr);
		deleteTimer.cancel();
		deleteTimer.setCallback(nullptr);
		if (activeReqId) {
			api.request(std::exchange(activeReqId, 0)).cancel();
		}
		onStatusChanged = nullptr;
		onListChanged = nullptr;
		onDeleteFinished = nullptr;
	}

	void startSearch(const QString &queryText) {
		if (deleting) {
			return;
		}
		nextTimer.cancel();
		if (activeReqId) {
			api.request(std::exchange(activeReqId, 0)).cancel();
		}
		rawQuery = queryText;
		tags = ParseKeywordTags(queryText);
		entries.clear();
		entryIndexByUser.clear();
		checkedIds.clear();
		totalScannedMessages = 0;
		currentTagIdx = 0;
		currentPageInTag = 0;
		nextRate = 0;
		offsetId = 0;
		offsetPeer = nullptr;
		hasSearched = !tags.isEmpty();
		scanning = !tags.isEmpty();
		finishedAction = false;

		if (!scanning) {
			notifyUi(true);
			return;
		}
		const auto weak = weak_from_this();
		nextTimer.setCallback([weak] {
			if (const auto self = weak.lock()) {
				self->stepSearch();
			}
		});
		notifyUi(true);
		stepSearch();
	}

	void stepSearch() {
		if (cancelled || !scanning) {
			return;
		}
		if (currentTagIdx >= int(tags.size())) {
			scanning = false;
			notifyUi(true);
			return;
		}
		const auto tagIdx = currentTagIdx;
		const auto &tag = tags[tagIdx];
		constexpr auto kSearchPageLimit = 100;
		constexpr auto kMaxPagesPerTag = 30;
		const auto weak = weak_from_this();
		activeReqId = api.request(MTPmessages_SearchGlobal(
			MTP_flags(MTPmessages_SearchGlobal::Flag::f_users_only),
			MTP_int(0),
			MTPInputChannel(),
			MTP_string(tag),
			MTP_inputMessagesFilterEmpty(),
			MTP_int(0),
			MTP_int(0),
			MTP_int(currentPageInTag == 0 ? 0 : nextRate),
			(currentPageInTag == 0 || !offsetPeer)
				? MTP_inputPeerEmpty()
				: offsetPeer->input(),
			MTP_int(currentPageInTag == 0
				? 0
				: int(std::clamp(offsetId.bare, int64(0), int64(0x3FFFFFFF)))),
			MTP_int(kSearchPageLimit)
		)).done([weak, tagIdx](const MTPmessages_Messages &result) {
			const auto self = weak.lock();
			if (!self) {
				return;
			}
			self->activeReqId = 0;
			if (self->cancelled || !self->scanning) {
				return;
			}
			const QVector<MTPMessage> *messages = nullptr;
			bool tagDone = false;
			int32 receivedNextRate = self->nextRate;
			bool rateUpdated = false;

			result.match([&](const MTPDmessages_messages &data) {
				self->session->data().processUsers(data.vusers());
				self->session->data().processChats(data.vchats());
				messages = &data.vmessages().v;
				tagDone = true;
			}, [&](const MTPDmessages_messagesSlice &data) {
				self->session->data().processUsers(data.vusers());
				self->session->data().processChats(data.vchats());
				messages = &data.vmessages().v;
				if (const auto nr = data.vnext_rate()) {
					rateUpdated = (nr->v != self->nextRate);
					receivedNextRate = nr->v;
				}
			}, [&](const MTPDmessages_channelMessages &data) {
				self->session->data().processUsers(data.vusers());
				self->session->data().processChats(data.vchats());
				messages = &data.vmessages().v;
				tagDone = true;
			}, [&](const MTPDmessages_messagesNotModified &) {
				tagDone = true;
			});

			bool foundAny = false;
			MsgId lastMsgId = self->offsetId;
			PeerData *lastPeer = self->offsetPeer;
			if (messages && !messages->isEmpty()) {
				self->totalScannedMessages += int(messages->size());
				for (const auto &m : *messages) {
					if (m.type() == mtpc_message) {
						const auto &d = m.c_message();
						const auto pid = peerFromMTP(d.vpeer_id());
						if (const auto peer = self->session->data().peerLoaded(pid)) {
							lastMsgId = MsgId(d.vid().v);
							lastPeer = peer;
							if (const auto user = peer->asUser()) {
								if (!user->isSelf() && !user->isServiceUser()) {
									const auto uid = user->id.value;
									auto idx = self->entryIndexByUser.value(uid, -1);
									if (idx < 0) {
										idx = int(self->entries.size());
										self->entryIndexByUser.insert(uid, idx);
										self->entries.push_back(KeywordChatEntry{
											.user = user,
										});
									}
									auto &entry = self->entries[idx];
									entry.matchedTagsAll.insert(tagIdx);
									if (!d.is_out()) {
										entry.matchedTagsIncoming.insert(tagIdx);
									}
									const auto midVal = int64(d.vid().v);
									if (!entry.seenMsgIds.contains(midVal)) {
										entry.seenMsgIds.insert(midVal);
										const auto isOut = d.is_out();
										int dirCount = 0;
										for (const auto &existingMsg : entry.messages) {
											if (existingMsg.isOut == isOut) {
												++dirCount;
											}
										}
										if (dirCount < 30) {
											entry.messages.push_back(KeywordChatMsg{
												.msgId = MsgId(d.vid().v),
												.date = int64(d.vdate().v),
												.isOut = isOut,
												.line = FormatShortMtpMessageLine(d, user->isBot()),
											});
										}
									}
									foundAny = true;
								}
							}
						}
					} else if (m.type() == mtpc_messageService) {
						const auto &d = m.c_messageService();
						const auto pid = peerFromMTP(d.vpeer_id());
						if (const auto peer = self->session->data().peerLoaded(pid)) {
							lastMsgId = MsgId(d.vid().v);
							lastPeer = peer;
						}
					}
				}
				++self->currentPageInTag;
				if (!tagDone) {
					if (int(messages->size()) < kSearchPageLimit
						|| !rateUpdated
						|| !lastPeer
						|| self->currentPageInTag >= kMaxPagesPerTag) {
						tagDone = true;
					} else {
						self->nextRate = receivedNextRate;
						self->offsetId = lastMsgId;
						self->offsetPeer = lastPeer;
					}
				}
			} else {
				tagDone = true;
			}

			if (tagDone) {
				++self->currentTagIdx;
				self->currentPageInTag = 0;
				self->nextRate = 0;
				self->offsetId = 0;
				self->offsetPeer = nullptr;
				if (self->currentTagIdx >= int(self->tags.size())) {
					self->scanning = false;
				}
			}

			self->notifyUi(foundAny || !self->scanning);
			if (!self->cancelled && self->scanning) {
				self->nextTimer.callOnce(kRequestDelayMs);
			}
		}).fail([weak](const MTP::Error &error) {
			const auto self = weak.lock();
			if (!self) {
				return;
			}
			self->activeReqId = 0;
			if (self->cancelled || !self->scanning) {
				return;
			}
			const auto errType = error.type();
			if (errType.startsWith(u"FLOOD_WAIT_"_q)) {
				const auto waitSec = std::clamp(errType.mid(11).toInt(), 2, 60);
				self->nextTimer.callOnce(waitSec * 1000 + 300);
				return;
			}
			++self->currentTagIdx;
			self->currentPageInTag = 0;
			self->nextRate = 0;
			self->offsetId = 0;
			self->offsetPeer = nullptr;
			if (self->currentTagIdx >= int(self->tags.size())) {
				self->scanning = false;
			}
			self->notifyUi(!self->scanning);
			if (!self->cancelled && self->scanning) {
				self->nextTimer.callOnce(kRequestDelayMs);
			}
		}).send();
	}

	void startDelete(std::vector<not_null<UserData*>> toDelete, bool revoke) {
		if (deleting || toDelete.empty()) {
			return;
		}
		scanning = false;
		nextTimer.cancel();
		if (activeReqId) {
			api.request(std::exchange(activeReqId, 0)).cancel();
		}
		deleting = true;
		revokeForBoth = revoke;
		deleteQueue = std::move(toDelete);
		deleteIdx = 0;
		deleteDoneCount = 0;
		const auto weak = weak_from_this();
		deleteTimer.setCallback([weak] {
			if (const auto self = weak.lock()) {
				self->stepDelete();
			}
		});
		stepDelete();
	}

	void stepDelete() {
		if (cancelled || !deleting) {
			return;
		}
		if (deleteIdx >= int(deleteQueue.size())) {
			deleteTimer.cancel();
			deleteTimer.setCallback(nullptr);
			deleting = false;
			finishedAction = true;
			minimized = false;
			RemoveBgTaskPill(u"keyword_chats"_q);
			if (const auto ctrl = ResolveActiveSessionController()) {
				if (ctrl->session().userId().bare == accountId) {
					ctrl->showToast(revokeForBoth
						? Tr::Get(
							QString::fromUtf8("Удалено переписок у обоих: %1").arg(deleteDoneCount),
							u"Deleted %1 chats for both"_q.arg(deleteDoneCount))
						: Tr::Get(
							QString::fromUtf8("Удалено переписок: %1").arg(deleteDoneCount),
							u"Deleted %1 chats"_q.arg(deleteDoneCount)));
				}
			}
			const auto cb = std::exchange(onDeleteFinished, nullptr);
			if (ActiveKeywordChats().session.get() == this) {
				ActiveKeywordChats().session.reset();
			}
			if (cb) {
				cb();
			}
			return;
		}
		const auto user = deleteQueue[deleteIdx];
		++deleteIdx;
		notifyUi(false);
		session->api().deleteConversation(user, revokeForBoth);
		++deleteDoneCount;
		deleteTimer.callOnce(220);
	}
};

ActiveKeywordChatsHolder &ActiveKeywordChats() {
	static ActiveKeywordChatsHolder holder;
	static bool quitHooked = false;
	if (!quitHooked) {
		quitHooked = true;
		if (const auto app = QCoreApplication::instance()) {
			QObject::connect(app, &QCoreApplication::aboutToQuit, [] {
				RemoveBgTaskPill(u"keyword_chats"_q);
				if (ActiveKeywordChats().session) {
					ActiveKeywordChats().session->stopAll();
					ActiveKeywordChats().session.reset();
				}
			});
		}
	}
	return holder;
}

void SyncKeywordChatsFloatingPill(const std::shared_ptr<KeywordChatsSession> &state) {
	if (!state || !state->minimized || state->cancelled || state->finishedAction
		|| (!state->scanning && !state->deleting && !state->hasSearched)) {
		RemoveBgTaskPill(u"keyword_chats"_q);
		return;
	}
	const auto matchedCount = int(state->collectMatching().size());
	const auto isRunning = state->scanning || state->deleting;
	QString subtitle;
	if (state->deleting) {
		subtitle = Tr::Get(
			QString::fromUtf8("Удалено: %1/%2...").arg(state->deleteIdx).arg(state->deleteQueue.size()),
			u"Deleted: %1/%2..."_q.arg(state->deleteIdx).arg(state->deleteQueue.size()));
	} else if (state->scanning) {
		subtitle = Tr::Get(
			QString::fromUtf8("Найдено чатов: %1...").arg(matchedCount),
			u"Chats found: %1..."_q.arg(matchedCount));
	} else {
		subtitle = Tr::Get(
			QString::fromUtf8("Найдено чатов: %1").arg(matchedCount),
			u"Chats found: %1"_q.arg(matchedCount));
	}
	const auto weak = std::weak_ptr<KeywordChatsSession>(state);
	UpsertBgTaskPill({
		.key = u"keyword_chats"_q,
		.accountId = state->accountId,
		.accountName = state->accountName,
		.title = state->deleting
			? Tr::Get(QString::fromUtf8("Удаление чатов"), u"Deleting chats"_q)
			: Tr::Get(QString::fromUtf8("Поиск по словам"), u"Keyword search"_q),
		.subtitle = subtitle,
		.icon = &st::menuIconSearch,
		.running = isRunning,
		.hasMatches = (matchedCount > 0),
		.onReopen = [weak](not_null<Window::SessionController*> ctrl) {
			if (const auto s = weak.lock()) {
				s->minimized = false;
				OpenKeywordChatsSearchBox(ctrl, s);
			}
		},
		.onDismiss = [weak] {
			if (const auto s = weak.lock()) {
				s->minimized = false;
				s->stopAll();
				if (ActiveKeywordChats().session == s) {
					ActiveKeywordChats().session.reset();
				}
			}
		},
	});
}

void OpenKeywordChatsSearchBox(
		not_null<Window::SessionController*> controller,
		const std::shared_ptr<KeywordChatsSession> &state) {
	state->minimized = false;
	RemoveBgTaskPill(u"keyword_chats"_q);

	controller->show(Box([=](not_null<Ui::GenericBox*> box) {
		box->setWidth(style::ConvertScale(720));
		box->setMaxHeight(style::ConvertScale(720));
		box->setTitle(Tr::Value(
			QString::fromUtf8("Найти переписки по ключевым словам"),
			u"Search Chats by Keywords"_q));

		const auto session = &controller->session();
		const auto weakController = base::make_weak(controller);
		const auto weakBox = QPointer<Ui::GenericBox>(box.get());

		struct ViewState {
			std::vector<std::pair<quint64, int>> lastRendered;
			bool lastIncomingOnly = false;
			bool lastMatchAll = true;
			bool lastScanning = false;
			bool lastHasSearched = false;
			bool hasRendered = false;
			bool deleteButtonsApplied = false;
			base::unique_qptr<Ui::PopupMenu> contextMenu;
		};
		const auto view = box->lifetime().make_state<ViewState>();
		const auto deleteProgressText = box->lifetime().make_state<rpl::variable<QString>>(QString());
		const auto searchBtnText = box->lifetime().make_state<rpl::variable<QString>>(
			state->scanning
				? Tr::Get(QString::fromUtf8("Остановить"), u"Stop"_q)
				: Tr::Get(QString::fromUtf8("Найти"), u"Search"_q));
		const auto selectAllBtnText = box->lifetime().make_state<rpl::variable<QString>>(
			Tr::Get(QString::fromUtf8("Выбрать все"), u"Select all"_q));

		auto pinnedTop = object_ptr<Ui::VerticalLayout>(box);

		const auto queryRow = pinnedTop->add(
			object_ptr<Ui::RpWidget>(pinnedTop),
			style::margins(
				st::boxRowPadding.left(),
				4,
				st::boxRowPadding.right(),
				8));
		const auto queryField = Ui::CreateChild<Ui::InputField>(
			queryRow,
			st::defaultInputField,
			Tr::Value(
				QString::fromUtf8("Ключевые слова через запятую (например: хочешь, продай, заработать)"),
				u"Comma-separated keywords (e.g. want, sell, earn)"_q),
			state->rawQuery);
		const auto searchBtn = Ui::CreateChild<Ui::RoundButton>(
			queryRow,
			searchBtnText->value(),
			st::defaultActiveButton);
		const auto layoutQueryRow = [=](int totalW) {
			const auto gap = style::ConvertScale(10);
			const auto btnW = std::max(style::ConvertScale(96), searchBtn->width());
			const auto btnH = std::max(style::ConvertScale(34), searchBtn->height());
			const auto fieldW = std::max(80, totalW - btnW - gap);
			queryField->resizeToWidth(fieldW);
			const auto rowH = std::max(queryField->height(), btnH);
			queryRow->resize(totalW, rowH);
			queryField->moveToLeft(0, (rowH - queryField->height()) / 2);
			searchBtn->moveToRight(0, (rowH - btnH) / 2, totalW);
		};
		queryRow->widthValue() | rpl::on_next([=](int w) {
			if (w > 0) {
				layoutQueryRow(w);
			}
		}, queryRow->lifetime());
		queryField->heightValue() | rpl::on_next([=](int) {
			if (queryRow->width() > 0) {
				layoutQueryRow(queryRow->width());
			}
		}, queryRow->lifetime());
		searchBtnText->changes() | rpl::on_next([=](const QString &) {
			if (queryRow->width() > 0) {
				layoutQueryRow(queryRow->width());
			}
		}, queryRow->lifetime());

		const auto senderGroup = std::make_shared<Ui::RadiobuttonGroup>(
			state->filterIncomingOnly ? 1 : 0);
		const auto senderIncomingRadio = pinnedTop->add(
			object_ptr<Ui::Radiobutton>(
				pinnedTop,
				senderGroup,
				1,
				Tr::Get(
					QString::fromUtf8("Фильтровать по сообщениям собеседника"),
					u"Filter by peer messages only"_q),
				st::defaultBoxCheckbox),
			style::margins(
				st::boxRowPadding.left(),
				2,
				st::boxRowPadding.right(),
				4));
		const auto senderBothRadio = pinnedTop->add(
			object_ptr<Ui::Radiobutton>(
				pinnedTop,
				senderGroup,
				0,
				Tr::Get(
					QString::fromUtf8("Фильтровать по сообщениям обоих"),
					u"Filter by both senders' messages"_q),
				st::defaultBoxCheckbox),
			style::margins(
				st::boxRowPadding.left(),
				0,
				st::boxRowPadding.right(),
				6));

		const auto multiTagWrap = pinnedTop->add(
			object_ptr<Ui::SlideWrap<Ui::VerticalLayout>>(
				pinnedTop,
				object_ptr<Ui::VerticalLayout>(pinnedTop)));
		const auto multiTagInner = multiTagWrap->entity();
		const auto tagModeGroup = std::make_shared<Ui::RadiobuttonGroup>(
			state->matchAllTags ? 0 : 1);
		const auto tagAllRadio = multiTagInner->add(
			object_ptr<Ui::Radiobutton>(
				multiTagInner,
				tagModeGroup,
				0,
				Tr::Get(
					QString::fromUtf8("Искать переписки строго со всеми указанными тегами вместе"),
					u"Match chats strictly containing all specified tags together"_q),
				st::defaultBoxCheckbox),
			style::margins(
				st::boxRowPadding.left(),
				4,
				st::boxRowPadding.right(),
				4));
		const auto tagAnyRadio = multiTagInner->add(
			object_ptr<Ui::Radiobutton>(
				multiTagInner,
				tagModeGroup,
				1,
				Tr::Get(
					QString::fromUtf8("Искать переписки с хотя бы одним из тегов (или / или)"),
					u"Match chats containing at least one tag (OR)"_q),
				st::defaultBoxCheckbox),
			style::margins(
				st::boxRowPadding.left(),
				0,
				st::boxRowPadding.right(),
				6));
		multiTagWrap->toggle(
			ParseKeywordTags(state->rawQuery).size() >= 2,
			anim::type::instant);

		const auto statusLabel = pinnedTop->add(
			object_ptr<Ui::FlatLabel>(
				pinnedTop,
				QString(),
				st::boxDividerLabel),
			style::margins(
				st::boxRowPadding.left(),
				0,
				st::boxRowPadding.right(),
				4));
		const auto weakStatus = QPointer<Ui::FlatLabel>(statusLabel);

		const auto countLabel = pinnedTop->add(
			object_ptr<Ui::FlatLabel>(
				pinnedTop,
				QString(),
				st::boxDividerLabel),
			style::margins(
				st::boxRowPadding.left(),
				0,
				st::boxRowPadding.right(),
				8));
		const auto weakCount = QPointer<Ui::FlatLabel>(countLabel);

		Ui::AddDivider(pinnedTop);
		box->setPinnedToTopContent(std::move(pinnedTop));

		const auto listContainer = box->addRow(
			object_ptr<Ui::VerticalLayout>(box),
			QMargins());
		const auto weakList = QPointer<Ui::VerticalLayout>(listContainer);
		SubscribeUserpicRepaint(session, listContainer, box->lifetime());

		if (state->deleting) {
			queryField->setEnabled(false);
			searchBtn->setDisabled(true);
			senderIncomingRadio->setDisabled(true);
			senderBothRadio->setDisabled(true);
			tagAllRadio->setDisabled(true);
			tagAnyRadio->setDisabled(true);
		}
		box->setFocusCallback([=] {
			if (!state->deleting) {
				queryField->setFocusFast();
			}
		});

		const auto applyDeletingUi = [=] {
			if (!state->deleting) {
				return;
			}
			*deleteProgressText = Tr::Get(
				QString::fromUtf8("Идёт удаление... (%1/%2)")
					.arg(state->deleteIdx)
					.arg(state->deleteQueue.size()),
				u"Deleting... (%1/%2)"_q
					.arg(state->deleteIdx)
					.arg(state->deleteQueue.size()));
			if (!view->deleteButtonsApplied) {
				view->deleteButtonsApplied = true;
				view->contextMenu = nullptr;
				queryField->setEnabled(false);
				searchBtn->setDisabled(true);
				senderIncomingRadio->setDisabled(true);
				senderBothRadio->setDisabled(true);
				tagAllRadio->setDisabled(true);
				tagAnyRadio->setDisabled(true);
				if (const auto lc = weakList.data()) {
					lc->setAttribute(Qt::WA_TransparentForMouseEvents, true);
					RepaintChildWidgets(lc);
				}
				if (const auto b = weakBox.data()) {
					b->clearButtons();
					b->addLeftButton(
						Tr::Value(QString::fromUtf8("Свернуть"), u"Minimize"_q),
						[=] {
							state->minimized = true;
							b->closeBox();
						});
					const auto progressBtn = b->addButton(
						deleteProgressText->value(),
						nullptr);
					if (progressBtn) {
						progressBtn->setDisabled(true);
						progressBtn->setAttribute(Qt::WA_TransparentForMouseEvents, true);
						progressBtn->setCursor(style::cur_default);
					}
					b->getDelegate()->updateButtonsPositions();
				}
			}
		};

		const auto syncLeftButtons = std::make_shared<Fn<void(bool)>>();

		const auto updateStatus = [=] {
			*searchBtnText = state->scanning
				? Tr::Get(QString::fromUtf8("Остановить"), u"Stop"_q)
				: Tr::Get(QString::fromUtf8("Найти"), u"Search"_q);

			if (*syncLeftButtons && !state->deleting) {
				(*syncLeftButtons)(state->scanning);
			}

			const auto matched = state->collectMatching();
			const auto totalFound = int(matched.size());
			int selectedCount = 0;
			for (const auto &m : matched) {
				if (state->checkedIds.contains(m.entry->user->id.value)) {
					++selectedCount;
				}
			}
			const auto allSelected = (totalFound > 0 && selectedCount == totalFound);
			*selectAllBtnText = allSelected
				? Tr::Get(QString::fromUtf8("Снять выбор"), u"Deselect all"_q)
				: Tr::Get(QString::fromUtf8("Выбрать все"), u"Select all"_q);

			if (const auto lbl = weakCount.data()) {
				lbl->setText(state->hasSearched
					? Tr::Get(
						QString::fromUtf8("Выбрано для удаления: %1 из %2").arg(selectedCount).arg(totalFound),
						u"Selected to delete: %1 of %2"_q.arg(selectedCount).arg(totalFound))
					: QString());
			}
			if (const auto sl = weakStatus.data()) {
				if (state->scanning) {
					const auto curTag = (state->currentTagIdx < int(state->tags.size()))
						? state->tags[state->currentTagIdx]
						: QString();
					sl->setText(Tr::Get(
						QString::fromUtf8("Поиск по тегу \"%1\" (%2/%3)... Проверено сообщений: %4 | Чатов: %5")
							.arg(curTag)
							.arg(std::min(state->currentTagIdx + 1, int(state->tags.size())))
							.arg(state->tags.size())
							.arg(state->totalScannedMessages)
							.arg(totalFound),
						u"Searching tag \"%1\" (%2/%3)... Messages scanned: %4 | Chats: %5"_q
							.arg(curTag)
							.arg(std::min(state->currentTagIdx + 1, int(state->tags.size())))
							.arg(state->tags.size())
							.arg(state->totalScannedMessages)
							.arg(totalFound)));
				} else if (state->hasSearched) {
					sl->setText(Tr::Get(
						QString::fromUtf8("Готово. Найдено переписок: %1 (проверено совпадений: %2)")
							.arg(totalFound)
							.arg(state->totalScannedMessages),
						u"Done. Chats found: %1 (matched messages checked: %2)"_q
							.arg(totalFound)
							.arg(state->totalScannedMessages)));
				} else {
					sl->setText(Tr::Get(
						QString::fromUtf8("Введите одно или несколько ключевых слов через запятую и нажмите \"Найти\"."),
						u"Enter one or more comma-separated keywords and click \"Search\"."_q));
				}
			}
			applyDeletingUi();
		};

		deleteProgressText->changes() | rpl::on_next([=](const QString &) {
			if (const auto b = weakBox.data()) {
				b->getDelegate()->updateButtonsPositions();
			}
		}, box->lifetime());
		selectAllBtnText->changes() | rpl::on_next([=](const QString &) {
			if (const auto b = weakBox.data()) {
				b->getDelegate()->updateButtonsPositions();
			}
		}, box->lifetime());

		const auto rebuildList = std::make_shared<Fn<void()>>();
		*rebuildList = [=] {
			const auto container = weakList.data();
			if (!container) {
				return;
			}
			const auto matched = state->collectMatching();
			updateStatus();

			std::vector<std::pair<quint64, int>> signature;
			signature.reserve(matched.size());
			for (const auto &m : matched) {
				signature.push_back({ m.entry->user->id.value, m.matchCount });
			}

			if (view->hasRendered
				&& signature == view->lastRendered
				&& state->filterIncomingOnly == view->lastIncomingOnly
				&& state->matchAllTags == view->lastMatchAll
				&& state->scanning == view->lastScanning
				&& state->hasSearched == view->lastHasSearched) {
				return;
			}

			const auto sameFilter = view->hasRendered
				&& (state->filterIncomingOnly == view->lastIncomingOnly)
				&& (state->matchAllTags == view->lastMatchAll);
			const auto b = weakBox.data();
			const auto savedScroll = (sameFilter && b) ? b->scrollTop() : 0;

			view->hasRendered = true;
			view->lastRendered = std::move(signature);
			view->lastIncomingOnly = state->filterIncomingOnly;
			view->lastMatchAll = state->matchAllTags;
			view->lastScanning = state->scanning;
			view->lastHasSearched = state->hasSearched;

			container->setUpdatesEnabled(false);
			container->clear();

			struct RowState {
				bool hovered = false;
			};

			for (const auto &m : matched) {
				const auto user = m.entry->user;
				const auto pidVal = user->id.value;
				const auto titleText = user->isInaccessible()
					? Tr::Get(QString::fromUtf8("Удалённый аккаунт"), u"Deleted Account"_q)
					: user->rawName().trimmed();
				const auto uname = user->rawUsername().trimmed();
				const auto latestMsgId = m.latestMsgId;
				const auto reasonCopy = Tr::Get(
					QString::fromUtf8("Совпадений: %1 | Теги: %2")
						.arg(m.matchCount)
						.arg(m.matchedTagNames.join(u", "_q)),
					u"Matches: %1 | Tags: %2"_q
						.arg(m.matchCount)
						.arg(m.matchedTagNames.join(u", "_q)));
				const auto msgsCopy = m.previewMessages;

				const auto msgLines = std::max(1, int(msgsCopy.size()));
				const auto lineH = st::normalFont->height + 2;
				const auto rowH = style::ConvertScale(46) + msgLines * lineH + style::ConvertScale(8);

				const auto row = container->add(
					object_ptr<Ui::RpWidget>(container),
					QMargins());
				row->resize(row->width(), rowH);
				row->setCursor(style::cur_pointer);

				const auto rs = row->lifetime().make_state<RowState>();

				base::install_event_filter(row, [=](not_null<QEvent*> e) {
					if (e->type() == QEvent::Enter) {
						if (!state->deleting) {
							rs->hovered = true;
							row->update();
						}
					} else if (e->type() == QEvent::Leave) {
						if (rs->hovered) {
							rs->hovered = false;
							row->update();
						}
					} else if (e->type() == QEvent::ContextMenu) {
						if (state->deleting) {
							return base::EventFilterResult::Cancel;
						}
						const auto ce = static_cast<QContextMenuEvent*>(e.get());
						view->contextMenu = base::make_unique_q<Ui::PopupMenu>(
							row,
							st::popupMenuWithIcons);
						view->contextMenu->addAction(
							Tr::Get(QString::fromUtf8("Открыть чат"), u"Open chat"_q),
							[=] {
								crl::on_main(weakController, [=] {
									if (const auto strong = weakController.get()) {
										OpenPostInSeparateWindow(strong, user, latestMsgId);
									}
								});
							},
							&st::menuIconNewWindow);
						view->contextMenu->popup(ce->globalPos());
						return base::EventFilterResult::Cancel;
					} else if (e->type() == QEvent::MouseButtonRelease) {
						const auto me = static_cast<QMouseEvent*>(e.get());
						if (me->button() == Qt::LeftButton && !state->deleting) {
							if (me->modifiers().testFlag(Qt::ControlModifier)) {
								crl::on_main(weakController, [=] {
									if (const auto strong = weakController.get()) {
										OpenPostInSeparateWindow(strong, user, latestMsgId);
									}
								});
								return base::EventFilterResult::Cancel;
							}
							if (state->checkedIds.contains(pidVal)) {
								state->checkedIds.remove(pidVal);
							} else {
								state->checkedIds.insert(pidVal);
							}
							updateStatus();
							row->update();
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
					if (state->deleting) {
						p.setOpacity(0.55);
					} else if (rs->hovered) {
						p.fillRect(0, 0, w, h, st::windowBgOver);
					}
					const auto padL = st::boxRowPadding.left();
					const auto padR = st::boxRowPadding.right();
					const auto avSize = style::ConvertScale(38);
					const auto topPad = style::ConvertScale(8);
					auto it = state->userpics.find(pidVal);
					if (it == state->userpics.end()) {
						it = state->userpics.insert(pidVal, user->createUserpicView());
					}
					user->paintUserpic(p, it.value(), padL, topPad, avSize);

					const auto checkSize = style::ConvertScale(22);
					const auto textLeft = padL + avSize + style::ConvertScale(12);
					const auto textRight = w - padR - checkSize - style::ConvertScale(12);
					const auto textW = std::max(40, textRight - textLeft);

					const auto f1 = st::semiboldFont;
					const auto f2 = st::normalFont;
					auto headerText = titleText;
					if (!uname.isEmpty()) {
						headerText += u" @"_q + uname;
					}
					p.setFont(f1);
					p.setPen(st::windowFg);
					p.drawText(textLeft, topPad + f1->ascent, f1->elided(headerText, textW));

					p.setFont(f2);
					p.setPen(st::windowActiveTextFg);
					p.drawText(textLeft, topPad + f1->height + 2 + f2->ascent, f2->elided(reasonCopy, textW));

					int msgY = topPad + f1->height + f2->height + style::ConvertScale(7);
					p.setFont(f2);
					p.setPen(st::windowSubTextFg);
					for (const auto &line : msgsCopy) {
						p.drawText(textLeft, msgY + f2->ascent, f2->elided(line, textW));
						msgY += f2->height + 2;
					}

					p.fillRect(textLeft, h - 1, std::max(0, w - padR - textLeft), 1, st::shadowFg);

					const auto checked = state->checkedIds.contains(pidVal);
					const auto cx = w - padR - checkSize;
					const auto cy = topPad + (avSize - checkSize) / 2;
					const auto cRect = QRect(cx, cy, checkSize, checkSize);
					if (checked) {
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

			if (matched.empty() && state->hasSearched) {
				container->add(
					object_ptr<Ui::FlatLabel>(
						container,
						state->scanning
							? Tr::Value(
								QString::fromUtf8("Идёт поиск совпадений в переписках..."),
								u"Searching chats for keywords..."_q)
							: Tr::Value(
								QString::fromUtf8("Подходящих переписок по указанным ключевым словам не найдено."),
								u"No matching chats found for the specified keywords."_q),
						st::boxDividerLabel),
					style::margins(
						st::boxRowPadding.left(),
						16,
						st::boxRowPadding.right(),
						16));
			}
			if (b) {
				container->resizeToWidth(b->width());
				b->scrollToY(savedScroll);
			}
			container->setUpdatesEnabled(true);
			if (state->deleting) {
				container->setAttribute(Qt::WA_TransparentForMouseEvents, true);
			}
		};

		const auto triggerSearch = [=] {
			if (state->deleting) {
				return;
			}
			if (state->scanning) {
				state->stopScanOnly();
				return;
			}
			const auto raw = queryField->getLastText();
			const auto parsed = ParseKeywordTags(raw);
			if (parsed.isEmpty()) {
				controller->showToast(Tr::Get(
					QString::fromUtf8("Введите хотя бы одно ключевое слово"),
					u"Enter at least one keyword"_q));
				return;
			}
			state->startSearch(raw);
		};

		searchBtn->setClickedCallback(triggerSearch);
		queryField->submits() | rpl::on_next([=] {
			if (!state->scanning) {
				triggerSearch();
			}
		}, box->lifetime());

		queryField->changes() | rpl::on_next([=] {
			state->rawQuery = queryField->getLastText();
			const auto tagsNow = ParseKeywordTags(state->rawQuery);
			multiTagWrap->toggle(tagsNow.size() >= 2, anim::type::normal);
		}, box->lifetime());

		senderGroup->setChangedCallback([=](int value) {
			state->filterIncomingOnly = (value == 1);
			(*rebuildList)();
		});
		tagModeGroup->setChangedCallback([=](int value) {
			state->matchAllTags = (value == 0);
			(*rebuildList)();
		});

		*syncLeftButtons = AddStopAndMinimizeLeftButtons(
			box,
			[=] {
				state->stopScanOnly();
			},
			[=] {
				state->minimized = true;
				box->closeBox();
			},
			state->scanning && !state->deleting);

		const auto runDelete = [=](bool revoke) {
			if (state->deleting) {
				return;
			}
			const auto matched = state->collectMatching();
			std::vector<not_null<UserData*>> toDelete;
			for (const auto &m : matched) {
				if (state->checkedIds.contains(m.entry->user->id.value)) {
					toDelete.push_back(m.entry->user);
				}
			}
			if (toDelete.empty()) {
				controller->showToast(Tr::Get(
					QString::fromUtf8("Не выбрано ни одной переписки"),
					u"No chats selected"_q));
				return;
			}
			state->startDelete(std::move(toDelete), revoke);
			applyDeletingUi();
		};

		box->addButton(
			Tr::Value(QString::fromUtf8("Удалить выбранные"), u"Delete selected"_q),
			[=] {
				runDelete(false);
			});

		box->addButton(
			Tr::Value(QString::fromUtf8("Удалить у обоих"), u"Delete for both"_q),
			[=] {
				runDelete(true);
			},
			st::attentionBoxButton);

		box->addButton(
			selectAllBtnText->value(),
			[=] {
				if (state->deleting) {
					return;
				}
				const auto matched = state->collectMatching();
				if (matched.empty()) {
					return;
				}
				int selectedCount = 0;
				for (const auto &m : matched) {
					if (state->checkedIds.contains(m.entry->user->id.value)) {
						++selectedCount;
					}
				}
				if (selectedCount == int(matched.size())) {
					for (const auto &m : matched) {
						state->checkedIds.remove(m.entry->user->id.value);
					}
				} else {
					for (const auto &m : matched) {
						state->checkedIds.insert(m.entry->user->id.value);
					}
				}
				updateStatus();
				RepaintChildWidgets(weakList.data());
			});

		state->onStatusChanged = crl::guard(box, [=] {
			updateStatus();
		});
		state->onListChanged = crl::guard(box, [=] {
			(*rebuildList)();
		});
		state->onDeleteFinished = crl::guard(box, [=] {
			if (const auto b = weakBox.data()) {
				b->closeBox();
			}
		});

		box->lifetime().add([=] {
			state->onStatusChanged = nullptr;
			state->onListChanged = nullptr;
			state->onDeleteFinished = nullptr;
			view->contextMenu = nullptr;
			if (ActiveKeywordChats().session == state
				&& !state->cancelled
				&& !state->finishedAction) {
				if (state->scanning || state->deleting || state->hasSearched) {
					state->minimized = true;
					crl::on_main(state->session, [=] {
						if (ActiveKeywordChats().session == state && state->minimized) {
							SyncKeywordChatsFloatingPill(state);
						}
					});
				} else {
					ActiveKeywordChats().session.reset();
				}
			}
		});

		updateStatus();
		(*rebuildList)();
	}));
}

void ShowKeywordChatsSearchBox(not_null<Window::SessionController*> controller) {
	if (const auto existing = ActiveKeywordChats().session) {
		if (!existing->cancelled && !existing->finishedAction) {
			if (existing->accountId != controller->session().userId().bare) {
				ShowWrongAccountToast(controller, existing->accountName);
				return;
			}
			OpenKeywordChatsSearchBox(controller, existing);
			return;
		}
		ActiveKeywordChats().session.reset();
	}
	const auto state = std::make_shared<KeywordChatsSession>(&controller->session());
	ActiveKeywordChats().session = state;
	const auto weak = std::weak_ptr<KeywordChatsSession>(state);
	controller->session().lifetime().add([weak] {
		if (const auto s = weak.lock()) {
			s->stopAll();
			if (ActiveKeywordChats().session == s) {
				RemoveBgTaskPill(u"keyword_chats"_q);
				ActiveKeywordChats().session.reset();
			}
		}
	});
	OpenKeywordChatsSearchBox(controller, state);
}

void ShowChannelToolsBox(not_null<Window::SessionController*> controller) {
	controller->show(Box([=](not_null<Ui::GenericBox*> box) {
		box->setWidth(style::ConvertScale(540));
		box->setMaxHeight(style::ConvertScale(690));
		box->setTitle(Tr::Value(
			QString::fromUtf8("Поиск переписок, постов и каналов"),
			u"Search Chats, Posts & Channels"_q));

		const auto content = box->verticalLayout();

		::Settings::AddButtonWithIcon(
			content,
			Tr::Value(
				QString::fromUtf8("Найти похожие фото по метаданным"),
				u"Find similar photos by metadata"_q),
			st::settingsButton,
			{ &st::infoIconMediaPhoto }
		)->setClickedCallback([=] {
			ShowPhotoMetadataSearchBox(controller);
		});
		content->add(
			object_ptr<Ui::FlatLabel>(
				content,
				Tr::Value(
					QString::fromUtf8("Если у вас есть изображение или мем и вы хотите найти его автора или источник, воспользуйтесь поиском по фото MakuGram. Выберите до 30 каналов и чатов - поиск проверит метаданные и сравнит изображения по миниатюрам без скачивания оригиналов."),
					u"If you have an image or meme and want to find its author or source, use MakuGram photo search. Select up to 30 channels and chats - the search checks metadata and compares image thumbnails without downloading originals."_q),
				st::boxDividerLabel),
			style::margins(
				st::boxRowPadding.left(),
				0,
				st::boxRowPadding.right(),
				10));

		::Settings::AddButtonWithIcon(
			content,
			Tr::Value(
				QString::fromUtf8("Найти похожие видео по метаданным"),
				u"Find similar videos by metadata"_q),
			st::settingsButton,
			{ &st::infoIconMediaVideo }
		)->setClickedCallback([=] {
			ShowVideoMetadataSearchBox(controller);
		});
		content->add(
			object_ptr<Ui::FlatLabel>(
				content,
				Tr::Value(
					QString::fromUtf8("Если у вас есть видеофайл и вы хотите найти его автора или источник, воспользуйтесь поиском по метаданным MakuGram. Выберите до 30 каналов и чатов - поиск проверит метаданные видео и сравнит кадры по миниатюрам без скачивания самих роликов."),
					u"If you have a video file and want to find its author or source, use MakuGram metadata search. Select up to 30 channels and chats - the search checks video metadata and compares frame thumbnails without downloading the videos."_q),
				st::boxDividerLabel),
			style::margins(
				st::boxRowPadding.left(),
				0,
				st::boxRowPadding.right(),
				10));

		::Settings::AddButtonWithIcon(
			content,
			Tr::Value(
				QString::fromUtf8("Поиск постов на канале по количеству реакций"),
				u"Search channel posts by reaction count"_q),
			st::settingsButton,
			{ &st::menuIconReactions }
		)->setClickedCallback([=] {
			ShowReactionSearchBox(controller);
		});
		content->add(
			object_ptr<Ui::FlatLabel>(
				content,
				Tr::Value(
					QString::fromUtf8("Выберите канал, одну из его реакций (или сумму всех реакций) и минимальный порог, чтобы найти самые популярные посты."),
					u"Choose a channel, one of its reactions (or total reactions), and a minimum threshold to find the most reacted posts."_q),
				st::boxDividerLabel),
			style::margins(
				st::boxRowPadding.left(),
				0,
				st::boxRowPadding.right(),
				10));

		::Settings::AddButtonWithIcon(
			content,
			Tr::Value(
				QString::fromUtf8("Поиск самых пересылаемых и комментируемых постов"),
				u"Search most forwarded & commented posts"_q),
			st::settingsButton,
			{ &st::menuIconForward }
		)->setClickedCallback([=] {
			ShowForwardCommentSearchBox(controller);
		});
		content->add(
			object_ptr<Ui::FlatLabel>(
				content,
				Tr::Value(
					QString::fromUtf8("Выберите канал, критерий (пересылки или комментарии) и минимальный порог, чтобы найти самые обсуждаемые и популярные посты."),
					u"Choose a channel, criterion (forwards or comments), and a minimum threshold to find the most discussed and shared posts."_q),
				st::boxDividerLabel),
			style::margins(
				st::boxRowPadding.left(),
				0,
				st::boxRowPadding.right(),
				10));

		::Settings::AddButtonWithIcon(
			content,
			Tr::Value(
				QString::fromUtf8("Найти заброшенные и забытые каналы в подписках"),
				u"Find abandoned & forgotten channels"_q),
			st::settingsButton,
			{ &st::menuIconLeave }
		)->setClickedCallback([=] {
			ShowDeadChannelsBox(controller);
		});
		content->add(
			object_ptr<Ui::FlatLabel>(
				content,
				Tr::Value(
					QString::fromUtf8("Находит каналы, в которых давно не было новых постов или которые вы не читали 1, 3 или 6 месяцев, и позволяет быстро отписаться от ненужных."),
					u"Finds channels with no new posts or unread for 1, 3, or 6 months so you can quickly unsubscribe."_q),
				st::boxDividerLabel),
			style::margins(
				st::boxRowPadding.left(),
				0,
				st::boxRowPadding.right(),
				10));

		::Settings::AddButtonWithIcon(
			content,
			Tr::Value(
				QString::fromUtf8("Найти переписки по ключевым словам"),
				u"Find chats by keywords"_q),
			st::settingsButton,
			{ &st::menuIconSearch }
		)->setClickedCallback([=] {
			ShowKeywordChatsSearchBox(controller);
		});
		content->add(
			object_ptr<Ui::FlatLabel>(
				content,
				Tr::Value(
					QString::fromUtf8("Ищет личные переписки по одному или нескольким ключевым словам через запятую, позволяет фильтровать по собеседнику или обоим, комбинировать теги (И / ИЛИ), просматривать последние 3 совпадения и удалять выбранные диалоги."),
					u"Searches private chats by one or more comma-separated keywords, filters by peer or both senders, combines tags (AND / OR), previews the last 3 matches, and lets you delete selected chats."_q),
				st::boxDividerLabel),
			style::margins(
				st::boxRowPadding.left(),
				0,
				st::boxRowPadding.right(),
				10));

		::Settings::AddButtonWithIcon(
			content,
			Tr::Value(
				QString::fromUtf8("Найти пустые переписки"),
				u"Find empty chats"_q),
			st::settingsButton,
			{ &st::menuIconClear }
		)->setClickedCallback([=] {
			ShowEmptyChatsBox(controller);
		});
		content->add(
			object_ptr<Ui::FlatLabel>(
				content,
				Tr::Value(
					QString::fromUtf8("Сканирует все личные переписки с людьми за всё время и находит чаты, в которых от 0 до 3 сообщений, показывает их содержимое и позволяет быстро удалить ненужные диалоги."),
					u"Scans all private chats with people across all time, finds chats with 0 to 3 messages, previews their messages, and lets you quickly delete unwanted conversations."_q),
				st::boxDividerLabel),
			style::margins(
				st::boxRowPadding.left(),
				0,
				st::boxRowPadding.right(),
				10));

		::Settings::AddButtonWithIcon(
			content,
			Tr::Value(
				QString::fromUtf8("Найти переписки со спам-ботами и удалёнными аккаунтами"),
				u"Find spam bots & deleted accounts"_q),
			st::settingsButton,
			{ &st::menuIconBot }
		)->setClickedCallback([=] {
			ShowSpamBotsAndDeletedBox(controller);
		});
		content->add(
			object_ptr<Ui::FlatLabel>(
				content,
				Tr::Value(
					QString::fromUtf8("Находит переписки со спам-ботами (с непрочитанными сообщениями или без ваших ответов) и удалёнными аккаунтами за 1, 3 или 12 месяцев, показывает последние 3 сообщения и позволяет быстро удалить ненужные диалоги."),
					u"Finds chats with spam bots (unread or with no outgoing replies) and deleted accounts over 1, 3, or 12 months, previews the last 3 messages, and lets you delete them."_q),
				st::boxDividerLabel),
			style::margins(
				st::boxRowPadding.left(),
				0,
				st::boxRowPadding.right(),
				10));

		::Settings::AddButtonWithIcon(
			content,
			Tr::Value(
				QString::fromUtf8("Найти в каких группах и каналах я администратор"),
				u"Find groups & channels where I'm admin"_q),
			st::settingsButton,
			{ &st::menuIconAdmin }
		)->setClickedCallback([=] {
			ShowAdminPeersBox(controller);
		});
		content->add(
			object_ptr<Ui::FlatLabel>(
				content,
				Tr::Value(
					QString::fromUtf8("Показывает все ваши группы и каналы (включая архив), разделённые на категории \"Создатель\" и \"Администратор\"."),
					u"Lists all your groups and channels (including archive), split into \"Creator\" and \"Administrator\" categories."_q),
				st::boxDividerLabel),
			style::margins(
				st::boxRowPadding.left(),
				0,
				st::boxRowPadding.right(),
				12));

		box->addButton(tr::lng_close(), [=] {
			box->closeBox();
		});
	}));
}

} // namespace MakuGram::ChannelTools
