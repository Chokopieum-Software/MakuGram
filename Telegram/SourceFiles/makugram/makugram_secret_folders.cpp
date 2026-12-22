#include "makugram/makugram_secret_folders.h"

#include "apiwrap.h"
#include "base/event_filter.h"
#include "base/weak_ptr.h"
#include "data/data_changes.h"
#include "data/data_channel.h"
#include "data/data_chat.h"
#include "data/data_folder.h"
#include "data/data_peer.h"
#include "data/data_session.h"
#include "data/data_user.h"
#include "dialogs/dialogs_indexed_list.h"
#include "dialogs/dialogs_main_list.h"
#include "dialogs/dialogs_row.h"
#include "history/history.h"
#include "lang/lang_keys.h"
#include "main/main_session.h"
#include "makugram/makugram_lang.h"
#include "rpl/event_stream.h"
#include "rpl/merge.h"
#include "settings/settings_common.h"
#include "styles/style_boxes.h"
#include "styles/style_layers.h"
#include "styles/style_menu_icons.h"
#include "styles/style_settings.h"
#include "styles/style_widgets.h"
#include "ui/layers/generic_box.h"
#include "ui/painter.h"
#include "ui/rp_widget.h"
#include "ui/vertical_list.h"
#include "ui/widgets/buttons.h"
#include "ui/widgets/fields/input_field.h"
#include "ui/widgets/fields/password_input.h"
#include "ui/widgets/labels.h"
#include "ui/wrap/vertical_layout.h"
#include "window/window_controller.h"
#include "window/window_session_controller.h"

#include <QtCore/QDateTime>
#include <QtCore/QHash>
#include <QtCore/QJsonArray>
#include <QtCore/QJsonDocument>
#include <QtCore/QJsonObject>
#include <QtCore/QPointer>
#include <QtCore/QSet>
#include <QtCore/QSettings>
#include <QtGui/QPainter>
#include <QtGui/QPainterPath>

#include <algorithm>

namespace MakuGram::SecretFolders {
namespace {

struct StoreState {
	bool loadedEnabled = false;
	bool enabled = false;
	QHash<uint64, std::vector<SecretFolder>> cache;
	QHash<uint64, QSet<uint64>> hiddenPeerCache;
	rpl::event_stream<bool> enabledChanges;
	rpl::event_stream<> foldersChanges;
};

StoreState &Store() {
	static StoreState s;
	return s;
}

void RebuildHiddenPeerCache(uint64 accountUserId) {
	auto &st = Store();
	QSet<uint64> set;
	const auto it = st.cache.constFind(accountUserId);
	if (it != st.cache.constEnd()) {
		for (const auto &f : it.value()) {
			for (const auto pid : f.peerIds) {
				set.insert(pid);
			}
		}
	}
	st.hiddenPeerCache[accountUserId] = std::move(set);
}

void EnsureAccountLoaded(uint64 accountUserId) {
	auto &st = Store();
	if (st.cache.contains(accountUserId)) {
		return;
	}
	std::vector<SecretFolder> list;
	QSettings s(u"MakuGram"_q, u"MakuGram"_q);
	const auto raw = s.value(u"secretArchiveFolders_%1"_q.arg(accountUserId)).toByteArray();
	if (!raw.isEmpty()) {
		const auto doc = QJsonDocument::fromJson(raw);
		if (doc.isArray()) {
			for (const auto &val : doc.array()) {
				const auto obj = val.toObject();
				SecretFolder f;
				f.id = obj.value(u"id"_q).toString();
				f.name = obj.value(u"name"_q).toString().trimmed();
				f.pin = obj.value(u"pin"_q).toString();
				for (const auto &pVal : obj.value(u"peers"_q).toArray()) {
					bool ok = false;
					const auto pid = pVal.toString().toULongLong(&ok);
					if (ok && pid > 0) {
						f.peerIds.push_back(pid);
					}
				}
				if (!f.id.isEmpty() && !f.name.isEmpty()) {
					list.push_back(std::move(f));
				}
			}
		}
	}
	st.cache[accountUserId] = std::move(list);
	RebuildHiddenPeerCache(accountUserId);
}

void PersistAccount(uint64 accountUserId) {
	auto &st = Store();
	QJsonArray arr;
	for (const auto &f : st.cache.value(accountUserId)) {
		QJsonObject obj;
		obj.insert(u"id"_q, f.id);
		obj.insert(u"name"_q, f.name);
		obj.insert(u"pin"_q, f.pin);
		QJsonArray peersArr;
		for (const auto pid : f.peerIds) {
			peersArr.append(QString::number(pid));
		}
		obj.insert(u"peers"_q, peersArr);
		arr.append(obj);
	}
	QSettings s(u"MakuGram"_q, u"MakuGram"_q);
	s.setValue(
		u"secretArchiveFolders_%1"_q.arg(accountUserId),
		QJsonDocument(arr).toJson(QJsonDocument::Compact));
	RebuildHiddenPeerCache(accountUserId);
	st.foldersChanges.fire({});
}

void RepaintChildren(QWidget *root) {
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

void SubscribeUserpics(
		not_null<Main::Session*> session,
		not_null<QWidget*> target,
		rpl::lifetime &lifetime) {
	const auto weak = QPointer<QWidget>(target.get());
	session->downloaderTaskFinished() | rpl::on_next([=] {
		RepaintChildren(weak.data());
	}, lifetime);
	session->changes().peerUpdates(Data::PeerUpdate::Flag::Photo) | rpl::on_next([=] {
		RepaintChildren(weak.data());
	}, lifetime);
}

[[nodiscard]] std::vector<not_null<PeerData*>> CollectArchiveDialogsPeers(
		not_null<Main::Session*> session,
		const QSet<uint64> &excludeIds) {
	std::vector<not_null<PeerData*>> result;
	QSet<quint64> seen;
	const auto archive = session->data().folderLoaded(Data::Folder::kId);
	if (!archive) {
		return result;
	}
	for (const auto &row : archive->chatsList()->indexed()->all()) {
		const auto history = row->history();
		if (!history) {
			continue;
		}
		const auto peer = history->peer;
		if (peer->isSelf() || peer->isServiceUser()) {
			continue;
		}
		if (const auto ch = peer->asChannel(); ch && !ch->amIn()) {
			continue;
		}
		if (const auto chat = peer->asChat(); chat && !chat->amIn()) {
			continue;
		}
		if (excludeIds.contains(peer->id.value) || seen.contains(peer->id.value)) {
			continue;
		}
		seen.insert(peer->id.value);
		result.push_back(peer);
	}
	return result;
}

[[nodiscard]] int PeerMembers(not_null<PeerData*> peer) {
	if (const auto ch = peer->asChannel()) {
		return std::max(0, ch->membersCount());
	}
	if (const auto chat = peer->asChat()) {
		return std::max(0, chat->count);
	}
	return 0;
}

[[nodiscard]] QString FormatCountSpaced(int count) {
	auto s = QString::number(count);
	for (int i = int(s.size()) - 3; i > 0; i -= 3) {
		s.insert(i, QChar(' '));
	}
	return s;
}

void ShowEditFolderBox(
	not_null<Window::SessionController*> controller,
	std::optional<SecretFolder> existing,
	Fn<void()> onSaved);

void ShowSecretFolderChatsBox(
		not_null<Window::SessionController*> controller,
		const SecretFolder &folder) {
	controller->show(Box([=](not_null<Ui::GenericBox*> box) {
		box->setWidth(style::ConvertScale(520));
		box->setMaxHeight(style::ConvertScale(640));
		box->setTitle(rpl::single(folder.name));

		const auto session = &controller->session();
		const auto weakController = base::make_weak(controller);
		const auto listContainer = box->addRow(
			object_ptr<Ui::VerticalLayout>(box),
			QMargins());
		SubscribeUserpics(session, listContainer, box->lifetime());

		struct RowState {
			Ui::PeerUserpicView userpic;
			bool hovered = false;
		};

		int shown = 0;
		for (const auto pid : folder.peerIds) {
			const auto peer = session->data().peerLoaded(PeerId(pid));
			if (!peer) {
				continue;
			}
			++shown;
			const auto row = listContainer->add(
				object_ptr<Ui::RpWidget>(listContainer),
				QMargins());
			row->resize(row->width(), style::ConvertScale(58));
			row->setCursor(style::cur_pointer);
			const auto rs = row->lifetime().make_state<RowState>();
			rs->userpic = peer->createUserpicView();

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
						const auto targetId = peer->id;
						crl::on_main(weakController, [=] {
							if (const auto strong = weakController.get()) {
								strong->window().hideSettingsAndLayer();
								strong->showPeerHistory(targetId);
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
				peer->paintUserpic(p, rs->userpic, padL, (h - avSize) / 2, avSize);

				const auto history = session->data().historyLoaded(peer);
				const auto unread = history ? history->unreadCount() : 0;
				auto rightReserve = 0;
				if (unread > 0) {
					const auto badgeText = QString::number(unread);
					const auto badgeFont = st::semiboldFont;
					const auto bw = std::max(style::ConvertScale(22), badgeFont->width(badgeText) + style::ConvertScale(12));
					const auto bh = style::ConvertScale(22);
					const auto bx = w - padR - bw;
					const auto by = (h - bh) / 2;
					QPainterPath bp;
					bp.addRoundedRect(QRect(bx, by, bw, bh), bh / 2.0, bh / 2.0);
					p.fillPath(bp, st::windowBgActive);
					p.setFont(badgeFont);
					p.setPen(st::activeButtonFg);
					p.drawText(QRect(bx, by, bw, bh), Qt::AlignCenter, badgeText);
					rightReserve = bw + style::ConvertScale(10);
				}

				const auto tx = padL + avSize + style::ConvertScale(12);
				const auto tw = std::max(40, w - padR - rightReserve - tx);
				const auto f1 = st::semiboldFont;
				const auto f2 = st::normalFont;
				const auto tot = f1->height + f2->height + 2;
				const auto y0 = (h - tot) / 2;

				p.setFont(f1);
				p.setPen(st::windowFg);
				p.drawText(tx, y0 + f1->ascent, f1->elided(peer->rawName(), tw));

				auto sub = peer->isBroadcast()
					? Tr::Get(QString::fromUtf8("Канал"), u"Channel"_q)
					: (peer->isMegagroup() || peer->isChat())
					? Tr::Get(QString::fromUtf8("Группа"), u"Group"_q)
					: Tr::Get(QString::fromUtf8("Чат"), u"Chat"_q);
				const auto uname = peer->rawUsername().trimmed();
				if (!uname.isEmpty()) {
					sub += u" @"_q + uname;
				}
				p.setFont(f2);
				p.setPen(st::windowSubTextFg);
				p.drawText(tx, y0 + f1->height + 2 + f2->ascent, f2->elided(sub, tw));
			}, row->lifetime());
		}

		if (shown == 0) {
			listContainer->add(
				object_ptr<Ui::FlatLabel>(
					listContainer,
					Tr::Value(
						QString::fromUtf8("В этой папке пока нет загруженных чатов или каналов."),
						u"No loaded chats or channels in this folder yet."_q),
					st::boxDividerLabel),
				style::margins(
					st::boxRowPadding.left(),
					16,
					st::boxRowPadding.right(),
					16));
		}

		box->addLeftButton(
			Tr::Value(QString::fromUtf8("Редактировать папку"), u"Edit folder"_q),
			[=] {
				const auto folderId = folder.id;
				const auto accountId = session->userId().bare;
				const auto ctrl = controller;
				box->closeBox();
				ShowEditFolderBox(ctrl, folder, [=] {
					for (const auto &updated : FoldersForAccount(accountId)) {
						if (updated.id == folderId) {
							ShowSecretFolderChatsBox(ctrl, updated);
							break;
						}
					}
				});
			});
		box->addButton(tr::lng_close(), [=] {
			box->closeBox();
		});
	}));
}

void ShowPinUnlockBox(
		not_null<Window::SessionController*> controller,
		const SecretFolder &folder) {
	if (folder.pin.trimmed().isEmpty()) {
		ShowSecretFolderChatsBox(controller, folder);
		return;
	}
	controller->show(Box([=](not_null<Ui::GenericBox*> box) {
		box->setWidth(style::ConvertScale(380));
		box->setTitle(rpl::single(folder.name));

		const auto content = box->verticalLayout();
		const auto pinWrap = content->add(
			object_ptr<Ui::RpWidget>(content),
			style::margins(
				st::boxRowPadding.left(),
				4,
				st::boxRowPadding.right(),
				8));
		const auto pinField = Ui::CreateChild<Ui::PasswordInput>(
			pinWrap,
			st::defaultInputField,
			Tr::Value(
				QString::fromUtf8("Введите пароль"),
				u"Enter password"_q));
		pinField->show();
		pinWrap->resize(pinWrap->width(), std::max(pinField->height(), style::ConvertScale(36)));
		pinWrap->sizeValue() | rpl::on_next([=](QSize sz) {
			pinField->resizeToWidth(sz.width());
			pinField->moveToLeft(0, 0, sz.width());
			if (pinField->height() > 0 && pinField->height() != pinWrap->height()) {
				pinWrap->resize(sz.width(), pinField->height());
			}
		}, pinWrap->lifetime());
		box->setFocusCallback([=] {
			pinField->setFocusFast();
		});

		content->add(
			object_ptr<Ui::FlatLabel>(
				content,
				Tr::Value(
					QString::fromUtf8("Чаты скрыты только локально. Если вы забыли пароль, просто удалите папку в Настройках MakuGram -> Приватность и безопасность, и все чаты вернутся на свои места."),
					u"Chats are hidden locally only. If you forget the password, delete the folder in MakuGram Settings -> Privacy & Security and all chats will return to their places."_q),
				st::boxDividerLabel),
			style::margins(
				st::boxRowPadding.left(),
				4,
				st::boxRowPadding.right(),
				12));

		const auto weakPin = QPointer<Ui::PasswordInput>(pinField);
		const auto submit = [=] {
			const auto f = weakPin.data();
			if (!f) {
				return;
			}
			if (f->getLastText().trimmed() == folder.pin.trimmed()) {
				box->closeBox();
				ShowSecretFolderChatsBox(controller, folder);
			} else {
				f->showError();
				controller->showToast(Tr::Get(
					QString::fromUtf8("Неверный пароль"),
					u"Incorrect password"_q));
			}
		};

		QObject::connect(pinField, &QLineEdit::returnPressed, box.get(), [=] {
			crl::on_main(box, submit);
		});

		box->addButton(
			Tr::Value(QString::fromUtf8("Открыть"), u"Unlock"_q),
			submit);
		box->addButton(tr::lng_cancel(), [=] {
			box->closeBox();
		});
	}));
}

void ShowEditFolderBox(
		not_null<Window::SessionController*> controller,
		std::optional<SecretFolder> existing,
		Fn<void()> onSaved) {
	controller->show(Box([=](not_null<Ui::GenericBox*> box) {
		box->setWidth(style::ConvertScale(560));
		box->setMaxHeight(style::ConvertScale(680));
		box->setTitle(existing.has_value()
			? Tr::Value(QString::fromUtf8("Редактировать папку"), u"Edit Folder"_q)
			: Tr::Value(QString::fromUtf8("Новая секретная папка"), u"New Secret Folder"_q));

		const auto session = &controller->session();
		const auto accountId = session->userId().bare;
		const auto weakBox = QPointer<Ui::GenericBox>(box.get());

		struct State {
			std::vector<not_null<PeerData*>> channels;
			std::vector<not_null<PeerData*>> groups;
			std::vector<not_null<PeerData*>> users;
			QSet<uint64> selectedIds;
			QSet<uint64> initialSelectedIds;
			QSet<uint64> assignedInOtherFolders;
			QHash<quint64, Ui::PeerUserpicView> userpics;
			QString lastQuery;
		};
		const auto state = std::make_shared<State>();
		if (existing.has_value()) {
			for (const auto pid : existing->peerIds) {
				state->selectedIds.insert(pid);
				state->initialSelectedIds.insert(pid);
			}
		}

		const auto existingId = existing ? existing->id : QString();
		for (const auto &other : FoldersForAccount(accountId)) {
			if (!existingId.isEmpty() && other.id == existingId) {
				continue;
			}
			for (const auto pid : other.peerIds) {
				state->assignedInOtherFolders.insert(pid);
			}
		}

		const auto reloadPeers = [=] {
			state->channels.clear();
			state->groups.clear();
			state->users.clear();
			auto allPeers = CollectArchiveDialogsPeers(session, state->assignedInOtherFolders);
			if (existing.has_value()) {
				QSet<uint64> presentIds;
				for (const auto peer : allPeers) {
					presentIds.insert(peer->id.value);
				}
				for (const auto pid : existing->peerIds) {
					if (!presentIds.contains(pid)) {
						if (const auto peer = session->data().peerLoaded(PeerId(pid))) {
							presentIds.insert(pid);
							allPeers.push_back(peer);
						}
					}
				}
			}
			for (const auto peer : allPeers) {
				if (peer->isBroadcast()) {
					state->channels.push_back(peer);
				} else if (peer->isMegagroup() || peer->isChat()) {
					state->groups.push_back(peer);
				} else {
					state->users.push_back(peer);
				}
			}
			const auto sortByMembers = [](not_null<PeerData*> a, not_null<PeerData*> b) {
				const auto ma = PeerMembers(a);
				const auto mb = PeerMembers(b);
				if (ma != mb) {
					return ma > mb;
				}
				return QString::localeAwareCompare(
					a->rawName().toLower(),
					b->rawName().toLower()) < 0;
			};
			std::sort(state->channels.begin(), state->channels.end(), sortByMembers);
			std::sort(state->groups.begin(), state->groups.end(), sortByMembers);
			std::sort(state->users.begin(), state->users.end(), [](not_null<PeerData*> a, not_null<PeerData*> b) {
				return QString::localeAwareCompare(
					a->rawName().toLower(),
					b->rawName().toLower()) < 0;
			});
		};
		reloadPeers();

		auto pinnedTop = object_ptr<Ui::VerticalLayout>(box);

		const auto headerRow = pinnedTop->add(
			object_ptr<Ui::RpWidget>(pinnedTop),
			style::margins(
				st::boxRowPadding.left(),
				4,
				st::boxRowPadding.right(),
				8));
		const auto nameField = Ui::CreateChild<Ui::InputField>(
			headerRow,
			st::defaultInputField,
			Tr::Value(QString::fromUtf8("Название папки"), u"Folder name"_q),
			existing ? existing->name : QString());
		const auto pinField = Ui::CreateChild<Ui::InputField>(
			headerRow,
			st::defaultInputField,
			Tr::Value(QString::fromUtf8("Пароль"), u"Password"_q),
			existing ? existing->pin : QString());
		nameField->show();
		pinField->show();
		nameField->setMaxLength(32);
		pinField->setMaxLength(32);

		const auto syncHeaderRowHeight = [=] {
			const auto h = std::max(nameField->height(), pinField->height());
			headerRow->resize(headerRow->width(), std::max(h, style::ConvertScale(36)));
		};
		headerRow->sizeValue() | rpl::on_next([=](QSize sz) {
			const auto gap = style::ConvertScale(12);
			const auto pinW = std::clamp(style::ConvertScale(140), 90, std::max(90, sz.width() / 3));
			const auto nameW = std::max(80, sz.width() - pinW - gap);
			nameField->resizeToWidth(nameW);
			pinField->resizeToWidth(pinW);
			nameField->moveToLeft(0, 0, sz.width());
			pinField->moveToLeft(nameW + gap, 0, sz.width());
			const auto h = std::max(nameField->height(), pinField->height());
			if (h > 0 && h != headerRow->height()) {
				headerRow->resize(sz.width(), h);
			}
		}, headerRow->lifetime());
		syncHeaderRowHeight();
		box->setFocusCallback([=] {
			nameField->setFocusFast();
		});

		const auto searchField = pinnedTop->add(
			object_ptr<Ui::InputField>(
				pinnedTop,
				st::defaultInputField,
				Tr::Value(
					QString::fromUtf8("Поиск среди каналов и чатов..."),
					u"Search channels and chats..."_q)),
			style::margins(
				st::boxRowPadding.left(),
				0,
				st::boxRowPadding.right(),
				8));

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

		const auto updateCount = [=] {
			if (const auto lbl = weakCount.data()) {
				lbl->setText(Tr::Get(
					QString::fromUtf8("Выбрано чатов и каналов: %1").arg(state->selectedIds.size()),
					u"Selected chats & channels: %1"_q.arg(state->selectedIds.size())));
			}
		};
		updateCount();

		const auto listContainer = box->addRow(
			object_ptr<Ui::VerticalLayout>(box),
			QMargins());
		const auto weakList = QPointer<Ui::VerticalLayout>(listContainer);
		SubscribeUserpics(session, listContainer, box->lifetime());

		const auto rebuild = [=] {
			const auto container = weakList.data();
			if (!container) {
				return;
			}
			const auto query = searchField->getLastText().trimmed().toLower();
			const auto sameQuery = (query == state->lastQuery);
			state->lastQuery = query;
			const auto b = weakBox.data();
			const auto savedScroll = (sameQuery && b) ? b->scrollTop() : 0;

			container->setUpdatesEnabled(false);
			container->clear();

			struct RowState {
				bool hovered = false;
			};

			const auto filterList = [&](
					const std::vector<not_null<PeerData*>> &peers,
					bool wantInitialSelected) {
				std::vector<not_null<PeerData*>> out;
				out.reserve(peers.size());
				for (const auto peer : peers) {
					const auto isInit = state->initialSelectedIds.contains(peer->id.value);
					if (isInit != wantInitialSelected) {
						continue;
					}
					const auto name = peer->rawName().trimmed();
					const auto uname = peer->rawUsername().trimmed();
					if (!query.isEmpty()) {
						if (!name.toLower().contains(query)
							&& !uname.toLower().contains(query)) {
							continue;
						}
					}
					out.push_back(peer);
				}
				return out;
			};

			std::vector<not_null<PeerData*>> filteredSelected;
			for (const auto peer : filterList(state->channels, true)) {
				filteredSelected.push_back(peer);
			}
			for (const auto peer : filterList(state->groups, true)) {
				filteredSelected.push_back(peer);
			}
			for (const auto peer : filterList(state->users, true)) {
				filteredSelected.push_back(peer);
			}
			const auto filteredCh = filterList(state->channels, false);
			const auto filteredGr = filterList(state->groups, false);
			const auto filteredUs = filterList(state->users, false);
			const auto totalShown = int(filteredSelected.size() + filteredCh.size() + filteredGr.size() + filteredUs.size());

			const auto addGroup = [&](
					const QString &sectionTitle,
					const std::vector<not_null<PeerData*>> &filtered) {
				if (filtered.empty()) {
					return;
				}
				Ui::AddSubsectionTitle(
					container,
					rpl::single(QString::fromLatin1("%1 (%2)").arg(sectionTitle).arg(filtered.size())));

				for (const auto peer : filtered) {
					const auto name = peer->rawName().trimmed();
					const auto uname = peer->rawUsername().trimmed();
					const auto members = PeerMembers(peer);
					const auto pidVal = peer->id.value;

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
								if (state->selectedIds.contains(pidVal)) {
									state->selectedIds.remove(pidVal);
								} else {
									state->selectedIds.insert(pidVal);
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
						auto it = state->userpics.find(pidVal);
						if (it == state->userpics.end()) {
							it = state->userpics.insert(pidVal, peer->createUserpicView());
						}
						peer->paintUserpic(p, it.value(), padL, (h - avSize) / 2, avSize);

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
						p.drawText(textLeft, topY + titleFont->ascent, titleFont->elided(name, textW));

						auto sub = peer->isBroadcast()
							? Tr::Get(QString::fromUtf8("Канал"), u"Channel"_q)
							: (peer->isMegagroup() || peer->isChat())
							? Tr::Get(QString::fromUtf8("Группа"), u"Group"_q)
							: Tr::Get(QString::fromUtf8("Чат"), u"Chat"_q);
						if (!uname.isEmpty()) {
							sub += u" @"_q + uname;
						}
						if (members > 0) {
							sub += u" ("_q + FormatCountSpaced(members) + ')';
						}
						p.setFont(subFont);
						p.setPen(st::windowSubTextFg);
						p.drawText(textLeft, topY + titleFont->height + 2 + subFont->ascent, subFont->elided(sub, textW));

						const auto selected = state->selectedIds.contains(pidVal);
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
			};

			bool anyBefore = false;
			const auto addSectionWithDivider = [&](
					const QString &title,
					const std::vector<not_null<PeerData*>> &items) {
				if (items.empty()) {
					return;
				}
				if (anyBefore) {
					Ui::AddSkip(container, 4);
					Ui::AddDivider(container);
					Ui::AddSkip(container, 4);
				}
				addGroup(title, items);
				anyBefore = true;
			};
			addSectionWithDivider(Tr::Get(QString::fromUtf8("В папке"), u"In folder"_q), filteredSelected);
			addSectionWithDivider(Tr::Get(QString::fromUtf8("Каналы"), u"Channels"_q), filteredCh);
			addSectionWithDivider(Tr::Get(QString::fromUtf8("Группы"), u"Groups"_q), filteredGr);
			addSectionWithDivider(Tr::Get(QString::fromUtf8("Личные чаты"), u"Private Chats"_q), filteredUs);

			if (totalShown == 0) {
				const auto archive = session->data().folder(Data::Folder::kId);
				const auto archiveLoading = !session->data().chatsListLoaded(archive);
				container->add(
					object_ptr<Ui::FlatLabel>(
						container,
						!query.isEmpty()
							? Tr::Value(QString::fromUtf8("Ничего не найдено."), u"Nothing found."_q)
							: archiveLoading
							? Tr::Value(
								QString::fromUtf8("Загрузка списка чатов из архива..."),
								u"Loading Archive chats..."_q)
							: Tr::Value(
								QString::fromUtf8("В архиве нет доступных чатов и каналов для добавления."),
								u"No available chats or channels in Archive to add."_q),
						st::boxDividerLabel),
					style::margins(st::boxRowPadding.left(), 16, st::boxRowPadding.right(), 16));
			}
			if (b) {
				container->resizeToWidth(b->width());
				b->scrollToY(savedScroll);
			}
			container->setUpdatesEnabled(true);
		};

		const auto archiveFolder = session->data().folder(Data::Folder::kId);
		if (!session->data().chatsListLoaded(archiveFolder)) {
			session->api().requestDialogs(archiveFolder);
		}
		rpl::merge(
			session->data().chatsListChanges(),
			session->data().chatsListLoadedEvents()
		) | rpl::on_next([=](Data::Folder *folder) {
			if (folder == archiveFolder) {
				reloadPeers();
				rebuild();
			}
		}, box->lifetime());

		searchField->changes() | rpl::on_next([=] {
			rebuild();
		}, box->lifetime());
		rebuild();

		box->addButton(tr::lng_settings_save(), [=] {
			const auto name = nameField->getLastText().trimmed();
			const auto pin = pinField->getLastText().trimmed();
			if (name.isEmpty()) {
				nameField->showError();
				controller->showToast(Tr::Get(
					QString::fromUtf8("Введите название папки"),
					u"Enter folder name"_q));
				return;
			}
			if (pin.isEmpty()) {
				pinField->showError();
				controller->showToast(Tr::Get(
					QString::fromUtf8("Введите пароль для папки"),
					u"Enter password for the folder"_q));
				return;
			}
			SecretFolder folder;
			folder.id = existing
				? existing->id
				: u"sf_%1"_q.arg(QDateTime::currentMSecsSinceEpoch());
			folder.name = name;
			folder.pin = pin;
			for (const auto pid : state->selectedIds) {
				folder.peerIds.push_back(pid);
			}
			SaveFolder(accountId, folder);
			if (onSaved) {
				onSaved();
			}
			box->closeBox();
		});
		box->addButton(tr::lng_cancel(), [=] {
			box->closeBox();
		});
	}));
}

} // namespace

bool IsEnabled() {
	auto &st = Store();
	if (!st.loadedEnabled) {
		st.loadedEnabled = true;
		QSettings s(u"MakuGram"_q, u"MakuGram"_q);
		st.enabled = s.value(u"secretArchiveFoldersEnabled"_q, false).toBool();
	}
	return st.enabled;
}

void SetEnabled(bool enabled) {
	auto &st = Store();
	if (IsEnabled() != enabled) {
		st.enabled = enabled;
		QSettings s(u"MakuGram"_q, u"MakuGram"_q);
		s.setValue(u"secretArchiveFoldersEnabled"_q, enabled);
		st.enabledChanges.fire_copy(enabled);
		st.foldersChanges.fire({});
	}
}

rpl::producer<bool> EnabledChanges() {
	return Store().enabledChanges.events();
}

std::vector<SecretFolder> FoldersForAccount(uint64 accountUserId) {
	EnsureAccountLoaded(accountUserId);
	return Store().cache.value(accountUserId);
}

void SaveFolder(uint64 accountUserId, const SecretFolder &folder) {
	EnsureAccountLoaded(accountUserId);
	auto &list = Store().cache[accountUserId];
	bool updated = false;
	for (auto &item : list) {
		if (item.id == folder.id) {
			item = folder;
			updated = true;
			break;
		}
	}
	if (!updated) {
		list.push_back(folder);
	}
	PersistAccount(accountUserId);
}

void DeleteFolder(uint64 accountUserId, const QString &folderId) {
	EnsureAccountLoaded(accountUserId);
	auto &list = Store().cache[accountUserId];
	list.erase(
		std::remove_if(
			list.begin(),
			list.end(),
			[&](const SecretFolder &f) { return f.id == folderId; }),
		list.end());
	PersistAccount(accountUserId);
}

bool IsPeerHiddenInSecretFolder(uint64 accountUserId, uint64 peerId) {
	if (!IsEnabled()) {
		return false;
	}
	EnsureAccountLoaded(accountUserId);
	const auto it = Store().hiddenPeerCache.constFind(accountUserId);
	return (it != Store().hiddenPeerCache.constEnd()) && it.value().contains(peerId);
}

rpl::producer<> FoldersChanges() {
	return Store().foldersChanges.events();
}

void ShowManageFoldersBox(not_null<Window::SessionController*> controller) {
	controller->show(Box([=](not_null<Ui::GenericBox*> box) {
		box->setWidth(style::ConvertScale(520));
		box->setMaxHeight(style::ConvertScale(640));
		box->setTitle(Tr::Value(
			QString::fromUtf8("Секретные папки в архиве"),
			u"Secret Archive Folders"_q));

		const auto accountId = controller->session().userId().bare;
		const auto weakBox = QPointer<Ui::GenericBox>(box.get());
		const auto content = box->verticalLayout();

		content->add(
			object_ptr<Ui::FlatLabel>(
				content,
				Tr::Value(
					QString::fromUtf8("Добавленные чаты и каналы скрываются из архива локально и открываются только по паролю. При удалении папки или отключении функции все чаты мгновенно вернутся на свои места."),
					u"Added chats and channels are hidden locally and protected with a password in Archive. Deleting a folder or disabling the feature instantly restores all chats."_q),
				st::boxDividerLabel),
			style::margins(
				st::boxRowPadding.left(),
				4,
				st::boxRowPadding.right(),
				10));

		const auto listWrap = content->add(
			object_ptr<Ui::VerticalLayout>(content),
			QMargins());
		const auto weakList = QPointer<Ui::VerticalLayout>(listWrap);

		const auto rebuild = std::make_shared<Fn<void()>>();
		*rebuild = [=] {
			const auto wrap = weakList.data();
			if (!wrap) {
				return;
			}
			wrap->clear();

			::Settings::AddButtonWithIcon(
				wrap,
				Tr::Value(
					QString::fromUtf8("Создать секретную папку"),
					u"Create secret folder"_q),
				st::settingsButton,
				{ &st::menuIconLock }
			)->setClickedCallback([=] {
				ShowEditFolderBox(controller, std::nullopt, [=] {
					(*rebuild)();
				});
			});

			const auto folders = FoldersForAccount(accountId);
			if (!folders.empty()) {
				Ui::AddSkip(wrap, 6);
				Ui::AddDivider(wrap);
				Ui::AddSkip(wrap, 6);
			}

			for (const auto &folder : folders) {
				const auto folderCopy = folder;
				const auto row = wrap->add(
					object_ptr<Ui::RpWidget>(wrap),
					style::margins(
						st::boxRowPadding.left(),
						3,
						st::boxRowPadding.right(),
						3));
				row->resize(row->width(), style::ConvertScale(56));
				row->setCursor(style::cur_pointer);

				const auto delBtn = Ui::CreateChild<Ui::IconButton>(row, st::boxTitleClose);
				delBtn->show();
				delBtn->setClickedCallback([=] {
					DeleteFolder(accountId, folderCopy.id);
					(*rebuild)();
				});

				row->sizeValue() | rpl::on_next([=](QSize sz) {
					delBtn->moveToRight(
						style::ConvertScale(4),
						(sz.height() - delBtn->height()) / 2,
						sz.width());
				}, row->lifetime());

				struct HoverState {
					bool hovered = false;
				};
				const auto hs = row->lifetime().make_state<HoverState>();
				base::install_event_filter(row, [=](not_null<QEvent*> e) {
					if (e->type() == QEvent::Enter) {
						hs->hovered = true;
						row->update();
					} else if (e->type() == QEvent::Leave) {
						hs->hovered = false;
						row->update();
					} else if (e->type() == QEvent::MouseButtonRelease) {
						const auto me = static_cast<QMouseEvent*>(e.get());
						if (me->button() == Qt::LeftButton && !delBtn->geometry().contains(me->pos())) {
							ShowEditFolderBox(controller, folderCopy, [=] {
								(*rebuild)();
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

					QPainterPath bg;
					bg.addRoundedRect(QRect(0, 0, w, h), 8, 8);
					p.fillPath(bg, hs->hovered ? st::windowBgRipple : st::windowBgOver);

					const auto iconBox = style::ConvertScale(36);
					const auto iconRect = QRect(
						style::ConvertScale(10),
						(h - iconBox) / 2,
						iconBox,
						iconBox);
					p.setPen(Qt::NoPen);
					p.setBrush(st::windowBgActive);
					p.drawEllipse(iconRect);
					st::menuIconLock.paintInCenter(p, iconRect, st::activeButtonFg->c);

					const auto tx = iconRect.right() + style::ConvertScale(10);
					const auto tw = std::max(40, delBtn->x() - tx - style::ConvertScale(6));
					const auto f1 = st::semiboldFont;
					const auto f2 = st::normalFont;
					const auto tot = f1->height + f2->height + 2;
					const auto y0 = (h - tot) / 2;

					p.setFont(f1);
					p.setPen(st::windowFg);
					p.drawText(tx, y0 + f1->ascent, f1->elided(folderCopy.name, tw));

					const auto sub = Tr::Get(
						QString::fromUtf8("Чатов и каналов: %1 | Пароль: %2")
							.arg(folderCopy.peerIds.size())
							.arg(QString(folderCopy.pin.size(), QChar('*'))),
						u"Chats & channels: %1 | Password: %2"_q
							.arg(folderCopy.peerIds.size())
							.arg(QString(folderCopy.pin.size(), QChar('*'))));
					p.setFont(f2);
					p.setPen(st::windowSubTextFg);
					p.drawText(tx, y0 + f1->height + 2 + f2->ascent, f2->elided(sub, tw));
				}, row->lifetime());
			}

			if (const auto b = weakBox.data()) {
				wrap->resizeToWidth(b->width());
			}
		};
		(*rebuild)();

		box->addButton(tr::lng_close(), [=] {
			box->closeBox();
		});
	}));
}

object_ptr<Ui::RpWidget> CreateArchiveFoldersWidget(
		QWidget *parent,
		not_null<Window::SessionController*> controller) {
	auto widget = object_ptr<Ui::RpWidget>(parent);
	const auto raw = widget.data();
	const auto weakCtrl = base::make_weak(controller);
	const auto accountId = controller->session().userId().bare;

	struct StripState {
		std::vector<SecretFolder> folders;
		int hoveredIdx = -1;
	};
	const auto st = raw->lifetime().make_state<StripState>();
	const auto rowH = style::ConvertScale(46);

	const auto reload = [=] {
		if (!IsEnabled()) {
			st->folders.clear();
		} else {
			st->folders = FoldersForAccount(accountId);
		}
		const auto totalH = st->folders.empty()
			? 0
			: (int(st->folders.size()) * rowH + st::lineWidth);
		raw->resize(raw->width(), totalH);
		raw->setVisible(totalH > 0);
		raw->update();
	};

	raw->setMouseTracking(true);
	raw->setCursor(style::cur_pointer);

	base::install_event_filter(raw, [=](not_null<QEvent*> e) {
		if (e->type() == QEvent::MouseMove) {
			const auto me = static_cast<QMouseEvent*>(e.get());
			const auto idx = (rowH > 0) ? (me->pos().y() / rowH) : -1;
			const auto validIdx = (idx >= 0 && idx < int(st->folders.size())) ? idx : -1;
			if (validIdx != st->hoveredIdx) {
				st->hoveredIdx = validIdx;
				raw->update();
			}
		} else if (e->type() == QEvent::Leave) {
			if (st->hoveredIdx != -1) {
				st->hoveredIdx = -1;
				raw->update();
			}
		} else if (e->type() == QEvent::MouseButtonRelease) {
			const auto me = static_cast<QMouseEvent*>(e.get());
			if (me->button() == Qt::LeftButton) {
				const auto idx = (rowH > 0) ? (me->pos().y() / rowH) : -1;
				if (idx >= 0 && idx < int(st->folders.size())) {
					const auto folderCopy = st->folders[idx];
					crl::on_main(weakCtrl, [=] {
						if (const auto strong = weakCtrl.get()) {
							ShowPinUnlockBox(strong, folderCopy);
						}
					});
					return base::EventFilterResult::Cancel;
				}
			}
		}
		return base::EventFilterResult::Continue;
	});

	raw->paintRequest() | rpl::on_next([=] {
		if (st->folders.empty()) {
			return;
		}
		auto p = QPainter(raw);
		auto hq = PainterHighQualityEnabler(p);
		const auto w = raw->width();
		p.fillRect(raw->rect(), st::windowBg);

		for (int i = 0; i < int(st->folders.size()); ++i) {
			const auto &f = st->folders[i];
			const auto y = i * rowH;
			const auto rect = QRect(0, y, w, rowH);
			if (st->hoveredIdx == i) {
				p.fillRect(rect, st::windowBgOver);
			}
			const auto iconSize = style::ConvertScale(32);
			const auto iconRect = QRect(
				style::ConvertScale(12),
				y + (rowH - iconSize) / 2,
				iconSize,
				iconSize);
			p.setPen(Qt::NoPen);
			p.setBrush(st::windowBgActive);
			p.drawEllipse(iconRect);
			st::menuIconLock.paintInCenter(p, iconRect, st::activeButtonFg->c);

			const auto countText = QString::number(f.peerIds.size());
			const auto f1 = st::semiboldFont;
			const auto f2 = st::normalFont;
			const auto badgeW = std::max(style::ConvertScale(22), f2->width(countText) + style::ConvertScale(12));
			const auto badgeH = style::ConvertScale(20);
			const auto badgeRect = QRect(
				w - style::ConvertScale(12) - badgeW,
				y + (rowH - badgeH) / 2,
				badgeW,
				badgeH);
			QPainterPath bp;
			bp.addRoundedRect(badgeRect, badgeH / 2.0, badgeH / 2.0);
			p.fillPath(bp, st::windowBgRipple);
			p.setFont(f2);
			p.setPen(st::windowSubTextFg);
			p.drawText(badgeRect, Qt::AlignCenter, countText);

			const auto tx = iconRect.right() + style::ConvertScale(10);
			const auto tw = std::max(30, badgeRect.left() - tx - style::ConvertScale(8));
			p.setFont(f1);
			p.setPen(st::windowFg);
			p.drawText(
				tx,
				y + (rowH - f1->height) / 2 + f1->ascent,
				f1->elided(f.name, tw));
		}

		p.fillRect(0, raw->height() - st::lineWidth, w, st::lineWidth, st::shadowFg);
	}, raw->lifetime());

	FoldersChanges() | rpl::on_next([=] {
		reload();
	}, raw->lifetime());

	reload();
	return widget;
}

} // namespace MakuGram::SecretFolders
