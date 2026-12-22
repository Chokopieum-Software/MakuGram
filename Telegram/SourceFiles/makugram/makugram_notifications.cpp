#include "makugram/makugram_notifications.h"

#include "core/application.h"
#include "core/core_settings.h"
#include "window/notifications_manager.h"

#include <QtCore/QCoreApplication>
#include <QtCore/QDateTime>
#include <QtCore/QPointer>
#include <QtCore/QSettings>
#include <QtCore/QTimer>

#include <algorithm>

namespace MakuGram::Notifications {
namespace {

constexpr auto kMuteDurationSeconds = qint64(30 * 60);

struct State {
	bool loaded = false;
	bool mute30mButton = false;
	bool copyButton = false;
	bool hideReplyButton = false;
	bool restoring = false;
	QPointer<QTimer> unmuteTimer;
};

State &GetState() {
	static State state;
	return state;
}

void EnsureLoaded() {
	auto &st = GetState();
	if (st.loaded) {
		return;
	}
	st.loaded = true;
	QSettings s(u"MakuGram"_q, u"MakuGram"_q);
	st.mute30mButton = s.value(u"notifyMute30mButton"_q, false).toBool();
	st.copyButton = s.value(u"notifyCopyButton"_q, false).toBool();
	st.hideReplyButton = s.value(u"notifyHideReplyButton"_q, false).toBool();
}

void CancelTimer() {
	auto &st = GetState();
	if (st.unmuteTimer) {
		st.unmuteTimer->stop();
	}
}

void RestoreGlobalNotifications() {
	if (!Core::IsAppLaunched()) {
		return;
	}
	QSettings qs(u"MakuGram"_q, u"MakuGram"_q);
	const auto until = qs.value(u"globalMuteUntil"_q, 0).toLongLong();
	if (until <= 0) {
		return;
	}
	const auto prevDesktop = qs.value(u"globalMutePrevDesktop"_q, true).toBool();
	const auto prevSound = qs.value(u"globalMutePrevSound"_q, true).toBool();
	const auto prevFlash = qs.value(u"globalMutePrevFlash"_q, true).toBool();
	qs.setValue(u"globalMuteUntil"_q, 0);

	auto &st = GetState();
	st.restoring = true;
	auto &settings = Core::App().settings();
	bool desktopChanged = false;
	bool soundChanged = false;
	bool flashChanged = false;
	if (prevDesktop && !settings.desktopNotify()) {
		settings.setDesktopNotify(true);
		desktopChanged = true;
	}
	if (prevSound && !settings.soundNotify()) {
		settings.setSoundNotify(true);
		soundChanged = true;
	}
	if (prevFlash && !settings.flashBounceNotify()) {
		settings.setFlashBounceNotify(true);
		flashChanged = true;
	}
	if (desktopChanged || soundChanged || flashChanged) {
		Core::App().saveSettingsDelayed();
		using Change = Window::Notifications::ChangeType;
		auto &notifications = Core::App().notifications();
		if (desktopChanged) {
			notifications.notifySettingsChanged(Change::DesktopEnabled);
		}
		if (soundChanged) {
			notifications.notifySettingsChanged(Change::SoundEnabled);
		}
		if (flashChanged) {
			notifications.notifySettingsChanged(Change::FlashBounceEnabled);
		}
	}
	st.restoring = false;
}

void ScheduleUnmuteInMs(qint64 delayMs) {
	auto &st = GetState();
	if (!st.unmuteTimer) {
		const auto timer = new QTimer(QCoreApplication::instance());
		timer->setSingleShot(true);
		QObject::connect(timer, &QTimer::timeout, [] {
			RestoreGlobalNotifications();
		});
		st.unmuteTimer = timer;
	}
	const auto clamped = int(std::clamp<qint64>(delayMs, 100, qint64(24 * 3600 * 1000)));
	st.unmuteTimer->start(clamped);
}

}

bool Mute30mButtonEnabled() {
	EnsureLoaded();
	return GetState().mute30mButton;
}

void SetMute30mButtonEnabled(bool enabled) {
	EnsureLoaded();
	auto &st = GetState();
	if (st.mute30mButton != enabled) {
		st.mute30mButton = enabled;
		QSettings s(u"MakuGram"_q, u"MakuGram"_q);
		s.setValue(u"notifyMute30mButton"_q, enabled);
	}
}

bool CopyButtonEnabled() {
	EnsureLoaded();
	return GetState().copyButton;
}

void SetCopyButtonEnabled(bool enabled) {
	EnsureLoaded();
	auto &st = GetState();
	if (st.copyButton != enabled) {
		st.copyButton = enabled;
		QSettings s(u"MakuGram"_q, u"MakuGram"_q);
		s.setValue(u"notifyCopyButton"_q, enabled);
	}
}

bool HideReplyButtonEnabled() {
	EnsureLoaded();
	return GetState().hideReplyButton;
}

void SetHideReplyButtonEnabled(bool enabled) {
	EnsureLoaded();
	auto &st = GetState();
	if (st.hideReplyButton != enabled) {
		st.hideReplyButton = enabled;
		QSettings s(u"MakuGram"_q, u"MakuGram"_q);
		s.setValue(u"notifyHideReplyButton"_q, enabled);
	}
}

qint64 GlobalMuteRemainingSeconds() {
	QSettings qs(u"MakuGram"_q, u"MakuGram"_q);
	const auto until = qs.value(u"globalMuteUntil"_q, 0).toLongLong();
	if (until <= 0) {
		return 0;
	}
	const auto now = QDateTime::currentSecsSinceEpoch();
	return (until > now) ? (until - now) : 0;
}

void MuteAllFor30Minutes() {
	if (!Core::IsAppLaunched()) {
		return;
	}
	const auto now = QDateTime::currentSecsSinceEpoch();
	auto &settings = Core::App().settings();
	QSettings qs(u"MakuGram"_q, u"MakuGram"_q);
	const auto existingUntil = qs.value(u"globalMuteUntil"_q, 0).toLongLong();
	if (existingUntil <= now) {
		qs.setValue(u"globalMutePrevDesktop"_q, settings.desktopNotify());
		qs.setValue(u"globalMutePrevSound"_q, settings.soundNotify());
		qs.setValue(u"globalMutePrevFlash"_q, settings.flashBounceNotify());
	}
	qs.setValue(u"globalMuteUntil"_q, now + kMuteDurationSeconds);

	bool desktopChanged = false;
	bool soundChanged = false;
	bool flashChanged = false;
	if (settings.desktopNotify()) {
		settings.setDesktopNotify(false);
		desktopChanged = true;
	}
	if (settings.soundNotify()) {
		settings.setSoundNotify(false);
		soundChanged = true;
	}
	if (settings.flashBounceNotify()) {
		settings.setFlashBounceNotify(false);
		flashChanged = true;
	}
	Core::App().saveSettingsDelayed();

	using Change = Window::Notifications::ChangeType;
	auto &notifications = Core::App().notifications();
	if (desktopChanged) {
		notifications.notifySettingsChanged(Change::DesktopEnabled);
	}
	if (soundChanged) {
		notifications.notifySettingsChanged(Change::SoundEnabled);
	}
	if (flashChanged) {
		notifications.notifySettingsChanged(Change::FlashBounceEnabled);
	}
	notifications.clearAll();
	ScheduleUnmuteInMs(kMuteDurationSeconds * 1000);
}

void CheckAndScheduleUnmute() {
	if (!Core::IsAppLaunched()) {
		return;
	}
	QSettings qs(u"MakuGram"_q, u"MakuGram"_q);
	const auto until = qs.value(u"globalMuteUntil"_q, 0).toLongLong();
	if (until <= 0) {
		return;
	}
	const auto now = QDateTime::currentSecsSinceEpoch();
	if (now >= until) {
		RestoreGlobalNotifications();
	} else {
		ScheduleUnmuteInMs((until - now) * 1000);
	}
}

void OnDesktopNotifyManuallyEnabled() {
	auto &st = GetState();
	if (st.restoring) {
		return;
	}
	QSettings qs(u"MakuGram"_q, u"MakuGram"_q);
	if (qs.value(u"globalMuteUntil"_q, 0).toLongLong() > 0) {
		qs.setValue(u"globalMuteUntil"_q, 0);
		CancelTimer();
	}
}

}
