/*
This file is part of MakuGram,
a custom Telegram Desktop client fork.
*/
#include "makugram/settings_makugram.h"
#include "makugram/currency_converter.h"
#include "makugram/makugram_updater.h"
#include "makugram/makugram_lang.h"
#include "boxes/connection_box.h"

#include "makugram/makugram_settings.h"
#include "apiwrap.h"
#include "base/event_filter.h"
#include "core/click_handler_types.h"
#include "core/version.h"
#include "data/data_changes.h"
#include "data/data_channel.h"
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
#include "settings/sections/settings_main.h"
#include "settings/settings_builder.h"
#include "settings/settings_common_session.h"
#include "styles/style_menu_icons.h"
#include "styles/style_settings.h"
#include "styles/style_boxes.h"
#include "styles/style_layers.h"
#include "ui/basic_click_handlers.h"
#include "ui/boxes/confirm_box.h"
#include "ui/empty_userpic.h"
#include "ui/layers/generic_box.h"
#include "ui/painter.h"
#include "ui/widgets/buttons.h"
#include "ui/widgets/checkbox.h"
#include "ui/widgets/fields/input_field.h"
#include "ui/widgets/labels.h"
#include "ui/wrap/vertical_layout.h"
#include "window/window_session_controller.h"
#include <QtCore/QDateTime>
#include <QtCore/QHash>
#include <QtCore/QPointer>
#include <QtCore/QRegularExpression>
#include <QtCore/QSet>
#include <QtGui/QPainterPath>

namespace Settings {
namespace {

using namespace Builder;
using namespace MakuGram;

constexpr auto kBoxContentWidth = 540;
constexpr auto kBoxMaxHeight = 690;

[[nodiscard]] [[maybe_unused]] int CheckboxTextSkip() {
	return st::defaultBoxCheckbox.checkPosition.x()
		+ st::defaultCheck.diameter
		+ st::defaultBoxCheckbox.textPosition.x();
}

[[nodiscard]] const style::RoundButton &TelegramButtonStyle() {
	static auto result = [] {
		auto st = st::defaultActiveButton;
		st.height = 46;
		st.textTop = 13;
		st.style = st::semiboldTextStyle;
		return st;
	}();
	return result;
}

[[nodiscard]] const style::RoundButton &AddPlusButtonStyle() {
	static auto result = [] {
		auto st = st::defaultActiveButton;
		st.height = 36;
		st.width = 36;
		st.padding = QMargins();
		return st;
	}();
	return result;
}

[[nodiscard]] const style::RoundButton &YouTubeButtonStyle() {
	static auto ytBg = style::complex_color([] { return QColor(230, 33, 23); });
	static auto ytBgOver = style::complex_color([] { return QColor(200, 25, 16); });
	static auto ripple = style::complex_color([] { return QColor(255, 255, 255, 50); });
	static auto result = [] {
		auto st = st::defaultActiveButton;
		st.height = 46;
		st.textTop = 13;
		st.style = st::semiboldTextStyle;
		st.textFg = st::activeButtonFg;
		st.textFgOver = st::activeButtonFg;
		st.textBg = ytBg.color();
		st.textBgOver = ytBgOver.color();
		st.ripple.color = ripple.color();
		return st;
	}();
	return result;
}

[[nodiscard]] const style::RoundButton &BoostyButtonStyle() {
	static auto boostyBg = style::complex_color([] { return QColor(241, 95, 44); });
	static auto boostyBgOver = style::complex_color([] { return QColor(220, 80, 32); });
	static auto ripple = style::complex_color([] { return QColor(255, 255, 255, 50); });
	static auto result = [] {
		auto st = st::defaultActiveButton;
		st.height = 46;
		st.textTop = 13;
		st.style = st::semiboldTextStyle;
		st.textFg = st::activeButtonFg;
		st.textFgOver = st::activeButtonFg;
		st.textBg = boostyBg.color();
		st.textBgOver = boostyBgOver.color();
		st.ripple.color = ripple.color();
		return st;
	}();
	return result;
}

class MakuGramSection : public Section<MakuGramSection> {
public:
	MakuGramSection(
		QWidget *parent,
		not_null<Window::SessionController*> controller);

	[[nodiscard]] rpl::producer<QString> title() override;

private:
	void setupContent();
};

Ui::Checkbox *AddCheckboxRow(
		not_null<Ui::GenericBox*> box,
		rpl::producer<QString> title,
		bool checked,
		Fn<void(bool)> onChange,
		rpl::producer<QString> about = nullptr,
		int bottomSkip = -1) {
	const auto cb = box->addRow(
		object_ptr<Ui::Checkbox>(
			box,
			std::move(title),
			checked,
			st::defaultBoxCheckbox),
		style::margins(
			st::boxRowPadding.left(),
			4,
			st::boxRowPadding.right(),
			about ? 0 : (bottomSkip >= 0 ? bottomSkip : st::boxMediumSkip)),
		style::al_justify);
	cb->setCursor(style::cur_pointer);
	cb->setAllowTextLines(0);
	cb->setCheckAlignment(style::al_topleft);
	cb->checkedChanges(
	) | rpl::on_next([=](bool checked) {
		onChange(checked);
	}, cb->lifetime());

	if (about) {
		const auto label = box->addRow(
			object_ptr<Ui::FlatLabel>(
				box,
				std::move(about),
				st::boxDividerLabel),
			style::margins(
				st::boxRowPadding.left(),
				9,
				st::boxRowPadding.right(),
				bottomSkip >= 0 ? bottomSkip : st::boxMediumSkip),
			style::al_justify);
		label->setCursor(style::cur_pointer);
		base::install_event_filter(label, [=](not_null<QEvent*> e) {
			if (e->type() == QEvent::MouseButtonPress) {
				cb->setChecked(!cb->checked());
				return base::EventFilterResult::Cancel;
			}
			return base::EventFilterResult::Continue;
		});
	}
	return cb;
}

void ShowSpamFilterBox(not_null<Window::SessionController*> controller) {
	controller->show(Box([=](not_null<Ui::GenericBox*> box) {
		box->setWidth(kBoxContentWidth);
		box->setMaxHeight(kBoxMaxHeight);
		box->setTitle(Tr::Value(
			QString::fromUtf8("Локальный спам-фильтр"),
			u"Local Spam Filter"_q));

		box->addRow(
			object_ptr<Ui::FlatLabel>(
				box,
				Tr::Value(
					QString::fromUtf8(
						"Введите скрываемые слова через запятую или с новой строки.\n"
						"Поддерживается звёздочка * (например: кошк* скроет \"кошка\", \"кошку\", \"кошки\" и т.д.):"),
					u"Enter filtered words comma-separated or one per line.\n"
					"Asterisk * wildcard is supported (e.g.: cat* will hide \"cat\", \"cats\", etc.):"_q),
				st::boxLabel),
			st::boxRowPadding);

		const auto field = box->addRow(
			object_ptr<Ui::InputField>(
				box,
				st::supportInfoField,
				Ui::InputField::Mode::MultiLine,
				Tr::Value(
					QString::fromUtf8("Введите слова или шаблоны (*)..."),
					u"Enter words or patterns (*)..."_q),
				MakuGram::Settings::instance().spamKeywords()),
			st::boxRowPadding);
		field->setFocus();
		field->setMinHeight(130);

		const auto excludeSearch = box->addRow(
			object_ptr<Ui::Checkbox>(
				box,
				Tr::Value(
					QString::fromUtf8("Исключить скрываемые слова из поиска"),
					u"Exclude hidden words from search"_q),
				MakuGram::Settings::instance().filterSpamInSearch(),
				st::defaultBoxCheckbox),
			style::margins(
				st::boxRowPadding.left(),
				st::boxMediumSkip,
				st::boxRowPadding.right(),
				2),
			style::al_justify);
		excludeSearch->setCursor(style::cur_pointer);
		excludeSearch->setAllowTextLines(0);
		excludeSearch->setCheckAlignment(style::al_topleft);

		const auto excludeAbout = box->addRow(
			object_ptr<Ui::FlatLabel>(
				box,
				Tr::Value(
					QString::fromUtf8("Сообщения, содержащие скрываемые слова, не будут отображаться в результатах глобального поиска и поиска по чату."),
					u"Messages containing hidden words will not appear in global and chat search results."_q),
				st::boxDividerLabel),
			style::margins(
				st::boxRowPadding.left(),
				9,
				st::boxRowPadding.right(),
				st::boxMediumSkip),
			style::al_justify);
		excludeAbout->setCursor(style::cur_pointer);
		base::install_event_filter(excludeAbout, [=](not_null<QEvent*> e) {
			if (e->type() == QEvent::MouseButtonPress) {
				excludeSearch->setChecked(!excludeSearch->checked());
				return base::EventFilterResult::Cancel;
			}
			return base::EventFilterResult::Continue;
		});

		box->addButton(tr::lng_settings_save(), [=] {
			MakuGram::Settings::instance().setSpamKeywords(field->getLastText());
			MakuGram::Settings::instance().setFilterSpamInSearch(excludeSearch->checked());
			box->closeBox();
			controller->showToast(Tr::Get(
				QString::fromUtf8("Настройки сохранены"),
				u"Settings saved"_q));
		});
		box->addButton(tr::lng_cancel(), [=] {
			box->closeBox();
		});
	}));
}

struct HiddenUsersBoxConfig {
	rpl::producer<QString> title;
	rpl::producer<QString> description;
	bool showEnableToggle = false;
	rpl::producer<QString> enableToggleTitle;
	Fn<bool()> getEnabled;
	Fn<void(bool)> setEnabled;
	Fn<std::vector<HiddenUserEntry>()> getEntries;
	Fn<void(const QString &)> addEntry;
	Fn<void(const QString &)> removeEntry;
	Fn<rpl::producer<bool>()> changes;
};

[[nodiscard]] QString NormalizeUserInputIdentifier(const QString &raw) {
	auto clean = raw.trimmed();
	if (clean.startsWith(u"https://t.me/"_q, Qt::CaseInsensitive)) {
		clean = clean.mid(13);
	} else if (clean.startsWith(u"http://t.me/"_q, Qt::CaseInsensitive)) {
		clean = clean.mid(12);
	} else if (clean.startsWith(u"t.me/"_q, Qt::CaseInsensitive)) {
		clean = clean.mid(5);
	}
	if (clean.startsWith('@')) {
		clean = clean.mid(1);
	}
	const auto slash = clean.indexOf('/');
	if (slash > 0) {
		clean = clean.left(slash);
	}
	clean = clean.trimmed();
	if (clean.isEmpty()) {
		return QString();
	}
	bool ok = false;
	if (const auto id = clean.toULongLong(&ok); ok && id > 0) {
		return QString::number(id);
	}
	static const auto kUsernameRx = QRegularExpression(u"^[a-zA-Z0-9_]{3,64}$"_q);
	if (kUsernameRx.match(clean).hasMatch()) {
		return '@' + clean.toLower();
	}
	return QString();
}

[[nodiscard]] PeerData *ResolveLocalPeer(
		not_null<Main::Session*> session,
		const QString &identifier) {
	auto clean = identifier.trimmed().toLower();
	if (clean.startsWith('@')) {
		clean.remove(0, 1);
	}
	if (clean.isEmpty()) {
		return nullptr;
	}
	bool ok = false;
	if (const auto rawId = clean.toULongLong(&ok); ok && rawId > 0) {
		if (const auto user = session->data().userLoaded(UserId(rawId))) {
			return user;
		}
		return session->data().peerLoaded(PeerId(rawId));
	}
	return session->data().peerByUsername(clean);
}

void ShowHiddenUsersManagerBox(
		not_null<Window::SessionController*> controller,
		HiddenUsersBoxConfig config) {
	const auto sharedConfig = std::make_shared<HiddenUsersBoxConfig>(std::move(config));
	controller->show(Box([=](not_null<Ui::GenericBox*> box) {
		box->setWidth(kBoxContentWidth);
		box->setMaxHeight(kBoxMaxHeight);
		box->setTitle(std::move(sharedConfig->title));

		box->addRow(
			object_ptr<Ui::FlatLabel>(
				box,
				std::move(sharedConfig->description),
				st::boxDividerLabel),
			style::margins(
				st::boxRowPadding.left(),
				4,
				st::boxRowPadding.right(),
				st::boxMediumSkip),
			style::al_justify);

		if (sharedConfig->showEnableToggle) {
			AddCheckboxRow(
				box,
				std::move(sharedConfig->enableToggleTitle),
				sharedConfig->getEnabled(),
				[=](bool checked) {
					sharedConfig->setEnabled(checked);
				});
		}

		const auto inputRow = box->addRow(
			object_ptr<Ui::RpWidget>(box),
			style::margins(
				st::boxRowPadding.left(),
				0,
				st::boxRowPadding.right(),
				st::boxMediumSkip));
		const auto field = Ui::CreateChild<Ui::InputField>(
			inputRow,
			st::defaultInputField,
			Tr::Value(
				QString::fromUtf8("Введите @username или user_id..."),
				u"Enter @username or user_id..."_q));
		field->setFocus();

		const auto addBtn = Ui::CreateChild<Ui::RoundButton>(
			inputRow,
			rpl::single(QString()),
			AddPlusButtonStyle());
		addBtn->setFullRadius(true);

		constexpr auto kAddBtnSize = 36;
		const auto plusIcon = Ui::CreateChild<Ui::RpWidget>(addBtn);
		plusIcon->setAttribute(Qt::WA_TransparentForMouseEvents);
		plusIcon->resize(kAddBtnSize, kAddBtnSize);
		plusIcon->paintRequest() | rpl::on_next([=] {
			auto p = QPainter(plusIcon);
			auto hq = PainterHighQualityEnabler(p);
			p.setPen(QPen(st::activeButtonFg->c, 2.0, Qt::SolidLine, Qt::RoundCap));
			const auto cx = plusIcon->width() / 2.0;
			const auto cy = plusIcon->height() / 2.0;
			constexpr auto kArm = 6.0;
			p.drawLine(QPointF(cx - kArm, cy), QPointF(cx + kArm, cy));
			p.drawLine(QPointF(cx, cy - kArm), QPointF(cx, cy + kArm));
		}, plusIcon->lifetime());
		plusIcon->show();

		const auto layoutInputRow = [=] {
			const auto w = inputRow->width();
			if (w <= 0) {
				return;
			}
			const auto fieldWidth = std::max(80, w - kAddBtnSize - 10);
			field->resizeToWidth(fieldWidth);
			const auto rowHeight = std::max(field->height(), kAddBtnSize);
			inputRow->resize(w, rowHeight);
			field->moveToLeft(0, std::max(0, (rowHeight - field->height()) / 2));
			addBtn->resize(kAddBtnSize, kAddBtnSize);
			addBtn->moveToRight(0, std::max(0, (rowHeight - kAddBtnSize) / 2));
			plusIcon->resize(kAddBtnSize, kAddBtnSize);
		};
		inputRow->widthValue() | rpl::on_next([=](int) {
			layoutInputRow();
		}, inputRow->lifetime());
		field->heightValue() | rpl::on_next([=](int) {
			layoutInputRow();
		}, inputRow->lifetime());
		layoutInputRow();

		const auto cardsContainer = box->addRow(
			object_ptr<Ui::VerticalLayout>(box),
			QMargins());

		const auto weakBox = QPointer<Ui::GenericBox>(box);
		const auto weakCards = QPointer<Ui::VerticalLayout>(cardsContainer);
		const auto resolveAttempted = std::make_shared<QSet<QString>>();
		const auto rebuildPtr = std::make_shared<Fn<void()>>();

		const auto session = &controller->session();
		const auto requestResolveUsername = [=](const QString &usernameNoAt) {
			const auto lower = usernameNoAt.toLower();
			if (lower.isEmpty() || resolveAttempted->contains(lower)) {
				return;
			}
			resolveAttempted->insert(lower);
			session->api().request(MTPcontacts_ResolveUsername(
				MTP_flags(0),
				MTP_string(lower),
				MTP_string(QString())
			)).done([=](const MTPcontacts_ResolvedPeer &result) {
				result.match([&](const MTPDcontacts_resolvedPeer &data) {
					session->data().processUsers(data.vusers());
					session->data().processChats(data.vchats());
				});
				if (weakBox && rebuildPtr && *rebuildPtr) {
					(*rebuildPtr)();
				}
			}).send();
		};

		*rebuildPtr = [=] {
			const auto container = weakCards.data();
			if (!container) {
				return;
			}
			container->clear();
			const auto entries = sharedConfig->getEntries();
			if (entries.empty()) {
				container->add(
					object_ptr<Ui::FlatLabel>(
						container,
						Tr::Value(
							QString::fromUtf8("Список пуст. Добавьте пользователя по @username или user_id выше."),
							u"The list is empty. Add a user by @username or user_id above."_q),
						st::boxDividerLabel),
					style::margins(
						st::boxRowPadding.left(),
						8,
						st::boxRowPadding.right(),
						12));
				if (container->width() > 0) {
					container->resizeToWidth(container->width());
				}
				return;
			}

			struct CardState {
				Ui::PeerUserpicView userpic;
			};

			for (const auto &entry : entries) {
				const auto idText = entry.identifier;
				auto cleanKey = idText.trimmed().toLower();
				if (cleanKey.startsWith('@')) {
					cleanKey.remove(0, 1);
				}
				bool ok = false;
				const auto numericId = cleanKey.toULongLong(&ok);
				const auto isNumeric = (ok && numericId > 0);
				if (!isNumeric && !ResolveLocalPeer(session, idText)) {
					requestResolveUsername(cleanKey);
				}

				const auto card = container->add(
					object_ptr<Ui::RpWidget>(container),
					style::margins(
						st::boxRowPadding.left(),
						0,
						st::boxRowPadding.right(),
						8));
				const auto state = card->lifetime().make_state<CardState>();
				const auto &titleFont = st::semiboldTextStyle.font;
				const auto &subFont = st::defaultTextStyle.font;
				const auto &dateFont = st::boxDividerLabel.style.font;
				constexpr auto kLineGap = 1;
				const auto totalTextHeight = titleFont->height
					+ kLineGap
					+ subFont->height
					+ kLineGap
					+ dateFont->height;
				const auto cardHeight = std::max(82, totalTextHeight + 14);
				const auto titleTop = (cardHeight - totalTextHeight) / 2;
				const auto subTop = titleTop + titleFont->height + kLineGap;
				const auto dateTop = subTop + subFont->height + kLineGap;
				card->resize(card->width(), cardHeight);

				const auto removeBtn = Ui::CreateChild<Ui::IconButton>(
					card,
					st::boxTitleClose);
				removeBtn->setCursor(style::cur_pointer);
				removeBtn->show();
				removeBtn->setClickedCallback([=] {
					sharedConfig->removeEntry(idText);
				});

				card->sizeValue() | rpl::on_next([=](QSize s) {
					removeBtn->moveToRight(
						6,
						std::max(0, (s.height() - removeBtn->height()) / 2));
				}, card->lifetime());

				card->paintRequest() | rpl::on_next([=] {
					auto p = QPainter(card);
					auto hq = PainterHighQualityEnabler(p);

					QPainterPath path;
					path.addRoundedRect(
						QRectF(0, 0, card->width(), card->height()),
						st::roundRadiusLarge,
						st::roundRadiusLarge);
					p.fillPath(path, st::boxDividerBg);

					constexpr auto kAvatarSize = 42;
					constexpr auto kAvatarLeft = 12;
					const auto avatarTop = (card->height() - kAvatarSize) / 2;
					const auto peer = ResolveLocalPeer(session, idText);

					if (peer) {
						peer->paintRawUserpic(p, state->userpic, {
							.position = QPoint(kAvatarLeft, avatarTop),
							.size = kAvatarSize,
							.shape = Ui::PeerUserpicShape::Circle,
						});
					} else {
						const auto fallbackLetter = cleanKey.isEmpty()
							? u"?"_q
							: cleanKey.left(1).toUpper();
						Ui::EmptyUserpic(
							Ui::EmptyUserpic::UserpicColor(qHash(cleanKey) % 8),
							fallbackLetter).paintCircle(
								p,
								kAvatarLeft,
								avatarTop,
								kAvatarSize,
								kAvatarSize);
					}

					const auto textLeft = kAvatarLeft + kAvatarSize + 12;
					const auto textRight = card->width() - removeBtn->width() - 10;
					const auto textWidth = std::max(40, textRight - textLeft);

					QString titleLine;
					QString subLine;
					if (peer) {
						const auto rawName = peer->rawName().trimmed();
						const auto uname = peer->rawUsername().trimmed();
						const auto rawPeerId = peer->id.value & PeerId::kChatTypeMask;
						if (!rawName.isEmpty() && !uname.isEmpty()) {
							titleLine = u"%1 (@%2)"_q.arg(rawName, uname);
						} else if (!rawName.isEmpty()) {
							titleLine = rawName;
						} else if (!uname.isEmpty()) {
							titleLine = u"@%1"_q.arg(uname);
						} else {
							titleLine = idText;
						}
						subLine = u"ID: %1"_q.arg(rawPeerId);
					} else {
						titleLine = isNumeric
							? Tr::Get(QString::fromUtf8("Пользователь %1").arg(cleanKey), u"User %1"_q.arg(cleanKey))
							: idText;
						subLine = isNumeric
							? u"ID: %1"_q.arg(cleanKey)
							: idText;
					}

					const auto dateValue = (entry.addedAt > 0)
						? QDateTime::fromSecsSinceEpoch(entry.addedAt).toString(u"dd.MM.yyyy"_q)
						: Tr::Get(QString::fromUtf8("ранее"), u"earlier"_q);
					const auto dateLine = Tr::Get(
						QString::fromUtf8("Добавлено: %1").arg(dateValue),
						u"Added: %1"_q.arg(dateValue));

					p.setPen(st::windowBoldFg);
					p.setFont(titleFont);
					p.drawText(
						textLeft,
						titleTop + titleFont->ascent,
						titleFont->elided(titleLine, textWidth));

					p.setPen(st::windowSubTextFg);
					p.setFont(subFont);
					p.drawText(
						textLeft,
						subTop + subFont->ascent,
						subFont->elided(subLine, textWidth));

					p.setFont(dateFont);
					p.drawText(
						textLeft,
						dateTop + dateFont->ascent,
						dateFont->elided(dateLine, textWidth));
				}, card->lifetime());
			}

			if (container->width() > 0) {
				container->resizeToWidth(container->width());
			}
		};

		const auto tryAdd = [=] {
			const auto normalized = NormalizeUserInputIdentifier(field->getLastText());
			if (normalized.isEmpty()) {
				field->showError();
				return;
			}
			auto cleanTarget = normalized.toLower();
			if (cleanTarget.startsWith('@')) {
				cleanTarget.remove(0, 1);
			}
			for (const auto &existing : sharedConfig->getEntries()) {
				auto cleanExisting = existing.identifier.toLower();
				if (cleanExisting.startsWith('@')) {
					cleanExisting.remove(0, 1);
				}
				if (cleanExisting == cleanTarget) {
					controller->showToast(Tr::Get(
						QString::fromUtf8("Пользователь уже есть в списке"),
						u"User is already in the list"_q));
					field->setText(QString());
					return;
				}
			}
			sharedConfig->addEntry(normalized);
			field->setText(QString());
			field->setFocus();
			if (!normalized.startsWith('@')) {
				return;
			}
			if (!ResolveLocalPeer(session, normalized)) {
				requestResolveUsername(normalized.mid(1));
			}
		};

		addBtn->setClickedCallback(tryAdd);
		field->submits() | rpl::on_next(tryAdd, field->lifetime());

		sharedConfig->changes() | rpl::on_next([=] {
			if (*rebuildPtr) {
				(*rebuildPtr)();
			}
		}, box->lifetime());

		const auto updateCards = [=] {
			if (const auto container = weakCards.data()) {
				for (const auto child : container->children()) {
					if (const auto w = qobject_cast<QWidget*>(child)) {
						w->update();
					}
				}
			}
		};

		session->downloaderTaskFinished() | rpl::on_next([=] {
			updateCards();
		}, box->lifetime());

		session->changes().peerUpdates(
			Data::PeerUpdate::Flag::Name
				| Data::PeerUpdate::Flag::Photo
				| Data::PeerUpdate::Flag::Username
		) | rpl::on_next([=] {
			updateCards();
		}, box->lifetime());

		(*rebuildPtr)();

		box->addButton(tr::lng_close(), [=] {
			box->closeBox();
		});
	}));
}

void ShowHiddenUsersBox(not_null<Window::SessionController*> controller) {
	ShowHiddenUsersManagerBox(controller, {
		.title = Tr::Value(
			QString::fromUtf8("Скрытые пользователи"),
			u"Hidden Users"_q),
		.description = Tr::Value(
			QString::fromUtf8(
				"Сообщения от этих пользователей будут отображаться с именем \"Скрытый пользователь\", с аватаркой удалённого аккаунта, а текст и медиа будут спрятаны под спойлер (без блокировки в Telegram)."),
			u"Messages from these users will appear as \"Hidden User\" with a deleted account avatar, and their text and media will be hidden under a spoiler (without blocking them in Telegram)."_q),
		.showEnableToggle = false,
		.getEntries = [] {
			return MakuGram::Settings::instance().hiddenUsersEntries();
		},
		.addEntry = [](const QString &id) {
			MakuGram::Settings::instance().addHiddenUser(id);
		},
		.removeEntry = [](const QString &id) {
			MakuGram::Settings::instance().removeHiddenUser(id);
		},
		.changes = [] {
			return MakuGram::Settings::instance().hiddenUsersChanges();
		},
	});
}

void ShowFullHiddenUsersBox(not_null<Window::SessionController*> controller) {
	ShowHiddenUsersManagerBox(controller, {
		.title = Tr::Value(
			QString::fromUtf8("Полностью скрытые пользователи"),
			u"Full-Hidden Users"_q),
		.description = Tr::Value(
			QString::fromUtf8(
				"Эти пользователи полностью исчезнут из списка чатов, поиска и списка участников, а их сообщения, статусы набора текста и уведомления вообще не будут отображаться (без блокировки в Telegram)."),
			u"These users will completely disappear from the chat list, search, and member lists, and their messages, typing indicators, and notifications will not be displayed at all (without blocking them in Telegram)."_q),
		.showEnableToggle = false,
		.getEntries = [] {
			return MakuGram::Settings::instance().fullHiddenUsersEntries();
		},
		.addEntry = [](const QString &id) {
			MakuGram::Settings::instance().addFullHiddenUser(id);
		},
		.removeEntry = [](const QString &id) {
			MakuGram::Settings::instance().removeFullHiddenUser(id);
		},
		.changes = [] {
			return MakuGram::Settings::instance().fullHiddenUsersChanges();
		},
	});
}

void ShowNewbiePeriodBox(
		not_null<Window::SessionController*> controller,
		Fn<void()> onSaved = nullptr) {
	controller->show(Box([=](not_null<Ui::GenericBox*> box) {
		box->setWidth(kBoxContentWidth);
		box->setMaxHeight(kBoxMaxHeight);
		box->setTitle(Tr::Value(
			QString::fromUtf8("Период статуса \"Новичок\""),
			u"Newbie status period"_q));

		box->addRow(
			object_ptr<Ui::FlatLabel>(
				box,
				Tr::Value(
					QString::fromUtf8(
						"Выберите срок пребывания в чате, в течение которого участник считается новичком, или укажите своё количество дней:"),
					u"Choose how long a member is considered a newbie after joining a chat, or enter a custom number of days:"_q),
				st::boxLabel),
			st::boxRowPadding);

		struct Preset {
			int days;
			QString ru;
			QString en;
		};
		const std::vector<Preset> presets = {
			{ 1, QString::fromUtf8("1 день"), u"1 day"_q },
			{ 7, QString::fromUtf8("7 дней (1 неделя)"), u"7 days (1 week)"_q },
			{ 14, QString::fromUtf8("14 дней (2 недели)"), u"14 days (2 weeks)"_q },
			{ 30, QString::fromUtf8("30 дней (1 месяц)"), u"30 days (1 month)"_q },
			{ 90, QString::fromUtf8("90 дней (3 месяца)"), u"90 days (3 months)"_q },
			{ 180, QString::fromUtf8("180 дней (полгода)"), u"180 days (6 months)"_q },
			{ 365, QString::fromUtf8("365 дней (1 год)"), u"365 days (1 year)"_q },
			{ 0, QString::fromUtf8("Свой срок (в днях)"), u"Custom period (days)"_q },
		};

		const auto currentDays = MakuGram::Settings::instance().newbiePeriodDays();
		auto initialGroup = 0;
		for (const auto &p : presets) {
			if (p.days > 0 && p.days == currentDays) {
				initialGroup = p.days;
				break;
			}
		}

		const auto group = std::make_shared<Ui::RadiobuttonGroup>(initialGroup);
		const auto syncing = std::make_shared<bool>(false);

		box->addSkip(st::boxMediumSkip);
		for (const auto &p : presets) {
			const auto radio = box->addRow(
				object_ptr<Ui::Radiobutton>(
					box,
					group,
					p.days,
					Tr::Get(p.ru, p.en),
					st::defaultBoxCheckbox),
				style::margins(
					st::boxRowPadding.left(),
					4,
					st::boxRowPadding.right(),
					4));
			radio->setCursor(style::cur_pointer);
		}

		const auto customField = box->addRow(
			object_ptr<Ui::InputField>(
				box,
				st::defaultInputField,
				Tr::Value(
					QString::fromUtf8("Количество дней (1-36500)"),
					u"Number of days (1-36500)"_q),
				QString::number(currentDays)),
			style::margins(
				st::boxRowPadding.left(),
				st::boxMediumSkip,
				st::boxRowPadding.right(),
				st::boxMediumSkip));

		group->setChangedCallback([=](int value) {
			if (*syncing) {
				return;
			}
			*syncing = true;
			if (value > 0) {
				customField->setText(QString::number(value));
			} else {
				customField->setFocus();
			}
			*syncing = false;
		});

		customField->changes(
		) | rpl::on_next([=] {
			if (*syncing) {
				return;
			}
			*syncing = true;
			bool ok = false;
			const auto typed = customField->getLastText().trimmed().toInt(&ok);
			auto matched = 0;
			if (ok && typed > 0) {
				for (const auto &p : presets) {
					if (p.days > 0 && p.days == typed) {
						matched = p.days;
						break;
					}
				}
			}
			group->setValue(matched);
			*syncing = false;
		}, customField->lifetime());

		const auto saveAndClose = [=] {
			auto days = group->current();
			if (days <= 0) {
				bool ok = false;
				days = customField->getLastText().trimmed().toInt(&ok);
				if (!ok || days < 1) {
					customField->showError();
					return;
				}
			}
			MakuGram::Settings::instance().setNewbiePeriodDays(days);
			if (onSaved) {
				onSaved();
			}
			box->closeBox();
			controller->showToast(Tr::Get(
				QString::fromUtf8("Настройки сохранены"),
				u"Settings saved"_q));
		};

		customField->submits() | rpl::on_next(saveAndClose, customField->lifetime());
		box->addButton(tr::lng_settings_save(), saveAndClose);
		box->addButton(tr::lng_cancel(), [=] {
			box->closeBox();
		});
	}));
}

void ShowMessagesBox(not_null<Window::SessionController*> controller) {
	controller->show(Box([=](not_null<Ui::GenericBox*> box) {
		box->setWidth(kBoxContentWidth);
		box->setMaxHeight(kBoxMaxHeight);
		box->setTitle(Tr::Value(
			QString::fromUtf8("Сообщения"),
			u"Messages"_q));

		AddCheckboxRow(
			box,
			Tr::Value(
				QString::fromUtf8("Кнопка \"Только непрочитанные\" над чатами"),
				u"\"Unread only\" button above chats"_q),
			MakuGram::Settings::instance().showUnreadFilterButton(),
			[=](bool checked) {
				MakuGram::Settings::instance().setShowUnreadFilterButton(checked);
			},
			Tr::Value(
				QString::fromUtf8("Отображает кнопку над списком чатов для быстрого показа только непрочитанных диалогов в один клик."),
				u"Displays a button above the chat list to quickly show only unread dialogs in one click."_q));

		AddCheckboxRow(
			box,
			Tr::Value(
				QString::fromUtf8("Переслать без автора"),
				u"Forward without author"_q),
			MakuGram::Settings::instance().forwardWithoutAuthor(),
			[=](bool checked) {
				MakuGram::Settings::instance().setForwardWithoutAuthor(checked);
			},
			Tr::Value(
				QString::fromUtf8("Добавляет пункт \"Переслать без автора\" в контекстное меню сообщений."),
				u"Adds a \"Forward without author\" item to the message context menu."_q));

		AddCheckboxRow(
			box,
			Tr::Value(
				QString::fromUtf8("Увеличить лимит выделяемых сообщений с 100 до 1000"),
				u"Increase message selection limit from 100 to 1000"_q),
			MakuGram::Settings::instance().increaseMessageSelectLimit(),
			[=](bool checked) {
				MakuGram::Settings::instance().setIncreaseMessageSelectLimit(checked);
			},
			Tr::Value(
				QString::fromUtf8("Позволяет одновременно выделять до 1000 сообщений в чатах и медиа для их пересылки или удаления."),
				u"Allows selecting up to 1000 messages in chats and media at once for forwarding or deleting."_q));

		AddCheckboxRow(
			box,
			Tr::Value(
				QString::fromUtf8("Точное время сообщений (с секундами)"),
				u"Exact message time (with seconds)"_q),
			MakuGram::Settings::instance().showExactTime(),
			[=](bool checked) {
				MakuGram::Settings::instance().setShowExactTime(checked);
			},
			Tr::Value(
				QString::fromUtf8("Отображать время отправленных сообщений с точностью до секунды (ЧЧ:ММ:СС)."),
				u"Display message sent time with second precision (HH:MM:SS)."_q));

		AddCheckboxRow(
			box,
			Tr::Value(
				QString::fromUtf8("Локальный спам-фильтр по ключевым словам"),
				u"Local keyword spam filter"_q),
			MakuGram::Settings::instance().spamFilterEnabled(),
			[=](bool checked) {
				MakuGram::Settings::instance().setSpamFilterEnabled(checked);
			},
			Tr::Value(
				QString::fromUtf8("Скрывать сообщения со скрываемыми словами в чатах и в личных сообщениях."),
				u"Hide messages containing filtered words in chats and direct messages."_q),
			0);

		const auto spamSetupBtn = box->addRow(
			object_ptr<Ui::RoundButton>(
				box,
				Tr::Value(
					QString::fromUtf8("Настроить скрываемые слова..."),
					u"Configure hidden words..."_q),
				st::defaultBoxButton),
			style::margins(
				st::boxRowPadding.left(),
				9,
				st::boxRowPadding.right(),
				st::boxMediumSkip));
		spamSetupBtn->setClickedCallback([=] {
			ShowSpamFilterBox(controller);
		});

		AddCheckboxRow(
			box,
			Tr::Value(
				QString::fromUtf8("Конвертер валют"),
				u"Currency converter"_q),
			MakuGram::Settings::instance().currencyConverter(),
			[=](bool checked) {
				MakuGram::Settings::instance().setCurrencyConverter(checked);
			},
			Tr::Value(
				QString::fromUtf8("Автоматически подсвечивает суммы в сообщениях (например, \"15 рублей\", \"10M IDR\", \"100$\") и показывает их конвертацию при наведении или клике."),
				u"Automatically detects amounts in messages (e.g. \"15 rubles\", \"10M IDR\", \"100$\") and shows conversion on hover or click."_q),
			0);

		const auto curSetupBtn = box->addRow(
			object_ptr<Ui::RoundButton>(
				box,
				Tr::Value(
					QString::fromUtf8("Выбрать целевые валюты..."),
					u"Select target currencies..."_q),
				st::defaultBoxButton),
			style::margins(
				st::boxRowPadding.left(),
				9,
				st::boxRowPadding.right(),
				st::boxMediumSkip));
		curSetupBtn->setClickedCallback([=] {
			MakuGram::ShowCurrencyTargetsBox(controller);
		});

		box->addButton(tr::lng_close(), [=] {
			box->closeBox();
		});
	}));
}

void ShowPrivacyBox(not_null<Window::SessionController*> controller) {
	controller->show(Box([=](not_null<Ui::GenericBox*> box) {
		box->setWidth(kBoxContentWidth);
		box->setMaxHeight(kBoxMaxHeight);
		box->setTitle(Tr::Value(
			QString::fromUtf8("Приватность и безопасность"),
			u"Privacy & Security"_q));

		AddCheckboxRow(
			box,
			Tr::Value(
				QString::fromUtf8("Разрешить копирование и сохранение контента"),
				u"Allow copying and saving protected content"_q),
			MakuGram::Settings::instance().bypassRestrictedContent(),
			[=](bool checked) {
				MakuGram::Settings::instance().setBypassRestrictedContent(checked);
			},
			Tr::Value(
				QString::fromUtf8("Снимает ограничения на пересылку, сохранение медиа, копирование текста и скриншоты в защищённых каналах и группах (при пересылке защищённых сообщений они копируются с сохранением текста, медиа и указанием автора в конце)."),
				u"Removes restrictions on forwarding, saving media, copying text, and screenshots in protected channels and groups."_q));

		AddCheckboxRow(
			box,
			Tr::Value(
				QString::fromUtf8("Массовое удаление сообщений за период"),
				u"Mass delete messages by period"_q),
			MakuGram::Settings::instance().quickMassDeleteMyMessages(),
			[=](bool checked) {
				MakuGram::Settings::instance().setQuickMassDeleteMyMessages(checked);
			},
			Tr::Value(
				QString::fromUtf8("Добавляет в меню диалога пункт для быстрого удаления сообщений за сегодня, неделю, месяц или всё время."),
				u"Adds an option to chat menu for quickly deleting messages for today, week, month, or all time."_q));

		AddCheckboxRow(
			box,
			Tr::Value(
				QString::fromUtf8("Скрывать сообщения от заблокированных"),
				u"Hide messages from blocked users"_q),
			MakuGram::Settings::instance().hideMessagesFromBlocked(),
			[=](bool checked) {
				MakuGram::Settings::instance().setHideMessagesFromBlocked(checked);
			},
			Tr::Value(
				QString::fromUtf8("Не отображать сообщения заблокированных пользователей в общих чатах и группах."),
				u"Do not display messages from blocked users in public and group chats."_q));

		AddCheckboxRow(
			box,
			Tr::Value(
				QString::fromUtf8("Спрятать номер телефона из профиля и настроек"),
				u"Hide phone number in profile and settings"_q),
			MakuGram::Settings::instance().hidePhoneNumberInSettings(),
			[=](bool checked) {
				MakuGram::Settings::instance().setHidePhoneNumberInSettings(checked);
			},
			Tr::Value(
				QString::fromUtf8("Скрывает номер телефона в вашем профиле, в шапке настроек и в меню редактирования для защиты от случайной демонстрации."),
				u"Hides your phone number in profile, settings header, and edit menu to protect against accidental exposure."_q));

		box->addButton(tr::lng_close(), [=] {
			box->closeBox();
		});
	}));
}

void ShowModerationBox(not_null<Window::SessionController*> controller) {
	controller->show(Box([=](not_null<Ui::GenericBox*> box) {
		box->setWidth(kBoxContentWidth);
		box->setMaxHeight(kBoxMaxHeight);
		box->setTitle(Tr::Value(
			QString::fromUtf8("Модерация чатов"),
			u"Chat Moderation"_q));

		AddCheckboxRow(
			box,
			Tr::Value(
				QString::fromUtf8("Поиск сообщений пользователя в чате"),
				u"Search user messages in chat"_q),
			MakuGram::Settings::instance().searchUserMessagesInChat(),
			[=](bool checked) {
				MakuGram::Settings::instance().setSearchUserMessagesInChat(checked);
			},
			Tr::Value(
				QString::fromUtf8("Добавляет пункт в контекстное меню сообщения для быстрого поиска всех сообщений автора в текущей группе."),
				u"Adds an item to message context menu to quickly find all messages from this author in current group."_q));

		AddCheckboxRow(
			box,
			Tr::Value(
				QString::fromUtf8("Кнопка \"Забанить\" в заявках"),
				u"\"Ban\" button in join requests"_q),
			MakuGram::Settings::instance().quickBanInRequests(),
			[=](bool checked) {
				MakuGram::Settings::instance().setQuickBanInRequests(checked);
			},
			Tr::Value(
				QString::fromUtf8("Добавляет кнопку быстрого бана прямо рядом с кнопками одобрения и отклонения заявок на вступление."),
				u"Adds a quick ban button directly next to approve and decline join requests."_q));

		AddCheckboxRow(
			box,
			Tr::Value(
				QString::fromUtf8("Кнопки \"Принять всех\" и \"Отклонить всех\""),
				u"\"Accept all\" and \"Decline all\" buttons"_q),
			MakuGram::Settings::instance().massJoinRequests(),
			[=](bool checked) {
				MakuGram::Settings::instance().setMassJoinRequests(checked);
			},
			Tr::Value(
				QString::fromUtf8("Отображать кнопки для массового одобрения или отклонения всех заявок на вступление в группу или канал."),
				u"Show buttons to mass approve or decline all join requests in a group or channel."_q));

		AddCheckboxRow(
			box,
			Tr::Value(
				QString::fromUtf8("Массовый бан авторов выделенных сообщений"),
				u"Mass ban authors of selected messages"_q),
			MakuGram::Settings::instance().massBanSelectedMessages(),
			[=](bool checked) {
				MakuGram::Settings::instance().setMassBanSelectedMessages(checked);
			},
			Tr::Value(
				QString::fromUtf8("Добавляет кнопку бана в верхнюю панель и контекстное меню при выделении сообщений - позволяет забанить авторов очередью без удаления их сообщений."),
				u"Adds a Ban button to the selection top bar and context menu to ban selected message authors without deleting their messages."_q));

		AddCheckboxRow(
			box,
			Tr::Value(
				QString::fromUtf8("Бейдж \"Новичок\" в чатах"),
				u"\"Newbie\" badge in chats"_q),
			MakuGram::Settings::instance().showNewbieBadge(),
			[=](bool checked) {
				MakuGram::Settings::instance().setShowNewbieBadge(checked);
			},
			Tr::Value(
				QString::fromUtf8("Отображать бейдж \"Новичок\" рядом с именем участников, недавно вступивших в чат."),
				u"Show \"Newbie\" badge next to members who recently joined the chat."_q),
			0);

		const auto newbieBtnText = [] {
			const auto days = MakuGram::Settings::instance().newbiePeriodDays();
			return Tr::Value(
				QString::fromUtf8("Период новичка: %1 дн. (настроить)").arg(days),
				u"Newbie period: %1 d. (configure)"_q.arg(days));
		};
		const auto newbiePeriodBtn = box->addRow(
			object_ptr<Ui::RoundButton>(
				box,
				newbieBtnText(),
				st::defaultBoxButton),
			style::margins(
				st::boxRowPadding.left(),
				9,
				st::boxRowPadding.right(),
				st::boxMediumSkip));
		const auto weakNewbieBtn = QPointer<Ui::RoundButton>(newbiePeriodBtn);
		newbiePeriodBtn->setClickedCallback([=] {
			ShowNewbiePeriodBox(controller, [=] {
				if (const auto btn = weakNewbieBtn.data()) {
					btn->setText(newbieBtnText());
				}
			});
		});

		box->addButton(tr::lng_close(), [=] {
			box->closeBox();
		});
	}));
}

void ShowProfileBox(not_null<Window::SessionController*> controller) {
	controller->show(Box([=](not_null<Ui::GenericBox*> box) {
		box->setWidth(kBoxContentWidth);
		box->setMaxHeight(kBoxMaxHeight);
		box->setTitle(Tr::Value(
			QString::fromUtf8("Профиль и информация"),
			u"Profile & Info"_q));

		AddCheckboxRow(
			box,
			Tr::Value(
				QString::fromUtf8("Показывать ID аккаунта"),
				u"Show account ID"_q),
			MakuGram::Settings::instance().showProfileDetails(),
			[=](bool checked) {
				MakuGram::Settings::instance().setShowProfileDetails(checked);
			},
			Tr::Value(
				QString::fromUtf8("Отображать числовой ID (с копированием в буфер по клику) в профиле пользователя."),
				u"Display numeric ID (clickable to copy) in user profile."_q));

		AddCheckboxRow(
			box,
			Tr::Value(
				QString::fromUtf8("Отключить сторис"),
				u"Disable Stories"_q),
			MakuGram::Settings::instance().disableStories(),
			[=](bool checked) {
				MakuGram::Settings::instance().setDisableStories(checked);
			},
			Tr::Value(
				QString::fromUtf8("Полностью скрывает истории пользователей и каналов: ободки на аватарках, верхнюю панель историй, кнопку создания истории, раздел в профиле и в архиве."),
				u"Completely hides user and channel stories: rings on avatars, top stories bar, add story button, profile and archive sections."_q));

		AddCheckboxRow(
			box,
			Tr::Value(
				QString::fromUtf8("Автообновление счётчика подписчиков (10 сек)"),
				u"Auto-refresh channel subscribers (10 sec)"_q),
			MakuGram::Settings::instance().autoRefreshChannelSubscribers(),
			[=](bool checked) {
				MakuGram::Settings::instance().setAutoRefreshChannelSubscribers(checked);
			},
			Tr::Value(
				QString::fromUtf8("Автоматически обновляет количество подписчиков открытого канала в шапке и профиле каждые 10 секунд."),
				u"Automatically refreshes the subscriber count of the open channel in the header and profile every 10 seconds."_q));

		box->addButton(tr::lng_close(), [=] {
			box->closeBox();
		});
	}));
}

void ShowHiddenUsersCategoryBox(not_null<Window::SessionController*> controller) {
	controller->show(Box([=](not_null<Ui::GenericBox*> box) {
		box->setWidth(kBoxContentWidth);
		box->setMaxHeight(kBoxMaxHeight);
		box->setTitle(Tr::Value(
			QString::fromUtf8("Скрытие пользователей"),
			u"Hidden Users"_q));

		AddCheckboxRow(
			box,
			Tr::Value(
				QString::fromUtf8("Скрытые пользователи (спойлер и маска)"),
				u"Hidden users (spoiler and mask)"_q),
			MakuGram::Settings::instance().hiddenUsersEnabled(),
			[=](bool checked) {
				MakuGram::Settings::instance().setHiddenUsersEnabled(checked);
			},
			Tr::Value(
				QString::fromUtf8("Маскирует выбранных пользователей под именем \"Скрытый пользователь\" с аватаркой удалённого аккаунта, прячет их текст и медиа под спойлер и глушит уведомления (без блокировки в Telegram)."),
				u"Masks selected users as \"Hidden User\" with a deleted account avatar, hides their text and media under a spoiler, and suppresses notifications (without blocking in Telegram)."_q),
			0);

		const auto hiddenUsersBtn = box->addRow(
			object_ptr<Ui::RoundButton>(
				box,
				Tr::Value(
					QString::fromUtf8("Настроить скрытых пользователей..."),
					u"Configure hidden users..."_q),
				st::defaultBoxButton),
			style::margins(
				st::boxRowPadding.left(),
				9,
				st::boxRowPadding.right(),
				st::boxMediumSkip));
		hiddenUsersBtn->setClickedCallback([=] {
			ShowHiddenUsersBox(controller);
		});

		AddCheckboxRow(
			box,
			Tr::Value(
				QString::fromUtf8("Полное скрытие пользователей (исчезновение)"),
				u"Full hide users (vanish)"_q),
			MakuGram::Settings::instance().fullHiddenUsersEnabled(),
			[=](bool checked) {
				MakuGram::Settings::instance().setFullHiddenUsersEnabled(checked);
			},
			Tr::Value(
				QString::fromUtf8("Полностью убирает выбранных пользователей из списка чатов, поиска и списка участников, а их сообщения, ответы, статусы набора и уведомления вообще не отображает (без блокировки в Telegram)."),
				u"Completely removes selected users from the chat list, search, and member lists, and hides all their messages, replies, typing indicators, and notifications (without blocking in Telegram)."_q),
			0);

		const auto fullHiddenUsersBtn = box->addRow(
			object_ptr<Ui::RoundButton>(
				box,
				Tr::Value(
					QString::fromUtf8("Настроить полностью скрытых..."),
					u"Configure full-hidden..."_q),
				st::defaultBoxButton),
			style::margins(
				st::boxRowPadding.left(),
				9,
				st::boxRowPadding.right(),
				st::boxMediumSkip));
		fullHiddenUsersBtn->setClickedCallback([=] {
			ShowFullHiddenUsersBox(controller);
		});

		box->addButton(tr::lng_close(), [=] {
			box->closeBox();
		});
	}));
}

void ShowMediaBox(not_null<Window::SessionController*> controller) {
	controller->show(Box([=](not_null<Ui::GenericBox*> box) {
		box->setWidth(kBoxContentWidth);
		box->setMaxHeight(kBoxMaxHeight);
		box->setTitle(Tr::Value(
			QString::fromUtf8("Медиа"),
			u"Media"_q));

		AddCheckboxRow(
			box,
			Tr::Value(
				QString::fromUtf8("Всегда открывать медиа по размеру экрана"),
				u"Always open media fit to window"_q),
			MakuGram::Settings::instance().alwaysZoomMediaToScreen(),
			[=](bool checked) {
				MakuGram::Settings::instance().setAlwaysZoomMediaToScreen(checked);
			},
			Tr::Value(
				QString::fromUtf8("Автоматически растягивать изображения и медиафайлы до границ окна по соотношению сторон при открытии (аналогично нажатию на колёсико мыши)."),
				u"Automatically fit images and media to window borders on open (like clicking mouse wheel)."_q));

		AddCheckboxRow(
			box,
			Tr::Value(
				QString::fromUtf8("Регулировка громкости колесиком мыши"),
				u"Mouse wheel volume control"_q),
			MakuGram::Settings::instance().videoVolumeWheel(),
			[=](bool checked) {
				MakuGram::Settings::instance().setVideoVolumeWheel(checked);
			},
			Tr::Value(
				QString::fromUtf8("При просмотре видео в полноэкранном режиме колесико мыши регулирует громкость звука вместо переключения на следующее или предыдущее медиа."),
				u"When viewing video in fullscreen, mouse wheel adjusts volume instead of switching to next/previous media."_q));

		AddCheckboxRow(
			box,
			Tr::Value(
				QString::fromUtf8("Отправлять медиа в высоком качестве"),
				u"Send media in high quality"_q),
			MakuGram::Settings::instance().sendMediaHighQuality(),
			[=](bool checked) {
				MakuGram::Settings::instance().setSendMediaHighQuality(checked);
			},
			Tr::Value(
				QString::fromUtf8("Автоматически включает отправку фото и медиа в максимальном HD-качестве (до 2560px) по умолчанию без необходимости каждый раз переключать режим."),
				u"Automatically enables sending photos in max HD quality (up to 2560px) by default without switching every time."_q));

		AddCheckboxRow(
			box,
			Tr::Value(
				QString::fromUtf8("Показывать разрешение"),
				u"Show media resolution"_q),
			MakuGram::Settings::instance().showMediaResolution(),
			[=](bool checked) {
				MakuGram::Settings::instance().setShowMediaResolution(checked);
			},
			Tr::Value(
				QString::fromUtf8("Отображает разрешение изображения или видео в полноэкранном режиме просмотра медиа."),
				u"Displays image or video resolution in fullscreen media viewer."_q));

		AddCheckboxRow(
			box,
			Tr::Value(
				QString::fromUtf8("Добавить выделение медиа в полноэкранном режиме"),
				u"Enable media selection in fullscreen"_q),
			MakuGram::Settings::instance().fullscreenMediaSelection(),
			[=](bool checked) {
				MakuGram::Settings::instance().setFullscreenMediaSelection(checked);
			},
			Tr::Value(
				QString::fromUtf8("Позволяет выделять и пересылать медиа при полноэкранном просмотре, сохраняя выделение при возврате в чат."),
				u"Allows selecting and forwarding media in fullscreen, preserving selection when returning to chat."_q));

		AddCheckboxRow(
			box,
			Tr::Value(
				QString::fromUtf8("Расширить окно отправки медиа"),
				u"Expand media send dialog"_q),
			MakuGram::Settings::instance().expandMediaSendDialog(),
			[=](bool checked) {
				MakuGram::Settings::instance().setExpandMediaSendDialog(checked);
			},
			Tr::Value(
				QString::fromUtf8("Увеличивает ширину окна предпросмотра при отправке фото и видео, а также расширяет поле ввода подписи по высоте для комфортного написания длинного текста."),
				u"Increases preview dialog width when sending media and expands caption input height for writing long text."_q));

		box->addButton(tr::lng_close(), [=] {
			box->closeBox();
		});
	}));
}

void ShowAppearanceBox(not_null<Window::SessionController*> controller) {
	controller->show(Box([=](not_null<Ui::GenericBox*> box) {
		box->setWidth(kBoxContentWidth);
		box->setMaxHeight(kBoxMaxHeight);
		box->setTitle(Tr::Value(
			QString::fromUtf8("Внешний вид"),
			u"Appearance"_q));

		AddCheckboxRow(
			box,
			Tr::Value(
				QString::fromUtf8("Компактный список чатов"),
				u"Compact chat list"_q),
			MakuGram::Settings::instance().compactChatList(),
			[=](bool checked) {
				MakuGram::Settings::instance().setCompactChatList(checked);
			},
			Tr::Value(
				QString::fromUtf8("Скрывает строку предпросмотра последнего сообщения и уменьшает высоту строк чатов, умещая в два раза больше диалогов на экране."),
				u"Hides last message preview line and reduces chat row height, fitting twice as many chats on screen."_q));

		AddCheckboxRow(
			box,
			Tr::Value(
				QString::fromUtf8("Отключить анимацию реакций и конфетти"),
				u"Disable reaction animations and confetti"_q),
			MakuGram::Settings::instance().disableReactionAnimations(),
			[=](bool checked) {
				MakuGram::Settings::instance().setDisableReactionAnimations(checked);
			},
			Tr::Value(
				QString::fromUtf8("Отключает летающие большие эмодзи, эффекты и конфетти при установке реакций для максимальной плавности."),
				u"Disables floating emoji effects and confetti when reacting for maximum smoothness."_q));

		box->addButton(tr::lng_close(), [=] {
			box->closeBox();
		});
	}));
}

enum class FavoritePeerKind {
	Channels,
	Chats,
};

[[nodiscard]] PeerData *ResolveFavoritePeer(
		not_null<Main::Session*> session,
		const QString &identifier) {
	auto clean = identifier.trimmed().toLower();
	if (clean.startsWith(u"p:"_q)) {
		bool ok = false;
		const auto rawPeer = clean.mid(2).toULongLong(&ok);
		return (ok && rawPeer > 0) ? session->data().peerLoaded(PeerId(rawPeer)) : nullptr;
	}
	if (clean.startsWith('@')) {
		clean.remove(0, 1);
	}
	if (clean.isEmpty()) {
		return nullptr;
	}
	bool ok = false;
	if (const auto rawId = clean.toULongLong(&ok); ok && rawId > 0) {
		if (const auto ch = session->data().channelLoaded(ChannelId(rawId))) {
			return ch;
		}
		if (const auto user = session->data().userLoaded(UserId(rawId))) {
			return user;
		}
		if (const auto peer = session->data().peerLoaded(PeerId(rawId))) {
			return peer;
		}
	}
	return session->data().peerByUsername(clean);
}

[[nodiscard]] QString FavoritePeerStorageKey(not_null<PeerData*> peer) {
	return u"p:"_q + QString::number(peer->id.value);
}

[[nodiscard]] bool MatchesFavoriteEntry(
		not_null<PeerData*> peer,
		const QString &entryId) {
	auto clean = entryId.trimmed().toLower();
	if (clean.startsWith(u"p:"_q)) {
		return clean == FavoritePeerStorageKey(peer);
	}
	if (clean.startsWith('@')) {
		clean.remove(0, 1);
	}
	if (clean.isEmpty()) {
		return false;
	}
	const auto bare = peer->id.value & PeerId::kChatTypeMask;
	if (clean == QString::number(bare)
		|| clean == QString::number(peer->id.value)) {
		return true;
	}
	const auto uname = peer->rawUsername().trimmed().toLower();
	if (!uname.isEmpty() && clean == uname) {
		return true;
	}
	for (const auto &u : peer->usernames()) {
		auto cu = u.trimmed().toLower();
		if (cu.startsWith('@')) {
			cu.remove(0, 1);
		}
		if (!cu.isEmpty() && clean == cu) {
			return true;
		}
	}
	return false;
}

[[nodiscard]] std::vector<FavoriteChannelEntry> GetFavoriteEntries(
		FavoritePeerKind kind,
		uint64 accountUserId) {
	return (kind == FavoritePeerKind::Channels)
		? MakuGram::Settings::instance().favoriteChannelsEntries(accountUserId)
		: MakuGram::Settings::instance().favoriteChatsEntries(accountUserId);
}

bool AddFavoriteEntry(
		FavoritePeerKind kind,
		uint64 accountUserId,
		const QString &id) {
	return (kind == FavoritePeerKind::Channels)
		? MakuGram::Settings::instance().addFavoriteChannel(accountUserId, id)
		: MakuGram::Settings::instance().addFavoriteChat(accountUserId, id);
}

void RemoveFavoriteEntry(
		FavoritePeerKind kind,
		uint64 accountUserId,
		const QString &id) {
	if (kind == FavoritePeerKind::Channels) {
		MakuGram::Settings::instance().removeFavoriteChannel(accountUserId, id);
	} else {
		MakuGram::Settings::instance().removeFavoriteChat(accountUserId, id);
	}
}

void MoveFavoriteEntry(
		FavoritePeerKind kind,
		uint64 accountUserId,
		int fromIdx,
		int toIdx) {
	if (kind == FavoritePeerKind::Channels) {
		MakuGram::Settings::instance().moveFavoriteChannel(accountUserId, fromIdx, toIdx);
	} else {
		MakuGram::Settings::instance().moveFavoriteChat(accountUserId, fromIdx, toIdx);
	}
}

void SetFavoriteEntries(
		FavoritePeerKind kind,
		uint64 accountUserId,
		const QStringList &ids) {
	if (kind == FavoritePeerKind::Channels) {
		MakuGram::Settings::instance().setFavoriteChannels(accountUserId, ids);
	} else {
		MakuGram::Settings::instance().setFavoriteChats(accountUserId, ids);
	}
}

[[nodiscard]] rpl::producer<bool> FavoriteEntriesChanges(FavoritePeerKind kind) {
	return (kind == FavoritePeerKind::Channels)
		? MakuGram::Settings::instance().favoriteChannelsChanges()
		: MakuGram::Settings::instance().favoriteChatsChanges();
}

void ShowFavoritePeerPickerBox(
		not_null<Window::SessionController*> controller,
		FavoritePeerKind kind) {
	const auto isChannels = (kind == FavoritePeerKind::Channels);
	controller->show(Box([=](not_null<Ui::GenericBox*> box) {
		box->setWidth(kBoxContentWidth);
		box->setMaxHeight(kBoxMaxHeight);
		box->setTitle(isChannels
			? Tr::Value(QString::fromUtf8("Выбрать каналы"), u"Select Channels"_q)
			: Tr::Value(QString::fromUtf8("Выбрать чаты и группы"), u"Select Chats & Groups"_q));

		const auto session = &controller->session();
		const auto accountUserId = session->userId().bare;

		std::vector<not_null<PeerData*>> allPeers;
		QSet<quint64> seenPeers;
		const auto collectFromList = [&](not_null<Dialogs::MainList*> list) {
			for (const auto &row : list->indexed()->all()) {
				const auto history = row->history();
				if (!history) {
					continue;
				}
				const auto peer = history->peer;
				if (isChannels) {
					if (!peer->isBroadcast()) {
						continue;
					}
				} else {
					if (peer->isBroadcast() || peer->isSelf()) {
						continue;
					}
				}
				if (seenPeers.contains(peer->id.value)) {
					continue;
				}
				seenPeers.insert(peer->id.value);
				allPeers.push_back(peer);
			}
		};
		collectFromList(session->data().chatsList());
		if (const auto archive = session->data().folderLoaded(Data::Folder::kId)) {
			collectFromList(archive->chatsList());
		}

		const auto existingEntries = GetFavoriteEntries(kind, accountUserId);
		struct PickerState {
			QStringList orderedIds;
			std::vector<not_null<PeerData*>> allPeers;
		};
		const auto state = std::make_shared<PickerState>();
		state->allPeers = std::move(allPeers);
		for (const auto &e : existingEntries) {
			state->orderedIds.append(e.identifier);
		}

		const auto isSelected = [=](not_null<PeerData*> peer) -> int {
			for (int i = 0; i < state->orderedIds.size(); ++i) {
				if (MatchesFavoriteEntry(peer, state->orderedIds[i])) {
					return i;
				}
			}
			return -1;
		};

		const auto searchField = box->addRow(
			object_ptr<Ui::InputField>(
				box,
				st::defaultInputField,
				isChannels
					? Tr::Value(QString::fromUtf8("Поиск среди ваших каналов..."), u"Search your channels..."_q)
					: Tr::Value(QString::fromUtf8("Поиск среди ваших чатов..."), u"Search your chats..."_q)),
			style::margins(
				st::boxRowPadding.left(),
				4,
				st::boxRowPadding.right(),
				st::boxMediumSkip));
		searchField->setFocus();

		const auto countLabel = box->addRow(
			object_ptr<Ui::FlatLabel>(
				box,
				QString(),
				st::boxDividerLabel),
			style::margins(
				st::boxRowPadding.left(),
				0,
				st::boxRowPadding.right(),
				8));
		const auto weakCount = QPointer<Ui::FlatLabel>(countLabel);
		const auto updateCount = [=] {
			if (const auto lbl = weakCount.data()) {
				lbl->setText(Tr::Get(
					QString::fromUtf8("Выбрано: %1 из %2")
						.arg(state->orderedIds.size())
						.arg(MakuGram::kMaxFavoriteChannels),
					u"Selected: %1 of %2"_q
						.arg(state->orderedIds.size())
						.arg(MakuGram::kMaxFavoriteChannels)));
			}
		};
		updateCount();

		const auto listContainer = box->addRow(
			object_ptr<Ui::VerticalLayout>(box),
			QMargins());
		const auto weakList = QPointer<Ui::VerticalLayout>(listContainer);

		const auto rebuild = [=] {
			const auto container = weakList.data();
			if (!container) {
				return;
			}
			container->clear();
			const auto query = searchField->getLastText().trimmed().toLower();
			int shown = 0;

			struct RowState {
				Ui::PeerUserpicView userpic;
				bool hovered = false;
			};

			for (const auto peer : state->allPeers) {
				const auto name = peer->rawName().trimmed();
				const auto uname = peer->rawUsername().trimmed();
				if (!query.isEmpty()) {
					const auto matchName = name.toLower().contains(query);
					const auto matchUser = uname.toLower().contains(query);
					if (!matchName && !matchUser) {
						continue;
					}
				}
				++shown;
				const auto row = container->add(
					object_ptr<Ui::RpWidget>(container),
					QMargins());
				row->resize(row->width(), 62);
				row->setCursor(style::cur_pointer);
				const auto rs = row->lifetime().make_state<RowState>();

				base::install_event_filter(row, [=](not_null<QEvent*> e) {
					if (e->type() == QEvent::Enter) {
						rs->hovered = true;
						row->update();
					} else if (e->type() == QEvent::Leave) {
						rs->hovered = false;
						row->update();
					} else if (e->type() == QEvent::MouseButtonPress) {
						const auto me = static_cast<QMouseEvent*>(e.get());
						if (me->button() == Qt::LeftButton) {
							const auto idx = isSelected(peer);
							if (idx >= 0) {
								state->orderedIds.removeAt(idx);
							} else {
								if (state->orderedIds.size() >= MakuGram::kMaxFavoriteChannels) {
									controller->showToast(isChannels
										? Tr::Get(
											QString::fromUtf8("Можно выбрать максимум %1 каналов").arg(MakuGram::kMaxFavoriteChannels),
											u"Maximum %1 channels allowed"_q.arg(MakuGram::kMaxFavoriteChannels))
										: Tr::Get(
											QString::fromUtf8("Можно выбрать максимум %1 чатов").arg(MakuGram::kMaxFavoriteChannels),
											u"Maximum %1 chats allowed"_q.arg(MakuGram::kMaxFavoriteChannels)));
									return base::EventFilterResult::Cancel;
								}
								state->orderedIds.append(FavoritePeerStorageKey(peer));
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
					if (rs->hovered) {
						p.fillRect(row->rect(), st::windowBgOver);
					}

					constexpr auto kAvatarSize = 40;
					const auto avatarLeft = st::boxRowPadding.left();
					const auto avatarTop = (row->height() - kAvatarSize) / 2;
					peer->paintRawUserpic(p, rs->userpic, {
						.position = QPoint(avatarLeft, avatarTop),
						.size = kAvatarSize,
						.shape = Ui::PeerUserpicShape::Circle,
					});

					constexpr auto kCheckSize = 22;
					const auto checkLeft = row->width() - st::boxRowPadding.right() - kCheckSize;
					const auto checkTop = (row->height() - kCheckSize) / 2;
					const auto checked = (isSelected(peer) >= 0);

					if (checked) {
						p.setPen(Qt::NoPen);
						p.setBrush(st::windowBgActive);
						p.drawEllipse(QRectF(checkLeft, checkTop, kCheckSize, kCheckSize));
						p.setPen(QPen(st::activeButtonFg->c, 2.0, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
						p.drawLine(QPointF(checkLeft + 6.0, checkTop + 11.5), QPointF(checkLeft + 9.5, checkTop + 15.0));
						p.drawLine(QPointF(checkLeft + 9.5, checkTop + 15.0), QPointF(checkLeft + 16.0, checkTop + 7.5));
					} else {
						p.setPen(QPen(st::windowSubTextFg->c, 1.5));
						p.setBrush(Qt::NoBrush);
						p.drawEllipse(QRectF(checkLeft + 1, checkTop + 1, kCheckSize - 2, kCheckSize - 2));
					}

					const auto textLeft = avatarLeft + kAvatarSize + 12;
					const auto textWidth = std::max(40, checkLeft - 12 - textLeft);
					const auto &titleFont = st::semiboldTextStyle.font;
					const auto &subFont = st::defaultTextStyle.font;
					const auto totalH = titleFont->height + 3 + subFont->height;
					const auto topY = (row->height() - totalH) / 2;

					p.setPen(st::windowBoldFg);
					p.setFont(titleFont);
					p.drawText(
						textLeft,
						topY + titleFont->ascent,
						titleFont->elided(name.isEmpty() ? u"Chat"_q : name, textWidth));

					QString sub;
					if (!uname.isEmpty()) {
						sub = '@' + uname;
					} else if (peer->isBroadcast()) {
						sub = Tr::Get(QString::fromUtf8("Частный канал"), u"Private channel"_q);
					} else if (peer->isChat() || peer->isMegagroup()) {
						sub = Tr::Get(QString::fromUtf8("Группа"), u"Group"_q);
					} else if (const auto u = peer->asUser(); u && u->isBot()) {
						sub = Tr::Get(QString::fromUtf8("Бот"), u"Bot"_q);
					} else {
						sub = Tr::Get(QString::fromUtf8("Личный чат"), u"Private chat"_q);
					}
					p.setPen(st::windowSubTextFg);
					p.setFont(subFont);
					p.drawText(
						textLeft,
						topY + titleFont->height + 3 + subFont->ascent,
						subFont->elided(sub, textWidth));
				}, row->lifetime());
			}

			if (shown == 0) {
				container->add(
					object_ptr<Ui::FlatLabel>(
						container,
						isChannels
							? Tr::Value(QString::fromUtf8("Каналы не найдены."), u"No channels found."_q)
							: Tr::Value(QString::fromUtf8("Чаты не найдены."), u"No chats found."_q),
						st::boxDividerLabel),
					style::margins(
						st::boxRowPadding.left(),
						10,
						st::boxRowPadding.right(),
						14));
			}

			if (container->width() > 0) {
				container->resizeToWidth(container->width());
			}
		};

		searchField->changes() | rpl::on_next(rebuild, searchField->lifetime());
		session->downloaderTaskFinished() | rpl::on_next([=] {
			if (const auto c = weakList.data()) {
				for (const auto child : c->children()) {
					if (const auto w = qobject_cast<QWidget*>(child)) {
						w->update();
					}
				}
			}
		}, box->lifetime());

		rebuild();

		box->addButton(tr::lng_settings_save(), [=] {
			SetFavoriteEntries(kind, accountUserId, state->orderedIds);
			box->closeBox();
		});
		box->addButton(tr::lng_cancel(), [=] {
			box->closeBox();
		});
	}));
}

class FavoritePeersListWidget final : public Ui::RpWidget {
public:
	FavoritePeersListWidget(
		QWidget *parent,
		not_null<Main::Session*> session,
		FavoritePeerKind kind,
		Fn<void(const QString &)> requestResolve)
	: RpWidget(parent)
	, _session(session)
	, _accountUserId(session->userId().bare)
	, _kind(kind)
	, _requestResolve(std::move(requestResolve)) {
		setMouseTracking(true);
		reload();
	}

	void reload() {
		if (_dragging) {
			return;
		}
		_entries = GetFavoriteEntries(_kind, _accountUserId);
		_userpics.resize(_entries.size());
		for (auto &e : _entries) {
			auto cleanKey = e.identifier.trimmed().toLower();
			if (cleanKey.startsWith(u"p:"_q)) {
				continue;
			}
			if (cleanKey.startsWith('@')) {
				cleanKey.remove(0, 1);
			}
			bool ok = false;
			const auto num = cleanKey.toULongLong(&ok);
			if (!(ok && num > 0) && !ResolveFavoritePeer(_session, e.identifier)) {
				_requestResolve(cleanKey);
			}
		}
		updateHeight();
		update();
	}

protected:
	void paintEvent(QPaintEvent *e) override {
		if (_entries.empty()) {
			return;
		}
		auto p = QPainter(this);
		auto hq = PainterHighQualityEnabler(p);

		const auto leftPad = st::boxRowPadding.left();
		const auto rightPad = st::boxRowPadding.right();
		const auto cardW = std::max(100, width() - leftPad - rightPad);

		const auto paintCard = [&](int i, int topY, bool isDragged) {
			const auto &entry = _entries[i];
			const auto idText = entry.identifier;
			auto cleanKey = idText.trimmed().toLower();
			const auto isPeerKey = cleanKey.startsWith(u"p:"_q);
			if (isPeerKey) {
				cleanKey = cleanKey.mid(2);
			} else if (cleanKey.startsWith('@')) {
				cleanKey.remove(0, 1);
			}
			bool ok = false;
			const auto numericId = cleanKey.toULongLong(&ok);
			const auto isNumeric = isPeerKey || (ok && numericId > 0);
			const auto peer = ResolveFavoritePeer(_session, idText);

			const auto cardRect = QRectF(leftPad, topY, cardW, kCardHeight);
			QPainterPath path;
			path.addRoundedRect(cardRect, st::roundRadiusLarge, st::roundRadiusLarge);
			p.fillPath(path, isDragged ? st::windowBgOver : st::boxDividerBg);
			if (isDragged) {
				p.setPen(QPen(st::windowActiveTextFg->c, 1.5));
				p.drawPath(path);
			}

			constexpr auto kAvatarSize = 42;
			const auto avatarLeft = leftPad + 12;
			const auto avatarTop = topY + (kCardHeight - kAvatarSize) / 2;

			if (peer) {
				peer->paintRawUserpic(p, _userpics[i], {
					.position = QPoint(avatarLeft, avatarTop),
					.size = kAvatarSize,
					.shape = Ui::PeerUserpicShape::Circle,
				});
			} else {
				const auto fallbackLetter = cleanKey.isEmpty()
					? u"?"_q
					: cleanKey.left(1).toUpper();
				Ui::EmptyUserpic(
					Ui::EmptyUserpic::UserpicColor(qHash(cleanKey) % 8),
					fallbackLetter).paintCircle(
						p,
						avatarLeft,
						avatarTop,
						kAvatarSize,
						kAvatarSize);
			}

			const auto closeRect = closeButtonRect(topY, cardW, leftPad);
			const auto closeHovered = (!isDragged && _hoverCloseIndex == i);
			p.setPen(QPen(
				closeHovered ? st::windowBoldFg->c : st::windowSubTextFg->c,
				1.8,
				Qt::SolidLine,
				Qt::RoundCap));
			const auto cx = closeRect.center().x();
			const auto cy = closeRect.center().y();
			constexpr auto kCross = 5.0;
			p.drawLine(QPointF(cx - kCross, cy - kCross), QPointF(cx + kCross, cy + kCross));
			p.drawLine(QPointF(cx + kCross, cy - kCross), QPointF(cx - kCross, cy + kCross));

			const auto textLeft = avatarLeft + kAvatarSize + 12;
			const auto textRight = int(closeRect.left()) - 8;
			const auto textWidth = std::max(40, textRight - textLeft);

			QString titleLine;
			if (peer) {
				const auto rawName = peer->rawName().trimmed();
				const auto uname = peer->rawUsername().trimmed();
				if (!rawName.isEmpty() && !uname.isEmpty()) {
					titleLine = u"%1 (@%2)"_q.arg(rawName, uname);
				} else if (!rawName.isEmpty()) {
					titleLine = rawName;
				} else if (!uname.isEmpty()) {
					titleLine = u"@%1"_q.arg(uname);
				} else {
					titleLine = idText;
				}
			} else {
				const auto bareStr = isPeerKey
					? QString::number(numericId & PeerId::kChatTypeMask)
					: cleanKey;
				titleLine = isNumeric
					? ((_kind == FavoritePeerKind::Channels)
						? Tr::Get(QString::fromUtf8("Канал %1").arg(bareStr), u"Channel %1"_q.arg(bareStr))
						: Tr::Get(QString::fromUtf8("Чат %1").arg(bareStr), u"Chat %1"_q.arg(bareStr)))
					: idText;
			}

			const auto dateValue = (entry.addedAt > 0)
				? QDateTime::fromSecsSinceEpoch(entry.addedAt).toString(u"dd.MM.yyyy"_q)
				: Tr::Get(QString::fromUtf8("ранее"), u"earlier"_q);
			const auto dateLine = Tr::Get(
				QString::fromUtf8("Добавлено: %1").arg(dateValue),
				u"Added: %1"_q.arg(dateValue));

			const auto &titleFont = st::semiboldTextStyle.font;
			const auto &dateFont = st::boxDividerLabel.style.font;
			const auto totalTextH = titleFont->height + 4 + dateFont->height;
			const auto titleTop = topY + (kCardHeight - totalTextH) / 2;
			const auto dateTop = titleTop + titleFont->height + 4;

			p.setPen(st::windowBoldFg);
			p.setFont(titleFont);
			p.drawText(
				textLeft,
				titleTop + titleFont->ascent,
				titleFont->elided(titleLine, textWidth));

			p.setPen(st::windowSubTextFg);
			p.setFont(dateFont);
			p.drawText(
				textLeft,
				dateTop + dateFont->ascent,
				dateFont->elided(dateLine, textWidth));
		};

		for (int i = 0; i < int(_entries.size()); ++i) {
			if (_dragging && i == _dragIndex) {
				continue;
			}
			paintCard(i, i * kStep, false);
		}
		if (_dragging && _dragIndex >= 0 && _dragIndex < int(_entries.size())) {
			const auto maxTop = std::max(0, (int(_entries.size()) - 1) * kStep);
			const auto draggedTop = std::clamp(_dragY - _dragOffsetY, 0, maxTop);
			paintCard(_dragIndex, draggedTop, true);
		}
	}

	void mousePressEvent(QMouseEvent *e) override {
		if (e->button() != Qt::LeftButton || _entries.empty()) {
			return;
		}
		const auto pos = e->pos();
		const auto idx = indexAtY(pos.y());
		if (idx < 0 || idx >= int(_entries.size())) {
			return;
		}
		const auto leftPad = st::boxRowPadding.left();
		const auto cardW = std::max(100, width() - leftPad - st::boxRowPadding.right());
		const auto topY = idx * kStep;
		if (closeButtonRect(topY, cardW, leftPad).contains(pos)) {
			const auto id = _entries[idx].identifier;
			RemoveFavoriteEntry(_kind, _accountUserId, id);
			return;
		}
		if (_entries.size() > 1) {
			_dragging = true;
			_dragIndex = idx;
			_dragY = pos.y();
			_dragOffsetY = pos.y() - topY;
			setCursor(Qt::ClosedHandCursor);
			update();
		}
	}

	void mouseMoveEvent(QMouseEvent *e) override {
		const auto pos = e->pos();
		if (_dragging && _dragIndex >= 0 && _dragIndex < int(_entries.size())) {
			_dragY = pos.y();
			const auto cardCenterY = (_dragY - _dragOffsetY) + (kCardHeight / 2);
			const auto target = std::clamp(cardCenterY / kStep, 0, int(_entries.size()) - 1);
			if (target != _dragIndex) {
				if (_dragIndex < target) {
					std::rotate(
						_entries.begin() + _dragIndex,
						_entries.begin() + _dragIndex + 1,
						_entries.begin() + target + 1);
					std::rotate(
						_userpics.begin() + _dragIndex,
						_userpics.begin() + _dragIndex + 1,
						_userpics.begin() + target + 1);
				} else {
					std::rotate(
						_entries.begin() + target,
						_entries.begin() + _dragIndex,
						_entries.begin() + _dragIndex + 1);
					std::rotate(
						_userpics.begin() + target,
						_userpics.begin() + _dragIndex,
						_userpics.begin() + _dragIndex + 1);
				}
				MoveFavoriteEntry(_kind, _accountUserId, _dragIndex, target);
				_dragIndex = target;
			}
			update();
			return;
		}
		const auto idx = indexAtY(pos.y());
		int newHoverClose = -1;
		if (idx >= 0 && idx < int(_entries.size())) {
			const auto leftPad = st::boxRowPadding.left();
			const auto cardW = std::max(100, width() - leftPad - st::boxRowPadding.right());
			if (closeButtonRect(idx * kStep, cardW, leftPad).contains(pos)) {
				newHoverClose = idx;
				setCursor(style::cur_pointer);
			} else if (_entries.size() > 1) {
				setCursor(Qt::OpenHandCursor);
			} else {
				setCursor(style::cur_default);
			}
		} else {
			setCursor(style::cur_default);
		}
		if (_hoverCloseIndex != newHoverClose) {
			_hoverCloseIndex = newHoverClose;
			update();
		}
	}

	void mouseReleaseEvent(QMouseEvent *e) override {
		if (_dragging) {
			_dragging = false;
			_dragIndex = -1;
			setCursor(_entries.size() > 1 ? Qt::OpenHandCursor : style::cur_default);
			reload();
		}
	}

	void leaveEventHook(QEvent *e) override {
		if (!_dragging && _hoverCloseIndex != -1) {
			_hoverCloseIndex = -1;
			update();
		}
	}

private:
	static constexpr auto kCardHeight = 68;
	static constexpr auto kCardGap = 8;
	static constexpr auto kStep = kCardHeight + kCardGap;

	[[nodiscard]] int indexAtY(int y) const {
		if (y < 0) return -1;
		const auto idx = y / kStep;
		if (idx < 0 || idx >= int(_entries.size())) return -1;
		if ((y % kStep) > kCardHeight) return -1;
		return idx;
	}

	[[nodiscard]] QRectF closeButtonRect(int topY, int cardW, int leftPad) const {
		constexpr auto kSize = 32;
		return QRectF(
			leftPad + cardW - kSize - 8,
			topY + (kCardHeight - kSize) / 2.0,
			kSize,
			kSize);
	}

	void updateHeight() {
		const auto h = _entries.empty()
			? 0
			: int(_entries.size()) * kStep;
		resize(width(), h);
	}

	not_null<Main::Session*> _session;
	uint64 _accountUserId = 0;
	FavoritePeerKind _kind = FavoritePeerKind::Channels;
	Fn<void(const QString &)> _requestResolve;
	std::vector<FavoriteChannelEntry> _entries;
	std::vector<Ui::PeerUserpicView> _userpics;
	bool _dragging = false;
	int _dragIndex = -1;
	int _dragY = 0;
	int _dragOffsetY = 0;
	int _hoverCloseIndex = -1;
};

void ShowFavoritePeersBox(
		not_null<Window::SessionController*> controller,
		FavoritePeerKind kind) {
	const auto isChannels = (kind == FavoritePeerKind::Channels);
	controller->show(Box([=](not_null<Ui::GenericBox*> box) {
		box->setWidth(kBoxContentWidth);
		box->setMaxHeight(kBoxMaxHeight);
		box->setTitle(isChannels
			? Tr::Value(QString::fromUtf8("Любимые каналы"), u"Favorite Channels"_q)
			: Tr::Value(QString::fromUtf8("Любимые чаты"), u"Favorite Chats"_q));

		box->addRow(
			object_ptr<Ui::FlatLabel>(
				box,
				isChannels
					? Tr::Value(
						QString::fromUtf8("Добавьте до 10 любимых каналов: введите @username или нажмите \"+\", чтобы выбрать из списка. Перетаскивайте карточки мышкой, чтобы менять порядок."),
						u"Add up to 10 favorite channels: type @username or click \"+\" to pick from your list. Drag cards with your mouse to reorder."_q)
					: Tr::Value(
						QString::fromUtf8("Добавьте до 10 любимых чатов и групп: введите @username или нажмите \"+\", чтобы выбрать из списка. Перетаскивайте карточки мышкой, чтобы менять порядок."),
						u"Add up to 10 favorite chats and groups: type @username or click \"+\" to pick from your list. Drag cards with your mouse to reorder."_q),
				st::boxDividerLabel),
			style::margins(
				st::boxRowPadding.left(),
				4,
				st::boxRowPadding.right(),
				st::boxMediumSkip),
			style::al_justify);

		const auto inputRow = box->addRow(
			object_ptr<Ui::RpWidget>(box),
			style::margins(
				st::boxRowPadding.left(),
				0,
				st::boxRowPadding.right(),
				st::boxMediumSkip));
		const auto field = Ui::CreateChild<Ui::InputField>(
			inputRow,
			st::defaultInputField,
			Tr::Value(
				QString::fromUtf8("Введите @ник или нажмите +"),
				u"Enter @username or click +"_q));
		field->setFocus();

		const auto addBtn = Ui::CreateChild<Ui::RoundButton>(
			inputRow,
			rpl::single(QString()),
			AddPlusButtonStyle());
		addBtn->setFullRadius(true);

		constexpr auto kAddBtnSize = 36;
		const auto plusIcon = Ui::CreateChild<Ui::RpWidget>(addBtn);
		plusIcon->setAttribute(Qt::WA_TransparentForMouseEvents);
		plusIcon->resize(kAddBtnSize, kAddBtnSize);
		plusIcon->paintRequest() | rpl::on_next([=] {
			auto p = QPainter(plusIcon);
			auto hq = PainterHighQualityEnabler(p);
			p.setPen(QPen(st::activeButtonFg->c, 2.0, Qt::SolidLine, Qt::RoundCap));
			const auto cx = plusIcon->width() / 2.0;
			const auto cy = plusIcon->height() / 2.0;
			constexpr auto kArm = 6.0;
			p.drawLine(QPointF(cx - kArm, cy), QPointF(cx + kArm, cy));
			p.drawLine(QPointF(cx, cy - kArm), QPointF(cx, cy + kArm));
		}, plusIcon->lifetime());
		plusIcon->show();

		const auto layoutInputRow = [=] {
			const auto w = inputRow->width();
			if (w <= 0) {
				return;
			}
			const auto fieldWidth = std::max(80, w - kAddBtnSize - 10);
			field->resizeToWidth(fieldWidth);
			const auto rowHeight = std::max(field->height(), kAddBtnSize);
			inputRow->resize(w, rowHeight);
			field->moveToLeft(0, std::max(0, (rowHeight - field->height()) / 2));
			addBtn->resize(kAddBtnSize, kAddBtnSize);
			addBtn->moveToRight(0, std::max(0, (rowHeight - kAddBtnSize) / 2));
			plusIcon->resize(kAddBtnSize, kAddBtnSize);
		};
		inputRow->widthValue() | rpl::on_next([=](int) {
			layoutInputRow();
		}, inputRow->lifetime());
		field->heightValue() | rpl::on_next([=](int) {
			layoutInputRow();
		}, inputRow->lifetime());
		layoutInputRow();

		const auto session = &controller->session();
		const auto accountUserId = session->userId().bare;
		const auto resolveAttempted = std::make_shared<QSet<QString>>();
		const auto weakListPtr = std::make_shared<QPointer<FavoritePeersListWidget>>();

		const auto requestResolveUsername = [=](const QString &usernameNoAt) {
			const auto lower = usernameNoAt.toLower();
			if (lower.isEmpty() || resolveAttempted->contains(lower)) {
				return;
			}
			resolveAttempted->insert(lower);
			session->api().request(MTPcontacts_ResolveUsername(
				MTP_flags(0),
				MTP_string(lower),
				MTP_string(QString())
			)).done([=](const MTPcontacts_ResolvedPeer &result) {
				result.match([&](const MTPDcontacts_resolvedPeer &data) {
					session->data().processUsers(data.vusers());
					session->data().processChats(data.vchats());
				});
				if (const auto w = weakListPtr->data()) {
					w->update();
				}
			}).send();
		};

		const auto listWidget = box->addRow(
			object_ptr<FavoritePeersListWidget>(box, session, kind, requestResolveUsername),
			QMargins());
		*weakListPtr = listWidget;

		const auto weakController = base::make_weak(controller);
		const auto weakField = QPointer<Ui::InputField>(field);
		const auto resolvingInput = std::make_shared<bool>(false);

		const auto addResolvedPeer = [=](not_null<PeerData*> peer) {
			const auto ctrl = weakController.get();
			const auto targetKind = peer->isBroadcast()
				? FavoritePeerKind::Channels
				: FavoritePeerKind::Chats;
			const auto targetIsChannels = (targetKind == FavoritePeerKind::Channels);
			const auto redirected = (targetKind != kind);
			const auto isGroup = !targetIsChannels && (peer->isChat() || peer->isMegagroup());

			const auto targetEntries = GetFavoriteEntries(targetKind, accountUserId);
			for (const auto &existing : targetEntries) {
				if (MatchesFavoriteEntry(peer, existing.identifier)) {
					if (ctrl) {
						if (redirected) {
							const auto msg = targetIsChannels
								? Tr::Get(
									QString::fromUtf8("Вы ввели ник канала, но он уже есть в списке \"Любимые каналы\""),
									u"You entered a channel username, but it is already in \"Favorite Channels\""_q)
								: (isGroup
									? Tr::Get(
										QString::fromUtf8("Вы ввели ник группы, но она уже есть в списке \"Любимые чаты\""),
										u"You entered a group username, but it is already in \"Favorite Chats\""_q)
									: Tr::Get(
										QString::fromUtf8("Вы ввели ник чата, но он уже есть в списке \"Любимые чаты\""),
										u"You entered a chat username, but it is already in \"Favorite Chats\""_q));
							ctrl->showToast(msg, crl::time(4500));
						} else {
							ctrl->showToast(targetIsChannels
								? Tr::Get(QString::fromUtf8("Канал уже есть в списке"), u"Channel is already in the list"_q)
								: Tr::Get(QString::fromUtf8("Чат уже есть в списке"), u"Chat is already in the list"_q));
						}
					}
					if (const auto f = weakField.data()) {
						f->setText(QString());
						f->setFocus();
					}
					return;
				}
			}

			if (int(targetEntries.size()) >= MakuGram::kMaxFavoriteChannels) {
				if (ctrl) {
					if (redirected) {
						const auto msg = targetIsChannels
							? Tr::Get(
								QString::fromUtf8("Вы ввели ник канала, но в \"Любимых каналах\" уже достигнут лимит (%1)").arg(MakuGram::kMaxFavoriteChannels),
								u"You entered a channel username, but \"Favorite Channels\" already reached the limit (%1)"_q.arg(MakuGram::kMaxFavoriteChannels))
							: (isGroup
								? Tr::Get(
									QString::fromUtf8("Вы ввели ник группы, но в \"Любимых чатах\" уже достигнут лимит (%1)").arg(MakuGram::kMaxFavoriteChannels),
									u"You entered a group username, but \"Favorite Chats\" already reached the limit (%1)"_q.arg(MakuGram::kMaxFavoriteChannels))
								: Tr::Get(
									QString::fromUtf8("Вы ввели ник чата, но в \"Любимых чатах\" уже достигнут лимит (%1)").arg(MakuGram::kMaxFavoriteChannels),
									u"You entered a chat username, but \"Favorite Chats\" already reached the limit (%1)"_q.arg(MakuGram::kMaxFavoriteChannels)));
						ctrl->showToast(msg, crl::time(4500));
					} else {
						ctrl->showToast(targetIsChannels
							? Tr::Get(
								QString::fromUtf8("Достигнут лимит: максимум %1 любимых каналов").arg(MakuGram::kMaxFavoriteChannels),
								u"Limit reached: maximum %1 favorite channels"_q.arg(MakuGram::kMaxFavoriteChannels))
							: Tr::Get(
								QString::fromUtf8("Достигнут лимит: максимум %1 любимых чатов").arg(MakuGram::kMaxFavoriteChannels),
								u"Limit reached: maximum %1 favorite chats"_q.arg(MakuGram::kMaxFavoriteChannels)));
					}
				}
				return;
			}

			if (!AddFavoriteEntry(targetKind, accountUserId, FavoritePeerStorageKey(peer))) {
				if (ctrl) {
					ctrl->showToast(targetIsChannels
						? Tr::Get(QString::fromUtf8("Канал уже есть в списке"), u"Channel is already in the list"_q)
						: Tr::Get(QString::fromUtf8("Чат уже есть в списке"), u"Chat is already in the list"_q));
				}
				if (const auto f = weakField.data()) {
					f->setText(QString());
					f->setFocus();
				}
				return;
			}

			if (const auto f = weakField.data()) {
				f->setText(QString());
				f->setFocus();
			}

			if (redirected && ctrl) {
				const auto msg = targetIsChannels
					? Tr::Get(
						QString::fromUtf8("Вы ввели ник канала, поэтому его добавление было перенаправлено в \"Любимые каналы\""),
						u"You entered a channel username, so it was redirected to \"Favorite Channels\""_q)
					: (isGroup
						? Tr::Get(
							QString::fromUtf8("Вы ввели ник группы, поэтому её добавление было перенаправлено в \"Любимые чаты\""),
							u"You entered a group username, so it was redirected to \"Favorite Chats\""_q)
						: Tr::Get(
							QString::fromUtf8("Вы ввели ник чата, поэтому его добавление было перенаправлено в \"Любимые чаты\""),
							u"You entered a chat username, so it was redirected to \"Favorite Chats\""_q));
				ctrl->showToast(msg, crl::time(4500));
			}
		};

		const auto tryAddText = [=] {
			if (*resolvingInput) {
				return;
			}
			const auto raw = field->getLastText().trimmed();
			if (raw.isEmpty()) {
				ShowFavoritePeerPickerBox(controller, kind);
				return;
			}
			const auto normalized = NormalizeUserInputIdentifier(raw);
			if (normalized.isEmpty()) {
				field->showError();
				return;
			}
			if (const auto resolvedPeer = ResolveFavoritePeer(session, normalized)) {
				addResolvedPeer(resolvedPeer);
				return;
			}
			if (normalized.startsWith('@')) {
				const auto uname = normalized.mid(1).toLower();
				*resolvingInput = true;
				session->api().request(MTPcontacts_ResolveUsername(
					MTP_flags(0),
					MTP_string(uname),
					MTP_string(QString())
				)).done([=](const MTPcontacts_ResolvedPeer &result) {
					*resolvingInput = false;
					PeerData *resolved = nullptr;
					result.match([&](const MTPDcontacts_resolvedPeer &data) {
						session->data().processUsers(data.vusers());
						session->data().processChats(data.vchats());
						resolved = session->data().peerLoaded(peerFromMTP(data.vpeer()));
					});
					if (resolved) {
						addResolvedPeer(resolved);
					} else {
						if (const auto f = weakField.data()) {
							f->showError();
						}
						if (const auto ctrl = weakController.get()) {
							ctrl->showToast(Tr::Get(
								QString::fromUtf8("Чат или канал не найден"),
								u"Chat or channel not found"_q));
						}
					}
				}).fail([=] {
					*resolvingInput = false;
					if (const auto f = weakField.data()) {
						f->showError();
					}
					if (const auto ctrl = weakController.get()) {
						ctrl->showToast(Tr::Get(
							QString::fromUtf8("Чат или канал не найден"),
							u"Chat or channel not found"_q));
					}
				}).send();
				return;
			}
			const auto current = GetFavoriteEntries(kind, accountUserId);
			if (int(current.size()) >= MakuGram::kMaxFavoriteChannels) {
				controller->showToast(isChannels
					? Tr::Get(
						QString::fromUtf8("Достигнут лимит: максимум %1 любимых каналов").arg(MakuGram::kMaxFavoriteChannels),
						u"Limit reached: maximum %1 favorite channels"_q.arg(MakuGram::kMaxFavoriteChannels))
					: Tr::Get(
						QString::fromUtf8("Достигнут лимит: максимум %1 любимых чатов").arg(MakuGram::kMaxFavoriteChannels),
						u"Limit reached: maximum %1 favorite chats"_q.arg(MakuGram::kMaxFavoriteChannels)));
				return;
			}
			if (!AddFavoriteEntry(kind, accountUserId, normalized)) {
				controller->showToast(isChannels
					? Tr::Get(QString::fromUtf8("Канал уже есть в списке"), u"Channel is already in the list"_q)
					: Tr::Get(QString::fromUtf8("Чат уже есть в списке"), u"Chat is already in the list"_q));
				field->setText(QString());
				return;
			}
			field->setText(QString());
			field->setFocus();
		};

		addBtn->setClickedCallback(tryAddText);
		field->submits() | rpl::on_next(tryAddText, field->lifetime());

		FavoriteEntriesChanges(kind) | rpl::on_next([=] {
			if (const auto w = weakListPtr->data()) {
				w->reload();
			}
		}, box->lifetime());

		session->downloaderTaskFinished() | rpl::on_next([=] {
			if (const auto w = weakListPtr->data()) {
				w->update();
			}
		}, box->lifetime());

		session->changes().peerUpdates(
			Data::PeerUpdate::Flag::Name
				| Data::PeerUpdate::Flag::Photo
				| Data::PeerUpdate::Flag::Username
		) | rpl::on_next([=] {
			if (const auto w = weakListPtr->data()) {
				w->update();
			}
		}, box->lifetime());

		box->addButton(tr::lng_close(), [=] {
			box->closeBox();
		});
	}));
}

void ShowSideMenuBox(not_null<Window::SessionController*> controller) {
	controller->show(Box([=](not_null<Ui::GenericBox*> box) {
		box->setWidth(kBoxContentWidth);
		box->setMaxHeight(kBoxMaxHeight);
		box->setTitle(Tr::Value(
			QString::fromUtf8("Боковое меню"),
			u"Side Menu"_q));

		AddCheckboxRow(
			box,
			Tr::Value(
				QString::fromUtf8("Вынести настройки MakuGram в меню"),
				u"Add MakuGram Settings to side menu"_q),
			MakuGram::Settings::instance().showMakuGramInMenu(),
			[=](bool checked) {
				MakuGram::Settings::instance().setShowMakuGramInMenu(checked);
			},
			Tr::Value(
				QString::fromUtf8("Обычно функции MakuGram находятся внутри настроек Telegram в самом верху, но их можно вынести в боковое меню отдельным пунктом сразу под кнопкой \"Настройки\"."),
				u"MakuGram features are normally located at the top of Telegram Settings, but you can add a dedicated \"MakuGram Features\" entry right under \"Settings\" in the side menu."_q));

		AddCheckboxRow(
			box,
			Tr::Value(
				QString::fromUtf8("Вынести настройки прокси в меню"),
				u"Add Proxy Settings to side menu"_q),
			MakuGram::Settings::instance().showProxyInMenu(),
			[=](bool checked) {
				MakuGram::Settings::instance().setShowProxyInMenu(checked);
			},
			Tr::Value(
				QString::fromUtf8("Настройки прокси будут находиться в самом верху бокового меню сразу под кнопкой \"Мой профиль\". Полезно для России и стран, где Telegram работает нестабильно, чтобы не искать кнопку далеко в настройках."),
				u"Places Proxy Settings at the very top of the side menu right under \"My Profile\" for quick access in regions where Telegram has connection issues."_q));

		AddCheckboxRow(
			box,
			Tr::Value(
				QString::fromUtf8("Убрать кнопку \"Деньги\""),
				u"Hide \"Money\" button"_q),
			MakuGram::Settings::instance().hideWalletButton(),
			[=](bool checked) {
				MakuGram::Settings::instance().setHideWalletButton(checked);
			},
			Tr::Value(
				QString::fromUtf8("Убирает кнопку \"Деньги\" из боковой шторки."),
				u"Hides the \"Money\" button from the side menu."_q));

		AddCheckboxRow(
			box,
			Tr::Value(
				QString::fromUtf8("Убрать новостную ленту"),
				u"Disable News Feed"_q),
			MakuGram::Settings::instance().disableNewsFeed(),
			[=](bool checked) {
				MakuGram::Settings::instance().setDisableNewsFeed(checked);
			},
			Tr::Value(
				QString::fromUtf8("Убирает раздел \"Новости\" из бокового меню, а также кнопки добавления каналов в новостную ленту."),
				u"Hides the \"News\" section from the side menu as well as buttons to add channels to the news feed."_q));

		AddCheckboxRow(
			box,
			Tr::Value(
				QString::fromUtf8("Скрыть кнопку \"Создать группу\""),
				u"Hide \"New Group\" button"_q),
			MakuGram::Settings::instance().hideCreateGroupButton(),
			[=](bool checked) {
				MakuGram::Settings::instance().setHideCreateGroupButton(checked);
			},
			nullptr,
			8);

		AddCheckboxRow(
			box,
			Tr::Value(
				QString::fromUtf8("Скрыть кнопку \"Создать канал\""),
				u"Hide \"New Channel\" button"_q),
			MakuGram::Settings::instance().hideCreateChannelButton(),
			[=](bool checked) {
				MakuGram::Settings::instance().setHideCreateChannelButton(checked);
			},
			nullptr,
			8);

		AddCheckboxRow(
			box,
			Tr::Value(
				QString::fromUtf8("Скрыть вкладку \"Контакты\""),
				u"Hide \"Contacts\" tab"_q),
			MakuGram::Settings::instance().hideContactsButton(),
			[=](bool checked) {
				MakuGram::Settings::instance().setHideContactsButton(checked);
			},
			nullptr,
			8);

		AddCheckboxRow(
			box,
			Tr::Value(
				QString::fromUtf8("Скрыть вкладку \"Звонки\""),
				u"Hide \"Calls\" tab"_q),
			MakuGram::Settings::instance().hideCallsButton(),
			[=](bool checked) {
				MakuGram::Settings::instance().setHideCallsButton(checked);
			},
			nullptr,
			8);

		AddCheckboxRow(
			box,
			Tr::Value(
				QString::fromUtf8("Скрыть кнопку \"Ночной режим\""),
				u"Hide \"Night Mode\" button"_q),
			MakuGram::Settings::instance().hideNightModeButton(),
			[=](bool checked) {
				MakuGram::Settings::instance().setHideNightModeButton(checked);
			},
			nullptr,
			st::boxMediumSkip);

		AddCheckboxRow(
			box,
			Tr::Value(
				QString::fromUtf8("Вынести любимые каналы в меню"),
				u"Add favorite channels to side menu"_q),
			MakuGram::Settings::instance().showFavoriteChannelsInMenu(),
			[=](bool checked) {
				MakuGram::Settings::instance().setShowFavoriteChannelsInMenu(checked);
			},
			Tr::Value(
				QString::fromUtf8("Прямо как во ВКонтакте старой эпохи - вы можете добавить свои любимые Telegram-каналы, и они будут отображаться в боковом меню при его открытии (до 10 каналов)."),
				u"Just like classic VK - add up to 10 of your favorite Telegram channels to display them directly in the side menu when you open it."_q),
			0);

		const auto favChannelsBtn = box->addRow(
			object_ptr<Ui::RoundButton>(
				box,
				Tr::Value(
					QString::fromUtf8("Добавить каналы в меню"),
					u"Add channels to menu"_q),
				st::defaultBoxButton),
			style::margins(
				st::boxRowPadding.left(),
				9,
				st::boxRowPadding.right(),
				st::boxMediumSkip));
		favChannelsBtn->setClickedCallback([=] {
			ShowFavoritePeersBox(controller, FavoritePeerKind::Channels);
		});

		AddCheckboxRow(
			box,
			Tr::Value(
				QString::fromUtf8("Вынести любимые чаты в меню"),
				u"Add favorite chats to side menu"_q),
			MakuGram::Settings::instance().showFavoriteChatsInMenu(),
			[=](bool checked) {
				MakuGram::Settings::instance().setShowFavoriteChatsInMenu(checked);
			},
			Tr::Value(
				QString::fromUtf8("Функция работает аналогично добавлению каналов в меню. Вы можете добавить до 10 любимых чатов и групп."),
				u"Works the same way as adding favorite channels. You can add up to 10 favorite chats and groups."_q),
			0);

		const auto favChatsBtn = box->addRow(
			object_ptr<Ui::RoundButton>(
				box,
				Tr::Value(
					QString::fromUtf8("Добавить чаты в меню"),
					u"Add chats to menu"_q),
				st::defaultBoxButton),
			style::margins(
				st::boxRowPadding.left(),
				9,
				st::boxRowPadding.right(),
				st::boxMediumSkip));
		favChatsBtn->setClickedCallback([=] {
			ShowFavoritePeersBox(controller, FavoritePeerKind::Chats);
		});

		box->addButton(tr::lng_close(), [=] {
			box->closeBox();
		});
	}));
}

void ShowGhostModeBox(not_null<Window::SessionController*> controller) {
	controller->show(Box([=](not_null<Ui::GenericBox*> box) {
		box->setWidth(kBoxContentWidth);
		box->setMaxHeight(kBoxMaxHeight);
		box->setTitle(Tr::Value(
			QString::fromUtf8("Режим невидимки"),
			u"Ghost Mode"_q));

		const auto syncing = std::make_shared<bool>(false);
		auto cbOnline = std::make_shared<QPointer<Ui::Checkbox>>();
		auto cbRead = std::make_shared<QPointer<Ui::Checkbox>>();
		auto cbTyping = std::make_shared<QPointer<Ui::Checkbox>>();
		auto cbStories = std::make_shared<QPointer<Ui::Checkbox>>();
		auto cbMaster = std::make_shared<QPointer<Ui::Checkbox>>();

		const auto master = AddCheckboxRow(
			box,
			Tr::Value(
				QString::fromUtf8("Включить полный режим невидимки"),
				u"Enable full Ghost Mode"_q),
			MakuGram::Settings::instance().ghostMode(),
			[=](bool checked) {
				if (*syncing) {
					return;
				}
				*syncing = true;
				auto &s = MakuGram::Settings::instance();
				s.setGhostMode(checked);
				s.setGhostHideOnline(checked);
				s.setGhostMarkRead(checked);
				s.setHideTypingStatus(checked);
				s.setGhostHideStoriesView(checked);
				if (const auto w = cbOnline->data()) w->setChecked(checked);
				if (const auto w = cbRead->data()) w->setChecked(checked);
				if (const auto w = cbTyping->data()) w->setChecked(checked);
				if (const auto w = cbStories->data()) w->setChecked(checked);
				*syncing = false;
			},
			Tr::Value(
				QString::fromUtf8("Включает сразу все параметры невидимки ниже в один клик. Вы также можете настроить каждый пункт отдельно."),
				u"Enables all Ghost Mode options below in one click. You can also toggle each option individually."_q));
		*cbMaster = master;

		const auto syncSubOptions = [=] {
			auto &s = MakuGram::Settings::instance();
			const auto onlineOn = cbOnline->data() && cbOnline->data()->checked();
			const auto readOn = cbRead->data() && cbRead->data()->checked();
			const auto typingOn = cbTyping->data() && cbTyping->data()->checked();
			const auto storiesOn = cbStories->data() && cbStories->data()->checked();
			const auto allOn = onlineOn && readOn && typingOn && storiesOn;
			*syncing = true;
			s.setGhostHideOnline(onlineOn);
			s.setGhostMarkRead(readOn);
			s.setHideTypingStatus(typingOn);
			s.setGhostHideStoriesView(storiesOn);
			if (s.ghostMode() != allOn) {
				s.setGhostMode(allOn);
			}
			if (const auto m = cbMaster->data(); m && m->checked() != allOn) {
				m->setChecked(allOn);
			}
			*syncing = false;
		};

		*cbOnline = AddCheckboxRow(
			box,
			Tr::Value(
				QString::fromUtf8("Не передавать статус \"В сети\""),
				u"Don't send \"Online\" status"_q),
			MakuGram::Settings::instance().ghostHideOnline(),
			[=](bool) {
				if (*syncing) {
					return;
				}
				syncSubOptions();
			},
			Tr::Value(
				QString::fromUtf8("Собеседники всегда видят статус \"был(а) недавно\", даже когда окно активно или вы отправляете сообщения."),
				u"Others always see \"last seen recently\", even while the window is active or when sending messages."_q));

		*cbRead = AddCheckboxRow(
			box,
			Tr::Value(
				QString::fromUtf8("Не отмечать сообщения прочитанными"),
				u"Don't mark messages as read"_q),
			MakuGram::Settings::instance().ghostMarkRead(),
			[=](bool) {
				if (*syncing) {
					return;
				}
				syncSubOptions();
			},
			Tr::Value(
				QString::fromUtf8("Входящие сообщения, голосовые и видеокружки остаются непрочитанными и непрослушанными на сервере."),
				u"Incoming messages, voice messages, and video notes remain unread and unplayed on the server."_q));

		*cbTyping = AddCheckboxRow(
			box,
			Tr::Value(
				QString::fromUtf8("Не передавать статус набора текста"),
				u"Don't send typing status"_q),
			MakuGram::Settings::instance().hideTypingStatus(),
			[=](bool) {
				if (*syncing) {
					return;
				}
				syncSubOptions();
			},
			Tr::Value(
				QString::fromUtf8("Собеседники не будут видеть, когда вы печатаете текст, выбираете стикер или записываете голосовое/видеосообщение."),
				u"Others will not see when you are typing, choosing a sticker, or recording a voice/video message."_q));

		*cbStories = AddCheckboxRow(
			box,
			Tr::Value(
				QString::fromUtf8("Анонимный просмотр историй"),
				u"Anonymous story viewing"_q),
			MakuGram::Settings::instance().ghostHideStoriesView(),
			[=](bool) {
				if (*syncing) {
					return;
				}
				syncSubOptions();
			},
			Tr::Value(
				QString::fromUtf8("Просмотр историй пользователей и каналов без отметки о просмотре и без попадания в список зрителей."),
				u"View user and channel stories without sending read receipts or appearing in the viewer list."_q));

		box->addButton(tr::lng_close(), [=] {
			box->closeBox();
		});
	}));
}

void ShowStreamerModeBox(not_null<Window::SessionController*> controller) {
	controller->show(Box([=](not_null<Ui::GenericBox*> box) {
		box->setWidth(kBoxContentWidth);
		box->setMaxHeight(kBoxMaxHeight);
		box->setTitle(Tr::Value(
			QString::fromUtf8("Режим стримера"),
			u"Streamer Mode"_q));

		AddCheckboxRow(
			box,
			Tr::Value(
				QString::fromUtf8("Включить режим стримера"),
				u"Enable Streamer Mode"_q),
			MakuGram::Settings::instance().streamerMode(),
			[=](bool checked) {
				MakuGram::Settings::instance().setStreamerMode(checked);
			},
			Tr::Value(
				QString::fromUtf8("Скрывает номера телефонов и числовой ID профилей, а также размывает все аватарки пользователей и каналов во всём приложении для защиты личных данных при записи видео, демонстрации экрана или стриминге."),
				u"Hides phone numbers and profile IDs, and blurs all user and channel avatars across the app to protect personal data during streaming or screen recording."_q));

		box->addButton(tr::lng_close(), [=] {
			box->closeBox();
		});
	}));
}

void ShowAboutBox(not_null<Window::SessionController*> controller) {
	controller->show(Box([=](not_null<Ui::GenericBox*> box) {
		box->setWidth(kBoxContentWidth);
		box->setMaxHeight(kBoxMaxHeight);
		box->setTitle(Tr::Value(
			QString::fromUtf8("О клиенте MakuGram"),
			u"About MakuGram"_q));

		box->addRow(
			object_ptr<Ui::FlatLabel>(
				box,
				Tr::Value(
					QString::fromUtf8("MakuGram - форк Telegram с расширенными возможностями модерации, приватности, скрытия пользователей и режимом невидимки."),
					u"MakuGram is a Telegram fork with advanced moderation, privacy, hidden users, and Ghost Mode."_q),
				st::boxLabel),
			st::boxRowPadding);

		box->addSkip(st::boxMediumSkip);

		box->addRow(
			object_ptr<Ui::FlatLabel>(
				box,
				Tr::Value(
					QString::fromUtf8("Версия: %1 (Telegram Desktop %2)\nАвтор - Марк Аддерли\nОтдельная благодарность за новые функции - pon4ikisdonut (MakuGramR)")
						.arg(MakuGram::kVersion)
						.arg(AppVersionStr),
					QString::fromUtf8("Version: %1 (Telegram Desktop %2)\nAuthor - Mark Adderly\nSpecial thanks for features & improvements - pon4ikisdonut (MakuGramR)")
						.arg(MakuGram::kVersion)
						.arg(AppVersionStr)),
				st::boxLabel),
			st::boxRowPadding);

		box->addSkip(st::boxMediumSkip);

		const auto buttonWidth = kBoxContentWidth
			- st::boxRowPadding.left()
			- st::boxRowPadding.right();

		const auto checkUpdateBtn = box->addRow(
			object_ptr<Ui::RoundButton>(
				box,
				Tr::Value(
					QString::fromUtf8("Проверить обновления"),
					u"Check for updates"_q),
				st::defaultBoxButton),
			style::margins(
				st::boxRowPadding.left(),
				4,
				st::boxRowPadding.right(),
				4));
		checkUpdateBtn->setFullWidth(buttonWidth);
		checkUpdateBtn->setFullRadius(true);
		checkUpdateBtn->setClickedCallback([=] {
			MakuGram::CheckForUpdates(controller, false);
		});

		const auto ghBtn = box->addRow(
			object_ptr<Ui::RoundButton>(
				box,
				Tr::Value(
					QString::fromUtf8("GitHub репозиторий проекта"),
					u"Project GitHub Repository"_q),
				st::defaultBoxButton),
			style::margins(
				st::boxRowPadding.left(),
				4,
				st::boxRowPadding.right(),
				4));
		ghBtn->setFullWidth(buttonWidth);
		ghBtn->setFullRadius(true);
		ghBtn->setClickedCallback([=] {
			UrlClickHandler::Open(u"https://github.com/MarkAdderly/MakuGram"_q);
		});

		const auto tgBtn = box->addRow(
			object_ptr<Ui::RoundButton>(
				box,
				Tr::Value(
					QString::fromUtf8("Telegram канал автора"),
					u"Author's Telegram Channel"_q),
				TelegramButtonStyle()),
			style::margins(
				st::boxRowPadding.left(),
				4,
				st::boxRowPadding.right(),
				4));
		tgBtn->setFullWidth(buttonWidth);
		tgBtn->setFullRadius(true);
		tgBtn->setClickedCallback([=] {
			UrlClickHandler::Open(
				u"https://t.me/adderly324"_q,
				QVariant::fromValue(ClickHandlerContext{
					.sessionWindow = base::make_weak(controller),
				}));
		});

		const auto ytBtn = box->addRow(
			object_ptr<Ui::RoundButton>(
				box,
				Tr::Value(
					QString::fromUtf8("YouTube канал автора"),
					u"Author's YouTube Channel"_q),
				YouTubeButtonStyle()),
			style::margins(
				st::boxRowPadding.left(),
				4,
				st::boxRowPadding.right(),
				4));
		ytBtn->setFullWidth(buttonWidth);
		ytBtn->setFullRadius(true);
		ytBtn->setClickedCallback([=] {
			UrlClickHandler::Open(u"https://youtube.com/@makuadarii"_q);
		});

		const auto boostyBtn = box->addRow(
			object_ptr<Ui::RoundButton>(
				box,
				Tr::Value(
					QString::fromUtf8("Поддержать разработку"),
					u"Support Development"_q),
				BoostyButtonStyle()),
			style::margins(
				st::boxRowPadding.left(),
				4,
				st::boxRowPadding.right(),
				8));
		boostyBtn->setFullWidth(buttonWidth);
		boostyBtn->setFullRadius(true);
		boostyBtn->setClickedCallback([=] {
			UrlClickHandler::Open(u"https://boosty.to/adderly"_q);
		});

		box->addButton(tr::lng_close(), [=] {
			box->closeBox();
		});
	}));
}

void BuildMakuGramSection(SectionBuilder &builder) {
	const auto controller = builder.controller();
	if (!controller) {
		return;
	}

	static bool updateChecked = false;
	if (!updateChecked) {
		updateChecked = true;
		MakuGram::CheckForUpdates(controller, true);
	}

	builder.addSubsectionTitle(Tr::Value(
		QString::fromUtf8("Категории настроек"),
		u"Setting Categories"_q));

	builder.addButton({
		.title = Tr::Value(QString::fromUtf8("Сообщения"), u"Messages"_q),
		.icon = { &st::menuIconChats },
		.onClick = [=] { ShowMessagesBox(controller); },
		.keywords = { u"currency"_q, u"messages"_q, u"unread"_q, u"spam"_q, u"time"_q, u"seconds"_q, u"валюта"_q, u"сообщения"_q, u"спам"_q, u"время"_q, u"секунды"_q },
	});

	builder.addButton({
		.title = Tr::Value(QString::fromUtf8("Приватность и безопасность"), u"Privacy & Security"_q),
		.icon = { &st::menuIconLock },
		.onClick = [=] { ShowPrivacyBox(controller); },
		.keywords = { u"privacy"_q, u"copy"_q, u"delete"_q, u"phone"_q, u"blocked"_q, u"приватность"_q, u"копирование"_q, u"удаление"_q, u"телефон"_q, u"номер"_q, u"блок"_q },
	});

	builder.addButton({
		.title = Tr::Value(QString::fromUtf8("Модерация чатов"), u"Chat Moderation"_q),
		.icon = { &st::menuIconAdmin },
		.onClick = [=] { ShowModerationBox(controller); },
		.keywords = { u"moderation"_q, u"ban"_q, u"badge"_q, u"requests"_q, u"search"_q, u"newbie"_q, u"period"_q, u"days"_q, u"бан"_q, u"новичок"_q, u"период"_q, u"заявки"_q, u"модерация"_q, u"поиск"_q },
	});

	builder.addButton({
		.title = Tr::Value(QString::fromUtf8("Профиль и информация"), u"Profile & Info"_q),
		.icon = { &st::menuIconProfile },
		.onClick = [=] { ShowProfileBox(controller); },
		.keywords = { u"id"_q, u"profile"_q, u"stories"_q, u"subscribers"_q, u"профиль"_q, u"айди"_q, u"сторис"_q, u"истории"_q, u"подписчики"_q },
	});

	builder.addButton({
		.title = Tr::Value(QString::fromUtf8("Скрытие пользователей"), u"Hidden Users"_q),
		.icon = { &st::menuIconSpoiler },
		.onClick = [=] { ShowHiddenUsersCategoryBox(controller); },
		.keywords = { u"hidden"_q, u"hide"_q, u"spoiler"_q, u"vanish"_q, u"users"_q, u"скрытие"_q, u"скрытые"_q, u"спойлер"_q, u"пользователи"_q },
	});

	builder.addButton({
		.title = Tr::Value(QString::fromUtf8("Внешний вид"), u"Appearance"_q),
		.icon = { &st::menuIconChangeColors },
		.onClick = [=] { ShowAppearanceBox(controller); },
		.keywords = { u"appearance"_q, u"compact"_q, u"reactions"_q, u"вид"_q, u"компактный"_q, u"реакции"_q },
	});

	builder.addButton({
		.title = Tr::Value(QString::fromUtf8("Боковое меню"), u"Side Menu"_q),
		.icon = { &st::menuIconCustomize },
		.onClick = [=] { ShowSideMenuBox(controller); },
		.keywords = { u"menu"_q, u"sidebar"_q, u"proxy"_q, u"wallet"_q, u"money"_q, u"news"_q, u"feed"_q, u"contacts"_q, u"calls"_q, u"night"_q, u"channels"_q, u"chats"_q, u"favorites"_q, u"меню"_q, u"шторка"_q, u"прокси"_q, u"деньги"_q, u"новости"_q, u"лента"_q, u"контакты"_q, u"звонки"_q, u"ночной"_q, u"каналы"_q, u"чаты"_q, u"любимые"_q },
	});

	builder.addButton({
		.title = Tr::Value(QString::fromUtf8("Медиа"), u"Media"_q),
		.icon = { &st::menuIconPhoto },
		.onClick = [=] { ShowMediaBox(controller); },
		.keywords = { u"media"_q, u"zoom"_q, u"volume"_q, u"медиа"_q, u"масштаб"_q, u"экран"_q },
	});

	builder.addButton({
		.title = Tr::Value(QString::fromUtf8("Режим невидимки"), u"Ghost Mode"_q),
		.icon = { &st::menuIconStealth },
		.onClick = [=] { ShowGhostModeBox(controller); },
		.keywords = { u"ghost"_q, u"offline"_q, u"typing"_q, u"read"_q, u"stories"_q, u"невидимка"_q, u"призрак"_q, u"офлайн"_q, u"тайпинг"_q, u"прочитано"_q },
	});

	builder.addButton({
		.title = Tr::Value(QString::fromUtf8("Режим стримера"), u"Streamer Mode"_q),
		.icon = { &st::menuIconPermissions },
		.onClick = [=] { ShowStreamerModeBox(controller); },
		.keywords = { u"stream"_q, u"streamer"_q, u"blur"_q, u"стрим"_q, u"стример"_q, u"блюр"_q, u"аватарки"_q, u"приватность"_q },
	});

	builder.addButton({
		.title = Tr::Value(QString::fromUtf8("О клиенте"), u"About MakuGram"_q),
		.icon = { &st::menuIconInfo },
		.onClick = [=] { ShowAboutBox(controller); },
		.keywords = { u"about"_q, u"makugram"_q, u"version"_q, u"версия"_q, u"информация"_q, u"pon4ikisdonut"_q },
	});

	builder.addDivider();
	builder.addDividerText(Tr::Value(
		QString::fromUtf8("Нажмите на категорию для настройки параметров MakuGram."),
		u"Click a category to configure MakuGram settings."_q));
}

const auto kMeta = BuildHelper({
	.id = MakuGramSection::Id(),
	.parentId = MainId(),
	.title = &tr::lng_settings_makugram,
	.icon = &st::menuIconManage,
}, [](SectionBuilder &builder) {
	BuildMakuGramSection(builder);
});

MakuGramSection::MakuGramSection(
	QWidget *parent,
	not_null<Window::SessionController*> controller)
: Section(parent, controller) {
	setupContent();
}

rpl::producer<QString> MakuGramSection::title() {
	return Tr::Value(QString::fromUtf8("Функции MakuGram"), u"MakuGram Features"_q);
}

void MakuGramSection::setupContent() {
	const auto content = Ui::CreateChild<Ui::VerticalLayout>(this);
	build(content, kMeta.build);
	Ui::ResizeFitChild(this, content);
}

} // namespace

Type MakuGramId() {
	return MakuGramSection::Id();
}

} // namespace Settings
