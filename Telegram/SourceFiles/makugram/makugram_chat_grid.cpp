#include "makugram/makugram_chat_grid.h"

#include "makugram/makugram_lang.h"
#include "makugram/makugram_secret_folders.h"
#include "makugram/makugram_settings.h"
#include "apiwrap.h"
#include "base/qt/qt_key_modifiers.h"
#include "base/unique_qptr.h"
#include "data/components/top_peers.h"
#include "data/data_changes.h"
#include "data/data_channel.h"
#include "data/data_chat.h"
#include "data/data_chat_filters.h"
#include "data/data_folder.h"
#include "data/data_peer.h"
#include "data/data_peer_values.h"
#include "data/data_send_action.h"
#include "data/data_session.h"
#include "data/data_user.h"
#include "dialogs/dialogs_indexed_list.h"
#include "dialogs/dialogs_key.h"
#include "dialogs/dialogs_main_list.h"
#include "dialogs/dialogs_pinned_list.h"
#include "dialogs/dialogs_row.h"
#include "history/history.h"
#include "history/history_item.h"
#include "history/view/history_view_element.h"
#include "history/view/history_view_send_action.h"
#include "lang/lang_keys.h"
#include "main/main_session.h"
#include "mainwindow.h"
#include "mtproto/sender.h"
#include "ui/empty_userpic.h"
#include "ui/layers/generic_box.h"
#include "ui/painter.h"
#include "ui/widgets/buttons.h"
#include "ui/widgets/checkbox.h"
#include "ui/widgets/fields/input_field.h"
#include "ui/widgets/labels.h"
#include "ui/widgets/menu/menu_add_action_callback.h"
#include "ui/widgets/menu/menu_add_action_callback_factory.h"
#include "ui/widgets/popup_menu.h"
#include "ui/widgets/scroll_area.h"
#include "ui/wrap/vertical_layout.h"
#include "window/window_peer_menu.h"
#include "window/window_separate_id.h"
#include "window/window_session_controller.h"
#include "styles/style_boxes.h"
#include "styles/style_chat.h"
#include "styles/style_dialogs.h"
#include "styles/style_layers.h"
#include "styles/style_menu_icons.h"
#include "styles/style_settings.h"
#include "styles/style_widgets.h"

#include <QtCore/QDateTime>
#include <QtCore/QHash>
#include <QtCore/QPointer>
#include <QtCore/QSet>
#include <QtCore/QSettings>
#include <QtCore/QTimer>
#include <QtGui/QMouseEvent>
#include <QtGui/QPainter>
#include <QtGui/QPainterPath>

#include <algorithm>
#include <cmath>

namespace MakuGram::ChatGrid {
namespace {

constexpr auto kMinColumns = 2;
constexpr auto kMaxColumns = 6;
constexpr auto kMaxFavorites = 40;
constexpr auto kMaxQuickSearchHistory = 25;

struct GridSettingsState {
	bool loaded = false;
	bool enabled = false;
	int columns = 4;
	int tempMinColumns = 0;
	bool showDivider = true;
	bool showTypingInMiniatures = true;
	bool hideSavedMessagesButton = false;
	bool hideLeftSelectChats = true;
	QHash<quint64, std::vector<quint64>> favorites;
	QHash<quint64, bool> initializedAccounts;
	QHash<quint64, std::vector<quint64>> quickSearchHistory;
	QHash<quint64, QHash<quint64, Ui::PeerUserpicView>> avatarCaches;
	QSet<quint64> hookedAvatarSessions;
	rpl::event_stream<> changes;
	rpl::event_stream<bool> typingMiniaturesChanges;
	rpl::event_stream<bool> hideSavedMessagesChanges;
};

GridSettingsState &State() {
	static GridSettingsState state;
	return state;
}

void EnsureLoaded() {
	auto &st = State();
	if (st.loaded) {
		return;
	}
	st.loaded = true;
	QSettings qs(u"MakuGram"_q, u"MakuGram"_q);
	st.enabled = qs.value(u"chatGridEnabled"_q, false).toBool();
	st.columns = std::clamp(
		qs.value(u"chatGridColumns"_q, 4).toInt(),
		kMinColumns,
		kMaxColumns);
	st.showDivider = qs.value(u"chatGridShowDivider"_q, true).toBool();
	st.showTypingInMiniatures = qs.value(u"showTypingInMiniatures"_q, true).toBool();
	st.hideSavedMessagesButton = qs.value(u"hideSavedMessagesButton"_q, false).toBool();
	st.hideLeftSelectChats = qs.value(u"hideLeftSelectChats"_q, true).toBool();
}

std::vector<quint64> &EnsureAccountFavorites(quint64 accountUserId) {
	EnsureLoaded();
	auto &st = State();
	auto it = st.favorites.find(accountUserId);
	if (it != st.favorites.end()) {
		return it.value();
	}
	std::vector<quint64> list;
	QSettings qs(u"MakuGram"_q, u"MakuGram"_q);
	const auto raw = qs.value(
		u"chatGridFavorites_%1"_q.arg(accountUserId)).toStringList();
	QSet<quint64> seen;
	for (const auto &s : raw) {
		bool ok = false;
		const auto id = s.toULongLong(&ok);
		if (ok && id > 0 && !seen.contains(id)) {
			seen.insert(id);
			list.push_back(id);
			if (int(list.size()) >= kMaxFavorites) {
				break;
			}
		}
	}
	return st.favorites.insert(accountUserId, std::move(list)).value();
}

bool IsAccountInitialized(quint64 accountUserId) {
	EnsureLoaded();
	auto &st = State();
	auto it = st.initializedAccounts.find(accountUserId);
	if (it != st.initializedAccounts.end()) {
		return it.value();
	}
	QSettings qs(u"MakuGram"_q, u"MakuGram"_q);
	const auto key = u"chatGridFavoritesInit_%1"_q.arg(accountUserId);
	const auto init = qs.value(key, !EnsureAccountFavorites(accountUserId).empty()).toBool();
	st.initializedAccounts.insert(accountUserId, init);
	return init;
}

void MarkAccountInitialized(quint64 accountUserId) {
	EnsureLoaded();
	auto &st = State();
	st.initializedAccounts[accountUserId] = true;
	QSettings qs(u"MakuGram"_q, u"MakuGram"_q);
	qs.setValue(u"chatGridFavoritesInit_%1"_q.arg(accountUserId), true);
}

std::vector<quint64> &EnsureQuickSearchHistory(quint64 accountUserId) {
	EnsureLoaded();
	auto &st = State();
	auto it = st.quickSearchHistory.find(accountUserId);
	if (it != st.quickSearchHistory.end()) {
		return it.value();
	}
	std::vector<quint64> list;
	QSettings qs(u"MakuGram"_q, u"MakuGram"_q);
	const auto raw = qs.value(
		u"quickSearchHistory_%1"_q.arg(accountUserId)).toStringList();
	QSet<quint64> seen;
	for (const auto &s : raw) {
		bool ok = false;
		const auto id = s.toULongLong(&ok);
		if (ok && id > 0 && !seen.contains(id)) {
			seen.insert(id);
			list.push_back(id);
			if (int(list.size()) >= kMaxQuickSearchHistory) {
				break;
			}
		}
	}
	return st.quickSearchHistory.insert(accountUserId, std::move(list)).value();
}

void PersistQuickSearchHistory(quint64 accountUserId, const std::vector<quint64> &list) {
	QStringList out;
	out.reserve(int(list.size()));
	for (const auto id : list) {
		out.push_back(QString::number(id));
	}
	QSettings qs(u"MakuGram"_q, u"MakuGram"_q);
	qs.setValue(u"quickSearchHistory_%1"_q.arg(accountUserId), out);
}

void RecordQuickSearchClick(quint64 accountUserId, quint64 peerId) {
	if (!peerId) {
		return;
	}
	auto &list = EnsureQuickSearchHistory(accountUserId);
	list.erase(std::remove(list.begin(), list.end(), peerId), list.end());
	list.insert(list.begin(), peerId);
	if (int(list.size()) > kMaxQuickSearchHistory) {
		list.resize(kMaxQuickSearchHistory);
	}
	PersistQuickSearchHistory(accountUserId, list);
}

void RemoveQuickSearchHistoryItem(quint64 accountUserId, quint64 peerId) {
	auto &list = EnsureQuickSearchHistory(accountUserId);
	const auto before = list.size();
	list.erase(std::remove(list.begin(), list.end(), peerId), list.end());
	if (list.size() != before) {
		PersistQuickSearchHistory(accountUserId, list);
	}
}

QHash<quint64, Ui::PeerUserpicView> &EnsureAccountAvatarCache(not_null<Main::Session*> session) {
	auto &st = State();
	const auto accountId = session->userId().bare;
	if (!st.hookedAvatarSessions.contains(accountId)) {
		st.hookedAvatarSessions.insert(accountId);
		session->lifetime().add([accountId] {
			auto &s = State();
			s.avatarCaches.remove(accountId);
			s.hookedAvatarSessions.remove(accountId);
		});
	}
	return st.avatarCaches[accountId];
}

void WarmPeerAvatar(
		QHash<quint64, Ui::PeerUserpicView> &cache,
		not_null<PeerData*> peer) {
	if (peer->isSelf() || peer->isRepliesChat()) {
		return;
	}
	peer->loadUserpic();
	auto &view = cache[peer->id.value];
	(void)peer->userpicCloudImage(view);
}

void PrefetchAccountAvatars(not_null<Main::Session*> session) {
	auto &cache = EnsureAccountAvatarCache(session);
	const auto accountId = session->userId().bare;
	QSet<quint64> touched;

	const auto warmPeer = [&](PeerData *peer) {
		if (!peer) {
			return;
		}
		const auto pid = peer->id.value;
		if (touched.contains(pid)) {
			return;
		}
		touched.insert(pid);
		WarmPeerAvatar(cache, peer);
	};

	const auto warmList = [&](Dialogs::MainList *list, int limit) {
		if (!list) {
			return;
		}
		int count = 0;
		for (const auto &row : list->indexed()->all()) {
			if (const auto h = row->key().history()) {
				warmPeer(h->peer.get());
				if (++count >= limit) {
					break;
				}
			}
		}
	};

	for (const auto pid : EnsureAccountFavorites(accountId)) {
		warmPeer(session->data().peerLoaded(PeerId(pid)));
	}
	warmList(session->data().chatsList().get(), 180);
	if (const auto archive = session->data().folderLoaded(Data::Folder::kId)) {
		warmList(archive->chatsList().get(), 120);
	}
	for (const auto &filter : session->data().chatsFilters().list()) {
		if (filter.id() != 0) {
			warmList(session->data().chatsFilters().chatsList(filter.id()).get(), 120);
		}
	}
}

bool MaybeImportPinnedForAccount(not_null<Main::Session*> session, bool forceIfEmpty) {
	const auto accountId = session->userId().bare;
	auto &favs = EnsureAccountFavorites(accountId);
	if (!favs.empty()) {
		if (!IsAccountInitialized(accountId)) {
			MarkAccountInitialized(accountId);
		}
		return false;
	}
	if (!forceIfEmpty && IsAccountInitialized(accountId)) {
		return false;
	}
	const auto pinnedOrder = session->data().chatsList()->pinned()->order();
	if (pinnedOrder.empty() && !session->data().chatsListLoaded()) {
		return false;
	}
	std::vector<quint64> pinnedIds;
	for (const auto &key : pinnedOrder) {
		if (const auto h = key.history()) {
			pinnedIds.push_back(h->peer->id.value);
		}
	}
	MarkAccountInitialized(accountId);
	if (!pinnedIds.empty()) {
		SetFavoritePeers(accountId, pinnedIds);
		return true;
	}
	return false;
}

void PaintPeerAvatar(
		QPainter &p,
		PeerData *peer,
		Ui::PeerUserpicView &view,
		int x,
		int y,
		int outerWidth,
		int size,
		quint64 fallbackId = 0) {
	if (!peer) {
		Ui::EmptyUserpic(
			Ui::EmptyUserpic::UserpicColor(fallbackId % 7),
			u"?"_q
		).paintCircle(p, x, y, outerWidth, size);
		return;
	}
	if (peer->isSelf()) {
		Ui::EmptyUserpic::PaintSavedMessages(p, x, y, outerWidth, size);
	} else if (peer->isRepliesChat()) {
		Ui::EmptyUserpic::PaintRepliesMessages(p, x, y, outerWidth, size);
	} else {
		peer->paintUserpic(p, view, x, y, size);
	}
}

QString DisplayPeerTitle(not_null<PeerData*> peer) {
	if (peer->isSelf()) {
		return tr::lng_saved_messages(tr::now);
	}
	if (peer->isRepliesChat()) {
		return tr::lng_replies_messages(tr::now);
	}
	return peer->name();
}

QString FormatMembersLabel(int count) {
	if (count <= 0) {
		return QString();
	}
	const auto s = QString::number(count);
	QString grouped;
	for (int i = 0; i < s.size(); ++i) {
		if (i > 0 && (s.size() - i) % 3 == 0) {
			grouped += QChar(' ');
		}
		grouped += s[i];
	}
	return Tr::Get(
		QString::fromUtf8("%1 подписчиков").arg(grouped),
		u"%1 subscribers"_q.arg(grouped));
}

int PeerMembersCount(not_null<PeerData*> peer) {
	if (const auto ch = peer->asChannel()) {
		return std::max(0, ch->membersCount());
	}
	if (const auto chat = peer->asChat()) {
		return std::max(0, chat->count);
	}
	return 0;
}

struct HistoryRecency {
	int64 myLastMsgId = 0;
	TimeId myLastDate = 0;
	TimeId anyLastDate = 0;
};

HistoryRecency HistoryRecencyInfo(not_null<History*> history) {
	HistoryRecency res;
	res.anyLastDate = history->chatListTimeId();
	if (const auto last = history->lastMessage()) {
		res.anyLastDate = std::max(res.anyLastDate, last->date());
		if (last->out()) {
			res.myLastDate = std::max(res.myLastDate, last->date());
			if (history->peer->isUser()) {
				res.myLastMsgId = std::max(res.myLastMsgId, int64(last->id.bare));
			}
		}
	}
	if (res.myLastDate == 0) {
		for (auto it = history->blocks.rbegin(); it != history->blocks.rend(); ++it) {
			const auto &msgs = (*it)->messages;
			for (auto mit = msgs.rbegin(); mit != msgs.rend(); ++mit) {
				const auto item = (*mit)->data();
				if (item->out()) {
					res.myLastDate = item->date();
					if (history->peer->isUser()) {
						res.myLastMsgId = std::max(res.myLastMsgId, int64(item->id.bare));
					}
					break;
				}
			}
			if (res.myLastDate != 0) {
				break;
			}
		}
	}
	if (history->peer->isUser()) {
		const auto outboxRead = int64(history->outboxReadTillId().bare);
		if (outboxRead > 0) {
			res.myLastMsgId = std::max(res.myLastMsgId, outboxRead);
		}
	}
	return res;
}

void ShowPickGridPeerBox(
		not_null<Window::SessionController*> controller,
		const QSet<quint64> &alreadyAdded,
		Fn<void(std::vector<quint64>)> onPickedMany) {
	controller->show(Box([=](not_null<Ui::GenericBox*> box) {
		box->setWidth(style::ConvertScale(430));
		box->setMaxHeight(style::ConvertScale(580));
		box->setTitle(Tr::Value(
			QString::fromUtf8("Выбрать чаты для плитки"),
			u"Choose chats for tile"_q));

		const auto session = &controller->session();
		const auto accountId = session->userId().bare;
		QHash<quint64, int> topPeerRank;
		{
			const auto topList = session->topPeers().list();
			for (int i = 0; i < int(topList.size()); ++i) {
				topPeerRank.insert(topList[i]->id.value, i);
			}
		}

		struct Candidate {
			PeerData *peer = nullptr;
			QString title;
			QString username;
			QString subtitle;
			int64 myLastMsgId = 0;
			TimeId myLastDate = 0;
			TimeId anyLastDate = 0;
			int topRank = -1;
			int membersCount = 0;
			bool hasMyActivity = false;
		};
		std::vector<Candidate> chatItems;
		std::vector<Candidate> groupItems;
		std::vector<Candidate> channelItems;
		QSet<quint64> seen;
		const auto addFromList = [&](Dialogs::MainList *list) {
			if (!list) {
				return;
			}
			for (const auto &row : list->indexed()->all()) {
				const auto history = row->key().history();
				if (!history) {
					continue;
				}
				const auto peer = history->peer.get();
				if (!peer || seen.contains(peer->id.value) || alreadyAdded.contains(peer->id.value)) {
					continue;
				}
				if (const auto user = peer->asUser()) {
					if (Settings::instance().isUserFullHidden(user)) {
						continue;
					}
				}
				if (SecretFolders::IsPeerHiddenInSecretFolder(accountId, peer->id.value)) {
					continue;
				}
				seen.insert(peer->id.value);
				peer->loadUserpic();
				const auto rec = HistoryRecencyInfo(history);
				const auto members = PeerMembersCount(peer);
				const auto rank = topPeerRank.value(peer->id.value, -1);
				const auto hasMine = (rec.myLastMsgId > 0)
					|| (rec.myLastDate > 0)
					|| (rank >= 0);
				Candidate item{
					.peer = peer,
					.title = DisplayPeerTitle(peer),
					.username = peer->username(),
					.subtitle = peer->isBroadcast() ? FormatMembersLabel(members) : QString(),
					.myLastMsgId = rec.myLastMsgId,
					.myLastDate = rec.myLastDate,
					.anyLastDate = rec.anyLastDate,
					.topRank = rank,
					.membersCount = members,
					.hasMyActivity = hasMine,
				};
				if (peer->isBroadcast()) {
					channelItems.push_back(std::move(item));
				} else if (peer->isChat() || peer->isMegagroup()) {
					groupItems.push_back(std::move(item));
				} else {
					chatItems.push_back(std::move(item));
				}
			}
		};
		addFromList(session->data().chatsList());
		if (const auto archive = session->data().folderLoaded(Data::Folder::kId)) {
			addFromList(archive->chatsList());
		}

		const auto sortChatsByMyMessage = [](const Candidate &a, const Candidate &b) {
			if (a.hasMyActivity != b.hasMyActivity) {
				return a.hasMyActivity;
			}
			if (a.myLastMsgId != b.myLastMsgId) {
				return a.myLastMsgId > b.myLastMsgId;
			}
			if (a.myLastDate != b.myLastDate) {
				return a.myLastDate > b.myLastDate;
			}
			if ((a.topRank >= 0) != (b.topRank >= 0)) {
				return a.topRank >= 0;
			}
			if (a.topRank != b.topRank) {
				return a.topRank < b.topRank;
			}
			if (a.anyLastDate != b.anyLastDate) {
				return a.anyLastDate > b.anyLastDate;
			}
			return QString::localeAwareCompare(
				a.title.toLower(),
				b.title.toLower()) < 0;
		};
		const auto sortGroupsByMyRecent = [](const Candidate &a, const Candidate &b) {
			if (a.myLastDate != b.myLastDate) {
				return a.myLastDate > b.myLastDate;
			}
			if ((a.topRank >= 0) != (b.topRank >= 0)) {
				return a.topRank >= 0;
			}
			if (a.topRank != b.topRank) {
				return a.topRank < b.topRank;
			}
			if (a.anyLastDate != b.anyLastDate) {
				return a.anyLastDate > b.anyLastDate;
			}
			return QString::localeAwareCompare(
				a.title.toLower(),
				b.title.toLower()) < 0;
		};
		const auto sortBySubscribers = [](const Candidate &a, const Candidate &b) {
			if (a.membersCount != b.membersCount) {
				return a.membersCount > b.membersCount;
			}
			return QString::localeAwareCompare(
				a.title.toLower(),
				b.title.toLower()) < 0;
		};
		std::sort(chatItems.begin(), chatItems.end(), sortChatsByMyMessage);
		std::sort(groupItems.begin(), groupItems.end(), sortGroupsByMyRecent);
		std::sort(channelItems.begin(), channelItems.end(), sortBySubscribers);

		struct PickerState {
			std::vector<Candidate> chats;
			std::vector<Candidate> groups;
			std::vector<Candidate> channels;
			std::vector<quint64> selectedOrder;
			std::vector<QPointer<Ui::RpWidget>> rows;
			rpl::variable<QString> confirmText;
			int maxCanAdd = 0;
		};
		const auto pstate = box->lifetime().make_state<PickerState>();
		pstate->chats = std::move(chatItems);
		pstate->groups = std::move(groupItems);
		pstate->channels = std::move(channelItems);
		pstate->maxCanAdd = std::max(0, kMaxFavorites - int(alreadyAdded.size()));
		pstate->confirmText = Tr::Get(QString::fromUtf8("Добавить"), u"Add"_q);

		const auto updateConfirmLabel = [=] {
			const auto n = int(pstate->selectedOrder.size());
			pstate->confirmText = (n > 0)
				? Tr::Get(
					QString::fromUtf8("Добавить (%1)").arg(n),
					u"Add (%1)"_q.arg(n))
				: Tr::Get(QString::fromUtf8("Добавить"), u"Add"_q);
		};

		const auto orderIndexOf = [=](quint64 pid) -> int {
			for (int i = 0; i < int(pstate->selectedOrder.size()); ++i) {
				if (pstate->selectedOrder[i] == pid) {
					return i;
				}
			}
			return -1;
		};

		const auto searchWrap = box->setPinnedToTopContent(
			object_ptr<Ui::VerticalLayout>(box));
		const auto searchField = searchWrap->add(
			object_ptr<Ui::InputField>(
				searchWrap,
				st::defaultInputField,
				Tr::Value(
					QString::fromUtf8("Поиск чатов, групп и каналов..."),
					u"Search chats, groups and channels..."_q),
				QString()),
			style::margins(
				st::boxRowPadding.left(),
				style::ConvertScale(8),
				st::boxRowPadding.right(),
				style::ConvertScale(10)));

		const auto listWrap = box->addRow(
			object_ptr<Ui::VerticalLayout>(box),
			style::margins(0, 0, 0, style::ConvertScale(8)));

		const auto rebuild = [=](const QString &qRaw) {
			listWrap->clear();
			pstate->rows.clear();
			const auto q = qRaw.trimmed().toLower();
			const auto rowW = style::ConvertScale(430);
			const auto perSectionLimit = q.isEmpty() ? 80 : 120;
			int totalShown = 0;

			const auto addSection = [&](
					const QString &sectionTitle,
					const std::vector<Candidate> &items,
					bool requireMyActivityWhenEmptyQuery) {
				std::vector<const Candidate*> matched;
				for (const auto &c : items) {
					if (q.isEmpty() && requireMyActivityWhenEmptyQuery && !c.hasMyActivity) {
						continue;
					}
					if (!q.isEmpty()
						&& !c.title.toLower().contains(q)
						&& !c.username.toLower().contains(q)) {
						continue;
					}
					matched.push_back(&c);
					if (int(matched.size()) >= perSectionLimit) {
						break;
					}
				}
				if (matched.empty()) {
					return;
				}
				listWrap->add(
					object_ptr<Ui::FlatLabel>(
						listWrap,
						sectionTitle,
						st::defaultSubsectionTitle),
					style::margins(
						style::ConvertScale(18),
						totalShown == 0 ? style::ConvertScale(4) : style::ConvertScale(12),
						style::ConvertScale(18),
						style::ConvertScale(4)));
				for (const auto *cp : matched) {
					++totalShown;
					const auto &c = *cp;
					const auto row = listWrap->add(object_ptr<Ui::RpWidget>(listWrap));
					row->resize(rowW, style::ConvertScale(52));
					row->setMouseTracking(true);
					row->setCursor(style::cur_pointer);
					pstate->rows.push_back(row);

					struct RowSt {
						bool hovered = false;
						Ui::PeerUserpicView view;
					};
					const auto rst = row->lifetime().make_state<RowSt>();
					const auto peer = c.peer;
					const auto title = c.title;
					const auto subtitle = c.subtitle;
					const auto pid = peer->id.value;
					row->paintRequest() | rpl::on_next([=] {
						auto p = QPainter(row);
						auto hq = PainterHighQualityEnabler(p);
						const auto ord = orderIndexOf(pid);
						const auto selected = (ord >= 0);
						if (rst->hovered || selected) {
							p.fillRect(row->rect(), st::windowBgOver);
						}
						const auto numSize = style::ConvertScale(24);
						const auto nx = style::ConvertScale(16);
						const auto ny = (row->height() - numSize) / 2;
						const auto numRect = QRect(nx, ny, numSize, numSize);
						if (selected) {
							p.setPen(Qt::NoPen);
							p.setBrush(st::windowBgActive);
							p.drawEllipse(numRect);
							p.setFont(st::semiboldFont);
							p.setPen(st::activeButtonFg);
							p.drawText(numRect, Qt::AlignCenter, QString::number(ord + 1));
						} else {
							p.save();
							p.setOpacity(0.35);
							p.setPen(QPen(st::windowSubTextFg->c, 1.5));
							p.setBrush(Qt::NoBrush);
							p.drawEllipse(numRect.adjusted(1, 1, -1, -1));
							p.restore();
						}

						const auto avSize = style::ConvertScale(36);
						const auto ax = nx + numSize + style::ConvertScale(10);
						const auto ay = (row->height() - avSize) / 2;
						PaintPeerAvatar(p, peer, rst->view, ax, ay, row->width(), avSize, pid);
						const auto tx = ax + avSize + style::ConvertScale(12);
						const auto tw = std::max(style::ConvertScale(40), row->width() - tx - style::ConvertScale(20));
						if (!subtitle.isEmpty()) {
							p.setFont(st::semiboldFont);
							p.setPen(st::windowFg);
							p.drawText(
								QRect(tx, style::ConvertScale(7), tw, style::ConvertScale(20)),
								Qt::AlignLeft | Qt::AlignVCenter,
								st::semiboldFont->elided(title, tw));
							p.setFont(st::normalFont);
							p.setPen(st::windowSubTextFg);
							p.drawText(
								QRect(tx, style::ConvertScale(27), tw, style::ConvertScale(18)),
								Qt::AlignLeft | Qt::AlignVCenter,
								st::normalFont->elided(subtitle, tw));
						} else {
							p.setFont(st::semiboldFont);
							p.setPen(st::windowFg);
							p.drawText(
								QRect(tx, 0, tw, row->height()),
								Qt::AlignLeft | Qt::AlignVCenter,
								st::semiboldFont->elided(title, tw));
						}
					}, row->lifetime());
					row->events() | rpl::on_next([=](not_null<QEvent*> e) {
						if (e->type() == QEvent::Enter) {
							rst->hovered = true;
							row->update();
						} else if (e->type() == QEvent::Leave) {
							rst->hovered = false;
							row->update();
						} else if (e->type() == QEvent::MouseButtonRelease) {
							const auto me = static_cast<QMouseEvent*>(e.get());
							if (me->button() == Qt::LeftButton && row->rect().contains(me->pos())) {
								const auto idx = orderIndexOf(pid);
								if (idx >= 0) {
									pstate->selectedOrder.erase(pstate->selectedOrder.begin() + idx);
								} else if (int(pstate->selectedOrder.size()) < pstate->maxCanAdd) {
									pstate->selectedOrder.push_back(pid);
								}
								updateConfirmLabel();
								for (const auto &w : pstate->rows) {
									if (w) {
										w->update();
									}
								}
							}
						}
					}, row->lifetime());
				}
			};

			addSection(Tr::Get(QString::fromUtf8("Чаты"), u"Chats"_q), pstate->chats, true);
			addSection(Tr::Get(QString::fromUtf8("Группы"), u"Groups"_q), pstate->groups, false);
			addSection(Tr::Get(QString::fromUtf8("Каналы"), u"Channels"_q), pstate->channels, false);

			if (totalShown == 0) {
				listWrap->add(
					object_ptr<Ui::FlatLabel>(
						listWrap,
						Tr::Value(
							QString::fromUtf8("Подходящих чатов не найдено."),
							u"No matching chats found."_q),
						st::boxDividerLabel),
					style::margins(
						st::boxRowPadding.left(),
						style::ConvertScale(12),
						st::boxRowPadding.right(),
						style::ConvertScale(12)));
			}
		};

		searchField->changes() | rpl::on_next([=] {
			rebuild(searchField->getLastText());
		}, searchField->lifetime());
		session->changes().peerUpdates(
			Data::PeerUpdate::Flag::Photo
		) | rpl::on_next([=] {
			for (const auto &w : pstate->rows) {
				if (w) {
					w->update();
				}
			}
		}, box->lifetime());
		rebuild(QString());

		box->setFocusCallback([=] {
			searchField->setFocusFast();
		});
		box->addLeftButton(tr::lng_cancel(), [=] {
			box->closeBox();
		});
		box->addButton(pstate->confirmText.value(), [=] {
			if (!pstate->selectedOrder.empty()) {
				onPickedMany(pstate->selectedOrder);
			}
			box->closeBox();
		});
	}));
}

}

bool IsEnabled() {
	EnsureLoaded();
	return State().enabled;
}

void SetEnabled(bool enabled, Main::Session *session) {
	EnsureLoaded();
	auto &st = State();
	bool importedPinned = false;
	if (enabled) {
		if (Settings::instance().compactChatList()) {
			Settings::instance().setCompactChatList(false);
		}
		if (session) {
			importedPinned = MaybeImportPinnedForAccount(session, true);
		}
	}
	if (st.enabled != enabled) {
		st.enabled = enabled;
		if (!enabled) {
			st.tempMinColumns = 0;
		}
		QSettings qs(u"MakuGram"_q, u"MakuGram"_q);
		qs.setValue(u"chatGridEnabled"_q, enabled);
		st.changes.fire({});
	} else if (importedPinned) {
		st.changes.fire({});
	}
}

int Columns() {
	EnsureLoaded();
	return State().columns;
}

void SetColumns(int columns) {
	EnsureLoaded();
	const auto clamped = std::clamp(columns, kMinColumns, kMaxColumns);
	auto &st = State();
	if (st.columns != clamped) {
		st.columns = clamped;
		QSettings qs(u"MakuGram"_q, u"MakuGram"_q);
		qs.setValue(u"chatGridColumns"_q, clamped);
		st.changes.fire({});
	}
}

int EffectiveColumns() {
	EnsureLoaded();
	const auto &st = State();
	return std::clamp(std::max(st.columns, st.tempMinColumns), kMinColumns, kMaxColumns);
}

void SetTemporaryMinColumns(int minColumns) {
	EnsureLoaded();
	auto &st = State();
	const auto clamped = (minColumns > 0)
		? std::clamp(minColumns, kMinColumns, kMaxColumns)
		: 0;
	const auto prevEff = EffectiveColumns();
	if (st.tempMinColumns != clamped) {
		st.tempMinColumns = clamped;
		if (EffectiveColumns() != prevEff) {
			st.changes.fire({});
		}
	}
}

bool ShowDivider() {
	EnsureLoaded();
	return State().showDivider;
}

void SetShowDivider(bool show) {
	EnsureLoaded();
	auto &st = State();
	if (st.showDivider != show) {
		st.showDivider = show;
		QSettings qs(u"MakuGram"_q, u"MakuGram"_q);
		qs.setValue(u"chatGridShowDivider"_q, show);
		st.changes.fire({});
	}
}

bool ShowTypingInMiniatures() {
	EnsureLoaded();
	return State().showTypingInMiniatures;
}

void SetShowTypingInMiniatures(bool enabled) {
	EnsureLoaded();
	auto &st = State();
	if (st.showTypingInMiniatures != enabled) {
		st.showTypingInMiniatures = enabled;
		QSettings qs(u"MakuGram"_q, u"MakuGram"_q);
		qs.setValue(u"showTypingInMiniatures"_q, enabled);
		st.typingMiniaturesChanges.fire_copy(enabled);
	}
}

rpl::producer<bool> ShowTypingInMiniaturesChanges() {
	return State().typingMiniaturesChanges.events();
}

bool HideSavedMessagesButton() {
	EnsureLoaded();
	return State().hideSavedMessagesButton;
}

void SetHideSavedMessagesButton(bool hidden) {
	EnsureLoaded();
	auto &st = State();
	if (st.hideSavedMessagesButton != hidden) {
		st.hideSavedMessagesButton = hidden;
		QSettings qs(u"MakuGram"_q, u"MakuGram"_q);
		qs.setValue(u"hideSavedMessagesButton"_q, hidden);
		st.hideSavedMessagesChanges.fire_copy(hidden);
	}
}

rpl::producer<bool> HideSavedMessagesButtonChanges() {
	return State().hideSavedMessagesChanges.events();
}

bool HideLeftSelectChats() {
	EnsureLoaded();
	return State().hideLeftSelectChats;
}

void SetHideLeftSelectChats(bool hidden) {
	EnsureLoaded();
	auto &st = State();
	if (st.hideLeftSelectChats != hidden) {
		st.hideLeftSelectChats = hidden;
		QSettings qs(u"MakuGram"_q, u"MakuGram"_q);
		qs.setValue(u"hideLeftSelectChats"_q, hidden);
	}
}

void PaintTypingDotsBadge(
		QPainter &p,
		int avatarX,
		int avatarY,
		int avatarSize,
		const QColor &borderColor,
		crl::time now,
		bool topRight) {
	const auto compact = (avatarSize < style::ConvertScale(44));
	const auto pillW = style::ConvertScale(compact ? 20 : 24);
	const auto pillH = style::ConvertScale(compact ? 12 : 14);
	const auto bx = avatarX + avatarSize - pillW + style::ConvertScale(compact ? 3 : 2);
	const auto by = topRight
		? (avatarY - style::ConvertScale(1))
		: (avatarY + avatarSize - pillH + style::ConvertScale(1));
	const auto rect = QRectF(bx, by, pillW, pillH);

	p.save();
	auto hq = PainterHighQualityEnabler(p);
	p.setPen(QPen(borderColor, compact ? 1.5 : 1.8));
	p.setBrush(st::dialogsOnlineBadgeFg);
	p.drawRoundedRect(rect, pillH / 2.0, pillH / 2.0);

	constexpr auto kPeriodMs = 900.0;
	const auto basePhase = std::fmod(double(now), kPeriodMs) / kPeriodMs;
	const auto dotR = compact ? 1.55 : 1.95;
	const auto spacing = compact ? 4.4 : 5.4;
	const auto amp = compact ? 1.6 : 2.1;
	const auto cx = rect.center().x();
	const auto cy = rect.center().y() + (amp * 0.25);

	p.setPen(Qt::NoPen);
	for (int i = 0; i < 3; ++i) {
		auto phase = basePhase - i * 0.22;
		if (phase < 0.0) {
			phase += 1.0;
		}
		const auto wave = (phase < 0.5)
			? std::sin(phase * 6.28318530717958647692)
			: 0.0;
		const auto dy = -amp * std::max(0.0, wave);
		const auto alpha = 0.62 + 0.38 * std::max(0.0, wave);
		QColor dotColor(255, 255, 255);
		dotColor.setAlphaF(alpha);
		p.setBrush(dotColor);
		const auto x = cx + (i - 1) * spacing;
		p.drawEllipse(QPointF(x, cy + dy), dotR, dotR);
	}
	p.restore();
}

std::vector<quint64> FavoritePeers(quint64 accountUserId) {
	return EnsureAccountFavorites(accountUserId);
}

void SetFavoritePeers(quint64 accountUserId, const std::vector<quint64> &peers) {
	EnsureLoaded();
	std::vector<quint64> cleaned;
	QSet<quint64> seen;
	QStringList serialized;
	for (const auto id : peers) {
		if (id > 0 && !seen.contains(id)) {
			seen.insert(id);
			cleaned.push_back(id);
			serialized.push_back(QString::number(id));
			if (int(cleaned.size()) >= kMaxFavorites) {
				break;
			}
		}
	}
	auto &st = State();
	st.favorites[accountUserId] = std::move(cleaned);
	st.initializedAccounts[accountUserId] = true;
	QSettings qs(u"MakuGram"_q, u"MakuGram"_q);
	qs.setValue(u"chatGridFavorites_%1"_q.arg(accountUserId), serialized);
	qs.setValue(u"chatGridFavoritesInit_%1"_q.arg(accountUserId), true);
	st.changes.fire({});
}

bool IsFavoritePeer(quint64 accountUserId, quint64 peerId) {
	if (!peerId) {
		return false;
	}
	const auto &favs = EnsureAccountFavorites(accountUserId);
	return std::find(favs.begin(), favs.end(), peerId) != favs.end();
}

void AddFavoritePeer(quint64 accountUserId, quint64 peerId) {
	if (!peerId) {
		return;
	}
	auto favs = EnsureAccountFavorites(accountUserId);
	if (std::find(favs.begin(), favs.end(), peerId) != favs.end()) {
		return;
	}
	if (int(favs.size()) >= kMaxFavorites) {
		return;
	}
	favs.push_back(peerId);
	SetFavoritePeers(accountUserId, favs);
}

void RemoveFavoritePeer(quint64 accountUserId, quint64 peerId) {
	if (!peerId) {
		return;
	}
	auto favs = EnsureAccountFavorites(accountUserId);
	const auto before = favs.size();
	favs.erase(std::remove(favs.begin(), favs.end(), peerId), favs.end());
	if (favs.size() != before) {
		SetFavoritePeers(accountUserId, favs);
	}
}

rpl::producer<> Changes() {
	return State().changes.events();
}

int CellSize() {
	return st::defaultDialogRow.photoSize + style::ConvertScale(14);
}

int MinColumnWidth() {
	return kMinColumns * CellSize() + style::ConvertScale(12);
}

int DesiredColumnWidth() {
	return EffectiveColumns() * CellSize() + style::ConvertScale(12);
}

int ColumnsForWidth(int width) {
	const auto cell = std::max(1, CellSize());
	const auto raw = int(std::round(
		float64(width - style::ConvertScale(12)) / float64(cell)));
	return std::clamp(raw, kMinColumns, kMaxColumns);
}

void ShowChatGridConfigBox(not_null<Window::SessionController*> controller) {
	controller->show(Box([=](not_null<Ui::GenericBox*> box) {
		const auto boxW = style::ConvertScale(500);
		box->setWidth(boxW);
		box->setMaxHeight(style::ConvertScale(660));
		box->setTitle(Tr::Value(
			QString::fromUtf8("Настроить плитку чатов"),
			u"Configure chat grid"_q));

		const auto session = &controller->session();
		const auto accountId = session->userId().bare;

		const auto colsLabel = box->addRow(
			object_ptr<Ui::FlatLabel>(
				box,
				Tr::Get(
					QString::fromUtf8("Количество колонок: %1").arg(Columns()),
					u"Columns: %1"_q.arg(Columns())),
				st::defaultSubsectionTitle),
			style::margins(
				st::boxRowPadding.left(),
				style::ConvertScale(8),
				st::boxRowPadding.right(),
				style::ConvertScale(4)));

		const auto stepSlider = box->addRow(
			object_ptr<Ui::RpWidget>(box),
			style::margins(
				st::boxRowPadding.left(),
				style::ConvertScale(2),
				st::boxRowPadding.right(),
				style::ConvertScale(10)));
		const auto sliderW = boxW - st::boxRowPadding.left() - st::boxRowPadding.right();
		stepSlider->setFixedSize(sliderW, style::ConvertScale(46));
		stepSlider->setMouseTracking(true);
		stepSlider->setCursor(style::cur_pointer);

		struct SliderState {
			bool dragging = false;
			int hoveredStep = -1;
		};
		const auto sstate = stepSlider->lifetime().make_state<SliderState>();

		const auto stepXFor = [=](int c, int w) -> int {
			const auto padX = style::ConvertScale(14);
			const auto usable = std::max(1, w - 2 * padX);
			const auto ratio = float64(c - kMinColumns) / float64(kMaxColumns - kMinColumns);
			return padX + int(std::round(ratio * usable));
		};
		const auto stepFromX = [=](int mx, int w) -> int {
			const auto padX = style::ConvertScale(14);
			const auto usable = std::max(1, w - 2 * padX);
			const auto t = std::clamp(float64(mx - padX) / float64(usable), 0., 1.);
			return std::clamp(
				kMinColumns + int(std::round(t * (kMaxColumns - kMinColumns))),
				kMinColumns,
				kMaxColumns);
		};

		stepSlider->paintRequest() | rpl::on_next([=] {
			auto p = QPainter(stepSlider);
			auto hq = PainterHighQualityEnabler(p);
			const auto w = stepSlider->width();
			const auto cur = Columns();
			const auto trackY = style::ConvertScale(14);
			const auto trackH = style::ConvertScale(4);
			const auto xMin = stepXFor(kMinColumns, w);
			const auto xMax = stepXFor(kMaxColumns, w);
			const auto xCur = stepXFor(cur, w);

			p.save();
			p.setOpacity(0.28);
			p.setPen(Qt::NoPen);
			p.setBrush(st::windowSubTextFg);
			p.drawRoundedRect(
				QRect(xMin, trackY - trackH / 2, xMax - xMin, trackH),
				trackH / 2.0,
				trackH / 2.0);
			p.restore();

			if (xCur > xMin) {
				p.setPen(Qt::NoPen);
				p.setBrush(st::windowBgActive);
				p.drawRoundedRect(
					QRect(xMin, trackY - trackH / 2, xCur - xMin, trackH),
					trackH / 2.0,
					trackH / 2.0);
			}

			for (int c = kMinColumns; c <= kMaxColumns; ++c) {
				const auto cx = stepXFor(c, w);
				const auto dotR = style::ConvertScale(4);
				if (c <= cur) {
					p.setPen(Qt::NoPen);
					p.setBrush(st::windowBgActive);
					p.drawEllipse(QPoint(cx, trackY), dotR, dotR);
				} else {
					p.setPen(QPen(st::windowSubTextFg->c, 1.5));
					p.setBrush(st::windowBg);
					p.drawEllipse(QPoint(cx, trackY), dotR, dotR);
				}

				const auto isActive = (c == cur);
				const auto isHovered = (c == sstate->hoveredStep);
				p.setFont(isActive ? st::semiboldFont : st::normalFont);
				p.setPen((isActive || isHovered) ? st::windowActiveTextFg : st::windowSubTextFg);
				const auto txt = QString::number(c);
				const auto tw = style::ConvertScale(20);
				p.drawText(
					QRect(cx - tw / 2, style::ConvertScale(25), tw, style::ConvertScale(18)),
					Qt::AlignCenter,
					txt);
			}

			const auto thumbR = style::ConvertScale(8);
			p.setPen(QPen(st::windowBg->c, 2.0));
			p.setBrush(st::windowBgActive);
			p.drawEllipse(QPoint(xCur, trackY), thumbR, thumbR);
		}, stepSlider->lifetime());

		const auto dividerCb = box->addRow(
			object_ptr<Ui::Checkbox>(
				box,
				Tr::Value(
					QString::fromUtf8("Добавить разделитель между любимыми чатами"),
					u"Add divider after favorite chats"_q),
				ShowDivider(),
				st::defaultBoxCheckbox),
			style::margins(
				st::boxRowPadding.left(),
				style::ConvertScale(2),
				st::boxRowPadding.right(),
				style::ConvertScale(12)));
		dividerCb->setCursor(style::cur_pointer);
		dividerCb->setAllowTextLines(0);
		dividerCb->setCheckAlignment(style::al_topleft);

		box->addRow(
			object_ptr<Ui::FlatLabel>(
				box,
				Tr::Value(
					QString::fromUtf8("Слоты любимых чатов (вверху плитки)"),
					u"Favorite chat slots (top of grid)"_q),
				st::defaultSubsectionTitle),
			style::margins(
				st::boxRowPadding.left(),
				style::ConvertScale(4),
				st::boxRowPadding.right(),
				style::ConvertScale(4)));

		box->addRow(
			object_ptr<Ui::FlatLabel>(
				box,
				Tr::Value(
					QString::fromUtf8("Нажмите \"+\", чтобы добавить чат в слот. Перетаскивайте кружки мышкой для смены порядка, правый клик или крестик - убрать. Остальные чаты автоматически пойдут следом по порядку."),
					u"Click \"+\" to add a chat slot. Drag circles to reorder, right-click or click the X badge to remove. Remaining chats follow automatically in their normal order."_q),
				st::boxDividerLabel),
			style::margins(
				st::boxRowPadding.left(),
				0,
				st::boxRowPadding.right(),
				style::ConvertScale(10)));

		const auto boardW = boxW - st::boxRowPadding.left() - st::boxRowPadding.right();
		const auto board = box->addRow(
			object_ptr<Ui::RpWidget>(box),
			style::margins(
				st::boxRowPadding.left(),
				style::ConvertScale(4),
				st::boxRowPadding.right(),
				style::ConvertScale(12)));
		board->setMouseTracking(true);

		struct BoardState {
			std::vector<quint64> favs;
			QHash<quint64, Ui::PeerUserpicView> views;
			int hoveredSlot = -1;
			bool hoveredRemove = false;
			int draggingFrom = -1;
			int dropTarget = -1;
			bool dragMoved = false;
			QPoint pressPos;
			QPoint dragPos;
		};
		const auto bstate = board->lifetime().make_state<BoardState>();
		bstate->favs = FavoritePeers(accountId);

		const auto cellW = style::ConvertScale(68);
		const auto cellH = style::ConvertScale(78);
		const auto avSize = style::ConvertScale(46);

		const auto slotRectAt = [=](int index, int cols) -> QRect {
			const auto gridW = cols * cellW;
			const auto startX = std::max(0, (boardW - gridW) / 2);
			const auto row = index / cols;
			const auto col = index % cols;
			return QRect(startX + col * cellW, style::ConvertScale(6) + row * cellH, cellW, cellH);
		};

		const auto removeBadgeRect = [=](const QRect &r) -> QRect {
			const auto ax = r.x() + (r.width() - avSize) / 2;
			const auto ay = r.y() + style::ConvertScale(4);
			const auto bsz = style::ConvertScale(18);
			return QRect(ax + avSize - bsz + style::ConvertScale(2), ay - style::ConvertScale(2), bsz, bsz);
		};

		const auto recalcBoardHeight = [=] {
			const auto cols = Columns();
			const auto totalSlots = int(bstate->favs.size())
				+ (int(bstate->favs.size()) < kMaxFavorites ? 1 : 0);
			const auto favRows = std::max(1, (totalSlots + cols - 1) / cols);
			const auto h = style::ConvertScale(14)
				+ favRows * cellH
				+ style::ConvertScale(ShowDivider() ? 22 : 10)
				+ avSize
				+ style::ConvertScale(24);
			board->setFixedSize(boardW, h);
			board->update();
		};
		recalcBoardHeight();

		board->paintRequest() | rpl::on_next([=] {
			auto p = QPainter(board);
			auto hq = PainterHighQualityEnabler(p);
			const auto cols = Columns();
			const auto count = int(bstate->favs.size());
			const auto hasPlus = (count < kMaxFavorites);
			const auto totalSlots = count + (hasPlus ? 1 : 0);

			for (int i = 0; i < totalSlots; ++i) {
				const auto r = slotRectAt(i, cols);
				const auto ax = r.x() + (r.width() - avSize) / 2;
				const auto ay = r.y() + style::ConvertScale(4);
				const auto circleRect = QRect(ax, ay, avSize, avSize);

				if (i < count) {
					const auto pid = bstate->favs[i];
					const auto peer = session->data().peerLoaded(PeerId(pid));
					if (peer) {
						peer->loadUserpic();
					}
					const auto isDraggingThis = (bstate->draggingFrom == i && bstate->dragMoved);
					if (bstate->dropTarget == i && bstate->draggingFrom != i && bstate->dragMoved) {
						p.setPen(QPen(st::windowBgActive->c, 2.5));
						p.setBrush(st::windowBgRipple);
						p.drawRoundedRect(r.adjusted(2, 2, -2, -2), style::ConvertScale(10), style::ConvertScale(10));
					} else if (bstate->hoveredSlot == i && !bstate->dragMoved) {
						p.setPen(Qt::NoPen);
						p.setBrush(st::windowBgOver);
						p.drawRoundedRect(r.adjusted(2, 2, -2, -2), style::ConvertScale(10), style::ConvertScale(10));
					}

					p.save();
					if (isDraggingThis) {
						p.setOpacity(0.3);
					}
					PaintPeerAvatar(
						p,
						peer,
						bstate->views[pid],
						ax,
						ay,
						board->width(),
						avSize,
						pid);
					const auto label = peer ? DisplayPeerTitle(peer) : QString::number(pid);
					p.setFont(st::normalFont);
					p.setPen(st::windowSubTextFg);
					p.drawText(
						QRect(r.x() + 2, ay + avSize + style::ConvertScale(4), r.width() - 4, style::ConvertScale(18)),
						Qt::AlignHCenter | Qt::AlignVCenter,
						st::normalFont->elided(label, r.width() - 4));
					p.restore();

					if (bstate->hoveredSlot == i && !bstate->dragMoved) {
						const auto br = removeBadgeRect(r);
						p.setPen(Qt::NoPen);
						p.setBrush(bstate->hoveredRemove ? st::attentionButtonFg : st::windowSubTextFg);
						p.drawEllipse(br);
						p.setPen(QPen(QColor(255, 255, 255), 1.8, Qt::SolidLine, Qt::RoundCap));
						const auto pad = style::ConvertScale(5);
						p.drawLine(br.left() + pad, br.top() + pad, br.right() - pad, br.bottom() - pad);
						p.drawLine(br.right() - pad, br.top() + pad, br.left() + pad, br.bottom() - pad);
					}
				} else {
					const auto hovered = (bstate->hoveredSlot == i);
					QPen dashPen(hovered ? st::windowBgActive->c : st::windowSubTextFg->c, 1.8, Qt::DashLine);
					p.setPen(dashPen);
					p.setBrush(hovered ? QBrush(st::windowBgOver->c) : QBrush(Qt::NoBrush));
					p.drawEllipse(circleRect.adjusted(1, 1, -1, -1));

					p.setPen(QPen(hovered ? st::windowBgActive->c : st::windowSubTextFg->c, 2.2, Qt::SolidLine, Qt::RoundCap));
					const auto cx = circleRect.center().x();
					const auto cy = circleRect.center().y();
					const auto arm = style::ConvertScale(8);
					p.drawLine(cx - arm, cy, cx + arm, cy);
					p.drawLine(cx, cy - arm, cx, cy + arm);

					p.setFont(st::normalFont);
					p.setPen(hovered ? st::windowActiveTextFg : st::windowSubTextFg);
					p.drawText(
						QRect(r.x(), ay + avSize + style::ConvertScale(4), r.width(), style::ConvertScale(18)),
						Qt::AlignHCenter | Qt::AlignVCenter,
						Tr::Get(QString::fromUtf8("Добавить"), u"Add"_q));
				}
			}

			{
				const auto favRows = std::max(1, (totalSlots + cols - 1) / cols);
				auto y = style::ConvertScale(8) + favRows * cellH;
				const auto gridW = cols * cellW;
				const auto startX = std::max(0, (boardW - gridW) / 2);
				if (ShowDivider()) {
					y += style::ConvertScale(6);
					p.fillRect(
						QRect(startX + style::ConvertScale(8), y, gridW - style::ConvertScale(16), st::lineWidth),
						st::shadowFg);
					y += style::ConvertScale(12);
				} else {
					y += style::ConvertScale(6);
				}
				p.setOpacity(0.45);
				for (int c = 0; c < cols; ++c) {
					const auto rx = startX + c * cellW + (cellW - avSize) / 2;
					p.setPen(Qt::NoPen);
					p.setBrush(st::windowBgOver);
					p.drawEllipse(QRect(rx, y, avSize, avSize));
				}
				p.setOpacity(1.0);
				p.setFont(st::normalFont);
				p.setPen(st::windowSubTextFg);
				p.drawText(
					QRect(0, y + avSize + style::ConvertScale(4), boardW, style::ConvertScale(18)),
					Qt::AlignHCenter | Qt::AlignVCenter,
					Tr::Get(
						QString::fromUtf8("Остальные чаты по порядку"),
						u"Other chats in regular order"_q));
			}

			if (bstate->draggingFrom >= 0 && bstate->draggingFrom < count && bstate->dragMoved) {
				const auto pid = bstate->favs[bstate->draggingFrom];
				const auto peer = session->data().peerLoaded(PeerId(pid));
				const auto dx = bstate->dragPos.x() - avSize / 2;
				const auto dy = bstate->dragPos.y() - avSize / 2;
				p.save();
				p.setOpacity(0.92);
				PaintPeerAvatar(
					p,
					peer,
					bstate->views[pid],
					dx,
					dy,
					board->width(),
					avSize,
					pid);
				p.setPen(QPen(st::windowBgActive->c, 2.0));
				p.setBrush(Qt::NoBrush);
				p.drawEllipse(QRect(dx, dy, avSize, avSize));
				p.restore();
			}
		}, board->lifetime());

		const auto hitSlot = [=](const QPoint &pos) -> int {
			const auto cols = Columns();
			const auto totalSlots = int(bstate->favs.size())
				+ (int(bstate->favs.size()) < kMaxFavorites ? 1 : 0);
			for (int i = 0; i < totalSlots; ++i) {
				if (slotRectAt(i, cols).contains(pos)) {
					return i;
				}
			}
			return -1;
		};

		board->events() | rpl::on_next([=](not_null<QEvent*> e) {
			const auto cols = Columns();
			const auto count = int(bstate->favs.size());
			if (e->type() == QEvent::MouseMove) {
				const auto me = static_cast<QMouseEvent*>(e.get());
				const auto pos = me->pos();
				if (bstate->draggingFrom >= 0) {
					if (!bstate->dragMoved && (pos - bstate->pressPos).manhattanLength() > 6) {
						bstate->dragMoved = true;
					}
					if (bstate->dragMoved) {
						bstate->dragPos = pos;
						const auto over = hitSlot(pos);
						bstate->dropTarget = (over >= 0 && over < count) ? over : -1;
						board->setCursor(style::cur_sizeall);
						board->update();
						return;
					}
				}
				const auto over = hitSlot(pos);
				const auto overRm = (over >= 0 && over < count)
					&& removeBadgeRect(slotRectAt(over, cols)).contains(pos);
				if (bstate->hoveredSlot != over || bstate->hoveredRemove != overRm) {
					bstate->hoveredSlot = over;
					bstate->hoveredRemove = overRm;
					board->setCursor((over >= 0) ? style::cur_pointer : style::cur_default);
					board->update();
				}
			} else if (e->type() == QEvent::Leave) {
				if (bstate->draggingFrom < 0) {
					bstate->hoveredSlot = -1;
					bstate->hoveredRemove = false;
					board->update();
				}
			} else if (e->type() == QEvent::MouseButtonPress) {
				const auto me = static_cast<QMouseEvent*>(e.get());
				const auto pos = me->pos();
				const auto idx = hitSlot(pos);
				if (me->button() == Qt::RightButton && idx >= 0 && idx < count) {
					bstate->favs.erase(bstate->favs.begin() + idx);
					SetFavoritePeers(accountId, bstate->favs);
					bstate->hoveredSlot = -1;
					recalcBoardHeight();
					return;
				}
				if (me->button() == Qt::LeftButton && idx >= 0) {
					if (idx < count && removeBadgeRect(slotRectAt(idx, cols)).contains(pos)) {
						bstate->favs.erase(bstate->favs.begin() + idx);
						SetFavoritePeers(accountId, bstate->favs);
						bstate->hoveredSlot = -1;
						bstate->hoveredRemove = false;
						recalcBoardHeight();
						return;
					}
					if (idx < count) {
						bstate->draggingFrom = idx;
						bstate->dropTarget = idx;
						bstate->dragMoved = false;
						bstate->pressPos = pos;
						bstate->dragPos = pos;
					} else {
						QSet<quint64> existing;
						for (const auto id : bstate->favs) {
							existing.insert(id);
						}
						const auto weakBoard = QPointer<Ui::RpWidget>(board);
						ShowPickGridPeerBox(controller, existing, [=](std::vector<quint64> pickedIds) {
							if (!weakBoard) {
								return;
							}
							for (const auto id : pickedIds) {
								bstate->favs.push_back(id);
							}
							SetFavoritePeers(accountId, bstate->favs);
							recalcBoardHeight();
						});
					}
				}
			} else if (e->type() == QEvent::MouseButtonRelease) {
				if (bstate->draggingFrom >= 0) {
					const auto from = bstate->draggingFrom;
					const auto to = bstate->dropTarget;
					const auto moved = bstate->dragMoved;
					bstate->draggingFrom = -1;
					bstate->dropTarget = -1;
					bstate->dragMoved = false;
					board->setCursor(style::cur_pointer);
					if (moved && to >= 0 && to < int(bstate->favs.size()) && from != to) {
						const auto item = bstate->favs[from];
						bstate->favs.erase(bstate->favs.begin() + from);
						bstate->favs.insert(bstate->favs.begin() + to, item);
						SetFavoritePeers(accountId, bstate->favs);
					}
					board->update();
				}
			}
		}, board->lifetime());

		const auto applyColumnsStep = [=](int cols) {
			SetColumns(cols);
			colsLabel->setText(Tr::Get(
				QString::fromUtf8("Количество колонок: %1").arg(Columns()),
				u"Columns: %1"_q.arg(Columns())));
			stepSlider->update();
			recalcBoardHeight();
		};
		stepSlider->events() | rpl::on_next([=](not_null<QEvent*> e) {
			if (e->type() == QEvent::MouseButtonPress) {
				const auto me = static_cast<QMouseEvent*>(e.get());
				if (me->button() == Qt::LeftButton) {
					sstate->dragging = true;
					applyColumnsStep(stepFromX(me->pos().x(), stepSlider->width()));
				}
			} else if (e->type() == QEvent::MouseMove) {
				const auto me = static_cast<QMouseEvent*>(e.get());
				const auto step = stepFromX(me->pos().x(), stepSlider->width());
				if (sstate->dragging) {
					applyColumnsStep(step);
				} else if (sstate->hoveredStep != step) {
					sstate->hoveredStep = step;
					stepSlider->update();
				}
			} else if (e->type() == QEvent::MouseButtonRelease) {
				const auto me = static_cast<QMouseEvent*>(e.get());
				if (me->button() == Qt::LeftButton && sstate->dragging) {
					sstate->dragging = false;
					applyColumnsStep(stepFromX(me->pos().x(), stepSlider->width()));
				}
			} else if (e->type() == QEvent::Leave) {
				if (sstate->hoveredStep != -1) {
					sstate->hoveredStep = -1;
					stepSlider->update();
				}
			}
		}, stepSlider->lifetime());

		Changes() | rpl::on_next([=] {
			if (bstate->draggingFrom < 0) {
				bstate->favs = FavoritePeers(accountId);
			}
			colsLabel->setText(Tr::Get(
				QString::fromUtf8("Количество колонок: %1").arg(Columns()),
				u"Columns: %1"_q.arg(Columns())));
			stepSlider->update();
			recalcBoardHeight();
		}, box->lifetime());

		dividerCb->checkedChanges() | rpl::on_next([=](bool checked) {
			SetShowDivider(checked);
			recalcBoardHeight();
		}, dividerCb->lifetime());

		session->changes().peerUpdates(
			Data::PeerUpdate::Flag::Photo | Data::PeerUpdate::Flag::Name
		) | rpl::on_next([=] {
			board->update();
		}, board->lifetime());

		box->addLeftButton(
			Tr::Value(QString::fromUtf8("Очистить слоты"), u"Clear slots"_q),
			[=] {
				if (!bstate->favs.empty()) {
					bstate->favs.clear();
					bstate->hoveredSlot = -1;
					bstate->hoveredRemove = false;
					SetFavoritePeers(accountId, bstate->favs);
					recalcBoardHeight();
				}
			});
		box->addButton(Tr::Value(QString::fromUtf8("Готово"), u"Done"_q), [=] {
			box->closeBox();
		});
	}));
}

void ShowQuickSearchBox(not_null<Window::SessionController*> controller) {
	controller->show(Box([=](not_null<Ui::GenericBox*> box) {
		const auto boxW = style::ConvertScale(450);
		const auto winH = controller->widget()->height();
		const auto fixedBoxH = std::clamp(
			int(winH * 0.75),
			style::ConvertScale(380),
			std::max(style::ConvertScale(380), winH - style::ConvertScale(64)));
		box->setWidth(boxW);
		box->setMinHeight(fixedBoxH);
		box->setMaxHeight(fixedBoxH);
		box->setTitle(tr::lng_dlg_filter());

		const auto session = &controller->session();
		const auto accountId = session->userId().bare;
		const auto weakBox = QPointer<Ui::GenericBox>(box.get());

		struct LocalPeerItem {
			PeerData *peer = nullptr;
			QString title;
			QString username;
			QString subtitle;
			int unreadCount = 0;
		};
		struct FoundMsgItem {
			PeerData *peer = nullptr;
			MsgId msgId = 0;
			QString peerTitle;
			QString snippet;
			QString dateStr;
		};
		struct SearchState {
			explicit SearchState(not_null<Main::Session*> s)
			: api(&s->mtp()) {
			}
			MTP::Sender api;
			mtpRequestId contactsReqId = 0;
			mtpRequestId messagesReqId = 0;
			QTimer remoteTimer;
			QString activeQuery;
			std::vector<LocalPeerItem> allLocal;
			std::vector<LocalPeerItem> globalPeers;
			std::vector<FoundMsgItem> foundMessages;
			bool searchingRemote = false;
			Fn<void()> activateFirst;
			base::unique_qptr<Ui::PopupMenu> contextMenu;
		};
		const auto sstate = box->lifetime().make_state<SearchState>(session);
		sstate->remoteTimer.setSingleShot(true);
		sstate->remoteTimer.setInterval(320);

		{
			QSet<quint64> seen;
			const auto addFrom = [&](Dialogs::MainList *list) {
				if (!list) {
					return;
				}
				for (const auto &row : list->indexed()->all()) {
					const auto h = row->key().history();
					if (!h) {
						continue;
					}
					const auto peer = h->peer.get();
					if (!peer || seen.contains(peer->id.value)) {
						continue;
					}
					if (const auto u = peer->asUser()) {
						if (Settings::instance().isUserFullHidden(u)) {
							continue;
						}
					}
					if (SecretFolders::IsPeerHiddenInSecretFolder(accountId, peer->id.value)) {
						continue;
					}
					seen.insert(peer->id.value);
					peer->loadUserpic();
					QString sub;
					if (!peer->username().isEmpty()) {
						sub = u"@"_q + peer->username();
					} else if (peer->isBroadcast()) {
						sub = FormatMembersLabel(PeerMembersCount(peer));
					}
					sstate->allLocal.push_back(LocalPeerItem{
						.peer = peer,
						.title = DisplayPeerTitle(peer),
						.username = peer->username(),
						.subtitle = sub,
						.unreadCount = h->chatListBadgesState().unreadCounter,
					});
				}
			};
			addFrom(session->data().chatsList());
			if (const auto archive = session->data().folderLoaded(Data::Folder::kId)) {
				addFrom(archive->chatsList());
			}
		}

		const auto topWrap = box->setPinnedToTopContent(
			object_ptr<Ui::VerticalLayout>(box));
		const auto searchField = topWrap->add(
			object_ptr<Ui::InputField>(
				topWrap,
				st::defaultInputField,
				Tr::Value(
					QString::fromUtf8("Поиск чатов, каналов и сообщений..."),
					u"Search chats, channels and messages..."_q),
				QString()),
			style::margins(
				st::boxRowPadding.left(),
				style::ConvertScale(8),
				st::boxRowPadding.right(),
				style::ConvertScale(10)));

		const auto listWrap = box->addRow(
			object_ptr<Ui::VerticalLayout>(box),
			style::margins(0, 0, 0, style::ConvertScale(8)));

		const auto openPeer = [=](not_null<PeerData*> peer, MsgId msgId) {
			RecordQuickSearchClick(accountId, peer->id.value);
			if (base::IsCtrlPressed()) {
				controller->showInNewWindow(Window::SeparateId(peer));
			} else {
				controller->showPeerHistory(
					peer,
					Window::SectionShow::Way::ClearStack,
					msgId ? msgId : ShowAtUnreadMsgId);
			}
			if (weakBox) {
				weakBox->closeBox();
			}
		};

		const auto renderResults = std::make_shared<Fn<void()>>();
		*renderResults = [=] {
			if (!weakBox) {
				return;
			}
			sstate->contextMenu = nullptr;
			listWrap->clear();
			sstate->activateFirst = nullptr;

			const auto q = sstate->activeQuery.trimmed();
			const auto qLower = q.toLower();
			const auto qNoAt = qLower.startsWith('@') ? qLower.mid(1) : qLower;
			int totalRows = 0;

			const auto addHeader = [&](const QString &title) {
				listWrap->add(
					object_ptr<Ui::FlatLabel>(
						listWrap,
						title,
						st::defaultSubsectionTitle),
					style::margins(
						style::ConvertScale(18),
						totalRows == 0 ? style::ConvertScale(10) : style::ConvertScale(12),
						style::ConvertScale(18),
						style::ConvertScale(4)));
			};

			const auto addPeerRow = [&](const LocalPeerItem &item, bool fromRecentHistory) {
				++totalRows;
				const auto peer = item.peer;
				if (!sstate->activateFirst && peer) {
					sstate->activateFirst = [=] { openPeer(peer, MsgId(0)); };
				}
				const auto row = listWrap->add(object_ptr<Ui::RpWidget>(listWrap));
				row->resize(boxW, style::ConvertScale(54));
				row->setMouseTracking(true);
				row->setCursor(style::cur_pointer);

				struct RowSt {
					bool hovered = false;
					Ui::PeerUserpicView view;
				};
				const auto rst = row->lifetime().make_state<RowSt>();
				const auto title = item.title;
				const auto subtitle = item.subtitle;
				row->paintRequest() | rpl::on_next([=] {
					auto p = QPainter(row);
					auto hq = PainterHighQualityEnabler(p);
					if (rst->hovered) {
						p.fillRect(row->rect(), st::windowBgOver);
					}
					const auto avSize = style::ConvertScale(38);
					const auto ax = style::ConvertScale(18);
					const auto ay = (row->height() - avSize) / 2;
					PaintPeerAvatar(p, peer, rst->view, ax, ay, row->width(), avSize, peer->id.value);

					const auto rightLimit = row->width() - style::ConvertScale(18);
					const auto tx = ax + avSize + style::ConvertScale(12);
					const auto tw = std::max(style::ConvertScale(40), rightLimit - tx);
					if (!subtitle.isEmpty()) {
						p.setFont(st::semiboldFont);
						p.setPen(st::windowFg);
						p.drawText(
							QRect(tx, style::ConvertScale(8), tw, style::ConvertScale(20)),
							Qt::AlignLeft | Qt::AlignVCenter,
							st::semiboldFont->elided(title, tw));
						p.setFont(st::normalFont);
						p.setPen(st::windowSubTextFg);
						p.drawText(
							QRect(tx, style::ConvertScale(28), tw, style::ConvertScale(18)),
							Qt::AlignLeft | Qt::AlignVCenter,
							st::normalFont->elided(subtitle, tw));
					} else {
						p.setFont(st::semiboldFont);
						p.setPen(st::windowFg);
						p.drawText(
							QRect(tx, 0, tw, row->height()),
							Qt::AlignLeft | Qt::AlignVCenter,
							st::semiboldFont->elided(title, tw));
					}
				}, row->lifetime());
				row->events() | rpl::on_next([=](not_null<QEvent*> e) {
					if (e->type() == QEvent::Enter) {
						rst->hovered = true;
						row->update();
					} else if (e->type() == QEvent::Leave) {
						rst->hovered = false;
						row->update();
					} else if (e->type() == QEvent::MouseButtonRelease) {
						const auto me = static_cast<QMouseEvent*>(e.get());
						if (me->button() == Qt::LeftButton && row->rect().contains(me->pos())) {
							openPeer(peer, MsgId(0));
						} else if (me->button() == Qt::RightButton && fromRecentHistory) {
							sstate->contextMenu = base::make_unique_q<Ui::PopupMenu>(
								row,
								st::popupMenuWithIcons);
							sstate->contextMenu->addAction(
								Tr::Get(QString::fromUtf8("Убрать из недавних"), u"Remove from recent"_q),
								[=] {
									RemoveQuickSearchHistoryItem(accountId, peer->id.value);
									crl::on_main(box, [=] {
										if (*renderResults) {
											(*renderResults)();
										}
									});
								},
								&st::menuIconDelete);
							sstate->contextMenu->popup(me->globalPos());
						}
					}
				}, row->lifetime());
			};

			QSet<quint64> localShownIds;
			if (q.isEmpty()) {
				std::vector<LocalPeerItem> recentItems;
				const auto &histIds = EnsureQuickSearchHistory(accountId);
				for (const auto pidVal : histIds) {
					const auto peer = session->data().peerLoaded(PeerId(pidVal));
					if (!peer) {
						continue;
					}
					if (const auto u = peer->asUser()) {
						if (Settings::instance().isUserFullHidden(u)) {
							continue;
						}
					}
					if (SecretFolders::IsPeerHiddenInSecretFolder(accountId, peer->id.value)) {
						continue;
					}
					peer->loadUserpic();
					QString sub;
					if (!peer->username().isEmpty()) {
						sub = u"@"_q + peer->username();
					} else if (peer->isBroadcast()) {
						sub = FormatMembersLabel(PeerMembersCount(peer));
					}
					recentItems.push_back(LocalPeerItem{
						.peer = peer,
						.title = DisplayPeerTitle(peer),
						.username = peer->username(),
						.subtitle = sub,
						.unreadCount = 0,
					});
				}
				if (!recentItems.empty()) {
					addHeader(Tr::Get(QString::fromUtf8("Недавние чаты"), u"Recent chats"_q));
					for (const auto &ri : recentItems) {
						addPeerRow(ri, true);
					}
				}
			} else {
				std::vector<const LocalPeerItem*> localMatches;
				for (const auto &item : sstate->allLocal) {
					const auto matchTitle = item.title.toLower().contains(qLower);
					const auto matchUser = !qNoAt.isEmpty()
						&& !item.username.isEmpty()
						&& item.username.toLower().contains(qNoAt);
					if (!matchTitle && !matchUser) {
						continue;
					}
					localMatches.push_back(&item);
					localShownIds.insert(item.peer->id.value);
					if (int(localMatches.size()) >= 30) {
						break;
					}
				}
				if (!localMatches.empty()) {
					addHeader(Tr::Get(QString::fromUtf8("Чаты и контакты"), u"Chats and contacts"_q));
					for (const auto *ip : localMatches) {
						addPeerRow(*ip, false);
					}
				}
			}

			if (!q.isEmpty() && !sstate->globalPeers.empty()) {
				std::vector<const LocalPeerItem*> filteredGlobal;
				for (const auto &gp : sstate->globalPeers) {
					if (gp.peer && !localShownIds.contains(gp.peer->id.value)) {
						filteredGlobal.push_back(&gp);
					}
				}
				if (!filteredGlobal.empty()) {
					addHeader(Tr::Get(QString::fromUtf8("Глобальный поиск"), u"Global search"_q));
					for (const auto *gp : filteredGlobal) {
						addPeerRow(*gp, false);
					}
				}
			}

			if (!q.isEmpty() && !sstate->foundMessages.empty()) {
				addHeader(Tr::Get(QString::fromUtf8("Сообщения"), u"Messages"_q));
				for (const auto &m : sstate->foundMessages) {
					if (!m.peer) {
						continue;
					}
					++totalRows;
					const auto peer = m.peer;
					const auto mid = m.msgId;
					if (!sstate->activateFirst) {
						sstate->activateFirst = [=] { openPeer(peer, mid); };
					}
					const auto row = listWrap->add(object_ptr<Ui::RpWidget>(listWrap));
					row->resize(boxW, style::ConvertScale(56));
					row->setMouseTracking(true);
					row->setCursor(style::cur_pointer);

					struct MsgRowSt {
						bool hovered = false;
						Ui::PeerUserpicView view;
					};
					const auto rst = row->lifetime().make_state<MsgRowSt>();
					const auto peerTitle = m.peerTitle;
					const auto snippet = m.snippet;
					const auto dateStr = m.dateStr;
					row->paintRequest() | rpl::on_next([=] {
						auto p = QPainter(row);
						auto hq = PainterHighQualityEnabler(p);
						if (rst->hovered) {
							p.fillRect(row->rect(), st::windowBgOver);
						}
						const auto avSize = style::ConvertScale(38);
						const auto ax = style::ConvertScale(18);
						const auto ay = (row->height() - avSize) / 2;
						PaintPeerAvatar(p, peer, rst->view, ax, ay, row->width(), avSize, peer->id.value);

						const auto tx = ax + avSize + style::ConvertScale(12);
						const auto rightPad = style::ConvertScale(18);
						p.setFont(st::normalFont);
						const auto dateW = st::normalFont->width(dateStr);
						const auto titleW = std::max(style::ConvertScale(40), row->width() - tx - dateW - rightPad - style::ConvertScale(8));
						p.setFont(st::semiboldFont);
						p.setPen(st::windowFg);
						p.drawText(
							QRect(tx, style::ConvertScale(8), titleW, style::ConvertScale(20)),
							Qt::AlignLeft | Qt::AlignVCenter,
							st::semiboldFont->elided(peerTitle, titleW));
						p.setFont(st::normalFont);
						p.setPen(st::windowSubTextFg);
						p.drawText(
							QRect(row->width() - rightPad - dateW, style::ConvertScale(8), dateW, style::ConvertScale(20)),
							Qt::AlignRight | Qt::AlignVCenter,
							dateStr);
						const auto snipW = std::max(style::ConvertScale(40), row->width() - tx - rightPad);
						p.drawText(
							QRect(tx, style::ConvertScale(29), snipW, style::ConvertScale(19)),
							Qt::AlignLeft | Qt::AlignVCenter,
							st::normalFont->elided(snippet, snipW));
					}, row->lifetime());
					row->events() | rpl::on_next([=](not_null<QEvent*> e) {
						if (e->type() == QEvent::Enter) {
							rst->hovered = true;
							row->update();
						} else if (e->type() == QEvent::Leave) {
							rst->hovered = false;
							row->update();
						} else if (e->type() == QEvent::MouseButtonRelease) {
							const auto me = static_cast<QMouseEvent*>(e.get());
							if (me->button() == Qt::LeftButton && row->rect().contains(me->pos())) {
								openPeer(peer, mid);
							}
						}
					}, row->lifetime());
				}
			}

			const auto remotePending = sstate->searchingRemote || sstate->remoteTimer.isActive();
			if (totalRows == 0 && !remotePending) {
				listWrap->add(
					object_ptr<Ui::FlatLabel>(
						listWrap,
						q.isEmpty()
							? Tr::Value(
								QString::fromUtf8("История поиска пуста. Введите название чата или канала."),
								u"Search history is empty. Type a chat or channel name."_q)
							: Tr::Value(
								QString::fromUtf8("Ничего не найдено."),
								u"Nothing found."_q),
						st::boxDividerLabel),
					style::margins(
						st::boxRowPadding.left(),
						style::ConvertScale(16),
						st::boxRowPadding.right(),
						style::ConvertScale(16)));
			} else if (remotePending && !q.isEmpty()) {
				const auto vPad = (totalRows == 0)
					? style::ConvertScale(16)
					: style::ConvertScale(8);
				listWrap->add(
					object_ptr<Ui::FlatLabel>(
						listWrap,
						Tr::Value(
							QString::fromUtf8("Поиск в Telegram..."),
							u"Searching Telegram..."_q),
						st::boxDividerLabel),
					style::margins(
						st::boxRowPadding.left(),
						vPad,
						st::boxRowPadding.right(),
						vPad));
			}
		};

		const auto runRemoteSearch = [=] {
			if (!weakBox) {
				return;
			}
			const auto q = sstate->activeQuery.trimmed();
			if (q.size() < 2) {
				return;
			}
			if (sstate->contactsReqId) {
				sstate->api.request(base::take(sstate->contactsReqId)).cancel();
			}
			if (sstate->messagesReqId) {
				sstate->api.request(base::take(sstate->messagesReqId)).cancel();
			}
			sstate->searchingRemote = true;
			(*renderResults)();

			const auto checkDone = [=] {
				if (!sstate->contactsReqId && !sstate->messagesReqId) {
					sstate->searchingRemote = false;
				}
				(*renderResults)();
			};

			if (q.size() >= 3) {
				sstate->contactsReqId = sstate->api.request(MTPcontacts_Search(
					MTP_flags(MTPcontacts_Search::Flags(0)),
					MTP_string(q),
					MTP_int(15)
				)).done([=](const MTPcontacts_Found &result) {
					sstate->contactsReqId = 0;
					if (!weakBox || sstate->activeQuery.trimmed() != q) {
						return;
					}
					const auto &d = result.data();
					session->data().processUsers(d.vusers());
					session->data().processChats(d.vchats());
					sstate->globalPeers.clear();
					QSet<quint64> seen;
					const auto pushMtpPeer = [&](const MTPPeer &mp) {
						const auto peer = session->data().peer(peerFromMTP(mp));
						if (seen.contains(peer->id.value)) {
							return;
						}
						if (const auto u = peer->asUser()) {
							if (Settings::instance().isUserFullHidden(u)) {
								return;
							}
						}
						if (SecretFolders::IsPeerHiddenInSecretFolder(accountId, peer->id.value)) {
							return;
						}
						seen.insert(peer->id.value);
						peer->loadUserpic();
						QString sub;
						if (!peer->username().isEmpty()) {
							sub = u"@"_q + peer->username();
						}
						if (peer->isBroadcast()) {
							const auto mstr = FormatMembersLabel(PeerMembersCount(peer));
							if (!mstr.isEmpty()) {
								sub = sub.isEmpty() ? mstr : (sub + u", "_q + mstr);
							}
						}
						sstate->globalPeers.push_back(LocalPeerItem{
							.peer = peer,
							.title = DisplayPeerTitle(peer),
							.username = peer->username(),
							.subtitle = sub,
							.unreadCount = 0,
						});
					};
					for (const auto &mp : d.vmy_results().v) {
						pushMtpPeer(mp);
					}
					for (const auto &mp : d.vresults().v) {
						pushMtpPeer(mp);
					}
					checkDone();
				}).fail([=] {
					sstate->contactsReqId = 0;
					if (weakBox && sstate->activeQuery.trimmed() == q) {
						checkDone();
					}
				}).send();
			}

			sstate->messagesReqId = sstate->api.request(MTPmessages_SearchGlobal(
				MTP_flags(MTPmessages_SearchGlobal::Flags(0)),
				MTP_int(0),
				MTPInputChannel(),
				MTP_string(q),
				MTP_inputMessagesFilterEmpty(),
				MTP_int(0),
				MTP_int(0),
				MTP_int(0),
				MTP_inputPeerEmpty(),
				MTP_int(0),
				MTP_int(25)
			)).done([=](const MTPmessages_Messages &result) {
				sstate->messagesReqId = 0;
				if (!weakBox || sstate->activeQuery.trimmed() != q) {
					return;
				}
				const QVector<MTPMessage> *msgs = nullptr;
				switch (result.type()) {
				case mtpc_messages_messages: {
					const auto &d = result.c_messages_messages();
					session->data().processUsers(d.vusers());
					session->data().processChats(d.vchats());
					msgs = &d.vmessages().v;
				} break;
				case mtpc_messages_messagesSlice: {
					const auto &d = result.c_messages_messagesSlice();
					session->data().processUsers(d.vusers());
					session->data().processChats(d.vchats());
					msgs = &d.vmessages().v;
				} break;
				case mtpc_messages_channelMessages: {
					const auto &d = result.c_messages_channelMessages();
					session->data().processUsers(d.vusers());
					session->data().processChats(d.vchats());
					msgs = &d.vmessages().v;
				} break;
				default:
					break;
				}
				sstate->foundMessages.clear();
				if (msgs) {
					const auto today = QDate::currentDate();
					for (const auto &msg : *msgs) {
						if (msg.type() != mtpc_message) {
							continue;
						}
						const auto &m = msg.c_message();
						const auto peer = session->data().peerLoaded(peerFromMTP(m.vpeer_id()));
						if (!peer) {
							continue;
						}
						if (const auto u = peer->asUser()) {
							if (Settings::instance().isUserFullHidden(u)) {
								continue;
							}
						}
						if (SecretFolders::IsPeerHiddenInSecretFolder(accountId, peer->id.value)) {
							continue;
						}
						peer->loadUserpic();
						auto snippet = qs(m.vmessage()).simplified();
						if (snippet.isEmpty()) {
							snippet = Tr::Get(QString::fromUtf8("Медиафайл"), u"Media"_q);
						}
						const auto dt = QDateTime::fromSecsSinceEpoch(m.vdate().v);
						const auto dStr = (dt.date() == today)
							? dt.toString(u"HH:mm"_q)
							: dt.toString(u"dd.MM.yy"_q);
						sstate->foundMessages.push_back(FoundMsgItem{
							.peer = peer,
							.msgId = MsgId(m.vid().v),
							.peerTitle = DisplayPeerTitle(peer),
							.snippet = snippet,
							.dateStr = dStr,
						});
					}
				}
				checkDone();
			}).fail([=] {
				sstate->messagesReqId = 0;
				if (weakBox && sstate->activeQuery.trimmed() == q) {
					checkDone();
				}
			}).send();
		};

		QObject::connect(&sstate->remoteTimer, &QTimer::timeout, box, runRemoteSearch);

		searchField->changes() | rpl::on_next([=] {
			sstate->activeQuery = searchField->getLastText();
			sstate->globalPeers.clear();
			sstate->foundMessages.clear();
			sstate->searchingRemote = false;
			if (sstate->contactsReqId) {
				sstate->api.request(base::take(sstate->contactsReqId)).cancel();
			}
			if (sstate->messagesReqId) {
				sstate->api.request(base::take(sstate->messagesReqId)).cancel();
			}
			sstate->remoteTimer.stop();
			if (sstate->activeQuery.trimmed().size() >= 2) {
				sstate->remoteTimer.start();
			}
			(*renderResults)();
		}, searchField->lifetime());

		searchField->submits() | rpl::on_next([=] {
			if (sstate->activateFirst) {
				sstate->activateFirst();
			}
		}, searchField->lifetime());

		session->changes().peerUpdates(
			Data::PeerUpdate::Flag::Photo
		) | rpl::on_next([=] {
			listWrap->update();
		}, box->lifetime());

		box->lifetime().add([=] {
			*renderResults = nullptr;
		});

		(*renderResults)();

		box->setFocusCallback([=] {
			searchField->setFocusFast();
		});
		box->addButton(tr::lng_close(), [=] {
			box->closeBox();
		});
	}));
}

struct GridWidget::Impl {
	struct TileEntry {
		History *history = nullptr;
		Data::Folder *folder = nullptr;
		bool isFavorite = false;
	};

	not_null<GridWidget*> host;
	not_null<Window::SessionController*> controller;
	Data::Folder *folder = nullptr;
	Ui::ScrollArea *scroll = nullptr;
	Ui::RpWidget *canvas = nullptr;
	std::vector<TileEntry> entries;
	int favoriteCount = 0;
	int hoveredIndex = -1;
	QTimer rebuildTimer;
	QTimer prefetchTimer;
	base::unique_qptr<Ui::PopupMenu> menu;
	bool loadMorePending = false;
	bool suppressNextClick = false;
	int pressedIndex = -1;
	QPoint pressPos;
	bool dragging = false;
	int dragIndex = -1;
	quint64 dragPeerId = 0;
	bool dragWasFavorite = false;
	QPoint dragPos;
	std::vector<quint64> dragFavs;

	Impl(
		not_null<GridWidget*> host,
		not_null<Window::SessionController*> controller)
	: host(host)
	, controller(controller) {
		scroll = Ui::CreateChild<Ui::ScrollArea>(host, st::defaultScrollArea);
		canvas = scroll->setOwnedWidget(object_ptr<Ui::RpWidget>(scroll));
		canvas->setMouseTracking(true);
		scroll->show();

		rebuildTimer.setSingleShot(true);
		rebuildTimer.setInterval(45);
		QObject::connect(&rebuildTimer, &QTimer::timeout, host, [=] {
			rebuildNow();
		});

		prefetchTimer.setSingleShot(true);
		prefetchTimer.setInterval(200);
		QObject::connect(&prefetchTimer, &QTimer::timeout, host, [=] {
			PrefetchAccountAvatars(&controller->session());
		});

		scroll->scrolls() | rpl::on_next([=] {
			maybeRequestMore();
		}, scroll->lifetime());

		canvas->paintRequest() | rpl::on_next([=] {
			paintCanvas();
		}, canvas->lifetime());

		canvas->events() | rpl::on_next([=](not_null<QEvent*> e) {
			handleCanvasEvent(e);
		}, canvas->lifetime());

		host->sizeValue() | rpl::on_next([=](QSize sz) {
			scroll->setGeometry(QRect(QPoint(), sz));
			updateCanvasSize();
		}, host->lifetime());

		const auto session = &controller->session();
		Changes() | rpl::on_next([=] {
			scheduleRebuild();
		}, host->lifetime());

		controller->activeChatsFilter() | rpl::on_next([=](FilterId) {
			loadMorePending = false;
			scroll->scrollToY(0);
			scheduleRebuild();
		}, host->lifetime());

		controller->activeChatChanges() | rpl::on_next([=] {
			canvas->update();
		}, host->lifetime());

		session->data().chatsListChanges() | rpl::on_next([=] {
			loadMorePending = false;
			scheduleRebuild();
			schedulePrefetch();
		}, host->lifetime());

		session->data().chatsListLoadedEvents() | rpl::on_next([=] {
			loadMorePending = false;
			scheduleRebuild();
			schedulePrefetch();
		}, host->lifetime());

		session->data().chatsFilters().changed() | rpl::on_next([=] {
			schedulePrefetch();
		}, host->lifetime());

		session->changes().peerUpdates(
			Data::PeerUpdate::Flag::Photo
			| Data::PeerUpdate::Flag::Name
			| Data::PeerUpdate::Flag::OnlineStatus
			| Data::PeerUpdate::Flag::Notifications
		) | rpl::on_next([=](const Data::PeerUpdate &update) {
			if (update.flags & Data::PeerUpdate::Flag::Photo) {
				WarmPeerAvatar(EnsureAccountAvatarCache(session), update.peer);
			}
			canvas->update();
		}, host->lifetime());

		session->changes().entryUpdates(
			Data::EntryUpdate::Flag::Repaint
			| Data::EntryUpdate::Flag::HasPinnedMessages
		) | rpl::on_next([=] {
			scheduleRebuild();
		}, host->lifetime());

		session->changes().entryUpdates(
			Data::EntryUpdate::Flag::Destroyed
		) | rpl::on_next([=] {
			rebuildNow();
		}, host->lifetime());

		SecretFolders::FoldersChanges() | rpl::on_next([=] {
			scheduleRebuild();
		}, host->lifetime());

		Settings::instance().unreadOnlyActiveChanges() | rpl::on_next([=] {
			scheduleRebuild();
		}, host->lifetime());

		Settings::instance().fullHiddenUsersChanges() | rpl::on_next([=] {
			scheduleRebuild();
		}, host->lifetime());

		Settings::instance().showArchiveButtonInTopBarChanges() | rpl::on_next([=] {
			scheduleRebuild();
		}, host->lifetime());

		Settings::instance().streamerModeChanges() | rpl::on_next([=] {
			canvas->update();
		}, host->lifetime());

		session->data().sendActionManager().animationUpdated() | rpl::on_next([=] {
			if (ShowTypingInMiniatures()) {
				canvas->update();
			}
		}, host->lifetime());

		ShowTypingInMiniaturesChanges() | rpl::on_next([=] {
			canvas->update();
		}, host->lifetime());

		style::PaletteChanged() | rpl::on_next([=] {
			canvas->update();
		}, host->lifetime());

		PrefetchAccountAvatars(session);
		rebuildNow();
	}

	void schedulePrefetch() {
		if (!prefetchTimer.isActive()) {
			prefetchTimer.start();
		}
	}

	void scheduleRebuild() {
		if (dragging) {
			return;
		}
		if (!rebuildTimer.isActive()) {
			rebuildTimer.start();
		}
	}

	void maybeRequestMore() {
		if (loadMorePending || !scroll) {
			return;
		}
		if (scroll->scrollTop() + style::ConvertScale(320) < scroll->scrollTopMax()) {
			return;
		}
		const auto session = &controller->session();
		const auto filterId = folder ? FilterId(0) : controller->activeChatsFilterCurrent();
		if (filterId != 0) {
			const auto loaded = session->data().chatsListLoaded(nullptr);
			if (!session->data().chatsFilters().loadNextExceptions(loaded) && !loaded) {
				loadMorePending = true;
				session->api().requestDialogs(nullptr);
			}
		} else if (!session->data().chatsListLoaded(folder)) {
			loadMorePending = true;
			session->api().requestDialogs(folder);
		}
	}

	int activeColumns() const {
		const auto desired = EffectiveColumns();
		if (!scroll) {
			return desired;
		}
		const auto cell = std::max(1, CellSize());
		const auto fit = std::max(kMinColumns, scroll->width() / cell);
		return std::min(desired, fit);
	}

	QRect tileRect(int index) const {
		const auto cols = activeColumns();
		const auto cell = CellSize();
		const auto availW = scroll->width();
		const auto gridW = cols * cell;
		const auto startX = std::max(0, (availW - gridW) / 2);
		const auto topPad = style::ConvertScale(4);
		const auto hasDivider = ShowDivider()
			&& (favoriteCount > 0)
			&& (int(entries.size()) > favoriteCount);

		if (index < favoriteCount || !hasDivider) {
			const auto row = index / cols;
			const auto col = index % cols;
			return QRect(startX + col * cell, topPad + row * cell, cell, cell);
		}
		const auto favRows = (favoriteCount + cols - 1) / cols;
		const auto dividerBand = style::ConvertScale(16);
		const auto regIndex = index - favoriteCount;
		const auto regRow = regIndex / cols;
		const auto regCol = regIndex % cols;
		return QRect(
			startX + regCol * cell,
			topPad + favRows * cell + dividerBand + regRow * cell,
			cell,
			cell);
	}

	int dividerY() const {
		const auto cols = activeColumns();
		const auto cell = CellSize();
		const auto favRows = (favoriteCount + cols - 1) / cols;
		return style::ConvertScale(4) + favRows * cell + style::ConvertScale(8);
	}

	void updateCanvasSize() {
		const auto w = std::max(1, scroll->width());
		const auto cols = activeColumns();
		const auto cell = CellSize();
		auto totalH = style::ConvertScale(12);
		if (!entries.empty()) {
			const auto hasDivider = ShowDivider()
				&& (favoriteCount > 0)
				&& (int(entries.size()) > favoriteCount);
			if (hasDivider) {
				const auto favRows = (favoriteCount + cols - 1) / cols;
				const auto regCount = int(entries.size()) - favoriteCount;
				const auto regRows = (regCount + cols - 1) / cols;
				totalH += favRows * cell + style::ConvertScale(16) + regRows * cell;
			} else {
				const auto totalRows = (int(entries.size()) + cols - 1) / cols;
				totalH += totalRows * cell;
			}
		}
		canvas->resize(w, std::max(totalH, scroll->height()));
		canvas->update();
		if (!entries.empty() && totalH < scroll->height() + style::ConvertScale(320)) {
			maybeRequestMore();
		}
	}

	void rebuildWithFavorites(const std::vector<quint64> &favsList) {
		entries.clear();
		favoriteCount = 0;

		const auto session = &controller->session();
		const auto accountId = session->userId().bare;
		auto &avatarCache = EnsureAccountAvatarCache(session);
		const auto filterId = folder ? FilterId(0) : controller->activeChatsFilterCurrent();
		const auto unreadOnly = Settings::instance().unreadOnlyActive();
		const auto hideArchiveRow = Settings::instance().showArchiveButtonInTopBar();
		const auto inArchive = (folder != nullptr && folder->id() == Data::Folder::kId);

		Dialogs::MainList *mainList = folder
			? folder->chatsList().get()
			: (filterId != 0
				? session->data().chatsFilters().chatsList(filterId).get()
				: session->data().chatsList().get());
		if (!mainList) {
			updateCanvasSize();
			return;
		}

		const auto passesFilters = [&](not_null<History*> history) {
			if (const auto user = history->peer->asUser()) {
				if (Settings::instance().isUserFullHidden(user)) {
					return false;
				}
			}
			if (inArchive && SecretFolders::IsPeerHiddenInSecretFolder(accountId, history->peer->id.value)) {
				return false;
			}
			if (unreadOnly) {
				const auto st = history->chatListBadgesState();
				if (!st.unread && st.unreadCounter <= 0 && !st.mention) {
					return false;
				}
			}
			return true;
		};

		QSet<quint64> listPeerIds;
		if (filterId != 0) {
			for (const auto &row : mainList->indexed()->all()) {
				if (const auto h = row->key().history()) {
					listPeerIds.insert(h->peer->id.value);
				}
			}
		}

		QSet<quint64> addedPeers;
		if (!inArchive) {
			for (const auto pid : favsList) {
				if (filterId != 0 && !listPeerIds.contains(pid)) {
					continue;
				}
				const auto peer = session->data().peerLoaded(PeerId(pid));
				if (!peer) {
					continue;
				}
				const auto history = session->data().historyLoaded(peer);
				if (!history || !passesFilters(history)) {
					continue;
				}
				WarmPeerAvatar(avatarCache, peer);
				addedPeers.insert(pid);
				entries.push_back(TileEntry{
					.history = history,
					.folder = nullptr,
					.isFavorite = true,
				});
			}
			favoriteCount = int(entries.size());
		}

		for (const auto &row : mainList->indexed()->all()) {
			if (const auto h = row->key().history()) {
				const auto pid = h->peer->id.value;
				if (addedPeers.contains(pid) || !passesFilters(h)) {
					continue;
				}
				WarmPeerAvatar(avatarCache, h->peer);
				addedPeers.insert(pid);
				entries.push_back(TileEntry{
					.history = h,
					.folder = nullptr,
					.isFavorite = false,
				});
			} else if (const auto f = row->key().folder()) {
				if (hideArchiveRow || unreadOnly) {
					continue;
				}
				entries.push_back(TileEntry{
					.history = nullptr,
					.folder = f,
					.isFavorite = false,
				});
			}
		}

		if (hoveredIndex >= int(entries.size())) {
			hoveredIndex = -1;
		}
		if (pressedIndex >= int(entries.size())) {
			pressedIndex = -1;
		}
		updateCanvasSize();
	}

	void rebuildNow() {
		if (dragging) {
			return;
		}
		const auto session = &controller->session();
		const auto accountId = session->userId().bare;
		if (IsEnabled()) {
			MaybeImportPinnedForAccount(session, false);
		}
		rebuildWithFavorites(FavoritePeers(accountId));
	}

	void beginDragFromPressed() {
		const auto inArchive = (folder != nullptr && folder->id() == Data::Folder::kId);
		if (inArchive
			|| pressedIndex < 0
			|| pressedIndex >= int(entries.size())
			|| !entries[pressedIndex].history) {
			return;
		}
		const auto accountId = controller->session().userId().bare;
		dragging = true;
		suppressNextClick = true;
		dragIndex = pressedIndex;
		dragPeerId = entries[pressedIndex].history->peer->id.value;
		dragWasFavorite = entries[pressedIndex].isFavorite;
		dragFavs = FavoritePeers(accountId);
		dragPos = pressPos;
		canvas->setCursor(Qt::ClosedHandCursor);
		canvas->update();
	}

	void updateDragAt(const QPoint &pos) {
		dragPos = pos;
		if (scroll) {
			const auto visY = pos.y() - scroll->scrollTop();
			const auto edge = style::ConvertScale(36);
			if (visY < edge && scroll->scrollTop() > 0) {
				scroll->scrollToY(std::max(0, scroll->scrollTop() - style::ConvertScale(14)));
			} else if (visY > scroll->height() - edge && scroll->scrollTop() < scroll->scrollTopMax()) {
				scroll->scrollToY(std::min(scroll->scrollTopMax(), scroll->scrollTop() + style::ConvertScale(14)));
			}
		}

		const auto targetIdx = hitTest(pos);
		const auto cols = activeColumns();
		const auto cell = CellSize();
		const auto favZoneBottomY = (favoriteCount > 0)
			? (ShowDivider()
				? dividerY()
				: (style::ConvertScale(4) + ((favoriteCount + cols - 1) / cols) * cell))
			: (style::ConvertScale(4) + cell);
		const auto aboveDivider = (favoriteCount > 0) && (pos.y() <= favZoneBottomY);
		const auto findInFavs = [&](quint64 pid) -> int {
			for (int i = 0; i < int(dragFavs.size()); ++i) {
				if (dragFavs[i] == pid) {
					return i;
				}
			}
			return -1;
		};
		const auto syncDragIndex = [&] {
			dragIndex = -1;
			for (int i = 0; i < int(entries.size()); ++i) {
				if (entries[i].history && entries[i].history->peer->id.value == dragPeerId) {
					dragIndex = i;
					break;
				}
			}
		};

		if (dragWasFavorite) {
			if (targetIdx >= 0
				&& targetIdx < favoriteCount
				&& targetIdx < int(entries.size())
				&& entries[targetIdx].history) {
				const auto targetPid = entries[targetIdx].history->peer->id.value;
				if (targetPid != dragPeerId) {
					const auto fromPos = findInFavs(dragPeerId);
					const auto toPos = findInFavs(targetPid);
					if (fromPos >= 0 && toPos >= 0 && fromPos != toPos) {
						dragFavs.erase(dragFavs.begin() + fromPos);
						dragFavs.insert(dragFavs.begin() + toPos, dragPeerId);
						rebuildWithFavorites(dragFavs);
						syncDragIndex();
					}
				}
			} else if (aboveDivider && targetIdx < 0 && favoriteCount > 0) {
				const auto lastFavIdx = favoriteCount - 1;
				if (lastFavIdx < int(entries.size()) && entries[lastFavIdx].history) {
					const auto lastPid = entries[lastFavIdx].history->peer->id.value;
					if (lastPid != dragPeerId) {
						const auto fromPos = findInFavs(dragPeerId);
						const auto toPos = findInFavs(lastPid);
						if (fromPos >= 0 && toPos >= 0 && fromPos != toPos) {
							dragFavs.erase(dragFavs.begin() + fromPos);
							dragFavs.insert(dragFavs.begin() + toPos, dragPeerId);
							rebuildWithFavorites(dragFavs);
							syncDragIndex();
						}
					}
				}
			}
		} else {
			const auto canPromote = (int(dragFavs.size()) < kMaxFavorites);
			if (canPromote
				&& targetIdx >= 0
				&& targetIdx < favoriteCount
				&& targetIdx < int(entries.size())
				&& entries[targetIdx].history) {
				const auto targetPid = entries[targetIdx].history->peer->id.value;
				const auto toPos = findInFavs(targetPid);
				if (toPos >= 0) {
					dragFavs.insert(dragFavs.begin() + toPos, dragPeerId);
					dragWasFavorite = true;
					rebuildWithFavorites(dragFavs);
					syncDragIndex();
				}
			} else if (canPromote && aboveDivider) {
				auto insertPos = int(dragFavs.size());
				if (favoriteCount > 0
					&& (favoriteCount - 1) < int(entries.size())
					&& entries[favoriteCount - 1].history) {
					const auto lastPos = findInFavs(entries[favoriteCount - 1].history->peer->id.value);
					if (lastPos >= 0) {
						insertPos = lastPos + 1;
					}
				}
				dragFavs.insert(dragFavs.begin() + insertPos, dragPeerId);
				dragWasFavorite = true;
				rebuildWithFavorites(dragFavs);
				syncDragIndex();
			} else if (canPromote && favoriteCount == 0 && (pressPos.y() - pos.y()) > style::ConvertScale(24)) {
				dragFavs.insert(dragFavs.begin(), dragPeerId);
				dragWasFavorite = true;
				rebuildWithFavorites(dragFavs);
				syncDragIndex();
			}
		}
		canvas->update();
	}

	void finishDrag(bool commit) {
		if (!dragging) {
			return;
		}
		const auto accountId = controller->session().userId().bare;
		const auto finalFavs = dragFavs;
		dragging = false;
		dragIndex = -1;
		dragPeerId = 0;
		dragWasFavorite = false;
		dragFavs.clear();
		canvas->setCursor((hoveredIndex >= 0) ? style::cur_pointer : style::cur_default);
		if (commit && finalFavs != FavoritePeers(accountId)) {
			SetFavoritePeers(accountId, finalFavs);
		} else {
			rebuildNow();
		}
	}

	int hitTest(const QPoint &pos) const {
		for (int i = 0; i < int(entries.size()); ++i) {
			if (tileRect(i).contains(pos)) {
				return i;
			}
		}
		return -1;
	}

	void paintCanvas() {
		auto p = QPainter(canvas);
		p.fillRect(canvas->rect(), st::dialogsBg);

		auto &avatarCache = EnsureAccountAvatarCache(&controller->session());
		const auto visTop = scroll->scrollTop();
		const auto visBottom = visTop + scroll->height();
		const auto activeHistory = controller->activeChatCurrent().history();
		const auto photoSize = st::defaultDialogRow.photoSize;
		const auto cols = activeColumns();
		const auto cell = CellSize();
		const auto gridW = cols * cell;
		const auto startX = std::max(0, (scroll->width() - gridW) / 2);

		const auto hasDivider = ShowDivider()
			&& (favoriteCount > 0)
			&& (int(entries.size()) > favoriteCount);
		if (hasDivider) {
			const auto dy = dividerY();
			if (dy >= visTop - 4 && dy <= visBottom + 4) {
				p.fillRect(
					QRect(startX + style::ConvertScale(10), dy, std::max(0, gridW - style::ConvertScale(20)), st::lineWidth),
					st::shadowFg);
			}
		}

		auto hq = PainterHighQualityEnabler(p);
		for (int i = 0; i < int(entries.size()); ++i) {
			const auto r = tileRect(i);
			if (r.bottom() < visTop || r.top() > visBottom) {
				continue;
			}
			const auto &entry = entries[i];
			const auto isDraggedSlot = dragging && (i == dragIndex);
			const auto isActive = (entry.history != nullptr && entry.history == activeHistory);
			const auto isHovered = !dragging && (hoveredIndex == i);

			if (isDraggedSlot) {
				const auto ax = r.x() + (r.width() - photoSize) / 2;
				const auto ay = r.y() + (r.height() - photoSize) / 2;
				p.setPen(QPen(st::windowBgActive->c, 2.0, Qt::DashLine));
				p.setBrush(Qt::NoBrush);
				p.drawEllipse(QRect(ax + 1, ay + 1, photoSize - 2, photoSize - 2));
				continue;
			}

			if (isActive) {
				p.fillRect(r, st::dialogsBgActive);
			} else if (isHovered) {
				p.fillRect(r, st::dialogsBgOver);
			}

			const auto ax = r.x() + (r.width() - photoSize) / 2;
			const auto ay = r.y() + (r.height() - photoSize) / 2;

			if (entry.history) {
				const auto peer = entry.history->peer;
				auto &view = avatarCache[peer->id.value];
				PaintPeerAvatar(p, peer, view, ax, ay, canvas->width(), photoSize, peer->id.value);

				const auto badges = entry.history->chatListBadgesState();
				const auto hasUnread = (badges.unreadCounter > 0) || badges.unread;
				const auto hasMention = badges.mention;
				const auto user = peer->asUser();
				const auto allowTyping = ShowTypingInMiniatures()
					&& !peer->displayAsForum()
					&& !entry.history->amMonoforumAdmin()
					&& !entry.history->sendActionPainter()->actionText().isEmpty();
				const auto tileBgColor = isActive
					? st::dialogsBgActive->c
					: (isHovered ? st::dialogsBgOver->c : st::dialogsBg->c);

				if (allowTyping) {
					PaintTypingDotsBadge(
						p,
						ax,
						ay,
						photoSize,
						tileBgColor,
						crl::now(),
						hasUnread || hasMention);
				} else if (!hasUnread && !hasMention) {
					if (user) {
						if (!user->isSelf()
							&& !user->isBot()
							&& !user->isServiceUser()
							&& !user->isRepliesChat()
							&& Data::IsUserOnline(user)) {
							const auto dotSize = style::ConvertScale(12);
							const auto dx = ax + photoSize - dotSize + style::ConvertScale(1);
							const auto dy = ay + photoSize - dotSize + style::ConvertScale(1);
							p.setPen(QPen(tileBgColor, 2.0));
							p.setBrush(st::dialogsOnlineBadgeFg);
							p.drawEllipse(QRect(dx, dy, dotSize, dotSize));
						}
					}
				}

				if (hasMention) {
					const auto badgeH = style::ConvertScale(20);
					const auto badgeW = badgeH;
					const auto bx = std::min(r.right() - badgeW - style::ConvertScale(2), ax + photoSize - badgeW + style::ConvertScale(6));
					const auto by = ay + photoSize - badgeH + style::ConvertScale(3);
					const auto badgeRect = QRect(bx, by, badgeW, badgeH);
					p.setPen(QPen(tileBgColor, 1.5));
					p.setBrush(badges.mentionMuted
						? (isActive ? st::dialogsUnreadBgMutedActive : st::dialogsUnreadBgMuted)
						: (isActive ? st::dialogsUnreadBgActive : st::dialogsUnreadBg));
					p.drawEllipse(badgeRect);
					p.setFont(st::dialogsUnreadFont);
					p.setPen(isActive ? st::dialogsUnreadFgActive : st::dialogsUnreadFg);
					p.drawText(badgeRect.adjusted(0, -1, 0, 0), Qt::AlignCenter, u"@"_q);
				} else if (hasUnread) {
					const auto countText = (badges.unreadCounter > 0)
						? (badges.unreadCounter > 999
							? u"999+"_q
							: QString::number(badges.unreadCounter))
						: QString();
					const auto badgeH = style::ConvertScale(20);
					p.setFont(st::dialogsUnreadFont);
					const auto textW = countText.isEmpty() ? 0 : st::dialogsUnreadFont->width(countText);
					const auto badgeW = std::max(badgeH, textW + style::ConvertScale(12));
					const auto bx = std::min(r.right() - badgeW - style::ConvertScale(2), ax + photoSize - badgeW + style::ConvertScale(6));
					const auto by = ay + photoSize - badgeH + style::ConvertScale(3);
					const auto badgeRect = QRect(bx, by, badgeW, badgeH);
					p.setPen(QPen(tileBgColor, 1.5));
					p.setBrush(badges.unreadMuted
						? (isActive ? st::dialogsUnreadBgMutedActive : st::dialogsUnreadBgMuted)
						: (isActive ? st::dialogsUnreadBgActive : st::dialogsUnreadBg));
					p.drawRoundedRect(badgeRect, badgeH / 2.0, badgeH / 2.0);
					if (!countText.isEmpty()) {
						p.setPen(isActive ? st::dialogsUnreadFgActive : st::dialogsUnreadFg);
						p.drawText(badgeRect, Qt::AlignCenter, countText);
					}
				}
			} else if (entry.folder) {
				entry.folder->paintUserpic(p, ax, ay, photoSize);
				const auto badges = entry.folder->chatListBadgesState();
				if (badges.unreadCounter > 0) {
					const auto countText = (badges.unreadCounter > 999)
						? u"999+"_q
						: QString::number(badges.unreadCounter);
					const auto badgeH = style::ConvertScale(20);
					p.setFont(st::dialogsUnreadFont);
					const auto badgeW = std::max(badgeH, st::dialogsUnreadFont->width(countText) + style::ConvertScale(12));
					const auto bx = std::min(r.right() - badgeW - style::ConvertScale(2), ax + photoSize - badgeW + style::ConvertScale(6));
					const auto by = ay + photoSize - badgeH + style::ConvertScale(3);
					const auto badgeRect = QRect(bx, by, badgeW, badgeH);
					p.setPen(QPen(isHovered ? st::dialogsBgOver->c : st::dialogsBg->c, 1.5));
					p.setBrush(st::dialogsUnreadBgMuted);
					p.drawRoundedRect(badgeRect, badgeH / 2.0, badgeH / 2.0);
					p.setPen(st::dialogsUnreadFg);
					p.drawText(badgeRect, Qt::AlignCenter, countText);
				}
			}
		}

		if (dragging && dragPeerId != 0) {
			if (const auto peer = controller->session().data().peerLoaded(PeerId(dragPeerId))) {
				const auto dragSize = photoSize + style::ConvertScale(4);
				const auto dx = dragPos.x() - dragSize / 2;
				const auto dy = dragPos.y() - dragSize / 2;
				p.save();
				p.setOpacity(0.95);
				auto &view = avatarCache[dragPeerId];
				PaintPeerAvatar(p, peer, view, dx, dy, canvas->width(), dragSize, dragPeerId);
				p.setPen(QPen(st::windowBgActive->c, 2.5));
				p.setBrush(Qt::NoBrush);
				p.drawEllipse(QRect(dx, dy, dragSize, dragSize));
				p.restore();
			}
		}
	}

	void handleCanvasEvent(not_null<QEvent*> e) {
		if (e->type() == QEvent::MouseMove) {
			const auto me = static_cast<QMouseEvent*>(e.get());
			if (dragging) {
				updateDragAt(me->pos());
				return;
			}
			if (pressedIndex >= 0
				&& (me->buttons() & Qt::LeftButton)
				&& (me->pos() - pressPos).manhattanLength() >= style::ConvertScale(6)) {
				beginDragFromPressed();
				if (dragging) {
					updateDragAt(me->pos());
					return;
				}
			}
			const auto idx = hitTest(me->pos());
			if (hoveredIndex != idx) {
				hoveredIndex = idx;
				canvas->setCursor((idx >= 0) ? style::cur_pointer : style::cur_default);
				canvas->update();
			}
		} else if (e->type() == QEvent::Leave) {
			if (!dragging) {
				if (hoveredIndex != -1) {
					hoveredIndex = -1;
					canvas->update();
				}
			}
		} else if (e->type() == QEvent::MouseButtonPress) {
			const auto me = static_cast<QMouseEvent*>(e.get());
			if (me->button() == Qt::LeftButton) {
				const auto idx = hitTest(me->pos());
				pressedIndex = idx;
				pressPos = me->pos();
				suppressNextClick = false;
				if (idx >= 0 && idx < int(entries.size())) {
					const auto &entry = entries[idx];
					if (entry.history && (me->modifiers() & Qt::AltModifier)) {
						const auto row = Dialogs::RowDescriptor(
							Dialogs::Key(entry.history),
							FullMsgId());
						const auto weakHost = QPointer<GridWidget>(host);
						const auto cb = [=](bool shown) {
							if (!weakHost) {
								return;
							}
							if (shown) {
								suppressNextClick = true;
								pressedIndex = -1;
							}
						};
						if (controller->showChatPreview(
								row,
								cb,
								nullptr,
								me->globalPosition().toPoint())) {
							suppressNextClick = true;
							pressedIndex = -1;
							return;
						}
					}
				}
			}
		} else if (e->type() == QEvent::MouseButtonRelease) {
			const auto me = static_cast<QMouseEvent*>(e.get());
			if (me->button() == Qt::LeftButton) {
				if (dragging) {
					finishDrag(true);
					pressedIndex = -1;
					return;
				}
				if (base::take(suppressNextClick)) {
					pressedIndex = -1;
					return;
				}
				const auto idx = hitTest(me->pos());
				const auto wasPressed = base::take(pressedIndex);
				if (idx >= 0 && idx == wasPressed && idx < int(entries.size())) {
					const auto &entry = entries[idx];
					if (entry.history) {
						if (base::IsCtrlPressed()) {
							controller->showInNewWindow(Window::SeparateId(entry.history));
						} else {
							controller->showPeerHistory(
								entry.history->peer,
								Window::SectionShow::Way::ClearStack,
								ShowAtUnreadMsgId);
						}
					} else if (entry.folder) {
						controller->openFolder(entry.folder);
					}
				}
			}
		} else if (e->type() == QEvent::Hide) {
			if (dragging) {
				finishDrag(false);
			}
		} else if (e->type() == QEvent::ContextMenu) {
			if (dragging) {
				finishDrag(false);
			}
			const auto ce = static_cast<QContextMenuEvent*>(e.get());
			const auto idx = hitTest(ce->pos());
			if (idx >= 0 && idx < int(entries.size())) {
				const auto &entry = entries[idx];
				Dialogs::Key key = entry.history
					? Dialogs::Key(entry.history)
					: entry.folder
					? Dialogs::Key(entry.folder)
					: Dialogs::Key();
				if (key) {
					menu = base::make_unique_q<Ui::PopupMenu>(
						host,
						st::popupMenuExpandedSeparator);
					const auto addAction = Ui::Menu::CreateAddActionCallback(menu);
					const auto filterId = folder
						? FilterId(0)
						: controller->activeChatsFilterCurrent();
					Window::FillDialogsEntryMenu(
						controller,
						Dialogs::EntryState{
							.key = key,
							.section = Dialogs::EntryState::Section::ContextMenu,
							.filterId = filterId,
						},
						addAction);
					if (menu->empty()) {
						menu = nullptr;
					} else {
						menu->popup(ce->globalPos());
						e->accept();
					}
				}
			}
		}
	}
	~Impl() {
		rebuildTimer.stop();
		prefetchTimer.stop();
	}
};

GridWidget::GridWidget(
	QWidget *parent,
	not_null<Window::SessionController*> controller)
: Ui::RpWidget(parent)
, _impl(std::make_unique<Impl>(this, controller)) {
}

GridWidget::~GridWidget() = default;

void GridWidget::setFolder(Data::Folder *folder) {
	if (_impl->folder != folder) {
		_impl->folder = folder;
		_impl->loadMorePending = false;
		_impl->scroll->scrollToY(0);
		_impl->rebuildNow();
	}
}

void GridWidget::scheduleRebuild() {
	_impl->scheduleRebuild();
}

GridWidget *CreateGridWidget(
	QWidget *parent,
	not_null<Window::SessionController*> controller) {
	return Ui::CreateChild<GridWidget>(parent, controller);
}

}
