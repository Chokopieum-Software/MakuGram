/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "window/window_main_menu.h"

#include "api/api_news_feed.h"
#include "apiwrap.h"
#include "base/event_filter.h"
#include "base/qt_signal_producer.h"
#include "base/timer.h"
#include "boxes/about_box.h"
#include "boxes/connection_box.h"
#include "core/update_channel.h"
#include "boxes/contacts_box.h"
#include "boxes/premium_preview_box.h"
#include "calls/group/calls_group_common.h"
#include "calls/calls_box_controller.h"
#include "calls/calls_instance.h"
#include "core/application.h"
#include "core/click_handler_types.h"
#include "core/update_channel.h"
#include "data/data_changes.h"
#include "data/data_channel.h"
#include "data/data_folder.h"
#include "data/data_group_call.h"
#include "data/data_session.h"
#include "data/data_stories.h"
#include "data/data_user.h"
#include "history/history.h"
#include "info/profile/info_profile_badge.h"
#include "info/profile/info_profile_emoji_status_panel.h"
#include "info/stories/info_stories_widget.h"
#include "info/info_memento.h"
#include "lang/lang_keys.h"
#include "main/main_account.h"
#include "main/main_app_config.h"
#include "main/main_domain.h"
#include "main/main_session.h"
#include "main/main_session_settings.h"
#include "makugram/makugram_chat_grid.h"
#include "makugram/makugram_lang.h"
#include "makugram/makugram_recent_posts.h"
#include "makugram/makugram_settings.h"
#include "makugram/settings_makugram.h"
#include "settings/sections/settings_advanced.h"
#include "settings/sections/settings_calls.h"
#include "settings/sections/settings_information.h"
#include "settings/settings_common.h"
#include "storage/localstorage.h"
#include "storage/storage_account.h"
#include "support/support_templates.h"
#include "ui/boxes/confirm_box.h"
#include "ui/controls/button_context_menu.h"
#include "ui/controls/swipe_handler.h"
#include "ui/controls/userpic_button.h"
#include "ui/effects/snowflakes.h"
#include "ui/effects/toggle_arrow.h"
#include "ui/empty_userpic.h"
#include "ui/text/text_options.h"
#include "ui/widgets/menu/menu_add_action_callback_factory.h"
#include "ui/widgets/popup_menu.h"
#include "ui/widgets/scroll_area.h"
#include "ui/widgets/shadow.h"
#include "ui/wrap/slide_wrap.h"
#include "ui/delayed_activation.h"
#include "ui/new_badges.h"
#include "ui/painter.h"
#include "ui/ui_utility.h"
#include "ui/unread_badge_paint.h"
#include "ui/vertical_list.h"
#include "wallet/wallet_panel.h"
#include "window/themes/window_theme.h"
#include "window/window_controller.h"
#include "window/window_main_menu_helpers.h"
#include "window/window_peer_menu.h"
#include "window/window_session_controller.h"

#include "styles/style_chat.h" // popupMenuExpandedSeparator
#include "styles/style_menu_icons.h"
#include "styles/style_settings.h"
#include "styles/style_wallet.h"
#include "styles/style_window.h"
#include "styles/style_window_main_menu.h"

#include <QtGui/QClipboard>
#include <QtGui/QGuiApplication>
#include <QtGui/QScreen>
#include <QtGui/QWindow>

namespace Window {
namespace {

constexpr auto kPlayStatusLimit = 2;

[[nodiscard]] bool CanCheckSpecialEvent() {
	static const auto result = [] {
		const auto now = QDate::currentDate();
		return (now.month() == 12) || (now.month() == 1 && now.day() == 1);
	}();
	return result;
}

[[nodiscard]] bool CheckSpecialEvent() {
	const auto now = QDate::currentDate();
	return (now.month() == 12 && now.day() >= 24)
		|| (now.month() == 1 && now.day() == 1);
}

[[nodiscard]] rpl::producer<TextWithEntities> SetStatusLabel(
		not_null<Main::Session*> session) {
	const auto self = session->user();
	return rpl::combine(
		session->changes().peerFlagsValue(
			self,
			Data::PeerUpdate::Flag::EmojiStatus
		) | rpl::map([=] {
			return !!self->emojiStatusId();
		}) | rpl::distinct_until_changed(),
		rpl::single(
			MakuGram::Settings::instance().hideAddAccountButton()
		) | rpl::then(
			MakuGram::Settings::instance().hideAddAccountButtonChanges()
		)
	) | rpl::map([](bool has, bool hideAdd) {
		const auto makeLink = [](const QString &text) {
			return tr::link(text);
		};
		if (hideAdd) {
			return tr::lng_menu_add_account(makeLink);
		}
		return (has
			? tr::lng_menu_change_status
			: tr::lng_menu_set_status)(makeLink);
	}) | rpl::flatten_latest();
}

class FavoriteRowButton final : public Ui::RippleButton {
public:
	FavoriteRowButton(
		QWidget *parent,
		const style::RippleAnimation &st,
		int rowHeight)
	: Ui::RippleButton(parent, st)
	, _rowHeight(rowHeight) {
		resize(width(), _rowHeight);
	}

protected:
	int resizeGetHeight(int newWidth) override {
		return _rowHeight;
	}

private:
	int _rowHeight = 0;

};

} // namespace

class MainMenu::ToggleAccountsButton final : public Ui::AbstractButton {
public:
	ToggleAccountsButton(QWidget *parent, not_null<Main::Account*> current);

	[[nodiscard]] int rightSkip() const {
		return _rightSkip.current();
	}
	[[nodiscard]] rpl::producer<int> rightSkipValue() const {
		return _rightSkip.value();
	}

private:
	void paintEvent(QPaintEvent *e) override;
	void paintUnreadBadge(QPainter &p);

	void validateUnreadBadge();
	[[nodiscard]] QString computeUnreadBadge() const;

	const not_null<Main::Account*> _current;
	rpl::variable<int> _rightSkip = 0;
	Ui::Animations::Simple _toggledAnimation;
	bool _toggled = false;

	QString _unreadBadge;
	bool _unreadBadgeStale = false;

};

class MainMenu::ResetScaleButton final : public Ui::AbstractButton {
public:
	ResetScaleButton(QWidget *parent);

protected:
	void paintEvent(QPaintEvent *e) override;

	static constexpr auto kText = "100%";

};

MainMenu::ToggleAccountsButton::ToggleAccountsButton(
	QWidget *parent,
	not_null<Main::Account*> current)
: AbstractButton(parent)
, _current(current) {
	rpl::single(rpl::empty) | rpl::then(
		Core::App().unreadBadgeChanges()
	) | rpl::on_next([=] {
		_unreadBadgeStale = true;
		if (!_toggled) {
			validateUnreadBadge();
			update();
		}
	}, lifetime());

	auto &settings = Core::App().settings();
	if (Core::App().domain().accounts().size() < 2
		&& settings.mainMenuAccountsShown()) {
		settings.setMainMenuAccountsShown(false);
	}
	settings.mainMenuAccountsShownValue(
	) | rpl::filter([=](bool value) {
		return (_toggled != value);
	}) | rpl::on_next([=](bool value) {
		_toggled = value;
		_toggledAnimation.start(
			[=] { update(); },
			_toggled ? 0. : 1.,
			_toggled ? 1. : 0.,
			st::slideWrapDuration);
		validateUnreadBadge();
	}, lifetime());
	_toggledAnimation.stop();

	rpl::merge(
		Core::App().domain().accountsChanges() | rpl::to_empty,
		MakuGram::Settings::instance().hideAddAccountButtonChanges() | rpl::to_empty
	) | rpl::on_next([=] {
		update();
	}, lifetime());
}

void MainMenu::ToggleAccountsButton::paintEvent(QPaintEvent *e) {
	if (Core::App().domain().accounts().size() < 2
		&& MakuGram::Settings::instance().hideAddAccountButton()) {
		return;
	}
	auto p = QPainter(this);

	const auto path = Ui::ToggleUpDownArrowPath(
		0. + width() - st::mainMenuTogglePosition.x(),
		0. + height() - st::mainMenuTogglePosition.y(),
		st::mainMenuToggleSize,
		st::mainMenuToggleFourStrokes,
		_toggledAnimation.value(_toggled ? 1. : 0.));

	auto hq = PainterHighQualityEnabler(p);
	p.fillPath(path, st::windowSubTextFg);

	paintUnreadBadge(p);
}

void MainMenu::ToggleAccountsButton::paintUnreadBadge(QPainter &p) {
	const auto progress = 1. - _toggledAnimation.value(_toggled ? 1. : 0.);
	if (!progress) {
		return;
	}
	validateUnreadBadge();
	if (_unreadBadge.isEmpty()) {
		return;
	}

	auto st = Settings::Badge::Style();
	const auto right = width()
		- st::mainMenuTogglePosition.x()
		- st::mainMenuToggleSize * 3;
	const auto top = height()
		- st::mainMenuTogglePosition.y()
		- st::mainMenuBadgeSize / 2;
	p.setOpacity(progress);
	Ui::PaintUnreadBadge(p, _unreadBadge, right, top, st);
}

void MainMenu::ToggleAccountsButton::validateUnreadBadge() {
	const auto base = st::mainMenuTogglePosition.x()
		+ 2 * st::mainMenuToggleSize;
	if (_toggled) {
		_rightSkip = base;
		return;
	} else if (!_unreadBadgeStale) {
		return;
	}
	_unreadBadge = computeUnreadBadge();

	auto skip = base;
	if (!_unreadBadge.isEmpty()) {
		const auto st = Settings::Badge::Style();
		skip += 2 * st::mainMenuToggleSize
			+ Ui::CountUnreadBadgeSize(_unreadBadge, st).width();
	}
	_rightSkip = skip;
}

QString MainMenu::ToggleAccountsButton::computeUnreadBadge() const {
	const auto state = OtherAccountsUnreadStateCurrent(_current);
	return state.allMuted
		? QString()
		: (state.count > 0)
		? Lang::FormatCountToShort(state.count).string
		: QString();
}

MainMenu::ResetScaleButton::ResetScaleButton(QWidget *parent)
: AbstractButton(parent) {
	const auto margin = st::mainMenuCloudButton.height
		- st::mainMenuCloudSize;
	const auto textWidth = st::mainMenuResetScaleFont->width(kText);
	const auto innerWidth = st::mainMenuResetScaleLeft
		+ textWidth
		+ st::mainMenuResetScaleRight;
	const auto width = margin + innerWidth;
	resize(width, st::mainMenuCloudButton.height);
}

void MainMenu::ResetScaleButton::paintEvent(QPaintEvent *e) {
	auto p = QPainter(this);

	const auto innerHeight = st::mainMenuCloudSize;
	const auto radius = innerHeight / 2;
	const auto margin = st::mainMenuCloudButton.height
		- st::mainMenuCloudSize;
	const auto textWidth = st::mainMenuResetScaleFont->width(kText);
	const auto innerWidth = st::mainMenuResetScaleLeft
		+ textWidth
		+ st::mainMenuResetScaleRight;
	const auto left = margin / 2;
	const auto top = margin / 2;
	p.setPen(Qt::NoPen);
	p.setBrush(st::mainMenuCloudBg);
	p.drawRoundedRect(left, top, innerWidth, innerHeight, radius, radius);

	st::settingsIconInterfaceScale.paint(
		p,
		left + st::mainMenuResetScaleIconLeft,
		top + ((innerHeight - st::settingsIconInterfaceScale.height()) / 2),
		width(),
		st::mainMenuCloudFg->c);

	p.setFont(st::mainMenuResetScaleFont);
	p.setPen(st::mainMenuCloudFg);
	p.drawText(
		left + st::mainMenuResetScaleLeft,
		top + st::mainMenuResetScaleTop + st::mainMenuResetScaleFont->ascent,
		kText);
}

MainMenu::MainMenu(
	QWidget *parent,
	not_null<SessionController*> controller)
: LayerWidget(parent)
, _controller(controller)
, _userpicButton(
	this,
	_controller->session().user(),
	st::mainMenuUserpic)
, _toggleAccounts(this, &controller->session().account())
, _setEmojiStatus(this, SetStatusLabel(&controller->session()))
, _emojiStatusPanel(std::make_unique<Info::Profile::EmojiStatusPanel>())
, _badge(std::make_unique<Info::Profile::Badge>(
	this,
	st::settingsInfoPeerBadge,
	&controller->session(),
	Info::Profile::BadgeContentForPeer(controller->session().user()),
	_emojiStatusPanel.get(),
	[=] { return controller->isGifPausedAtLeastFor(GifPauseReason::Layer); },
	kPlayStatusLimit,
	Info::Profile::BadgeType::Premium))
, _scroll(this, st::defaultSolidScroll)
, _inner(_scroll->setOwnedWidget(
	object_ptr<Ui::VerticalLayout>(_scroll.data())))
, _topShadowSkip(_inner->add(
	object_ptr<Ui::FixedHeightWidget>(_inner.get(), st::lineWidth)))
, _accounts(_inner->add(object_ptr<Ui::SlideWrap<Ui::VerticalLayout>>(
	_inner.get(),
	object_ptr<Ui::VerticalLayout>(_inner.get()))))
, _shadow(_inner->add(object_ptr<Ui::SlideWrap<Ui::PlainShadow>>(
	_inner.get(),
	object_ptr<Ui::PlainShadow>(_inner.get()))))
, _menu(_inner->add(
	object_ptr<Ui::VerticalLayout>(_inner.get()),
	{ 0, st::mainMenuSkip, 0, 0 }))
, _footer(_inner->add(object_ptr<Ui::RpWidget>(_inner.get())))
, _telegram(
	Ui::CreateChild<Ui::FlatLabel>(_footer.get(), st::mainMenuTelegramLabel))
, _version(AddVersionLabel(_footer)) {
	setAttribute(Qt::WA_OpaquePaintEvent);

	setupUserpicButton();
	setupAccountsToggle();
	setupSetEmojiStatus();
	setupAccounts();
	setupArchive();
	setupMenu();

	const auto shadow = Ui::CreateChild<Ui::PlainShadow>(this);
	widthValue(
	) | rpl::on_next([=](int width) {
		const auto line = st::lineWidth;
		shadow->setGeometry(0, st::mainMenuCoverHeight - line, width, line);
	}, shadow->lifetime());

	_nightThemeSwitch.setCallback([this] {
		Expects(_nightThemeToggle != nullptr);

		const auto nightMode = Window::Theme::IsNightMode();
		if (_nightThemeToggle->toggled() != nightMode) {
			Window::Theme::ToggleNightMode();
			Window::Theme::KeepApplied();
		}
	});

	_footer->heightValue(
	) | rpl::on_next([=] {
		_telegram->moveToLeft(st::mainMenuFooterLeft, _footer->height() - st::mainMenuTelegramBottom - _telegram->height());
		_version->moveToLeft(st::mainMenuFooterLeft, _footer->height() - st::mainMenuVersionBottom - _version->height());
	}, _footer->lifetime());

	rpl::combine(
		heightValue(),
		_scroll->heightValue(),
		_accounts->heightValue(),
		_shadow->heightValue(),
		_menu->heightValue()
	) | rpl::on_next([=] {
		updateInnerControlsGeometry();
	}, _inner->lifetime());

	parentResized();

	_telegram->setMarkedText(tr::link(
		u"Telegram Desktop"_q,
		u"https://desktop.telegram.org"_q));
	_telegram->setLinksTrusted();
	// The canary version is too long for the "Version {version}" form.
	_version->setMarkedText(
		tr::link(
			Core::BuildIsCanary
				? currentVersionShortText()
				: tr::lng_settings_current_version(
					tr::now,
					lt_version,
					currentVersionShortText()),
			1) // Link 1.
		.append(QChar(' '))
		.append(QChar(8211))
		.append(QChar(' '))
		.append(tr::link(tr::lng_menu_about(tr::now), 2))); // Link 2.
	_version->setLink(
		1,
		std::make_shared<UrlClickHandler>(Core::App().changelogLink()));
	_version->setLink(
		2,
		std::make_shared<LambdaClickHandler>([=] {
			controller->show(Box(AboutBox));
		}));

	rpl::combine(
		_toggleAccounts->rightSkipValue(),
		rpl::single(rpl::empty) | rpl::then(_badge->updated())
	) | rpl::on_next([=] {
		moveBadge();
	}, lifetime());
	_badge->setPremiumClickCallback([=] {
		chooseEmojiStatus();
	});

	_controller->session().downloaderTaskFinished(
	) | rpl::on_next([=] {
		update();
	}, lifetime());

	initResetScaleButton();

	if (CanCheckSpecialEvent() && CheckSpecialEvent()) {
		const auto snowLifetime = lifetime().make_state<rpl::lifetime>();
		const auto rebuild = [=] {
			const auto snowRaw = Ui::CreateChild<Ui::RpWidget>(this);
			const auto snow = snowLifetime->make_state<Ui::Snowflakes>(
				[=](const QRect &r) { snowRaw->update(r); });
			snow->setBrush(QColor(230, 230, 230));
			_showFinished.value(
			) | rpl::on_next([=](bool shown) {
				snow->setPaused(!shown);
			}, snowRaw->lifetime());
			snowRaw->paintRequest(
			) | rpl::on_next([=](const QRect &r) {
				auto p = QPainter(snowRaw);
				p.fillRect(r, st::mainMenuBg);
				drawName(p);
				snow->paint(p, snowRaw->rect());
			}, snowRaw->lifetime());
			widthValue(
			) | rpl::on_next([=](int width) {
				snowRaw->setGeometry(0, 0, width, st::mainMenuCoverHeight);
			}, snowRaw->lifetime());
			snowRaw->show();
			snowRaw->lower();
			snowRaw->setAttribute(Qt::WA_TransparentForMouseEvents);
			snowLifetime->add([=] { base::unique_qptr{ snowRaw }; });
		};
		Window::Theme::IsNightModeValue(
		) | rpl::on_next([=](bool isNightMode) {
			snowLifetime->destroy();
			if (isNightMode) {
				rebuild();
			}
		}, lifetime());
	}

	setupSwipe();
}

MainMenu::~MainMenu() = default;

void MainMenu::moveBadge() {
	if (!_badge->widget()) {
		return;
	}
	const auto available = width()
		- st::mainMenuCoverNameLeft
		- _toggleAccounts->rightSkip()
		- _badge->widget()->width();
	const auto left = st::mainMenuCoverNameLeft
		+ std::min(_name.maxWidth() + st::semiboldFont->spacew, available);
	_badge->move(
		left,
		st::mainMenuCoverNameTop,
		st::mainMenuCoverNameTop + st::semiboldFont->height);
}

void MainMenu::setupArchive() {
	using namespace Settings;

	const auto controller = _controller;
	const auto folder = [=] {
		return controller->session().data().folderLoaded(Data::Folder::kId);
	};
	const auto showArchive = [=](Qt::KeyboardModifiers modifiers) {
		if (const auto f = folder()) {
			if (modifiers & Qt::ControlModifier) {
				controller->showInNewWindow(Window::SeparateId(
					Window::SeparateType::Archive,
					&controller->session()));
			} else {
				controller->openFolder(f);
			}
			controller->window().hideSettingsAndLayer();
			controller->removeLayerBlackout();
		}
	};
	const auto checkArchive = [=] {
		const auto f = folder();
		return f
			&& (!f->chatsList()->empty() || f->storiesCount() > 0)
			&& controller->session().settings().archiveInMainMenu()
			&& !MakuGram::Settings::instance().showArchiveButtonInTopBar();
	};

	const auto wrap = _menu->add(
		object_ptr<Ui::SlideWrap<Ui::VerticalLayout>>(
			_menu,
			object_ptr<Ui::VerticalLayout>(_menu)));
	const auto inner = wrap->entity();
	wrap->toggle(checkArchive(), anim::type::instant);

	const auto button = AddButtonWithIcon(
		inner,
		tr::lng_archived_name(),
		st::mainMenuButton,
		{ &st::menuIconArchiveOpen });
	inner->add(
		object_ptr<Ui::PlainShadow>(inner),
		{ 0, st::mainMenuSkip, 0, st::mainMenuSkip });
	button->setAcceptBoth(true);
	button->clicks(
	) | rpl::on_next([=](Qt::MouseButton which) {
		if (which == Qt::LeftButton) {
			showArchive(button->clickModifiers());
			return;
		} else if (which != Qt::RightButton) {
			return;
		}
		_contextMenu = base::make_unique_q<Ui::PopupMenu>(
			this,
			st::popupMenuExpandedSeparator);
		Window::FillDialogsEntryMenu(
			_controller,
			Dialogs::EntryState{
				.key = folder(),
				.section = Dialogs::EntryState::Section::ContextMenu,
			},
			Ui::Menu::CreateAddActionCallback(_contextMenu));
		_contextMenu->popup(QCursor::pos());
	}, button->lifetime());

	const auto now = folder();
	auto folderValue = now
		? (rpl::single(now) | rpl::type_erased)
		: controller->session().data().chatsListChanges(
		) | rpl::filter([](Data::Folder *folder) {
			return folder && (folder->id() == Data::Folder::kId);
		}) | rpl::take(1);

	using namespace Settings;
	Badge::AddUnread(button, rpl::single(rpl::empty) | rpl::then(std::move(
		folderValue
	) | rpl::map([=](not_null<Data::Folder*> folder) {
		return folder->owner().chatsList(folder)->unreadStateChanges();
	}) | rpl::flatten_latest() | rpl::to_empty) | rpl::map([=] {
		const auto loaded = folder();
		const auto state = loaded
			? loaded->chatListBadgesState()
			: Dialogs::BadgesState();
		return Badge::UnreadBadge{ state.unreadCounter, true };
	}));

	rpl::merge(
		controller->session().data().chatsListChanges(
		) | rpl::filter([](Data::Folder *folder) {
			return folder && (folder->id() == Data::Folder::kId);
		}) | rpl::to_empty,
		controller->session().data().stories().sourcesChanged(
			Data::StorySourcesList::Hidden
		),
		MakuGram::Settings::instance().showArchiveButtonInTopBarChanges(
		) | rpl::to_empty
	) | rpl::on_next([=] {
		const auto isArchiveVisible = checkArchive();
		wrap->toggle(isArchiveVisible, anim::type::normal);
		if (!isArchiveVisible) {
			_contextMenu = nullptr;
		}
		update();
	}, lifetime());
}

void MainMenu::setupUserpicButton() {
	_userpicButton->setClickedCallback([=] { toggleAccounts(); });
	_userpicButton->show();
}

void MainMenu::toggleAccounts() {
	if (Core::App().domain().accounts().size() < 2
		&& MakuGram::Settings::instance().hideAddAccountButton()) {
		return;
	}
	auto &settings = Core::App().settings();
	const auto shown = !settings.mainMenuAccountsShown();
	settings.setMainMenuAccountsShown(shown);
	Core::App().saveSettingsDelayed();
}

void MainMenu::setupAccounts() {
	const auto inner = _accounts->entity();

	inner->add(object_ptr<Ui::FixedHeightWidget>(inner, st::mainMenuSkip));
	auto events = Settings::SetupAccounts(inner, _controller, true);
	inner->add(object_ptr<Ui::FixedHeightWidget>(inner, st::mainMenuSkip));

	std::move(
		events.closeRequests
	) | rpl::on_next([=] {
		closeLayer();
	}, inner->lifetime());

	_accounts->toggleOn(rpl::combine(
		Core::App().settings().mainMenuAccountsShownValue(),
		rpl::single(rpl::empty) | rpl::then(
			Core::App().domain().accountsChanges()
		) | rpl::map([] {
			return Core::App().domain().accounts().size() >= 2;
		}),
		rpl::single(
			MakuGram::Settings::instance().hideAddAccountButton()
		) | rpl::then(
			MakuGram::Settings::instance().hideAddAccountButtonChanges()
		)
	) | rpl::map([](bool shown, bool multiple, bool hideAdd) {
		return shown && (multiple || !hideAdd);
	}) | rpl::distinct_until_changed());
	_accounts->finishAnimating();

	_shadow->setDuration(0)->toggleOn(_accounts->shownValue());
}

void MainMenu::setupAccountsToggle() {
	_toggleAccounts->show();
	_toggleAccounts->setAcceptBoth();
	_toggleAccounts->addClickHandler([=](Qt::MouseButton button) {
		if (button == Qt::LeftButton) {
			toggleAccounts();
		}
	});
}

void MainMenu::setupSetEmojiStatus() {
	_setEmojiStatus->overrideLinkClickHandler([=] {
		if (MakuGram::Settings::instance().hideAddAccountButton()) {
			const auto newWindow = (QGuiApplication::keyboardModifiers()
				& Qt::ControlModifier) != 0;
			Settings::AddAccountFromMenu(_controller, newWindow);
			return;
		}
		chooseEmojiStatus();
	});
}

void MainMenu::parentResized() {
	resize(st::mainMenuWidth, parentWidget()->height());
}

void MainMenu::showFinished() {
	_showFinished = true;
	updateInnerControlsGeometry();
	_scroll->updateBars();

	_controller->checkHighlightControl(
		u"main-menu/emoji-status"_q,
		_setEmojiStatus,
		Settings::SubsectionTitleHighlight());
	_controller->checkHighlightControl(
		u"main-menu/night-mode"_q,
		_nightThemeToggle);
}

void MainMenu::setupMenu() {
	using namespace Settings;

	const auto controller = _controller;
	const auto addAction = [&](
			rpl::producer<QString> text,
			IconDescriptor &&descriptor) {
		return AddButtonWithIcon(
			_menu,
			std::move(text),
			st::mainMenuButton,
			std::move(descriptor));
	};
	const auto addBadgedAction = [&](
			rpl::producer<QString> text,
			IconDescriptor &&descriptor,
			rpl::producer<bool> shown,
			QDate firstPublicReleaseDateWithBadge,
			int badgeExtraDays = 0) {
		const auto result = _menu->add(
			object_ptr<Ui::SlideWrap<Ui::SettingsButton>>(
				_menu,
				CreateButtonWithIcon(
					_menu,
					rpl::duplicate(text),
					st::mainMenuButton,
					std::move(descriptor))));
		Ui::NewBadge::AddAfterButtonText(
			result->entity(),
			std::move(text),
			st::mainMenuButton,
			firstPublicReleaseDateWithBadge,
			badgeExtraDays);
		result->toggleOn(std::move(shown));
		result->finishAnimating();
		return result->entity();
	};
	const auto addToggleableAction = [&](
			rpl::producer<QString> text,
			IconDescriptor &&descriptor,
			rpl::producer<bool> shown) {
		const auto wrap = _menu->add(
			object_ptr<Ui::SlideWrap<Ui::SettingsButton>>(
				_menu,
				CreateButtonWithIcon(
					_menu,
					std::move(text),
					st::mainMenuButton,
					std::move(descriptor))))->setDuration(0);
		wrap->toggleOn(std::move(shown));
		wrap->finishAnimating();
		return wrap->entity();
	};
	if (!_controller->session().supportMode()) {
		addToggleableAction(
			tr::lng_menu_my_profile(),
			{ &st::menuIconProfile },
			rpl::single(
				!MakuGram::Settings::instance().hideMyProfileButton()
			) | rpl::then(
				MakuGram::Settings::instance().hideMyProfileButtonChanges()
				| rpl::map([](bool hidden) { return !hidden; })
			)
		)->setClickedCallback([=] {
			controller->showSection(
				Info::Stories::MakeMyProfile(controller->session().user()));
		});

		addToggleableAction(
			tr::lng_proxy_settings(),
			{ &st::menuIconNetwork },
			rpl::single(
				MakuGram::Settings::instance().showProxyInMenu()
			) | rpl::then(
				MakuGram::Settings::instance().showProxyInMenuChanges()
			)
		)->setClickedCallback([=] {
			ProxiesBoxController::Show(controller);
		});

		SetupMenuBots(_menu, controller);

		const auto topDividerWrap = _menu->add(
			object_ptr<Ui::SlideWrap<Ui::PlainShadow>>(
				_menu,
				object_ptr<Ui::PlainShadow>(_menu),
				style::margins(0, st::mainMenuSkip, 0, st::mainMenuSkip)))->setDuration(0);
		topDividerWrap->toggleOn(rpl::combine(
			rpl::single(
				!MakuGram::Settings::instance().hideMyProfileButton()
			) | rpl::then(
				MakuGram::Settings::instance().hideMyProfileButtonChanges()
				| rpl::map([](bool hidden) { return !hidden; })
			),
			rpl::single(
				MakuGram::Settings::instance().showProxyInMenu()
			) | rpl::then(
				MakuGram::Settings::instance().showProxyInMenuChanges()
			)
		) | rpl::map([](bool showProfile, bool showProxy) {
			return showProfile || showProxy;
		}) | rpl::distinct_until_changed());
		topDividerWrap->finishAnimating();

		{
			const auto session = &controller->session();
			const auto accountUserId = session->userId().bare;
			const auto resolveFavPeer = [=](const QString &identifier) -> PeerData* {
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
			};

			const auto addFavoriteSection = [&](
					Fn<bool()> isEnabled,
					Fn<std::vector<MakuGram::FavoriteChannelEntry>()> getEntries,
					Fn<void(const QString &)> removeEntry,
					rpl::producer<bool> onChanged) {
				const auto favWrap = _menu->add(
					object_ptr<Ui::SlideWrap<Ui::VerticalLayout>>(
						_menu,
						object_ptr<Ui::VerticalLayout>(_menu)))->setDuration(st::slideWrapDuration);
				favWrap->hide(anim::type::instant);
				const auto favContainer = favWrap->entity();
				const auto weakFavWrap = QPointer<Ui::SlideWrap<Ui::VerticalLayout>>(favWrap);
				const auto weakFavContainer = QPointer<Ui::VerticalLayout>(favContainer);
				const auto weakMenu = QPointer<Ui::VerticalLayout>(_menu);
				const auto resolveAttempted = std::make_shared<QSet<QString>>();

				struct FavSectionState {
					QVector<quint64> renderedPeerIds;
					bool revealed = false;
					int pollAttempts = 0;
					base::Timer pollTimer;
				};
				const auto secState = favWrap->lifetime().make_state<FavSectionState>();

				const auto rebuildSection = std::make_shared<Fn<void(bool, bool)>>();
				*rebuildSection = [=](bool animated, bool forceRebuild) {
					const auto container = weakFavContainer.data();
					const auto wrap = weakFavWrap.data();
					if (!container || !wrap) {
						return;
					}
					const auto entries = getEntries();
					if (!isEnabled() || entries.empty()) {
						secState->pollTimer.cancel();
						secState->renderedPeerIds.clear();
						secState->revealed = false;
						container->clear();
						wrap->toggle(false, animated ? anim::type::normal : anim::type::instant);
						Ui::SendPendingMoveResizeEvents(wrap);
						return;
					}

					struct ResolvedFav {
						QString idText;
						not_null<PeerData*> peer;
					};
					std::vector<ResolvedFav> resolved;
					resolved.reserve(entries.size());
					bool hasUnresolved = false;

					for (const auto &entry : entries) {
						const auto idText = entry.identifier;
						auto cleanKey = idText.trimmed().toLower();
						const auto isPeerKey = cleanKey.startsWith(u"p:"_q);
						if (isPeerKey) {
							cleanKey = cleanKey.mid(2);
						} else if (cleanKey.startsWith('@')) {
							cleanKey.remove(0, 1);
						}
						bool ok = false;
						const auto isNumeric = isPeerKey || (cleanKey.toULongLong(&ok) > 0 && ok);
						if (const auto peer = resolveFavPeer(idText); peer && !peer->name().trimmed().isEmpty()) {
							resolved.push_back({ idText, peer });
						} else {
							hasUnresolved = true;
							if (!isNumeric && !cleanKey.isEmpty() && !resolveAttempted->contains(cleanKey)) {
								resolveAttempted->insert(cleanKey);
								session->api().request(MTPcontacts_ResolveUsername(
									MTP_flags(0),
									MTP_string(cleanKey),
									MTP_string(QString())
								)).done([=](const MTPcontacts_ResolvedPeer &result) {
									result.match([&](const MTPDcontacts_resolvedPeer &data) {
										session->data().processUsers(data.vusers());
										session->data().processChats(data.vchats());
									});
									if (weakFavWrap.data()) {
										(*rebuildSection)(true, false);
									}
								}).send();
							}
						}
					}

					if (hasUnresolved && secState->pollAttempts < 30) {
						if (!secState->pollTimer.isActive()) {
							secState->pollTimer.callOnce(250);
						}
					} else {
						secState->pollTimer.cancel();
					}

					if (resolved.empty()) {
						if (secState->revealed) {
							secState->renderedPeerIds.clear();
							secState->revealed = false;
							container->clear();
							wrap->toggle(false, animated ? anim::type::normal : anim::type::instant);
							Ui::SendPendingMoveResizeEvents(wrap);
						}
						return;
					}

					if (hasUnresolved && !secState->revealed && !session->data().chatsListLoaded() && secState->pollAttempts < 8) {
						for (const auto &item : resolved) {
							item.peer->loadUserpic();
						}
						return;
					}

					QVector<quint64> newIds;
					newIds.reserve(int(resolved.size()));
					for (const auto &item : resolved) {
						newIds.push_back(item.peer->id.value);
					}
					if (!forceRebuild && secState->revealed && newIds == secState->renderedPeerIds) {
						return;
					}
					secState->renderedPeerIds = newIds;

					container->clear();

					struct FavRowState {
						Ui::PeerUserpicView userpic;
					};

					const auto rowHeight = st::mainMenuButton.padding.top()
						+ st::mainMenuButton.style.font->height
						+ st::mainMenuButton.padding.bottom();

					for (const auto &item : resolved) {
						const auto idText = item.idText;
						const auto peer = item.peer;

						const auto btn = container->add(
							object_ptr<FavoriteRowButton>(
								container,
								st::mainMenuButton.ripple,
								rowHeight));
						const auto st = btn->lifetime().make_state<FavRowState>();
						st->userpic = peer->createUserpicView();

						btn->paintRequest() | rpl::on_next([=] {
							auto p = QPainter(btn);
							auto hq = PainterHighQualityEnabler(p);
							const auto over = btn->isOver() || btn->isDown();
							p.fillRect(btn->rect(), over ? st::mainMenuButton.textBgOver : st::mainMenuButton.textBg);
							btn->paintRipple(p, 0, 0);

							constexpr auto kAvatarSize = 26;
							const auto avatarLeft = st::mainMenuButton.iconLeft - 1;
							const auto avatarTop = (btn->height() - kAvatarSize) / 2;
							peer->paintUserpic(p, st->userpic, avatarLeft, avatarTop, kAvatarSize);

							const auto textLeft = st::mainMenuButton.padding.left();
							const auto textWidth = std::max(40, btn->width() - textLeft - st::mainMenuButton.padding.right());
							const auto title = peer->name();
							const auto &font = st::mainMenuButton.style.font;
							const auto textTop = (btn->height() - font->height) / 2 + font->ascent;
							p.setPen(over ? st::mainMenuButton.textFgOver : st::mainMenuButton.textFg);
							p.setFont(font);
							p.drawText(textLeft, textTop, font->elided(title, textWidth));
						}, btn->lifetime());

						const auto openFavPeer = [=](not_null<PeerData*> targetPeer, bool inNewWindow) {
							if (inNewWindow) {
								Ui::PreventDelayedActivation();
								controller->window().hideSettingsAndLayer();
								const auto history = targetPeer->owner().history(targetPeer);
								if (const auto channel = targetPeer->asChannel(); channel && channel->isCommunity()) {
									controller->showInNewWindow(Window::SeparateId(
										Window::SeparateType::Community,
										history));
								} else {
									const auto forum = targetPeer->isForum() && !targetPeer->useSubsectionTabs();
									controller->showInNewWindow(Window::SeparateId(
										forum ? Window::SeparateType::Forum : Window::SeparateType::Chat,
										history));
								}
								controller->removeLayerBlackout();
							} else {
								controller->window().hideSettingsAndLayer();
								controller->showPeerHistory(targetPeer);
							}
						};

						btn->setClickedCallback([=] {
							const auto inNewWindow = (btn->clickModifiers() & Qt::ControlModifier) != 0;
							openFavPeer(peer, inNewWindow);
						});
						Ui::SetupButtonContextMenu(btn, &st::popupMenuWithIcons, [=](
								not_null<Ui::PopupMenu*> menu) {
							menu->addAction(
								tr::lng_context_new_window(tr::now),
								[=] {
									openFavPeer(peer, true);
								},
								&st::menuIconNewWindow);
							menu->addAction(
								MakuGram::Tr::Get(
									QString::fromUtf8("Удалить из меню"),
									u"Remove from menu"_q),
								[=] {
									crl::on_main(this, [=] {
										removeEntry(idText);
									});
								},
								&st::menuIconDelete);
						});
					}

					container->add(
						object_ptr<Ui::PlainShadow>(container),
						{ 0, st::mainMenuSkip, 0, st::mainMenuSkip });

					const auto targetW = (container->width() > 0)
						? container->width()
						: (weakMenu && weakMenu->width() > 0
							? weakMenu->width()
							: st::mainMenuWidth);
					container->resizeToWidth(targetW);
					Ui::SendPendingMoveResizeEvents(container);
					const auto wasRevealed = secState->revealed;
					secState->revealed = true;
					wrap->toggle(
						true,
						(animated && !wasRevealed) ? anim::type::normal : anim::type::instant);
					Ui::SendPendingMoveResizeEvents(wrap);
				};

				secState->pollTimer.setCallback([=] {
					++secState->pollAttempts;
					(*rebuildSection)(true, false);
				});

				(*rebuildSection)(false, true);

				std::move(onChanged) | rpl::on_next([=] {
					secState->pollAttempts = 0;
					(*rebuildSection)(true, true);
				}, favWrap->lifetime());

				session->data().chatsListLoadedEvents() | rpl::on_next([=] {
					(*rebuildSection)(true, false);
				}, favWrap->lifetime());

				session->data().chatsListChanges() | rpl::on_next([=] {
					if (!secState->revealed || secState->pollTimer.isActive()) {
						(*rebuildSection)(true, false);
					}
				}, favWrap->lifetime());

				session->downloaderTaskFinished() | rpl::on_next([=] {
					if (const auto c = weakFavContainer.data()) {
						for (const auto child : c->children()) {
							if (const auto w = qobject_cast<QWidget*>(child)) {
								w->update();
							}
						}
					}
				}, favWrap->lifetime());

				session->changes().peerUpdates(
					Data::PeerUpdate::Flag::Name
						| Data::PeerUpdate::Flag::Photo
						| Data::PeerUpdate::Flag::Username
				) | rpl::on_next([=] {
					if (!secState->revealed || secState->pollTimer.isActive()) {
						(*rebuildSection)(true, false);
					}
					if (const auto c = weakFavContainer.data()) {
						for (const auto child : c->children()) {
							if (const auto w = qobject_cast<QWidget*>(child)) {
								w->update();
							}
						}
					}
				}, favWrap->lifetime());
			};

			addFavoriteSection(
				[] { return MakuGram::Settings::instance().showFavoriteChatsInMenu(); },
				[=] { return MakuGram::Settings::instance().favoriteChatsEntries(accountUserId); },
				[=](const QString &id) { MakuGram::Settings::instance().removeFavoriteChat(accountUserId, id); },
				rpl::merge(
					MakuGram::Settings::instance().showFavoriteChatsInMenuChanges(),
					MakuGram::Settings::instance().favoriteChatsChanges()));

			addFavoriteSection(
				[] { return MakuGram::Settings::instance().showFavoriteChannelsInMenu(); },
				[=] { return MakuGram::Settings::instance().favoriteChannelsEntries(accountUserId); },
				[=](const QString &id) { MakuGram::Settings::instance().removeFavoriteChannel(accountUserId, id); },
				rpl::merge(
					MakuGram::Settings::instance().showFavoriteChannelsInMenuChanges(),
					MakuGram::Settings::instance().favoriteChannelsChanges()));

			const auto modesWrap = _menu->add(
				object_ptr<Ui::SlideWrap<Ui::VerticalLayout>>(
					_menu,
					object_ptr<Ui::VerticalLayout>(_menu)))->setDuration(0);
			const auto modesContainer = modesWrap->entity();

			const auto ghostBtnWrap = modesContainer->add(
				object_ptr<Ui::SlideWrap<Ui::SettingsButton>>(
					modesContainer,
					CreateButtonWithIcon(
						modesContainer,
						MakuGram::Tr::Value(
							QString::fromUtf8("Режим невидимки"),
							u"Ghost Mode"_q),
						st::mainMenuButton,
						{ &st::menuIconStealth })))->setDuration(0);
			ghostBtnWrap->toggleOn(
				rpl::single(MakuGram::Settings::instance().showGhostModeInMenu())
				| rpl::then(MakuGram::Settings::instance().showGhostModeInMenuChanges())
				| rpl::distinct_until_changed());
			ghostBtnWrap->finishAnimating();
			auto ghostStateChanges = rpl::single(
				MakuGram::Settings::instance().isAllGhostModeEnabled()
			) | rpl::then(
				rpl::merge(
					MakuGram::Settings::instance().ghostModeChanges(),
					MakuGram::Settings::instance().ghostHideOnlineChanges(),
					MakuGram::Settings::instance().ghostMarkReadChanges(),
					MakuGram::Settings::instance().ghostHideStoriesViewChanges(),
					MakuGram::Settings::instance().hideTypingStatusChanges()
				) | rpl::map([=] {
					return MakuGram::Settings::instance().isAllGhostModeEnabled();
				})
			) | rpl::distinct_until_changed();
			ghostBtnWrap->entity()->toggleOn(std::move(ghostStateChanges));
			ghostBtnWrap->entity()->toggledChanges(
			) | rpl::filter([=](bool checked) {
				return checked != MakuGram::Settings::instance().isAllGhostModeEnabled();
			}) | rpl::on_next([=](bool checked) {
				MakuGram::Settings::instance().setAllGhostMode(checked);
			}, ghostBtnWrap->lifetime());

			const auto streamerBtnWrap = modesContainer->add(
				object_ptr<Ui::SlideWrap<Ui::SettingsButton>>(
					modesContainer,
					CreateButtonWithIcon(
						modesContainer,
						MakuGram::Tr::Value(
							QString::fromUtf8("Режим стримера"),
							u"Streamer Mode"_q),
						st::mainMenuButton,
						{ &st::menuIconPermissions })))->setDuration(0);
			streamerBtnWrap->toggleOn(
				rpl::single(MakuGram::Settings::instance().showStreamerModeInMenu())
				| rpl::then(MakuGram::Settings::instance().showStreamerModeInMenuChanges())
				| rpl::distinct_until_changed());
			streamerBtnWrap->finishAnimating();
			streamerBtnWrap->entity()->toggleOn(
				rpl::single(MakuGram::Settings::instance().streamerMode())
				| rpl::then(MakuGram::Settings::instance().streamerModeChanges())
				| rpl::distinct_until_changed());
			streamerBtnWrap->entity()->toggledChanges(
			) | rpl::filter([=](bool checked) {
				return checked != MakuGram::Settings::instance().streamerMode();
			}) | rpl::on_next([=](bool checked) {
				MakuGram::Settings::instance().setStreamerMode(checked);
			}, streamerBtnWrap->lifetime());

			modesContainer->add(
				object_ptr<Ui::PlainShadow>(modesContainer),
				style::margins(0, st::mainMenuSkip, 0, st::mainMenuSkip));

			modesWrap->toggleOn(rpl::combine(
				rpl::single(MakuGram::Settings::instance().showGhostModeInMenu())
				| rpl::then(MakuGram::Settings::instance().showGhostModeInMenuChanges()),
				rpl::single(MakuGram::Settings::instance().showStreamerModeInMenu())
				| rpl::then(MakuGram::Settings::instance().showStreamerModeInMenuChanges())
			) | rpl::map([](bool g, bool s) {
				return g || s;
			}) | rpl::distinct_until_changed());
			modesWrap->finishAnimating();
		}

		AddMyChannelsBox(addToggleableAction(
			tr::lng_create_group_title(),
			{ &st::menuIconGroups },
			rpl::single(
				!MakuGram::Settings::instance().hideCreateGroupButton()
			) | rpl::then(
				MakuGram::Settings::instance().hideCreateGroupButtonChanges()
				| rpl::map([](bool hidden) { return !hidden; })
			)
		), controller, true)->addClickHandler([=](Qt::MouseButton which) {
			if (which == Qt::LeftButton) {
				controller->showNewGroup();
			}
		});

		AddMyChannelsBox(addToggleableAction(
			tr::lng_create_channel_title(),
			{ &st::menuIconChannel },
			rpl::single(
				!MakuGram::Settings::instance().hideCreateChannelButton()
			) | rpl::then(
				MakuGram::Settings::instance().hideCreateChannelButtonChanges()
				| rpl::map([](bool hidden) { return !hidden; })
			)
		), controller, false)->addClickHandler([=](Qt::MouseButton which) {
			if (which == Qt::LeftButton) {
				controller->showNewChannel();
			}
		});

		addToggleableAction(
			tr::lng_menu_contacts(),
			{ &st::menuIconUserShow },
			rpl::single(
				!MakuGram::Settings::instance().hideContactsButton()
			) | rpl::then(
				MakuGram::Settings::instance().hideContactsButtonChanges()
				| rpl::map([](bool hidden) { return !hidden; })
			)
		)->setClickedCallback([=] {
			controller->show(PrepareContactsBox(controller));
		});
		addToggleableAction(
			tr::lng_menu_calls(),
			{ &st::menuIconPhone },
			rpl::single(
				!MakuGram::Settings::instance().hideCallsButton()
			) | rpl::then(
				MakuGram::Settings::instance().hideCallsButtonChanges()
				| rpl::map([](bool hidden) { return !hidden; })
			)
		)->setClickedCallback([=] {
			::Calls::ShowCallsBox(controller);
		});
		addToggleableAction(
			MakuGram::Tr::Value(
				QString::fromUtf8("Недавно прочитанные"),
				u"Recently Read"_q),
			{ &st::menuIconArticle },
			rpl::single(
				MakuGram::Settings::instance().recentReadPostsEnabled()
			) | rpl::then(
				MakuGram::Settings::instance().recentReadPostsEnabledChanges()
			)
		)->setClickedCallback([=] {
			controller->window().hideSettingsAndLayer();
			MakuGram::RecentPosts::OpenRecentReadPostsSection(controller);
		});
		addToggleableAction(
			tr::lng_saved_messages(),
			{ &st::menuIconSavedMessages },
			rpl::single(
				!MakuGram::ChatGrid::HideSavedMessagesButton()
			) | rpl::then(
				MakuGram::ChatGrid::HideSavedMessagesButtonChanges()
				| rpl::map([](bool hidden) { return !hidden; })
			)
		)->setClickedCallback([=] {
			controller->showPeerHistory(controller->session().user());
		});
		const auto session = &controller->session();
		addBadgedAction(
			tr::lng_wallet_menu(),
			{ &st::walletMenuIcon },
			rpl::combine(
				session->appConfig().value() | rpl::map([=] {
					return session->appConfig().walletAvailable();
				}),
				rpl::single(
					MakuGram::Settings::instance().hideWalletButton()
				) | rpl::then(
					MakuGram::Settings::instance().hideWalletButtonChanges()
				)
			) | rpl::map([](bool available, bool hidden) {
				return available && !hidden;
			}) | rpl::distinct_until_changed(),
			QDate(2026, 10, 9),
			14
		)->setClickedCallback([=] {
			controller->window().hideSettingsAndLayer();
			Wallet::ShowWallet(session);
		});
		const auto showNews = [=](Qt::KeyboardModifiers modifiers) {
			controller->window().hideSettingsAndLayer();
			if (!(modifiers & Qt::ControlModifier)) {
				controller->openNews();
			} else if (Api::NewsAvailable(session)) {
				controller->showInNewWindow(Window::SeparateId(
					Window::SeparateType::News,
					session));
			}
			controller->removeLayerBlackout();
		};
		const auto news = addBadgedAction(
			tr::lng_menu_news(),
			{ &st::menuIconNews },
			Api::NewsAvailableValue(session),
			QDate(2026, 12, 3));
		news->setClickedCallback([=] {
			showNews(news->clickModifiers());
		});
		Ui::SetupButtonContextMenu(news, &st::popupMenuWithIcons, [=](
				not_null<Ui::PopupMenu*> menu) {
			menu->addAction(
				tr::lng_context_new_window(tr::now),
				[=] {
					Ui::PreventDelayedActivation();
					showNews(Qt::ControlModifier);
				},
				&st::menuIconNewWindow);
		});
	} else {
		addAction(
			tr::lng_profile_add_contact(),
			{ &st::menuIconProfile }
		)->setClickedCallback([=] {
			controller->showAddContact();
		});
		addAction(
			rpl::single(u"Fix chats order"_q),
			{ &st::menuIconPin }
		)->toggleOn(rpl::single(
			_controller->session().settings().supportFixChatsOrder()
		))->toggledChanges(
		) | rpl::on_next([=](bool fix) {
			_controller->session().settings().setSupportFixChatsOrder(fix);
			_controller->session().saveSettings();
		}, _menu->lifetime());
		addAction(
			rpl::single(u"Reload templates"_q),
			{ &st::menuIconRestore }
		)->setClickedCallback([=] {
			_controller->session().supportTemplates().reload();
		});
	}
	addAction(
		tr::lng_menu_settings(),
		{ &st::menuIconSettings }
	)->setClickedCallback([=] {
		controller->showSettings();
	});

	addToggleableAction(
		MakuGram::Tr::Value(
			QString::fromUtf8("Функции MakuGram"),
			u"MakuGram Features"_q),
		{ &st::menuIconManage },
		rpl::single(
			MakuGram::Settings::instance().showMakuGramInMenu()
		) | rpl::then(
			MakuGram::Settings::instance().showMakuGramInMenuChanges()
		)
	)->setClickedCallback([=] {
		controller->showSettings(Settings::MakuGramId());
	});

	_nightThemeToggle = addToggleableAction(
		tr::lng_menu_night_mode(),
		{ &st::menuIconNightMode },
		rpl::single(
			!MakuGram::Settings::instance().hideNightModeButton()
		) | rpl::then(
			MakuGram::Settings::instance().hideNightModeButtonChanges()
			| rpl::map([](bool hidden) { return !hidden; })
		)
	)->toggleOn(_nightThemeSwitches.events_starting_with(
		Window::Theme::IsNightMode()
	));
	_nightThemeToggle->toggledChanges(
	) | rpl::filter([=](bool night) {
		return (night != Window::Theme::IsNightMode());
	}) | rpl::on_next([=](bool night) {
		if (Window::Theme::Background()->editingTheme()) {
			_nightThemeSwitches.fire(!night);
			controller->show(Ui::MakeInformBox(
				tr::lng_theme_editor_cant_change_theme()));
			return;
		}
		const auto weak = base::make_weak(this);
		const auto toggle = [=] {
			if (!weak) {
				Window::Theme::ToggleNightMode();
				Window::Theme::KeepApplied();
			} else {
				_nightThemeSwitch.callOnce(st::mainMenu.itemToggle.duration);
			}
		};
		Window::Theme::ToggleNightModeWithConfirmation(
			&_controller->window(),
			toggle);
	}, _nightThemeToggle->lifetime());

	Core::App().settings().systemDarkModeValue(
	) | rpl::on_next([=](std::optional<bool> darkMode) {
		const auto darkModeEnabled
			= Core::App().settings().systemDarkModeEnabled();
		if (darkModeEnabled && darkMode.has_value()) {
			_nightThemeSwitches.fire_copy(*darkMode);
		}
	}, _nightThemeToggle->lifetime());
}

void MainMenu::resizeEvent(QResizeEvent *e) {
	_inner->resizeToWidth(width());
	updateControlsGeometry();
}

void MainMenu::updateControlsGeometry() {
	_userpicButton->moveToLeft(
		st::mainMenuUserpicLeft,
		st::mainMenuUserpicTop);
	if (_resetScaleButton) {
		_resetScaleButton->moveToRight(0, 0);
	}
	_setEmojiStatus->moveToLeft(
		st::mainMenuCoverStatusLeft,
		st::mainMenuCoverStatusTop,
		width());
	_toggleAccounts->setGeometry(
		0,
		st::mainMenuCoverNameTop,
		width(),
		st::mainMenuCoverHeight - st::mainMenuCoverNameTop);
	// Allow cover shadow over the scrolled content.
	const auto top = st::mainMenuCoverHeight - st::lineWidth;
	_scroll->setGeometry(0, top, width(), height() - top);
	updateInnerControlsGeometry();
}

void MainMenu::updateInnerControlsGeometry() {
	const auto contentHeight = _accounts->height()
		+ _shadow->height()
		+ st::mainMenuSkip
		+ _menu->height();
	const auto scrollHeight = (_scroll->height() > 0)
		? _scroll->height()
		: (height() - st::mainMenuCoverHeight + st::lineWidth);
	const auto available = scrollHeight - st::lineWidth - contentHeight;
	const auto footerHeight = std::max(
		available,
		st::mainMenuFooterHeightMin);
	if (_footer->height() != footerHeight) {
		_footer->resize(_footer->width(), footerHeight);
		Ui::SendPendingMoveResizeEvents(_footer);
	}
	const auto expectedInnerHeight = st::lineWidth + contentHeight + footerHeight;
	if (_inner->width() > 0 && _inner->height() != expectedInnerHeight) {
		_inner->resize(_inner->width(), expectedInnerHeight);
	}
}

void MainMenu::chooseEmojiStatus() {
	if (_controller->showFrozenError()) {
		return;
	} else if (const auto widget = _badge->widget()) {
		setupEmojiStatusDismiss();
		_emojiStatusPanel->show(_controller, widget, _badge->sizeTag());
	} else {
		ShowPremiumPreviewBox(_controller, PremiumFeature::EmojiStatus);
	}
}

void MainMenu::setupEmojiStatusDismiss() {
	if (_emojiStatusDismissSetup) {
		return;
	}
	_emojiStatusDismissSetup = true;

	base::install_event_filter(this, parentWidget(), [=](
			not_null<QEvent*> e) {
		if (e->type() != QEvent::MouseButtonPress
			|| !_emojiStatusPanel->shown()) {
			return base::EventFilterResult::Continue;
		}
		_emojiStatusPanel->hideAnimated();
		return base::EventFilterResult::Cancel;
	});
}

bool MainMenu::eventHook(QEvent *event) {
	const auto type = event->type();
	if (type == QEvent::TouchBegin
		|| type == QEvent::TouchUpdate
		|| type == QEvent::TouchEnd
		|| type == QEvent::TouchCancel) {
		QGuiApplication::sendEvent(_inner, event);
	}
	return RpWidget::eventHook(event);
}

void MainMenu::hideEvent(QHideEvent *e) {
	_emojiStatusPanel->hideFast();
}

void MainMenu::paintEvent(QPaintEvent *e) {
	auto p = QPainter(this);
	const auto clip = e->rect();
	const auto cover = QRect(0, 0, width(), st::mainMenuCoverHeight);

	p.fillRect(clip, st::mainMenuBg);
	if (cover.intersects(clip)) {
		drawName(p);
	}
}

void MainMenu::drawName(QPainter &p) {
	const auto widthText = width()
		- st::mainMenuCoverNameLeft
		- _toggleAccounts->rightSkip();

	const auto user = _controller->session().user();
	if (_nameVersion < user->nameVersion()) {
		_nameVersion = user->nameVersion();
		_name.setText(
			st::semiboldTextStyle,
			user->name(),
			Ui::NameTextOptions());
		moveBadge();
	}
	p.setFont(st::semiboldFont);
	p.setPen(st::windowBoldFg);
	_name.drawLeftElided(
		p,
		st::mainMenuCoverNameLeft,
		st::mainMenuCoverNameTop,
		(widthText
			- (_badge->widget()
				? (st::semiboldFont->spacew + _badge->widget()->width())
				: 0)),
		width());
}

void MainMenu::initResetScaleButton() {
	_controller->widget()->screenValue(
	) | rpl::map([](not_null<QScreen*> screen) {
		return rpl::single(
			screen->availableGeometry()
		) | rpl::then(
			base::qt_signal_producer(
				screen.get(),
				&QScreen::availableGeometryChanged
			)
		);
	}) | rpl::flatten_latest(
	) | rpl::map([](QRect available) {
		return (available.width() >= st::windowMinWidth)
			&& (available.height() >= st::windowMinHeight);
	}) | rpl::distinct_until_changed(
	) | rpl::on_next([=](bool good) {
		if (good) {
			_resetScaleButton.destroy();
		} else {
			_resetScaleButton.create(this);
			_resetScaleButton->addClickHandler([] {
				cSetConfigScale(style::kScaleDefault);
				Local::writeSettings();
				Core::Restart();
			});
			_resetScaleButton->show();
			updateControlsGeometry();
		}
	}, lifetime());
}

OthersUnreadState OtherAccountsUnreadStateCurrent(
		not_null<Main::Account*> current) {
	const auto &domain = Core::App().domain();
	auto counter = 0;
	auto allMuted = true;
	for (const auto &[index, account] : domain.accounts()) {
		if (account.get() == current) {
			continue;
		} else if (const auto session = account->maybeSession()) {
			counter += session->data().unreadWithMentionsBadge();
			if (!session->data().unreadWithMentionsBadgeMuted()) {
				allMuted = false;
			}
		}
	}
	return {
		.count = counter,
		.allMuted = allMuted,
	};
}

rpl::producer<OthersUnreadState> OtherAccountsUnreadState(
		not_null<Main::Account*> current) {
	return rpl::single(rpl::empty) | rpl::then(
		Core::App().unreadBadgeChanges()
	) | rpl::map([=] {
		return OtherAccountsUnreadStateCurrent(current);
	});
}

base::EventFilterResult MainMenu::redirectToInnerChecked(not_null<QEvent*> e) {
	if (_insideEventRedirect) {
		return base::EventFilterResult::Continue;
	}
	const auto weak = base::make_weak(this);
	_insideEventRedirect = true;
	QGuiApplication::sendEvent(_inner, e);
	if (weak) {
		_insideEventRedirect = false;
	}
	return base::EventFilterResult::Cancel;
}

void MainMenu::setupSwipe() {
	const auto outer = _controller->widget()->body();
	base::install_event_filter(this, outer, [=](not_null<QEvent*> e) {
		const auto type = e->type();
		if (type == QEvent::TouchBegin
			|| type == QEvent::TouchUpdate
			|| type == QEvent::TouchEnd
			|| type == QEvent::TouchCancel) {
			return redirectToInnerChecked(e);
		} else if (type == QEvent::Wheel) {
			const auto w = static_cast<QWheelEvent*>(e.get());
			const auto d = Ui::ScrollDeltaF(w);
			if (std::abs(d.x()) > std::abs(d.y())) {
				return redirectToInnerChecked(e);
			}
		}
		return base::EventFilterResult::Continue;
	});
	const auto handles = outer->testAttribute(Qt::WA_AcceptTouchEvents);
	if (!handles) {
		outer->setAttribute(Qt::WA_AcceptTouchEvents);
		lifetime().add([=] {
			outer->setAttribute(Qt::WA_AcceptTouchEvents, false);
		});
	}

	auto update = [=](Ui::Controls::SwipeContextData data) {
		if (data.translation < 0) {
			if (!_swipeBackData.callback) {
				_swipeBackData = Ui::Controls::SetupSwipeBack(
					this,
					[=]() -> std::pair<QColor, QColor> {
						return {
							st::historyForwardChooseBg->c,
							st::historyForwardChooseFg->c,
						};
					});
			}
			_swipeBackData.callback(data);
			return;
		} else if (_swipeBackData.lifetime) {
			_swipeBackData = {};
		}
	};

	auto init = [=](Ui::Controls::SwipeHandlerInitData data) {
		if (data.direction != Qt::LeftToRight) {
			return Ui::Controls::SwipeHandlerFinishData();
		}
		if (_emojiStatusPanel && _emojiStatusPanel->hasFocus()) {
			return Ui::Controls::SwipeHandlerFinishData();
		}
		return Ui::Controls::DefaultSwipeBackHandlerFinishData([=] {
			closeLayer();
		});
	};

	Ui::Controls::SetupSwipeHandler({
		.widget = _inner,
		.scroll = _scroll.data(),
		.update = std::move(update),
		.init = std::move(init),
	});
}

} // namespace Window
