#include "makugram/makugram_recent_posts.h"

#include "makugram/makugram_lang.h"
#include "makugram/makugram_settings.h"
#include "apiwrap.h"
#include "base/event_filter.h"
#include "base/unique_qptr.h"
#include "core/application.h"
#include "core/core_settings.h"
#include "data/data_channel.h"
#include "data/data_changes.h"
#include "data/data_document.h"
#include "data/data_groups.h"
#include "data/data_media_types.h"
#include "data/data_message_reactions.h"
#include "data/data_messages.h"
#include "data/data_peer.h"
#include "data/data_photo.h"
#include "data/data_session.h"
#include "history/history.h"
#include "history/history_item.h"
#include "history/view/history_view_element.h"
#include "history/view/history_view_list_widget.h"
#include "lang/lang_keys.h"
#include "main/main_session.h"
#include "ui/boxes/confirm_box.h"
#include "ui/effects/animations.h"
#include "ui/chat/chat_style.h"
#include "ui/chat/chat_theme.h"
#include "ui/click_handler.h"
#include "ui/empty_userpic.h"
#include "ui/painter.h"
#include "ui/widgets/buttons.h"
#include "ui/widgets/elastic_scroll.h"
#include "ui/widgets/fields/input_field.h"
#include "ui/widgets/labels.h"
#include "ui/widgets/popup_menu.h"
#include "ui/widgets/scroll_area.h"
#include "ui/widgets/shadow.h"
#include "ui/wrap/vertical_layout.h"
#include "window/section_memento.h"
#include "window/section_widget.h"
#include "window/window_adaptive.h"
#include "window/window_columns.h"
#include "window/window_session_controller.h"
#include "styles/style_boxes.h"
#include "styles/style_chat.h"
#include "styles/style_chat_helpers.h"
#include "styles/style_dialogs.h"
#include "styles/style_info.h"
#include "styles/style_layers.h"
#include "styles/style_menu_icons.h"
#include "styles/style_settings.h"
#include "styles/style_widgets.h"
#include "styles/style_window.h"

#include <QtCore/QDateTime>
#include <QtCore/QDir>
#include <QtCore/QFile>
#include <QtCore/QHash>
#include <QtCore/QJsonArray>
#include <QtCore/QJsonDocument>
#include <QtCore/QJsonObject>
#include <QtCore/QPointer>
#include <QtCore/QSet>
#include <QtCore/QStandardPaths>
#include <QtCore/QTimer>
#include <QtGui/QKeyEvent>
#include <QtGui/QMouseEvent>
#include <QtGui/QPainter>

#include <algorithm>
#include <memory>
#include <vector>

namespace MakuGram::RecentPosts {
namespace {

constexpr auto kMaxStoredPosts = 500;
constexpr auto kRecordThrottleSameChannelSeconds = 120;
constexpr auto kRecordThrottleOtherChannelSeconds = 3;

struct RecentPostEntry {
	quint64 channelPeerId = 0;
	quint64 channelBareId = 0;
	QString channelTitle;
	QString channelUsername;
	qint64 msgId = 0;
	qint64 postDate = 0;
	qint64 viewedAt = 0;
	qint64 viewedAtMs = 0;
	QString text;
	QString mediaLabel;
};

struct ChannelRankEntry {
	quint64 peerId = 0;
	quint64 bareId = 0;
	QString title;
	QString username;
	int count = 0;
	qint64 latestViewed = 0;
};

struct AccountStore {
	bool loaded = false;
	bool dirty = false;
	qint64 lastViewedAtMs = 0;
	quint64 lastRecordedChannelPeerId = 0;
	std::vector<RecentPostEntry> entries;
	QHash<QString, qint64> lastRecorded;
};

QHash<quint64, AccountStore> &Stores() {
	static QHash<quint64, AccountStore> stores;
	return stores;
}

QSet<const HistoryView::ElementDelegate*> &ActiveDelegates() {
	static QSet<const HistoryView::ElementDelegate*> delegates;
	return delegates;
}

std::vector<FullMsgId> &PendingMediaPlaylist() {
	static std::vector<FullMsgId> items;
	return items;
}

rpl::event_stream<quint64> &StoreUpdates() {
	static rpl::event_stream<quint64> updates;
	return updates;
}

bool &SaveScheduled() {
	static bool scheduled = false;
	return scheduled;
}

QString StoragePathForAccount(quint64 accountUserId) {
	const auto dirPath = QStandardPaths::writableLocation(
		QStandardPaths::AppDataLocation) + u"/MakuGram"_q;
	QDir().mkpath(dirPath);
	return dirPath + u"/recent_read_posts_%1.json"_q.arg(accountUserId);
}

QString MakeKey(quint64 peerId, qint64 msgId) {
	return u"%1:%2"_q.arg(peerId).arg(msgId);
}

void PruneEntries(std::vector<RecentPostEntry> &entries) {
	const auto hours = Settings::instance().recentReadPostsRetentionHours();
	const auto cutoff = QDateTime::currentSecsSinceEpoch()
		- qint64(hours) * 3600;
	entries.erase(
		std::remove_if(entries.begin(), entries.end(), [&](const RecentPostEntry &e) {
			return e.viewedAt < cutoff || e.channelPeerId == 0 || e.msgId <= 0;
		}),
		entries.end());
	std::stable_sort(entries.begin(), entries.end(), [](const RecentPostEntry &a, const RecentPostEntry &b) {
		const auto ams = a.viewedAtMs ? a.viewedAtMs : (a.viewedAt * 1000);
		const auto bms = b.viewedAtMs ? b.viewedAtMs : (b.viewedAt * 1000);
		return ams > bms;
	});
	if (int(entries.size()) > kMaxStoredPosts) {
		entries.resize(kMaxStoredPosts);
	}
}

void SaveAccountStore(quint64 accountUserId, AccountStore &store) {
	PruneEntries(store.entries);
	QJsonArray arr;
	for (const auto &e : store.entries) {
		QJsonObject obj;
		obj[u"peer"_q] = QString::number(e.channelPeerId);
		obj[u"cid"_q] = QString::number(e.channelBareId);
		obj[u"title"_q] = e.channelTitle;
		obj[u"user"_q] = e.channelUsername;
		obj[u"msg"_q] = e.msgId;
		obj[u"pdate"_q] = e.postDate;
		obj[u"vdate"_q] = e.viewedAt;
		obj[u"vdate_ms"_q] = e.viewedAtMs ? e.viewedAtMs : (e.viewedAt * 1000);
		obj[u"text"_q] = e.text;
		obj[u"media"_q] = e.mediaLabel;
		arr.append(obj);
	}
	const auto path = StoragePathForAccount(accountUserId);
	QFile f(path);
	if (f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
		f.write(QJsonDocument(arr).toJson(QJsonDocument::Compact));
		f.close();
	}
	store.dirty = false;
}

void ScheduleSave() {
	if (SaveScheduled()) {
		return;
	}
	SaveScheduled() = true;
	QTimer::singleShot(1500, [] {
		SaveScheduled() = false;
		auto &stores = Stores();
		for (auto it = stores.begin(); it != stores.end(); ++it) {
			if (it.value().dirty) {
				SaveAccountStore(it.key(), it.value());
			}
		}
	});
}

AccountStore &EnsureLoaded(quint64 accountUserId) {
	auto &store = Stores()[accountUserId];
	if (store.loaded) {
		return store;
	}
	store.loaded = true;
	const auto path = StoragePathForAccount(accountUserId);
	QFile f(path);
	if (!f.open(QIODevice::ReadOnly)) {
		return store;
	}
	const auto doc = QJsonDocument::fromJson(f.readAll());
	f.close();
	if (!doc.isArray()) {
		return store;
	}
	for (const auto &val : doc.array()) {
		const auto obj = val.toObject();
		RecentPostEntry e;
		e.channelPeerId = obj[u"peer"_q].toString().toULongLong();
		e.channelBareId = obj[u"cid"_q].toString().toULongLong();
		e.channelTitle = obj[u"title"_q].toString();
		e.channelUsername = obj[u"user"_q].toString();
		e.msgId = obj[u"msg"_q].toVariant().toLongLong();
		e.postDate = obj[u"pdate"_q].toVariant().toLongLong();
		e.viewedAt = obj[u"vdate"_q].toVariant().toLongLong();
		e.viewedAtMs = obj[u"vdate_ms"_q].toVariant().toLongLong();
		if (e.viewedAtMs <= 0) {
			e.viewedAtMs = e.viewedAt * 1000;
		}
		if (e.viewedAtMs > store.lastViewedAtMs) {
			store.lastViewedAtMs = e.viewedAtMs;
		}
		e.text = obj[u"text"_q].toString();
		e.mediaLabel = obj[u"media"_q].toString();
		if (e.channelPeerId > 0 && e.msgId > 0) {
			store.entries.push_back(std::move(e));
		}
	}
	const auto before = store.entries.size();
	PruneEntries(store.entries);
	if (store.entries.size() != before) {
		store.dirty = true;
		ScheduleSave();
	}
	return store;
}

QString DetectMediaLabel(not_null<HistoryItem*> item) {
	const auto media = item->media();
	if (!media) {
		return QString();
	}
	if (media->photo()) {
		return Tr::Get(QString::fromUtf8("Фото"), u"Photo"_q);
	}
	if (const auto doc = media->document()) {
		if (doc->isGifv()) {
			return u"GIF"_q;
		}
		if (doc->isVideoMessage()) {
			return Tr::Get(QString::fromUtf8("Видеосообщение"), u"Video message"_q);
		}
		if (doc->isVideoFile()) {
			return Tr::Get(QString::fromUtf8("Видео"), u"Video"_q);
		}
		if (doc->isVoiceMessage()) {
			return Tr::Get(QString::fromUtf8("Голосовое"), u"Voice"_q);
		}
		if (doc->isAudioFile()) {
			return Tr::Get(QString::fromUtf8("Аудио"), u"Audio"_q);
		}
		if (doc->sticker()) {
			return Tr::Get(QString::fromUtf8("Стикер"), u"Sticker"_q);
		}
		return Tr::Get(QString::fromUtf8("Файл"), u"File"_q);
	}
	if (media->poll()) {
		return Tr::Get(QString::fromUtf8("Опрос"), u"Poll"_q);
	}
	return Tr::Get(QString::fromUtf8("Медиа"), u"Media"_q);
}

class RecentPostsMemento;

class RecentPostsSection final
	: public Window::SectionWidget
	, private HistoryView::WindowListDelegate {
public:
	RecentPostsSection(
		QWidget *parent,
		not_null<Window::SessionController*> controller);
	~RecentPostsSection() override;

	Dialogs::RowDescriptor activeChat() const override {
		return {};
	}

	bool hasTopBarShadow() const override {
		return true;
	}

	bool showInternal(
		not_null<Window::SectionMemento*> memento,
		const Window::SectionShow &params) override;
	bool sameTypeAs(not_null<Window::SectionMemento*> memento) override;
	std::shared_ptr<Window::SectionMemento> createMemento() override;

	bool floatPlayerHandleWheelEvent(QEvent *e) override;
	QRect floatPlayerAvailableRect() override;

	HistoryView::Context listContext() override;
	bool listScrollTo(int top, bool syntetic = true) override;
	void listCancelRequest() override;
	void listDeleteRequest() override;
	void listTryProcessKeyInput(not_null<QKeyEvent*> e) override;
	rpl::producer<Data::MessagesSlice> listSource(
		Data::MessagePosition aroundId,
		int limitBefore,
		int limitAfter) override;
	bool listAllowsMultiSelect() override;
	bool listIsItemGoodForSelection(not_null<HistoryItem*> item) override;
	bool listIsLessInOrder(
		not_null<HistoryItem*> first,
		not_null<HistoryItem*> second) override;
	void listSelectionChanged(HistoryView::SelectedItems &&items) override;
	void listMarkReadTill(not_null<HistoryItem*> item) override;
	void listMarkContentsRead(
		const base::flat_set<not_null<HistoryItem*>> &items) override;
	HistoryView::MessagesBarData listMessagesBar(
		const std::vector<not_null<HistoryView::Element*>> &elements,
		bool markLastAsRead) override;
	void listContentRefreshed() override;
	void listUpdateDateLink(
		ClickHandlerPtr &link,
		not_null<HistoryView::Element*> view) override;
	bool listElementHideReply(
		not_null<const HistoryView::Element*> view) override;
	bool listElementShownUnread(
		not_null<const HistoryView::Element*> view) override;
	bool listIsGoodForAroundPosition(
		not_null<const HistoryView::Element*> view) override;
	void listSendBotCommand(
		const QString &command,
		const FullMsgId &context) override;
	void listSearch(
		const QString &query,
		const FullMsgId &context) override;
	void listHandleViaClick(not_null<UserData*> bot) override;
	not_null<Ui::ChatTheme*> listChatTheme() override;
	HistoryView::CopyRestrictionType listCopyRestrictionType(
		HistoryItem *item) override;
	HistoryView::CopyRestrictionType listCopyMediaRestrictionType(
		not_null<HistoryItem*> item) override;
	HistoryView::CopyRestrictionType listSelectRestrictionType() override;
	auto listAllowedReactionsValue()
		-> rpl::producer<Data::AllowedReactions> override;
	void listShowPremiumToast(not_null<DocumentData*> document) override;
	void listOpenPhoto(
		not_null<PhotoData*> photo,
		FullMsgId context) override;
	void listOpenDocument(
		not_null<DocumentData*> document,
		FullMsgId context,
		bool showInMediaView) override;
	void listPaintEmpty(
		QPainter &p,
		const Ui::ChatPaintContext &context) override;
	QString listElementAuthorRank(
		not_null<const HistoryView::Element*> view) override;
	bool listElementHideTopicButton(
		not_null<const HistoryView::Element*> view) override;
	History *listTranslateHistory() override;
	void listAddTranslatedItems(
		not_null<HistoryView::TranslateTracker*> tracker) override;
	Ui::ElasticScroll *listScrollArea() const override;

protected:
	void resizeEvent(QResizeEvent *e) override;
	void paintEvent(QPaintEvent *e) override;
	void keyPressEvent(QKeyEvent *e) override;
	void showFinishedHook() override;
	void doSetInnerFocus() override;

private:
	void ensureNoBackgroundChatFocus();
	void setupTopBar();
	void setupSearchBar();
	void setupInfoPanel();
	void rebuildInfoChannels();
	void updateInfoChildrenWidths(int panelWidth);
	int desiredInfoPanelWidth(int totalWidth) const;
	void updateControlsGeometry();
	void updateInnerVisibleArea();
	void scrollToBottomIfNeeded();
	void resetEmptyReveal();
	void onScroll();
	void pushCurrentSlice();
	void fetchMissingLiveMessages();
	void toggleSearch(bool shown);
	void toggleInfoPanel(bool shown);
	void confirmClearHistory();
	Data::MessagesSlice buildSlice();
	[[nodiscard]] std::vector<FullMsgId> collectViewableMediaIds(
		FullMsgId clickedId) const;

	std::shared_ptr<Ui::ChatTheme> _theme;
	Ui::RpWidget *_topBar = nullptr;
	Ui::IconButton *_backBtn = nullptr;
	Ui::IconButton *_searchBtn = nullptr;
	Ui::RpWidget *_clearBtn = nullptr;
	bool _clearHovered = false;
	Ui::IconButton *_infoBtn = nullptr;
	Ui::PlainShadow *_topShadow = nullptr;

	Ui::RpWidget *_searchBar = nullptr;
	Ui::InputField *_searchField = nullptr;
	Ui::IconButton *_searchCloseBtn = nullptr;
	Ui::PlainShadow *_searchShadow = nullptr;
	bool _searchShown = false;

	std::unique_ptr<Ui::ElasticScroll> _scroll;
	QPointer<HistoryView::ListWidget> _inner;
	bool _skipScrollEvent = false;
	bool _needScrollToBottom = true;
	bool _innerSawPress = false;

	Ui::RpWidget *_infoPanel = nullptr;
	Ui::PlainShadow *_infoLeftShadow = nullptr;
	Ui::RpWidget *_infoSplitter = nullptr;
	bool _draggingSplitter = false;
	int _dragStartGlobalX = 0;
	int _dragStartWidth = 0;
	Ui::RpWidget *_infoHeader = nullptr;
	Ui::IconButton *_infoCloseBtn = nullptr;
	Ui::PlainShadow *_infoHeaderShadow = nullptr;
	Ui::ScrollArea *_infoScroll = nullptr;
	Ui::VerticalLayout *_infoContent = nullptr;

	rpl::event_stream<Data::MessagesSlice> _sliceStream;
	base::flat_map<FullMsgId, int> _orderMap;
	std::vector<FullMsgId> _currentSliceIds;
	base::unique_qptr<Ui::PopupMenu> _contextMenu;
	QSet<quint64> _fetchedChannels;
	QSet<QString> _resolvedUsernames;
	quint64 _selectedChannelPeerId = 0;
	QString _selectedChannelTitle;
	int _totalCount = 0;
	int _shownCount = 0;
	int _channelsCount = 0;
	bool _fetchingPending = false;
	QTimer _emptyRevealTimer;
	bool _emptyRevealReady = false;
	Ui::Animations::Simple _emptyOpacityAnim;
};

class RecentPostsMemento final : public Window::SectionMemento {
public:
	object_ptr<Window::SectionWidget> createWidget(
			QWidget *parent,
			not_null<Window::SessionController*> controller,
			Window::Column column,
			const QRect &geometry) override {
		auto result = object_ptr<RecentPostsSection>(parent, controller);
		result->setGeometry(geometry);
		return result;
	}
};

RecentPostsSection::RecentPostsSection(
	QWidget *parent,
	not_null<Window::SessionController*> controller)
: Window::SectionWidget(parent, controller)
, HistoryView::WindowListDelegate(controller)
, _theme(controller->defaultChatTheme())
, _scroll(std::make_unique<Ui::ElasticScroll>(
	this,
	controller->chatStyle()->value(lifetime(), st::historyScroll))) {
	ClickHandler::clearActive();
	ClickHandler::unpressed();

	controller->setChatStyleTheme(_theme);
	controller->chatStyle()->paletteChanged() | rpl::on_next([=] {
		_scroll->updateBars();
	}, _scroll->lifetime());

	setupTopBar();
	setupSearchBar();
	setupInfoPanel();

	_scroll->setHandleTouch(false);
	_inner = _scroll->setOwnedWidget(object_ptr<HistoryView::ListWidget>(
		this,
		&controller->session(),
		static_cast<HistoryView::ListDelegate*>(this)));
	RegisterRecentPostsDelegate(_inner);
	_inner->lower();
	_scroll->setOverscrollBg(QColor(0, 0, 0, 0));
	_scroll->show();

	base::install_event_filter(_inner, [=](not_null<QEvent*> e) {
		const auto t = e->type();
		if (t == QEvent::Show || t == QEvent::Hide) {
			_innerSawPress = false;
			ClickHandler::clearActive();
			ClickHandler::unpressed();
		} else if (t == QEvent::MouseButtonPress) {
			_innerSawPress = true;
		} else if ((t == QEvent::MouseButtonRelease || t == QEvent::MouseButtonDblClick)
			&& !_innerSawPress) {
			ClickHandler::clearActive();
			ClickHandler::unpressed();
			return base::EventFilterResult::Cancel;
		} else if (t == QEvent::MouseButtonRelease) {
			_innerSawPress = false;
		}
		return base::EventFilterResult::Continue;
	});

	_scroll->scrolls() | rpl::on_next([=] {
		onScroll();
	}, _scroll->lifetime());

	_topShadow = Ui::CreateChild<Ui::PlainShadow>(this);
	_topShadow->show();
	_topBar->raise();
	_searchBar->raise();
	_searchShadow->raise();
	_topShadow->raise();
	_infoPanel->raise();
	_infoLeftShadow->raise();
	_infoSplitter->raise();

	controller->adaptive().value() | rpl::on_next([=] {
		updateControlsGeometry();
	}, lifetime());

	controller->columns().thirdSectionInfoEnabledValue() | rpl::on_next([=](bool) {
		updateControlsGeometry();
	}, lifetime());

	controller->columns().thirdColumnWidthChanges() | rpl::on_next([=](int) {
		updateControlsGeometry();
	}, lifetime());

	const auto session = &controller->session();
	const auto accountId = session->userId().bare;

	session->changes().peerUpdates(
		Data::PeerUpdate::Flag::Photo | Data::PeerUpdate::Flag::Name
	) | rpl::on_next([=] {
		if (_infoContent) {
			for (const auto child : _infoContent->children()) {
				if (const auto w = qobject_cast<QWidget*>(child)) {
					w->update();
				}
			}
		}
	}, lifetime());

	StoreUpdates().events() | rpl::on_next([=](quint64 accId) {
		if (accId == accountId) {
			fetchMissingLiveMessages();
			rebuildInfoChannels();
			pushCurrentSlice();
		}
	}, lifetime());

	Settings::instance().recentReadPostsRetentionHoursChanges() | rpl::on_next([=] {
		rebuildInfoChannels();
		pushCurrentSlice();
	}, lifetime());

	_emptyRevealTimer.setSingleShot(true);
	QObject::connect(&_emptyRevealTimer, &QTimer::timeout, this, [=] {
		if (_fetchingPending) {
			_emptyRevealTimer.start(500);
			return;
		}
		if (_shownCount == 0 && !_emptyRevealReady) {
			_emptyRevealReady = true;
			_emptyOpacityAnim.start(
				[=] {
					if (_inner) {
						_inner->update();
					}
					update();
				},
				0.,
				1.,
				300);
		}
	});
	resetEmptyReveal();

	ensureNoBackgroundChatFocus();
	fetchMissingLiveMessages();
	rebuildInfoChannels();
	HistoryView::ListMemento initialMemento(Data::MaxMessagePosition);
	_inner->restoreState(&initialMemento);
}

RecentPostsSection::~RecentPostsSection() {
	if (_inner) {
		UnregisterRecentPostsDelegate(_inner);
	}
}

void RecentPostsSection::ensureNoBackgroundChatFocus() {
	if (controller()->activeChatCurrent()) {
		controller()->setActiveChatEntry(Dialogs::RowDescriptor());
	}
}

void RecentPostsSection::showFinishedHook() {
	_innerSawPress = false;
	ClickHandler::clearActive();
	ClickHandler::unpressed();
	ensureNoBackgroundChatFocus();
	scrollToBottomIfNeeded();
	crl::on_main(this, [=] {
		scrollToBottomIfNeeded();
	});
}

bool RecentPostsSection::showInternal(
		not_null<Window::SectionMemento*> memento,
		const Window::SectionShow &params) {
	if (dynamic_cast<RecentPostsMemento*>(memento.get())) {
		_innerSawPress = false;
		_needScrollToBottom = true;
		resetEmptyReveal();
		ClickHandler::clearActive();
		ClickHandler::unpressed();
		ensureNoBackgroundChatFocus();
		fetchMissingLiveMessages();
		rebuildInfoChannels();
		pushCurrentSlice();
		scrollToBottomIfNeeded();
		return true;
	}
	return false;
}

bool RecentPostsSection::sameTypeAs(not_null<Window::SectionMemento*> memento) {
	return dynamic_cast<RecentPostsMemento*>(memento.get()) != nullptr;
}

std::shared_ptr<Window::SectionMemento> RecentPostsSection::createMemento() {
	return std::make_shared<RecentPostsMemento>();
}

bool RecentPostsSection::floatPlayerHandleWheelEvent(QEvent *e) {
	return _scroll->viewportEvent(e);
}

QRect RecentPostsSection::floatPlayerAvailableRect() {
	return mapToGlobal(_scroll->geometry());
}

int RecentPostsSection::desiredInfoPanelWidth(int totalWidth) const {
	const auto saved = controller()->columns().thirdColumnWidth();
	const auto base = (saved > 0) ? saved : st::columnMinimalWidthThird;
	const auto maxAllowed = std::min(
		st::columnMaximalWidthThird,
		std::max(st::columnMinimalWidthThird, totalWidth - style::ConvertScale(360)));
	return std::clamp(base, st::columnMinimalWidthThird, maxAllowed);
}

void RecentPostsSection::setupTopBar() {
	_topBar = Ui::CreateChild<Ui::RpWidget>(this);
	_topBar->setFixedHeight(st::topBarHeight);

	_backBtn = Ui::CreateChild<Ui::IconButton>(_topBar, st::historyTopBarBack);
	_backBtn->setClickedCallback([=] {
		controller()->showBackFromStack();
	});

	_searchBtn = Ui::CreateChild<Ui::IconButton>(_topBar, st::topBarSearch);
	_searchBtn->setClickedCallback([=] {
		toggleSearch(!_searchShown);
	});

	_clearBtn = Ui::CreateChild<Ui::RpWidget>(_topBar);
	const auto clearLabel = Tr::Get(
		QString::fromUtf8("Очистить историю"),
		u"Clear history"_q);
	const auto clearTextW = st::normalFont->width(clearLabel);
	const auto clearBtnW = style::ConvertScale(10)
		+ st::menuIconDelete.width()
		+ style::ConvertScale(6)
		+ clearTextW
		+ style::ConvertScale(10);
	_clearBtn->resize(clearBtnW, style::ConvertScale(34));
	_clearBtn->setCursor(style::cur_pointer);
	_clearBtn->setMouseTracking(true);
	_clearBtn->paintRequest() | rpl::on_next([=] {
		auto p = QPainter(_clearBtn);
		auto hq = PainterHighQualityEnabler(p);
		if (_clearHovered) {
			p.setPen(Qt::NoPen);
			p.setBrush(st::windowBgOver);
			p.drawRoundedRect(_clearBtn->rect(), style::ConvertScale(6), style::ConvertScale(6));
		}
		const auto iconX = style::ConvertScale(8);
		const auto iconY = (_clearBtn->height() - st::menuIconDelete.height()) / 2;
		st::menuIconDelete.paint(
			p,
			iconX,
			iconY,
			_clearBtn->width(),
			_clearHovered ? st::windowFg->c : st::windowSubTextFg->c);
		const auto textX = iconX + st::menuIconDelete.width() + style::ConvertScale(6);
		p.setFont(st::normalFont);
		p.setPen(_clearHovered ? st::windowFg : st::windowSubTextFg);
		p.drawText(
			QRect(textX, 0, _clearBtn->width() - textX - style::ConvertScale(6), _clearBtn->height()),
			Qt::AlignLeft | Qt::AlignVCenter,
			clearLabel);
	}, _clearBtn->lifetime());
	_clearBtn->events() | rpl::on_next([=](not_null<QEvent*> e) {
		if (e->type() == QEvent::Enter) {
			_clearHovered = true;
			_clearBtn->update();
		} else if (e->type() == QEvent::Leave) {
			_clearHovered = false;
			_clearBtn->update();
		} else if (e->type() == QEvent::MouseButtonRelease) {
			const auto me = static_cast<QMouseEvent*>(e.get());
			if (me->button() == Qt::LeftButton) {
				confirmClearHistory();
			}
		}
	}, _clearBtn->lifetime());

	_infoBtn = Ui::CreateChild<Ui::IconButton>(_topBar, st::topBarInfo);
	_infoBtn->setClickedCallback([=] {
		toggleInfoPanel(!controller()->columns().thirdSectionInfoEnabled());
	});

	_topBar->paintRequest() | rpl::on_next([=] {
		auto p = QPainter(_topBar);
		p.fillRect(_topBar->rect(), st::topBarBg);

		const auto showBack = !_backBtn->isHidden();
		const auto avatarLeft = showBack
			? (_backBtn->x() + _backBtn->width() + style::ConvertScale(2))
			: style::ConvertScale(16);
		const auto avatarSize = style::ConvertScale(38);
		const auto avatarTop = (_topBar->height() - avatarSize) / 2;

		{
			auto hq = PainterHighQualityEnabler(p);
			QLinearGradient grad(avatarLeft, avatarTop, avatarLeft, avatarTop + avatarSize);
			grad.setColorAt(0.0, QColor(0x52, 0xB3, 0xF7));
			grad.setColorAt(1.0, QColor(0x2A, 0x83, 0xE6));
			p.setPen(Qt::NoPen);
			p.setBrush(grad);
			p.drawEllipse(QRect(avatarLeft, avatarTop, avatarSize, avatarSize));

			const auto &ic = st::menuIconArticle;
			ic.paint(
				p,
				avatarLeft + (avatarSize - ic.width()) / 2,
				avatarTop + (avatarSize - ic.height()) / 2,
				_topBar->width(),
				QColor(255, 255, 255));
		}

		const auto textLeft = avatarLeft + avatarSize + style::ConvertScale(12);
		const auto rightBound = _searchBtn->x() - style::ConvertScale(8);
		const auto availW = std::max(style::ConvertScale(60), rightBound - textLeft);

		p.setFont(st::semiboldFont);
		p.setPen(st::windowBoldFg);
		const auto titleText = Tr::Get(
			QString::fromUtf8("Недавно прочитанные"),
			u"Recently Read"_q);
		p.drawText(
			QRect(textLeft, style::ConvertScale(8), availW, style::ConvertScale(20)),
			Qt::AlignLeft | Qt::AlignVCenter,
			st::semiboldFont->elided(titleText, availW));

		const auto retentionH = Settings::instance().recentReadPostsRetentionHours();
		const auto periodText = (retentionH <= 24)
			? Tr::Get(QString::fromUtf8("24 часа"), u"24 hours"_q)
			: (retentionH <= 72)
			? Tr::Get(QString::fromUtf8("3 дня"), u"3 days"_q)
			: Tr::Get(QString::fromUtf8("неделю"), u"1 week"_q);
		QString subText;
		if (_selectedChannelPeerId != 0 && !_selectedChannelTitle.isEmpty()) {
			subText = u"%1 (%2)"_q.arg(_selectedChannelTitle).arg(_shownCount);
		} else if (_searchShown && _searchField && !_searchField->getLastText().trimmed().isEmpty()) {
			subText = Tr::Get(
				QString::fromUtf8("Найдено: %1 из %2").arg(_shownCount).arg(_totalCount),
				u"Found: %1 of %2"_q.arg(_shownCount).arg(_totalCount));
		} else {
			subText = Tr::Get(
				QString::fromUtf8("Постов за %1: %2").arg(periodText).arg(_totalCount),
				u"Posts (%1): %2"_q.arg(periodText).arg(_totalCount));
		}
		p.setFont(st::dialogsTextFont);
		p.setPen(st::windowSubTextFg);
		p.drawText(
			QRect(textLeft, style::ConvertScale(28), availW, style::ConvertScale(18)),
			Qt::AlignLeft | Qt::AlignVCenter,
			st::dialogsTextFont->elided(subText, availW));
	}, _topBar->lifetime());
	_topBar->show();
}

void RecentPostsSection::setupSearchBar() {
	_searchBar = Ui::CreateChild<Ui::RpWidget>(this);
	_searchBar->resize(0, style::ConvertScale(66));
	_searchBar->hide();

	_searchField = Ui::CreateChild<Ui::InputField>(
		_searchBar,
		st::defaultInputField,
		Tr::Value(
			QString::fromUtf8("Поиск по постам и каналам..."),
			u"Search posts and channels..."_q),
		QString());
	_searchCloseBtn = Ui::CreateChild<Ui::IconButton>(_searchBar, st::boxTitleClose);
	_searchCloseBtn->setClickedCallback([=] {
		toggleSearch(false);
	});

	_searchField->changes() | rpl::on_next([=] {
		pushCurrentSlice();
		_topBar->update();
	}, _searchField->lifetime());

	_searchBar->paintRequest() | rpl::on_next([=] {
		auto p = QPainter(_searchBar);
		p.fillRect(_searchBar->rect(), st::topBarBg);
	}, _searchBar->lifetime());

	_searchShadow = Ui::CreateChild<Ui::PlainShadow>(this);
	_searchShadow->hide();
}

void RecentPostsSection::setupInfoPanel() {
	_infoPanel = Ui::CreateChild<Ui::RpWidget>(this);
	_infoPanel->paintRequest() | rpl::on_next([=] {
		auto p = QPainter(_infoPanel);
		p.fillRect(_infoPanel->rect(), st::windowBg);
	}, _infoPanel->lifetime());

	_infoLeftShadow = Ui::CreateChild<Ui::PlainShadow>(this);

	_infoSplitter = Ui::CreateChild<Ui::RpWidget>(this);
	_infoSplitter->setCursor(style::cur_sizehor);
	_infoSplitter->events() | rpl::on_next([=](not_null<QEvent*> e) {
		if (e->type() == QEvent::MouseButtonPress) {
			const auto me = static_cast<QMouseEvent*>(e.get());
			if (me->button() == Qt::LeftButton) {
				_draggingSplitter = true;
				_dragStartGlobalX = me->globalPosition().toPoint().x();
				_dragStartWidth = desiredInfoPanelWidth(width());
			}
		} else if (e->type() == QEvent::MouseMove && _draggingSplitter) {
			const auto me = static_cast<QMouseEvent*>(e.get());
			const auto dx = _dragStartGlobalX - me->globalPosition().toPoint().x();
			const auto maxAllowed = std::min(
				st::columnMaximalWidthThird,
				std::max(st::columnMinimalWidthThird, width() - style::ConvertScale(360)));
			const auto newWidth = std::clamp(
				_dragStartWidth + dx,
				st::columnMinimalWidthThird,
				maxAllowed);
			if (newWidth != controller()->columns().thirdColumnWidth()) {
				controller()->columns().setThirdColumnWidth(newWidth);
			}
		} else if (e->type() == QEvent::MouseButtonRelease && _draggingSplitter) {
			_draggingSplitter = false;
			Core::App().saveSettingsDelayed();
		}
	}, _infoSplitter->lifetime());

	_infoHeader = Ui::CreateChild<Ui::RpWidget>(_infoPanel);
	_infoHeader->setFixedHeight(st::topBarHeight);
	_infoCloseBtn = Ui::CreateChild<Ui::IconButton>(_infoHeader, st::boxTitleClose);
	_infoCloseBtn->setClickedCallback([=] {
		toggleInfoPanel(false);
	});
	_infoHeader->paintRequest() | rpl::on_next([=] {
		auto p = QPainter(_infoHeader);
		p.fillRect(_infoHeader->rect(), st::topBarBg);
		p.setFont(st::semiboldFont);
		p.setPen(st::windowBoldFg);
		p.drawText(
			QRect(
				style::ConvertScale(18),
				0,
				_infoHeader->width() - style::ConvertScale(24) - _infoCloseBtn->width(),
				_infoHeader->height()),
			Qt::AlignLeft | Qt::AlignVCenter,
			Tr::Get(QString::fromUtf8("Информация"), u"Info"_q));
	}, _infoHeader->lifetime());
	_infoHeader->show();

	_infoHeaderShadow = Ui::CreateChild<Ui::PlainShadow>(_infoPanel);
	_infoHeaderShadow->show();

	_infoScroll = Ui::CreateChild<Ui::ScrollArea>(_infoPanel, st::historyScroll);
	_infoContent = _infoScroll->setOwnedWidget(object_ptr<Ui::VerticalLayout>(_infoScroll));
	_infoScroll->show();
}

void RecentPostsSection::updateInfoChildrenWidths(int panelWidth) {
	if (!_infoContent || panelWidth <= 0) {
		return;
	}
	_infoContent->resizeToWidth(panelWidth);
	for (const auto child : _infoContent->children()) {
		if (const auto w = qobject_cast<QWidget*>(child)) {
			if (w->width() != panelWidth) {
				w->resize(panelWidth, w->height());
			}
			w->update();
		}
	}
}

void RecentPostsSection::rebuildInfoChannels() {
	if (!_infoContent) {
		return;
	}
	const auto session = &controller()->session();
	const auto accountUserId = session->userId().bare;
	auto &st = EnsureLoaded(accountUserId);
	PruneEntries(st.entries);

	QHash<quint64, ChannelRankEntry> grouped;
	for (const auto &e : st.entries) {
		auto &g = grouped[e.channelPeerId];
		if (g.peerId == 0) {
			g.peerId = e.channelPeerId;
			g.bareId = e.channelBareId;
			g.title = e.channelTitle;
			g.username = e.channelUsername;
			g.latestViewed = e.viewedAt;
		} else if (e.viewedAt > g.latestViewed) {
			g.latestViewed = e.viewedAt;
			if (!e.channelTitle.isEmpty()) {
				g.title = e.channelTitle;
			}
		}
		++g.count;
	}

	std::vector<ChannelRankEntry> ranked;
	ranked.reserve(grouped.size());
	bool selectedStillExists = false;
	for (auto it = grouped.begin(); it != grouped.end(); ++it) {
		if (it.value().peerId == _selectedChannelPeerId) {
			selectedStillExists = true;
			_selectedChannelTitle = it.value().title;
		}
		ranked.push_back(it.value());
	}
	if (_selectedChannelPeerId != 0 && !selectedStillExists) {
		_selectedChannelPeerId = 0;
		_selectedChannelTitle.clear();
	}
	std::sort(ranked.begin(), ranked.end(), [](const ChannelRankEntry &a, const ChannelRankEntry &b) {
		if (a.count != b.count) {
			return a.count > b.count;
		}
		return a.latestViewed > b.latestViewed;
	});

	_channelsCount = int(ranked.size());
	_totalCount = int(st.entries.size());

	_infoContent->clear();
	const auto panelW = (_infoScroll && _infoScroll->width() > 0)
		? _infoScroll->width()
		: desiredInfoPanelWidth(std::max(width(), style::ConvertScale(800)));

	const auto profileRow = _infoContent->add(
		object_ptr<Ui::RpWidget>(_infoContent),
		style::margins(0, style::ConvertScale(14), 0, style::ConvertScale(14)));
	profileRow->resize(panelW, style::ConvertScale(64));
	const auto totalNow = _totalCount;
	const auto channelsNow = _channelsCount;
	profileRow->paintRequest() | rpl::on_next([=] {
		auto p = QPainter(profileRow);
		auto hq = PainterHighQualityEnabler(p);
		const auto avSize = style::ConvertScale(54);
		const auto avX = style::ConvertScale(18);
		const auto avY = (profileRow->height() - avSize) / 2;

		QLinearGradient grad(avX, avY, avX, avY + avSize);
		grad.setColorAt(0.0, QColor(0x52, 0xB3, 0xF7));
		grad.setColorAt(1.0, QColor(0x2A, 0x83, 0xE6));
		p.setPen(Qt::NoPen);
		p.setBrush(grad);
		p.drawEllipse(QRect(avX, avY, avSize, avSize));

		const auto &ic = st::menuIconArticle;
		ic.paint(
			p,
			avX + (avSize - ic.width()) / 2,
			avY + (avSize - ic.height()) / 2,
			profileRow->width(),
			QColor(255, 255, 255));

		const auto tx = avX + avSize + style::ConvertScale(14);
		const auto tw = std::max(style::ConvertScale(60), profileRow->width() - tx - style::ConvertScale(14));
		p.setFont(st::semiboldFont);
		p.setPen(st::windowBoldFg);
		p.drawText(
			QRect(tx, avY + style::ConvertScale(6), tw, style::ConvertScale(22)),
			Qt::AlignLeft | Qt::AlignVCenter,
			st::semiboldFont->elided(
				Tr::Get(QString::fromUtf8("Недавно прочитанные"), u"Recently Read"_q),
				tw));

		p.setFont(st::normalFont);
		p.setPen(st::windowSubTextFg);
		p.drawText(
			QRect(tx, avY + style::ConvertScale(28), tw, style::ConvertScale(20)),
			Qt::AlignLeft | Qt::AlignVCenter,
			st::normalFont->elided(
				Tr::Get(
					QString::fromUtf8("%1 постов  |  %2 каналов").arg(totalNow).arg(channelsNow),
					u"%1 posts  |  %2 channels"_q.arg(totalNow).arg(channelsNow)),
				tw));
	}, profileRow->lifetime());

	_infoContent->add(
		object_ptr<Ui::PlainShadow>(_infoContent),
		style::margins(0, 0, 0, style::ConvertScale(10)));

	_infoContent->add(
		object_ptr<Ui::FlatLabel>(
			_infoContent,
			Tr::Value(QString::fromUtf8("Топ каналов"), u"Top channels"_q),
			st::defaultSubsectionTitle),
		style::margins(
			style::ConvertScale(18),
			style::ConvertScale(2),
			style::ConvertScale(18),
			style::ConvertScale(6)));

	const auto addAllRow = [&] {
		const auto row = _infoContent->add(object_ptr<Ui::RpWidget>(_infoContent));
		row->resize(panelW, style::ConvertScale(46));
		row->setMouseTracking(true);
		row->setCursor(style::cur_pointer);
		const auto hovered = row->lifetime().make_state<bool>(false);
		const auto isSelected = (_selectedChannelPeerId == 0);
		row->paintRequest() | rpl::on_next([=] {
			auto p = QPainter(row);
			if (isSelected) {
				p.fillRect(row->rect(), st::windowBgRipple);
				p.fillRect(QRect(0, 0, style::ConvertScale(3), row->height()), st::windowBgActive);
			} else if (*hovered) {
				p.fillRect(row->rect(), st::windowBgOver);
			}
			const auto iconSize = style::ConvertScale(28);
			const auto ix = style::ConvertScale(18);
			const auto iy = (row->height() - iconSize) / 2;
			const auto &ic = st::menuIconChannel;
			ic.paint(
				p,
				ix + (iconSize - ic.width()) / 2,
				iy + (iconSize - ic.height()) / 2,
				row->width(),
				isSelected ? st::windowActiveTextFg->c : st::windowSubTextFg->c);

			const auto countStr = QString::number(totalNow);
			p.setFont(st::normalFont);
			const auto countW = st::normalFont->width(countStr);
			const auto tx = ix + iconSize + style::ConvertScale(14);
			const auto tw = std::max(
				style::ConvertScale(40),
				row->width() - tx - countW - style::ConvertScale(26));

			p.setFont(isSelected ? st::semiboldFont : st::normalFont);
			p.setPen(isSelected ? st::windowActiveTextFg : st::windowFg);
			p.drawText(
				QRect(tx, 0, tw, row->height()),
				Qt::AlignLeft | Qt::AlignVCenter,
				(isSelected ? st::semiboldFont : st::normalFont)->elided(
					Tr::Get(QString::fromUtf8("Все каналы"), u"All channels"_q),
					tw));

			p.setFont(st::normalFont);
			p.setPen(isSelected ? st::windowActiveTextFg : st::windowSubTextFg);
			p.drawText(
				QRect(row->width() - style::ConvertScale(18) - countW, 0, countW, row->height()),
				Qt::AlignRight | Qt::AlignVCenter,
				countStr);
		}, row->lifetime());
		row->events() | rpl::on_next([=](not_null<QEvent*> e) {
			if (e->type() == QEvent::Enter) {
				*hovered = true;
				row->update();
			} else if (e->type() == QEvent::Leave) {
				*hovered = false;
				row->update();
			} else if (e->type() == QEvent::MouseButtonRelease) {
				const auto me = static_cast<QMouseEvent*>(e.get());
				if (me->button() == Qt::LeftButton && _selectedChannelPeerId != 0) {
					_selectedChannelPeerId = 0;
					_selectedChannelTitle.clear();
					_needScrollToBottom = true;
					rebuildInfoChannels();
					pushCurrentSlice();
				}
			}
		}, row->lifetime());
	};
	addAllRow();

	if (ranked.empty()) {
		_infoContent->add(
			object_ptr<Ui::FlatLabel>(
				_infoContent,
				Tr::Value(
					QString::fromUtf8("Пока нет просмотренных каналов."),
					u"No viewed channels yet."_q),
				st::boxDividerLabel),
			style::margins(
				style::ConvertScale(18),
				style::ConvertScale(10),
				style::ConvertScale(18),
				style::ConvertScale(10)));
	} else {
		for (const auto &ch : ranked) {
			PeerData *peer = session->data().peerLoaded(PeerId(ch.peerId));
			if (!peer && ch.bareId > 0) {
				peer = session->data().channelLoaded(ChannelId(ch.bareId));
			}
			if (peer) {
				peer->loadUserpic();
			}
			const auto row = _infoContent->add(object_ptr<Ui::RpWidget>(_infoContent));
			row->resize(panelW, style::ConvertScale(46));
			row->setMouseTracking(true);
			row->setCursor(style::cur_pointer);

			struct ChRowState {
				bool hovered = false;
				Ui::PeerUserpicView userpic;
			};
			const auto rstate = row->lifetime().make_state<ChRowState>();
			const auto isSelected = (_selectedChannelPeerId == ch.peerId);
			row->paintRequest() | rpl::on_next([=] {
				auto p = QPainter(row);
				if (isSelected) {
					p.fillRect(row->rect(), st::windowBgRipple);
					p.fillRect(QRect(0, 0, style::ConvertScale(3), row->height()), st::windowBgActive);
				} else if (rstate->hovered) {
					p.fillRect(row->rect(), st::windowBgOver);
				}
				const auto avSize = style::ConvertScale(28);
				const auto ax = style::ConvertScale(18);
				const auto ay = (row->height() - avSize) / 2;
				PeerData *curPeer = session->data().peerLoaded(PeerId(ch.peerId));
				if (!curPeer && ch.bareId > 0) {
					curPeer = session->data().channelLoaded(ChannelId(ch.bareId));
				}
				const auto titleNow = curPeer ? curPeer->name() : ch.title;
				if (curPeer) {
					curPeer->paintUserpic(p, rstate->userpic, ax, ay, avSize);
				} else {
					Ui::EmptyUserpic(
						Ui::EmptyUserpic::UserpicColor(ch.peerId % 7),
						titleNow.isEmpty() ? u"?"_q : titleNow
					).paintCircle(p, ax, ay, row->width(), avSize);
				}

				const auto countStr = QString::number(ch.count);
				p.setFont(st::normalFont);
				const auto countW = st::normalFont->width(countStr);
				const auto tx = ax + avSize + style::ConvertScale(14);
				const auto tw = std::max(
					style::ConvertScale(40),
					row->width() - tx - countW - style::ConvertScale(26));

				const auto &font = isSelected ? st::semiboldFont : st::normalFont;
				p.setFont(font);
				p.setPen(isSelected ? st::windowActiveTextFg : st::windowFg);
				p.drawText(
					QRect(tx, 0, tw, row->height()),
					Qt::AlignLeft | Qt::AlignVCenter,
					font->elided(titleNow, tw));

				p.setFont(st::normalFont);
				p.setPen(isSelected ? st::windowActiveTextFg : st::windowSubTextFg);
				p.drawText(
					QRect(row->width() - style::ConvertScale(18) - countW, 0, countW, row->height()),
					Qt::AlignRight | Qt::AlignVCenter,
					countStr);
			}, row->lifetime());

			row->events() | rpl::on_next([=](not_null<QEvent*> e) {
				if (e->type() == QEvent::Enter) {
					rstate->hovered = true;
					row->update();
				} else if (e->type() == QEvent::Leave) {
					rstate->hovered = false;
					row->update();
				} else if (e->type() == QEvent::MouseButtonRelease) {
					const auto me = static_cast<QMouseEvent*>(e.get());
					if (me->button() == Qt::LeftButton) {
						if (_selectedChannelPeerId == ch.peerId) {
							_selectedChannelPeerId = 0;
							_selectedChannelTitle.clear();
						} else {
							_selectedChannelPeerId = ch.peerId;
							PeerData *curPeer = session->data().peerLoaded(PeerId(ch.peerId));
							_selectedChannelTitle = curPeer ? curPeer->name() : ch.title;
						}
						_needScrollToBottom = true;
						rebuildInfoChannels();
						pushCurrentSlice();
					}
				} else if (e->type() == QEvent::ContextMenu) {
					_contextMenu = base::make_unique_q<Ui::PopupMenu>(
						this,
						st::popupMenuWithIcons);
					const auto peerId = ch.peerId;
					_contextMenu->addAction(
						Tr::Get(
							QString::fromUtf8("Убрать канал из истории"),
							u"Remove channel from history"_q),
						[=] {
							RemoveChannelFromHistory(accountUserId, peerId);
						},
						&st::menuIconDelete);
					_contextMenu->popup(QCursor::pos());
				}
			}, row->lifetime());
		}
	}

	updateInfoChildrenWidths(panelW);
	if (_topBar) {
		_topBar->update();
	}
}

void RecentPostsSection::toggleSearch(bool shown) {
	if (_searchShown == shown) {
		if (shown) {
			_searchField->setFocusFast();
		}
		return;
	}
	_searchShown = shown;
	_searchBar->setVisible(shown);
	_searchShadow->setVisible(shown);
	if (shown) {
		_searchField->setFocusFast();
	} else {
		if (!_searchField->getLastText().isEmpty()) {
			_searchField->setText(QString());
		}
		setFocus();
	}
	updateControlsGeometry();
	_topBar->update();
}

void RecentPostsSection::toggleInfoPanel(bool shown) {
	if (controller()->columns().thirdSectionInfoEnabled() == shown) {
		return;
	}
	controller()->columns().setThirdSectionInfoEnabled(shown);
	Core::App().saveSettingsDelayed();
	updateControlsGeometry();
}

void RecentPostsSection::confirmClearHistory() {
	const auto accountUserId = controller()->session().userId().bare;
	controller()->show(Ui::MakeConfirmBox({
		.text = Tr::Get(
			QString::fromUtf8("Очистить список недавно прочитанных постов для этого аккаунта?"),
			u"Clear recently read posts for this account?"_q),
		.confirmed = [=](Fn<void()> close) {
			auto &stRef = EnsureLoaded(accountUserId);
			stRef.entries.clear();
			stRef.lastRecorded.clear();
			SaveAccountStore(accountUserId, stRef);
			_selectedChannelPeerId = 0;
			_selectedChannelTitle.clear();
			close();
			StoreUpdates().fire_copy(accountUserId);
		},
		.confirmText = Tr::Get(QString::fromUtf8("Очистить"), u"Clear"_q),
		.confirmStyle = &st::attentionBoxButton,
	}));
}

void RecentPostsSection::fetchMissingLiveMessages() {
	const auto session = &controller()->session();
	const auto accountUserId = session->userId().bare;
	auto &st = EnsureLoaded(accountUserId);
	PruneEntries(st.entries);

	QHash<ChannelData*, QVector<MTPInputMessage>> perChannel;
	QSet<QString> usernamesToResolve;
	for (const auto &e : st.entries) {
		const auto fid = FullMsgId(PeerId(e.channelPeerId), MsgId(e.msgId));
		if (session->data().message(fid)) {
			continue;
		}
		PeerData *peer = session->data().peerLoaded(PeerId(e.channelPeerId));
		if (!peer && e.channelBareId > 0) {
			peer = session->data().channelLoaded(ChannelId(e.channelBareId));
		}
		if (!peer && !e.channelUsername.isEmpty()) {
			peer = session->data().peerByUsername(e.channelUsername);
		}
		const auto channel = peer ? peer->asChannel() : nullptr;
		if (!channel) {
			if (!e.channelUsername.isEmpty() && !_resolvedUsernames.contains(e.channelUsername)) {
				usernamesToResolve.insert(e.channelUsername);
			}
			continue;
		}
		if (_fetchedChannels.contains(channel->id.value)) {
			continue;
		}
		auto &vec = perChannel[channel];
		if (vec.size() < 50) {
			vec.push_back(MTP_inputMessageID(MTP_int(e.msgId)));
		}
	}

	const auto weakSelf = QPointer<RecentPostsSection>(this);
	int resolvedCount = 0;
	for (const auto &uname : usernamesToResolve) {
		if (resolvedCount >= 6) {
			break;
		}
		_resolvedUsernames.insert(uname);
		++resolvedCount;
		_fetchingPending = true;
		session->api().request(MTPcontacts_ResolveUsername(
			MTP_flags(0),
			MTP_string(uname),
			MTP_string(QString())
		)).done([=](const MTPcontacts_ResolvedPeer &result) {
			result.match([&](const MTPDcontacts_resolvedPeer &data) {
				session->data().processUsers(data.vusers());
				session->data().processChats(data.vchats());
			});
			if (const auto self = weakSelf.data()) {
				self->fetchMissingLiveMessages();
			}
		}).send();
	}

	int requested = 0;
	for (auto it = perChannel.begin(); it != perChannel.end() && requested < 15; ++it) {
		const auto channel = it.key();
		_fetchedChannels.insert(channel->id.value);
		++requested;
		_fetchingPending = true;
		session->api().request(MTPchannels_GetMessages(
			channel->inputChannel(),
			MTP_vector<MTPInputMessage>(it.value())
		)).done([=](const MTPmessages_Messages &result) {
			result.match([&](const MTPDmessages_messages &data) {
				session->data().processUsers(data.vusers());
				session->data().processChats(data.vchats());
				session->data().processMessages(data.vmessages(), NewMessageType::Existing);
			}, [&](const MTPDmessages_messagesSlice &data) {
				session->data().processUsers(data.vusers());
				session->data().processChats(data.vchats());
				session->data().processMessages(data.vmessages(), NewMessageType::Existing);
			}, [&](const MTPDmessages_channelMessages &data) {
				session->data().processUsers(data.vusers());
				session->data().processChats(data.vchats());
				session->data().processMessages(data.vmessages(), NewMessageType::Existing);
			}, [&](const MTPDmessages_messagesNotModified &) {
			});
			if (const auto self = weakSelf.data()) {
				self->_fetchingPending = false;
				self->rebuildInfoChannels();
				self->pushCurrentSlice();
			}
		}).fail([=] {
			if (const auto self = weakSelf.data()) {
				self->_fetchingPending = false;
				self->pushCurrentSlice();
			}
		}).send();
	}
}

Data::MessagesSlice RecentPostsSection::buildSlice() {
	const auto session = &controller()->session();
	const auto accountUserId = session->userId().bare;
	auto &st = EnsureLoaded(accountUserId);
	PruneEntries(st.entries);

	const auto query = _searchField
		? _searchField->getLastText().trimmed().toLower()
		: QString();

	std::vector<FullMsgId> matchedNewestFirst;
	matchedNewestFirst.reserve(std::min(int(st.entries.size()), 150));
	_orderMap.clear();
	_totalCount = int(st.entries.size());

	for (const auto &e : st.entries) {
		if (_selectedChannelPeerId != 0 && e.channelPeerId != _selectedChannelPeerId) {
			continue;
		}
		if (!query.isEmpty()) {
			const auto match = e.channelTitle.toLower().contains(query)
				|| e.channelUsername.toLower().contains(query)
				|| e.text.toLower().contains(query)
				|| e.mediaLabel.toLower().contains(query);
			if (!match) {
				continue;
			}
		}
		const auto fid = FullMsgId(PeerId(e.channelPeerId), MsgId(e.msgId));
		if (const auto item = session->data().message(fid)) {
			if (item->isRegular() && !item->isSponsored() && !item->isService()) {
				matchedNewestFirst.push_back(fid);
				if (int(matchedNewestFirst.size()) >= 150) {
					break;
				}
			}
		}
	}

	std::vector<FullMsgId> ids;
	ids.reserve(matchedNewestFirst.size());
	for (int i = int(matchedNewestFirst.size()) - 1; i >= 0; --i) {
		const auto fid = matchedNewestFirst[i];
		_orderMap.emplace(fid, int(ids.size()));
		ids.push_back(fid);
	}

	_currentSliceIds = ids;
	_shownCount = int(ids.size());
	if (_shownCount > 0) {
		_emptyRevealTimer.stop();
		_emptyRevealReady = false;
		_emptyOpacityAnim.stop();
	}
	if (_topBar) {
		_topBar->update();
	}

	Data::MessagesSlice slice;
	slice.fullCount = int(ids.size());
	slice.skippedBefore = 0;
	slice.skippedAfter = 0;
	if (!ids.empty()) {
		slice.nearestToAround = ids.back();
	}
	slice.ids = std::move(ids);
	return slice;
}

void RecentPostsSection::pushCurrentSlice() {
	_sliceStream.fire(buildSlice());
	if (_inner) {
		_inner->update();
	}
}

void RecentPostsSection::updateControlsGeometry() {
	const auto w = width();
	const auto h = height();
	if (w <= 0 || h <= 0) {
		return;
	}

	const auto canShowInfo = (w >= st::columnMinimalWidthThird + style::ConvertScale(360));
	const auto showInfo = controller()->columns().thirdSectionInfoEnabled() && canShowInfo;
	const auto infoW = showInfo ? desiredInfoPanelWidth(w) : 0;
	const auto mainW = w - infoW;

	_infoBtn->setVisible(canShowInfo);
	_infoBtn->setIconOverride(showInfo ? &st::topBarInfoActive : nullptr);
	_infoPanel->setVisible(showInfo);
	_infoLeftShadow->setVisible(showInfo);
	_infoSplitter->setVisible(showInfo);

	if (showInfo) {
		_infoLeftShadow->setGeometry(mainW, 0, st::lineWidth, h);
		_infoSplitter->setGeometry(
			mainW - style::ConvertScale(3),
			0,
			style::ConvertScale(6),
			h);
		_infoPanel->setGeometry(mainW + st::lineWidth, 0, infoW - st::lineWidth, h);
		const auto iw = _infoPanel->width();
		_infoHeader->setGeometry(0, 0, iw, st::topBarHeight);
		_infoCloseBtn->moveToRight(
			style::ConvertScale(6),
			(st::topBarHeight - _infoCloseBtn->height()) / 2);
		_infoHeaderShadow->setGeometry(0, st::topBarHeight, iw, st::lineWidth);
		_infoScroll->setGeometry(
			0,
			st::topBarHeight + st::lineWidth,
			iw,
			std::max(0, h - st::topBarHeight - st::lineWidth));
		updateInfoChildrenWidths(_infoScroll->width());
	}

	_topBar->setGeometry(0, 0, mainW, st::topBarHeight);
	const auto showBack = controller()->adaptive().isOneColumn();
	_backBtn->setVisible(showBack);
	if (showBack) {
		_backBtn->moveToLeft(0, (st::topBarHeight - _backBtn->height()) / 2);
	}

	auto right = style::ConvertScale(6);
	if (canShowInfo) {
		_infoBtn->moveToRight(right, (st::topBarHeight - _infoBtn->height()) / 2);
		right += _infoBtn->width() + style::ConvertScale(2);
	}
	_clearBtn->moveToRight(right, (st::topBarHeight - _clearBtn->height()) / 2);
	right += _clearBtn->width() + style::ConvertScale(4);
	_searchBtn->moveToRight(right, (st::topBarHeight - _searchBtn->height()) / 2);

	_topShadow->setGeometry(0, st::topBarHeight, mainW, st::lineWidth);

	auto scrollTop = st::topBarHeight;
	if (_searchShown) {
		const auto fieldW = std::max(
			style::ConvertScale(100),
			mainW - style::ConvertScale(32) - _searchCloseBtn->width());
		_searchField->resizeToWidth(fieldW);
		const auto topPad = style::ConvertScale(10);
		const auto bottomPad = style::ConvertScale(18);
		const auto barH = std::max(
			style::ConvertScale(66),
			topPad + _searchField->height() + bottomPad);
		_searchBar->setGeometry(0, scrollTop, mainW, barH);
		_searchField->moveToLeft(style::ConvertScale(16), topPad);
		_searchCloseBtn->moveToRight(
			style::ConvertScale(8),
			topPad + (_searchField->height() - _searchCloseBtn->height()) / 2);
		scrollTop += barH;
		_searchShadow->setGeometry(0, scrollTop, mainW, st::lineWidth);
	}

	const auto scrollH = std::max(0, h - scrollTop);
	const auto scrollSize = QSize(mainW, scrollH);
	if (_scroll->size() != scrollSize) {
		_skipScrollEvent = true;
		_scroll->resize(scrollSize);
		if (_inner) {
			_inner->resizeToWidth(scrollSize.width(), _scroll->height());
		}
		_skipScrollEvent = false;
	}
	_scroll->move(0, scrollTop);
	updateInnerVisibleArea();
	scrollToBottomIfNeeded();
}

void RecentPostsSection::resetEmptyReveal() {
	_emptyRevealReady = false;
	_emptyOpacityAnim.stop();
	_emptyRevealTimer.start(3000);
}

void RecentPostsSection::scrollToBottomIfNeeded() {
	if (!_needScrollToBottom || !_scroll || !_inner || _shownCount <= 0) {
		return;
	}
	const auto maxTop = _scroll->scrollTopMax();
	if (maxTop > 0) {
		_skipScrollEvent = true;
		_scroll->scrollToY(maxTop);
		_skipScrollEvent = false;
		updateInnerVisibleArea();
		if (!_fetchingPending) {
			_needScrollToBottom = false;
		}
	}
}

void RecentPostsSection::onScroll() {
	if (_skipScrollEvent) {
		return;
	}
	if (_scroll && _scroll->scrollTop() < _scroll->scrollTopMax() - style::ConvertScale(8)) {
		_needScrollToBottom = false;
	}
	updateInnerVisibleArea();
}

void RecentPostsSection::updateInnerVisibleArea() {
	if (!_inner || !_scroll) {
		return;
	}
	const auto scrollTop = _scroll->scrollTop();
	_inner->setVisibleTopBottom(scrollTop, scrollTop + _scroll->height());
}

void RecentPostsSection::resizeEvent(QResizeEvent *e) {
	Window::SectionWidget::resizeEvent(e);
	updateControlsGeometry();
}

void RecentPostsSection::paintEvent(QPaintEvent *e) {
	if (animatingShow()) {
		Window::SectionWidget::paintEvent(e);
		return;
	} else if (controller()->contentOverlapped(this, e)) {
		return;
	}
	const auto mainW = (_infoPanel && _infoPanel->isVisible())
		? _infoLeftShadow->x()
		: width();
	const auto aboveHeight = st::topBarHeight
		+ (_searchShown ? _searchBar->height() : 0);
	const auto bg = e->rect().intersected(
		QRect(0, aboveHeight, mainW, std::max(0, height() - aboveHeight)));
	if (!bg.isEmpty()) {
		Window::SectionWidget::PaintBackground(
			controller(),
			_theme.get(),
			static_cast<QWidget*>(this),
			bg);
	}
}

void RecentPostsSection::keyPressEvent(QKeyEvent *e) {
	if (e->key() == Qt::Key_Escape) {
		if (_searchShown) {
			toggleSearch(false);
		} else if (_selectedChannelPeerId != 0) {
			_selectedChannelPeerId = 0;
			_selectedChannelTitle.clear();
			rebuildInfoChannels();
			pushCurrentSlice();
		} else {
			controller()->showBackFromStack();
		}
		return;
	}
	Window::SectionWidget::keyPressEvent(e);
}

void RecentPostsSection::doSetInnerFocus() {
	if (_searchShown && _searchField) {
		_searchField->setFocusFast();
	} else if (_inner) {
		_inner->setFocus();
	} else {
		setFocus();
	}
}

HistoryView::Context RecentPostsSection::listContext() {
	return HistoryView::Context::Pinned;
}

bool RecentPostsSection::listScrollTo(int top, bool syntetic) {
	top = std::clamp(top, 0, _scroll->scrollTopMax());
	if (_scroll->scrollTop() == top) {
		updateInnerVisibleArea();
		return false;
	}
	_scroll->scrollToY(top);
	return true;
}

void RecentPostsSection::listCancelRequest() {
	if (_searchShown) {
		toggleSearch(false);
		return;
	}
	if (_selectedChannelPeerId != 0) {
		_selectedChannelPeerId = 0;
		_selectedChannelTitle.clear();
		rebuildInfoChannels();
		pushCurrentSlice();
		return;
	}
	controller()->showBackFromStack();
}

void RecentPostsSection::listDeleteRequest() {
}

void RecentPostsSection::listTryProcessKeyInput(not_null<QKeyEvent*> e) {
}

rpl::producer<Data::MessagesSlice> RecentPostsSection::listSource(
		Data::MessagePosition aroundId,
		int limitBefore,
		int limitAfter) {
	return rpl::single(buildSlice()) | rpl::then(_sliceStream.events());
}

bool RecentPostsSection::listAllowsMultiSelect() {
	return false;
}

bool RecentPostsSection::listIsItemGoodForSelection(not_null<HistoryItem*> item) {
	return false;
}

bool RecentPostsSection::listIsLessInOrder(
		not_null<HistoryItem*> first,
		not_null<HistoryItem*> second) {
	const auto i1 = _orderMap.find(first->fullId());
	const auto i2 = _orderMap.find(second->fullId());
	if (i1 != end(_orderMap) && i2 != end(_orderMap)) {
		return i1->second < i2->second;
	}
	return first->date() < second->date();
}

void RecentPostsSection::listSelectionChanged(HistoryView::SelectedItems &&items) {
}

void RecentPostsSection::listMarkReadTill(not_null<HistoryItem*> item) {
}

void RecentPostsSection::listMarkContentsRead(
		const base::flat_set<not_null<HistoryItem*>> &items) {
}

HistoryView::MessagesBarData RecentPostsSection::listMessagesBar(
		const std::vector<not_null<HistoryView::Element*>> &elements,
		bool markLastAsRead) {
	return {};
}

void RecentPostsSection::listContentRefreshed() {
	scrollToBottomIfNeeded();
}

void RecentPostsSection::listUpdateDateLink(
		ClickHandlerPtr &link,
		not_null<HistoryView::Element*> view) {
}

bool RecentPostsSection::listElementHideReply(
		not_null<const HistoryView::Element*> view) {
	return false;
}

bool RecentPostsSection::listElementShownUnread(
		not_null<const HistoryView::Element*> view) {
	return false;
}

bool RecentPostsSection::listIsGoodForAroundPosition(
		not_null<const HistoryView::Element*> view) {
	return view->data()->isRegular();
}

void RecentPostsSection::listSendBotCommand(
		const QString &command,
		const FullMsgId &context) {
}

void RecentPostsSection::listSearch(
		const QString &query,
		const FullMsgId &context) {
	toggleSearch(true);
	_searchField->setText(query);
}

void RecentPostsSection::listHandleViaClick(not_null<UserData*> bot) {
}

not_null<Ui::ChatTheme*> RecentPostsSection::listChatTheme() {
	return _theme.get();
}

HistoryView::CopyRestrictionType RecentPostsSection::listCopyRestrictionType(
		HistoryItem *item) {
	return item
		? HistoryView::CopyRestrictionTypeFor(item->history()->peer, item)
		: HistoryView::CopyRestrictionType::None;
}

HistoryView::CopyRestrictionType RecentPostsSection::listCopyMediaRestrictionType(
		not_null<HistoryItem*> item) {
	return HistoryView::CopyMediaRestrictionTypeFor(item->history()->peer, item);
}

HistoryView::CopyRestrictionType RecentPostsSection::listSelectRestrictionType() {
	return HistoryView::CopyRestrictionType::None;
}

auto RecentPostsSection::listAllowedReactionsValue()
-> rpl::producer<Data::AllowedReactions> {
	return rpl::single(Data::AllowedReactions());
}

void RecentPostsSection::listShowPremiumToast(not_null<DocumentData*> document) {
}

std::vector<FullMsgId> RecentPostsSection::collectViewableMediaIds(
		FullMsgId clickedId) const {
	const auto session = &controller()->session();
	std::vector<FullMsgId> result;
	base::flat_set<FullMsgId> seen;
	bool containsClicked = false;
	const auto isViewable = [](not_null<HistoryItem*> msg) {
		const auto media = msg->media();
		if (!media) {
			return false;
		}
		if (media->photo()) {
			return true;
		}
		if (const auto doc = media->document()) {
			if (doc->isAudioFile()
				|| doc->isVoiceMessage()
				|| doc->isVideoMessage()
				|| doc->sticker()
				|| doc->isTheme()) {
				return false;
			}
			return doc->isVideoFile()
				|| doc->isGifv()
				|| doc->isAnimation()
				|| doc->isImage();
		}
		return false;
	};
	const auto tryAdd = [&](not_null<HistoryItem*> msg) {
		const auto fid = msg->fullId();
		if (seen.contains(fid) || !isViewable(msg)) {
			return;
		}
		seen.insert(fid);
		result.push_back(fid);
		if (fid == clickedId) {
			containsClicked = true;
		}
	};
	for (const auto &fid : _currentSliceIds) {
		const auto item = session->data().message(fid);
		if (!item || !item->computeUnavailableReason().isEmpty()) {
			continue;
		}
		if (item->groupId()) {
			if (const auto group = session->data().groups().find(item)) {
				for (const auto &member : group->items) {
					if (member && member->computeUnavailableReason().isEmpty()) {
						tryAdd(member);
					}
				}
				continue;
			}
		}
		tryAdd(item);
	}
	if (!containsClicked) {
		return {};
	}
	return result;
}

void RecentPostsSection::listOpenPhoto(
		not_null<PhotoData*> photo,
		FullMsgId context) {
	SetPendingMediaPlaylist(collectViewableMediaIds(context));
	controller()->openPhoto(photo, { .id = context });
	ClearPendingMediaPlaylist();
}

void RecentPostsSection::listOpenDocument(
		not_null<DocumentData*> document,
		FullMsgId context,
		bool showInMediaView) {
	SetPendingMediaPlaylist(collectViewableMediaIds(context));
	controller()->openDocument(document, showInMediaView, { .id = context });
	ClearPendingMediaPlaylist();
}

void RecentPostsSection::listPaintEmpty(
		QPainter &p,
		const Ui::ChatPaintContext &context) {
	if (_fetchingPending) {
		return;
	}
	const auto query = _searchField
		? _searchField->getLastText().trimmed()
		: QString();
	if (query.isEmpty()) {
		if (!_emptyRevealReady) {
			return;
		}
		const auto alpha = _emptyOpacityAnim.value(1.);
		if (alpha <= 0.01) {
			return;
		}
		p.setOpacity(alpha);
	}
	const auto emptyText = query.isEmpty()
		? Tr::Get(
			QString::fromUtf8("Недавно прочитанных постов пока нет.\nЛистайте каналы, и прочитанные публикации будут появляться здесь."),
			u"No recently read posts yet.\nBrowse channels and read posts will appear here."_q)
		: Tr::Get(
			QString::fromUtf8("По вашему запросу ничего не найдено."),
			u"No matching posts found."_q);
	const auto area = _scroll->rect();
	auto hq = PainterHighQualityEnabler(p);
	p.setFont(st::normalFont);
	QFontMetrics fm(st::normalFont->f);
	const auto maxW = std::min(area.width() - style::ConvertScale(48), style::ConvertScale(380));
	const auto br = fm.boundingRect(
		QRect(0, 0, std::max(style::ConvertScale(120), maxW), 200),
		Qt::TextWordWrap | Qt::AlignCenter,
		emptyText);
	const auto pillW = br.width() + style::ConvertScale(32);
	const auto pillH = br.height() + style::ConvertScale(20);
	const auto pillRect = QRect(
		(area.width() - pillW) / 2,
		(area.height() - pillH) / 2,
		pillW,
		pillH);
	p.setPen(Qt::NoPen);
	p.setBrush(st::msgServiceBg);
	p.drawRoundedRect(pillRect, style::ConvertScale(14), style::ConvertScale(14));
	p.setPen(st::msgServiceFg);
	p.drawText(
		pillRect.adjusted(
			style::ConvertScale(14),
			style::ConvertScale(8),
			-style::ConvertScale(14),
			-style::ConvertScale(8)),
		Qt::TextWordWrap | Qt::AlignCenter,
		emptyText);
}

QString RecentPostsSection::listElementAuthorRank(
		not_null<const HistoryView::Element*> view) {
	return {};
}

bool RecentPostsSection::listElementHideTopicButton(
		not_null<const HistoryView::Element*> view) {
	return true;
}

History *RecentPostsSection::listTranslateHistory() {
	return nullptr;
}

void RecentPostsSection::listAddTranslatedItems(
		not_null<HistoryView::TranslateTracker*> tracker) {
}

Ui::ElasticScroll *RecentPostsSection::listScrollArea() const {
	return _scroll.get();
}

}

void RegisterRecentPostsDelegate(const HistoryView::ElementDelegate *delegate) {
	if (delegate) {
		ActiveDelegates().insert(delegate);
	}
}

void UnregisterRecentPostsDelegate(const HistoryView::ElementDelegate *delegate) {
	if (delegate) {
		ActiveDelegates().remove(delegate);
	}
}

bool IsRecentPostsDelegate(const HistoryView::ElementDelegate *delegate) {
	return delegate && ActiveDelegates().contains(delegate);
}

void SetPendingMediaPlaylist(std::vector<FullMsgId> items) {
	PendingMediaPlaylist() = std::move(items);
}

void ClearPendingMediaPlaylist() {
	PendingMediaPlaylist().clear();
}

std::vector<FullMsgId> TakePendingMediaPlaylist(FullMsgId forItem) {
	auto &pending = PendingMediaPlaylist();
	if (pending.empty()) {
		return {};
	}
	const auto it = std::find(pending.begin(), pending.end(), forItem);
	if (it == pending.end()) {
		pending.clear();
		return {};
	}
	auto result = std::move(pending);
	pending.clear();
	return result;
}

void RemovePostFromHistory(not_null<HistoryItem*> item) {
	const auto peerId = item->history()->peer->id.value;
	const auto accountUserId = item->history()->session().userId().bare;
	QSet<qint64> msgIds;
	msgIds.insert(item->id.bare);
	if (item->groupId()) {
		if (const auto group = item->history()->owner().groups().find(item)) {
			for (const auto &member : group->items) {
				if (member) {
					msgIds.insert(member->id.bare);
				}
			}
		}
	}
	auto &store = EnsureLoaded(accountUserId);
	const auto before = store.entries.size();
	store.entries.erase(
		std::remove_if(store.entries.begin(), store.entries.end(), [&](const RecentPostEntry &e) {
			return e.channelPeerId == peerId && msgIds.contains(e.msgId);
		}),
		store.entries.end());
	for (const auto mid : msgIds) {
		store.lastRecorded.remove(MakeKey(peerId, mid));
	}
	if (store.entries.size() != before) {
		SaveAccountStore(accountUserId, store);
		StoreUpdates().fire_copy(accountUserId);
	}
}

void RemovePostFromHistory(quint64 accountUserId, FullMsgId id) {
	const auto peerId = id.peer.value;
	const auto msgId = id.msg.bare;
	auto &store = EnsureLoaded(accountUserId);
	const auto before = store.entries.size();
	store.entries.erase(
		std::remove_if(store.entries.begin(), store.entries.end(), [&](const RecentPostEntry &e) {
			return e.channelPeerId == peerId && e.msgId == msgId;
		}),
		store.entries.end());
	store.lastRecorded.remove(MakeKey(peerId, msgId));
	if (store.entries.size() != before) {
		SaveAccountStore(accountUserId, store);
		StoreUpdates().fire_copy(accountUserId);
	}
}

void RemoveChannelFromHistory(quint64 accountUserId, quint64 channelPeerId) {
	auto &store = EnsureLoaded(accountUserId);
	const auto before = store.entries.size();
	store.entries.erase(
		std::remove_if(store.entries.begin(), store.entries.end(), [&](const RecentPostEntry &e) {
			return e.channelPeerId == channelPeerId;
		}),
		store.entries.end());
	const auto prefix = u"%1:"_q.arg(channelPeerId);
	for (auto it = store.lastRecorded.begin(); it != store.lastRecorded.end(); ) {
		if (it.key().startsWith(prefix)) {
			it = store.lastRecorded.erase(it);
		} else {
			++it;
		}
	}
	if (store.entries.size() != before) {
		SaveAccountStore(accountUserId, store);
		StoreUpdates().fire_copy(accountUserId);
	}
}

void RecordViewedPost(not_null<HistoryItem*> item) {
	if (!Settings::instance().recentReadPostsEnabled()) {
		return;
	}
	if (!item->isRegular() || item->isSponsored() || item->isService()) {
		return;
	}
	const auto peer = item->history()->peer;
	const auto channel = peer->asBroadcast();
	if (!channel) {
		return;
	}

	HistoryItem *canonical = item;
	if (item->groupId()) {
		if (const auto group = item->history()->owner().groups().find(item)) {
			if (!group->items.empty()) {
				canonical = group->items.front();
				for (const auto &member : group->items) {
					if (!member->originalText().text.trimmed().isEmpty()) {
						canonical = member;
						break;
					}
				}
			}
		}
	}

	const auto accountUserId = item->history()->session().userId().bare;
	auto &store = EnsureLoaded(accountUserId);
	const auto nowSec = QDateTime::currentSecsSinceEpoch();
	const auto key = MakeKey(peer->id.value, canonical->id.bare);
	const auto lastIt = store.lastRecorded.constFind(key);
	const auto throttleSec = (store.lastRecordedChannelPeerId == peer->id.value)
		? kRecordThrottleSameChannelSeconds
		: kRecordThrottleOtherChannelSeconds;
	if (lastIt != store.lastRecorded.constEnd()
		&& (nowSec - lastIt.value()) < throttleSec) {
		return;
	}
	const auto nowMs = std::max(
		QDateTime::currentMSecsSinceEpoch(),
		store.lastViewedAtMs + 1);
	const auto now = nowMs / 1000;
	store.lastViewedAtMs = nowMs;
	store.lastRecordedChannelPeerId = peer->id.value;
	store.lastRecorded.insert(key, nowSec);

	auto text = canonical->originalText().text.trimmed();
	text.replace('\r', ' ');
	if (text.size() > 900) {
		text = text.left(900).trimmed() + u"..."_q;
	}
	const auto mediaLabel = DetectMediaLabel(canonical);

	bool found = false;
	for (auto &existing : store.entries) {
		if (existing.channelPeerId == peer->id.value
			&& existing.msgId == canonical->id.bare) {
			existing.viewedAt = now;
			existing.viewedAtMs = nowMs;
			existing.channelTitle = channel->name();
			existing.channelUsername = channel->username();
			if (!text.isEmpty()) {
				existing.text = text;
			}
			if (!mediaLabel.isEmpty()) {
				existing.mediaLabel = mediaLabel;
			}
			found = true;
			break;
		}
	}
	if (!found) {
		RecentPostEntry entry;
		entry.channelPeerId = peer->id.value;
		entry.channelBareId = peerToChannel(peer->id).bare;
		entry.channelTitle = channel->name();
		entry.channelUsername = channel->username();
		entry.msgId = canonical->id.bare;
		entry.postDate = canonical->date();
		entry.viewedAt = now;
		entry.viewedAtMs = nowMs;
		entry.text = text;
		entry.mediaLabel = mediaLabel;
		store.entries.insert(store.entries.begin(), std::move(entry));
	}
	PruneEntries(store.entries);
	store.dirty = true;
	ScheduleSave();
	StoreUpdates().fire_copy(accountUserId);
}

void PruneExpiredForAllAccounts() {
	auto &stores = Stores();
	for (auto it = stores.begin(); it != stores.end(); ++it) {
		const auto before = it.value().entries.size();
		PruneEntries(it.value().entries);
		if (it.value().entries.size() != before) {
			SaveAccountStore(it.key(), it.value());
			StoreUpdates().fire_copy(it.key());
		}
	}
}

void OpenRecentReadPostsSection(not_null<Window::SessionController*> controller) {
	ClickHandler::clearActive();
	ClickHandler::unpressed();
	controller->setActiveChatEntry(Dialogs::RowDescriptor());
	controller->showPeerHistory(
		PeerId(0),
		Window::SectionShow(
			Window::SectionShow::Way::ClearStack,
			anim::type::instant));
	controller->clearSectionStack(
		Window::SectionShow(
			Window::SectionShow::Way::ClearStack,
			anim::type::instant));
	controller->showSection(
		std::make_shared<RecentPostsMemento>(),
		Window::SectionShow(Window::SectionShow::Way::ClearStack));
}

QString StorageFilePath(quint64 accountUserId) {
	return QDir::toNativeSeparators(StoragePathForAccount(accountUserId));
}

std::optional<QDateTime> ViewedDateTimeForPost(
		not_null<const HistoryItem*> item) {
	const auto peerId = item->history()->peer->id.value;
	const auto accountUserId = item->history()->session().userId().bare;
	auto &store = EnsureLoaded(accountUserId);
	const auto findById = [&](qint64 msgId) -> std::optional<QDateTime> {
		for (const auto &e : store.entries) {
			if (e.channelPeerId == peerId && e.msgId == msgId) {
				if (e.viewedAt > 0) {
					return QDateTime::fromSecsSinceEpoch(e.viewedAt);
				}
			}
		}
		return std::nullopt;
	};
	if (auto dt = findById(item->id.bare)) {
		return dt;
	}
	if (item->groupId()) {
		if (const auto group = item->history()->owner().groups().find(
				const_cast<HistoryItem*>(item.get()))) {
			for (const auto &member : group->items) {
				if (member) {
					if (auto dt = findById(member->id.bare)) {
						return dt;
					}
				}
			}
		}
	}
	return std::nullopt;
}

}
