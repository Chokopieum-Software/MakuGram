/*
This file is part of MakuGram,
a custom Telegram Desktop client fork.
*/
#include "makugram/makugram_settings.h"
#include "makugram/makugram_chat_grid.h"
#include "makugram/makugram_updater.h"
#include "data/data_peer.h"
#include "data/data_user.h"
#include "data/data_session.h"
#include "data/data_changes.h"
#include "main/main_account.h"
#include "main/main_domain.h"
#include "main/main_session.h"
#include "core/application.h"
#include "core/core_settings.h"
#include "window/window_controller.h"
#include "window/window_separate_id.h"
#include "rpl/then.h"
#include "config.h"
#include <QtGui/QImage>

#include <QtCore/QDateTime>
#include <QtCore/QDir>
#include <QtCore/QFile>
#include <QtCore/QFileInfo>
#include <QtCore/QSet>
#include <QtCore/QSettings>
#include <QtCore/QStandardPaths>
#include <QtCore/QStringList>
#include <QtCore/QTimer>
#include <QtCore/QVariantMap>

namespace MakuGram {

namespace {

bool IsRussianConsonant(QChar c) {
	const auto u = c.unicode();
	switch (u) {
	case 0x0431:
	case 0x0432:
	case 0x0433:
	case 0x0434:
	case 0x0436:
	case 0x0437:
	case 0x043A:
	case 0x043B:
	case 0x043C:
	case 0x043D:
	case 0x043F:
	case 0x0440:
	case 0x0441:
	case 0x0442:
	case 0x0444:
	case 0x0445:
	case 0x0446:
	case 0x0447:
	case 0x0448:
	case 0x0449:
		return true;
	default:
		return false;
	}
}

QString NormalizeHiddenIdentifierKey(const QString &value) {
	auto clean = value.trimmed().toLower();
	if (clean.startsWith(u"p:"_q)) {
		bool ok = false;
		const auto id = clean.mid(2).toULongLong(&ok);
		return (ok && id > 0) ? (u"p:"_q + QString::number(id)) : QString();
	}
	if (clean.startsWith(u"https://t.me/"_q)) {
		clean = clean.mid(13);
	} else if (clean.startsWith(u"http://t.me/"_q)) {
		clean = clean.mid(12);
	} else if (clean.startsWith(u"t.me/"_q)) {
		clean = clean.mid(5);
	}
	if (clean.startsWith('@')) {
		clean.remove(0, 1);
	}
	const auto slash = clean.indexOf('/');
	if (slash > 0) {
		clean = clean.left(slash);
	}
	return clean;
}

void LoadHiddenDates(const QString &key, QMap<QString, qint64> &out) {
	out.clear();
	QSettings s("MakuGram", "MakuGram");
	const auto map = s.value(key).toMap();
	for (auto it = map.begin(); it != map.end(); ++it) {
		const auto clean = NormalizeHiddenIdentifierKey(it.key());
		const auto ts = it.value().toLongLong();
		if (!clean.isEmpty() && ts > 0) {
			out[clean] = ts;
		}
	}
}

void SaveHiddenDates(const QString &key, const QMap<QString, qint64> &dates) {
	QVariantMap map;
	for (auto it = dates.begin(); it != dates.end(); ++it) {
		if (it.value() > 0) {
			map.insert(it.key(), it.value());
		}
	}
	QSettings s("MakuGram", "MakuGram");
	s.setValue(key, map);
}

void ParseHiddenList(const QString &raw, QStringList &out) {
	out.clear();
	const auto list = raw.split(
		QRegularExpression(u"[\\s,;\\n]+"_q),
		Qt::SkipEmptyParts);
	for (const auto &item : list) {
		const auto clean = NormalizeHiddenIdentifierKey(item);
		if (!clean.isEmpty() && !out.contains(clean)) {
			out.append(clean);
		}
	}
}

std::vector<HiddenUserEntry> BuildHiddenEntries(
		const QStringList &list,
		const QMap<QString, qint64> &dates) {
	std::vector<HiddenUserEntry> result;
	result.reserve(list.size());
	for (const auto &clean : list) {
		bool ok = false;
		const auto isNumeric = (clean.toULongLong(&ok) > 0 && ok);
		result.push_back({
			.identifier = isNumeric ? clean : ('@' + clean),
			.addedAt = dates.value(clean, 0),
		});
	}
	return result;
}

QString LiveWallpaperChatKey(uint64 accountUserId, uint64 peerId) {
	return QString::number(accountUserId) + '_' + QString::number(peerId);
}

LiveWallpaperEntry ClampLiveWallpaperEntry(const LiveWallpaperEntry &entry) {
	auto result = entry;
	result.cropW = std::clamp(result.cropW, 0.05, 1.0);
	result.cropH = std::clamp(result.cropH, 0.05, 1.0);
	result.cropX = std::clamp(result.cropX, 0.0, 1.0 - result.cropW);
	result.cropY = std::clamp(result.cropY, 0.0, 1.0 - result.cropH);
	result.dimPercent = std::clamp(result.dimPercent, 0, 80);
	return result;
}

void LoadLiveWallpapers(QMap<QString, LiveWallpaperEntry> &out) {
	out.clear();
	QSettings s("MakuGram", "MakuGram");
	const auto raw = s.value(u"liveWallpapersMap"_q).toMap();
	for (auto it = raw.begin(); it != raw.end(); ++it) {
		const auto item = it.value().toMap();
		const auto path = item.value(u"filePath"_q).toString().trimmed();
		if (path.isEmpty() || !QFileInfo::exists(path)) {
			continue;
		}
		LiveWallpaperEntry entry;
		entry.filePath = path;
		entry.cropX = item.value(u"cropX"_q, 0.0).toDouble();
		entry.cropY = item.value(u"cropY"_q, 0.0).toDouble();
		entry.cropW = item.value(u"cropW"_q, 1.0).toDouble();
		entry.cropH = item.value(u"cropH"_q, 1.0).toDouble();
		entry.dimPercent = item.value(u"dimPercent"_q, 20).toInt();
		entry.stretch = item.value(u"stretch"_q, false).toBool();
		out.insert(it.key(), ClampLiveWallpaperEntry(entry));
	}
}

void SaveLiveWallpapers(const QMap<QString, LiveWallpaperEntry> &map) {
	QVariantMap raw;
	for (auto it = map.begin(); it != map.end(); ++it) {
		const auto &entry = it.value();
		if (entry.filePath.isEmpty()) {
			continue;
		}
		QVariantMap item;
		item.insert(u"filePath"_q, entry.filePath);
		item.insert(u"cropX"_q, entry.cropX);
		item.insert(u"cropY"_q, entry.cropY);
		item.insert(u"cropW"_q, entry.cropW);
		item.insert(u"cropH"_q, entry.cropH);
		item.insert(u"dimPercent"_q, entry.dimPercent);
		item.insert(u"stretch"_q, entry.stretch);
		raw.insert(it.key(), item);
	}
	QSettings s("MakuGram", "MakuGram");
	s.setValue(u"liveWallpapersMap"_q, raw);
}

} // namespace

QString NormalizeRussianText(const QString &text) {
	auto res = text.toLower();
	for (auto &ch : res) {
		if (ch == QChar(0x0451) || ch == QChar(0x0401)) {
			ch = QChar(0x0435);
		}
	}
	return res;
}

QString RussianStem(const QString &word) {
	auto res = NormalizeRussianText(word);
	static const QString endings[] = {
		u"ами"_q, u"ями"_q, u"ою"_q, u"ею"_q, u"ейте"_q, u"уйте"_q, u"иями"_q, u"ьями"_q,
		u"ого"_q, u"его"_q, u"ому"_q, u"ему"_q, u"ыми"_q, u"ими"_q, u"ишь"_q, u"ешь"_q, u"ете"_q, u"ите"_q,
		u"ыла"_q, u"ила"_q, u"ыли"_q, u"или"_q, u"ыло"_q, u"ило"_q, u"ных"_q, u"ной"_q, u"ные"_q,
		u"ой"_q, u"ей"_q, u"ем"_q, u"им"_q, u"ом"_q, u"ым"_q, u"ам"_q, u"ям"_q, u"ах"_q, u"ях"_q, u"ов"_q, u"ев"_q,
		u"ая"_q, u"яя"_q, u"ое"_q, u"ее"_q, u"ые"_q, u"ие"_q, u"ый"_q, u"ий"_q, u"ую"_q, u"юю"_q,
		u"ся"_q, u"сь"_q, u"ть"_q, u"ти"_q, u"ла"_q, u"ло"_q, u"ли"_q,
		u"а"_q, u"е"_q, u"и"_q, u"о"_q, u"у"_q, u"ы"_q, u"э"_q, u"ю"_q, u"я"_q
	};
	for (const auto &end : endings) {
		if (res.size() >= end.size() + 3 && res.endsWith(end)) {
			res.chop(end.size());
			break;
		}
	}
	if (res.size() >= 4 && res.endsWith(u'к')) {
		const auto vowel = res[res.size() - 2];
		if (vowel == u'о' || vowel == u'е') {
			const auto c = res[res.size() - 3];
			if (IsRussianConsonant(c)) {
				res.remove(res.size() - 2, 1);
			}
		}
	}
	return res;
}

std::vector<QString> GenerateWordVariants(const QString &clean) {
	auto norm = NormalizeRussianText(clean);
	auto stem = RussianStem(norm);
	std::vector<QString> list;
	const auto addUnique = [&](const QString &s) {
		if (!s.isEmpty() && std::find(list.begin(), list.end(), s) == list.end()) {
			list.push_back(s);
		}
	};
	addUnique(norm);
	addUnique(stem);

	for (const auto &baseWord : { norm, stem }) {
		if (baseWord.size() >= 3 && baseWord.endsWith(u'к') && IsRussianConsonant(baseWord[baseWord.size() - 2])) {
			const auto base = baseWord.left(baseWord.size() - 1);
			addUnique(base + u"ок"_q);
			addUnique(base + u"ек"_q);
			addUnique(base);
		} else if (baseWord.size() >= 4 && baseWord.endsWith(u'к')
				&& (baseWord[baseWord.size() - 2] == u'о' || baseWord[baseWord.size() - 2] == u'е')
				&& IsRussianConsonant(baseWord[baseWord.size() - 3])) {
			const auto base = baseWord.left(baseWord.size() - 2);
			addUnique(base + u"к"_q);
			addUnique(base);
		}
	}
	return list;
}

Settings &Settings::instance() {
	static Settings instance;
	return instance;
}

Settings::Settings() {
	CleanOldUpdateFiles();
	QSettings s("MakuGram", "MakuGram");
	_hideMessagesFromBlocked = s.value("hideMessagesFromBlocked", false).toBool();
	_quickBanInRequests = s.value("quickBanInRequests", false).toBool();
	_massJoinRequests = s.value("massJoinRequests", true).toBool();
	_massBanSelectedMessages = s.value("massBanSelectedMessages", true).toBool();
	_autoRefreshChannelSubscribers = s.value("autoRefreshChannelSubscribers", true).toBool();
	_alwaysZoomMediaToScreen = s.value("alwaysZoomMediaToScreen", true).toBool();
	_showExactTime = s.value("showExactTime", false).toBool();
	_spamFilterEnabled = s.value("spamFilterEnabled", false).toBool();
	_filterSpamInSearch = s.value("filterSpamInSearch", false).toBool();
	_spamKeywords = s.value("spamKeywords", QString()).toString();
	_showNewbieBadge = s.value("showNewbieBadge", false).toBool();
	_newbiePeriodDays = qBound(1, s.value("newbiePeriodDays", 90).toInt(), 36500);
	_showProfileDetails = s.value("showProfileDetails", true).toBool();
	_ghostMode = s.value("ghostMode", false).toBool();
	_ghostHideOnline = s.value("ghostHideOnline", _ghostMode).toBool() || _ghostMode;
	_ghostMarkRead = s.value("ghostMarkRead", _ghostMode).toBool() || _ghostMode;
	_ghostHideStoriesView = s.value("ghostHideStoriesView", _ghostMode).toBool() || _ghostMode;
	_hideTypingStatus = s.value("hideTypingStatus", _ghostMode).toBool() || _ghostMode;
	_bypassRestrictedContent = s.value("bypassRestrictedContent", false).toBool();
	_showUnreadFilterButton = s.value("showUnreadFilterButton", true).toBool();
	_unreadOnlyActive = false;
	_showArchiveButtonInTopBar = s.value("showArchiveButtonInTopBar", false).toBool();
	_quickMassDeleteMyMessages = s.value("quickMassDeleteMyMessages", false).toBool();
	_searchUserMessagesInChat = s.value("searchUserMessagesInChat", true).toBool();
	_compactChatList = s.value("compactChatList", false).toBool();
	_disableReactionNotifications = s.value("disableReactionNotifications", false).toBool();
	_liveWallpapersEnabled = s.value("liveWallpapersEnabled", false).toBool();
	_liveWallpapersKeepPlayingMinimized = s.value("liveWallpapersKeepPlayingMinimized", false).toBool();
	LoadLiveWallpapers(_liveWallpapers);
	_disableStories = s.value("disableStories", false).toBool();
	_disableNewsFeed = s.value("disableNewsFeed", false).toBool();
	_showProxyInMenu = s.value("showProxyInMenu", true).toBool();
	_quickAccountSwitch = s.value("quickAccountSwitch", false).toBool();
	_showAdminLogButtonInTopBar = s.value("showAdminLogButtonInTopBar", false).toBool();
	_previousAccountId = uint64(s.value("quickSwitchPrevAccountId", 0).toULongLong());
	_showMakuGramInMenu = s.value("showMakuGramInMenu", false).toBool();
	_showFavoriteChannelsInMenu = s.value("showFavoriteChannelsInMenu", false).toBool();
	_showFavoriteChatsInMenu = s.value("showFavoriteChatsInMenu", false).toBool();
	_hideWalletButton = s.value("hideWalletButton", false).toBool();
	_hideMyProfileButton = s.value("hideMyProfileButton", false).toBool();
	_hideAddAccountButton = s.value("hideAddAccountButton", false).toBool();
	_hideCreateGroupButton = s.value("hideCreateGroupButton", false).toBool();
	_hideCreateChannelButton = s.value("hideCreateChannelButton", false).toBool();
	_hideContactsButton = s.value("hideContactsButton", false).toBool();
	_hideCallsButton = s.value("hideCallsButton", false).toBool();
	_hideNightModeButton = s.value("hideNightModeButton", false).toBool();
	_hidePhoneNumberInSettings = s.value("hidePhoneNumberInSettings", false).toBool();
	_forwardWithoutAuthor = s.value("forwardWithoutAuthor", true).toBool();
	_showMediaResolution = s.value("showMediaResolution", false).toBool();
	_fullscreenMediaSelection = s.value("fullscreenMediaSelection", false).toBool();
	_expandMediaSendDialog = s.value("expandMediaSendDialog", false).toBool();
	_increaseMessageSelectLimit = s.value("increaseMessageSelectLimit", true).toBool();
	_videoVolumeWheel = s.value("videoVolumeWheel", false).toBool();
	_sendMediaHighQuality = s.value("sendMediaHighQuality", false).toBool();
	_streamerMode = s.value("streamerMode", false).toBool();
	_currencyConverter = s.value("currencyConverter", false).toBool();
	_currencyConverterTargets = s.value("currencyConverterTargets", QString("USD,RUB,KZT")).toString();
	_hiddenUsersEnabled = s.value("hiddenUsersEnabled", true).toBool();
	_hiddenUsersRaw = s.value("hiddenUsersRaw", QString()).toString();
	LoadHiddenDates(u"hiddenUsersDates"_q, _hiddenUsersAddedAt);
	_fullHiddenUsersEnabled = s.value("fullHiddenUsersEnabled", true).toBool();
	_fullHiddenUsersRaw = s.value("fullHiddenUsersRaw", QString()).toString();
	LoadHiddenDates(u"fullHiddenUsersDates"_q, _fullHiddenUsersAddedAt);
	_contextMenuHiddenMask = uint64(s.value("contextMenuHiddenMask", 0).toULongLong());
	_promoteFormattingMenu = s.value("promoteFormattingMenu", false).toBool();
	_showGhostModeInMenu = s.value("showGhostModeInMenu", false).toBool();
	_showStreamerModeInMenu = s.value("showStreamerModeInMenu", false).toBool();
	_replyPrivatelyEnabled = s.value("replyPrivatelyEnabled", false).toBool();
	_showChannelForwards = s.value("showChannelForwards", false).toBool();
	_recentReadPostsEnabled = s.value("recentReadPostsEnabled", false).toBool();
	_recentReadPostsRetentionHours = s.value("recentReadPostsRetentionHours", 168).toInt();
	if (_recentReadPostsRetentionHours != 24
		&& _recentReadPostsRetentionHours != 72
		&& _recentReadPostsRetentionHours != 168) {
		_recentReadPostsRetentionHours = 168;
	}

	parseSpamKeywords();
	parseHiddenUsers();
	parseFullHiddenUsers();
}

void Settings::parseSpamKeywords() {
	_spamKeywordsList.clear();
	_spamPatterns.clear();
	if (_spamKeywords.trimmed().isEmpty()) {
		return;
	}
	auto parts = QStringList();
	const auto lines = _spamKeywords.split(QRegularExpression(u"[\r\n]+"_q), Qt::SkipEmptyParts);
	for (const auto &line : lines) {
		const auto trimmedLine = line.trimmed();
		if (trimmedLine.isEmpty()) {
			continue;
		}
		if (trimmedLine.contains(',') || trimmedLine.contains(';')) {
			parts.append(trimmedLine.split(QRegularExpression(u"[,;]+"_q), Qt::SkipEmptyParts));
		} else {
			parts.append(trimmedLine.split(QRegularExpression(u"\\s+"_q), Qt::SkipEmptyParts));
		}
	}
	for (const auto &part : parts) {
		const auto trimmed = part.trimmed().toLower();
		if (trimmed.isEmpty()) {
			continue;
		}
		_spamKeywordsList.push_back(trimmed);

		SpamPattern p;
		p.raw = trimmed;
		if (trimmed.startsWith('*') && trimmed.endsWith('*') && trimmed.size() > 2) {
			p.clean = trimmed;
			while (p.clean.startsWith('*')) p.clean.remove(0, 1);
			while (p.clean.endsWith('*')) p.clean.chop(1);
			p.type = PatternType::Contains;
		} else if (trimmed.endsWith('*') && !trimmed.startsWith('*')) {
			p.clean = trimmed;
			while (p.clean.endsWith('*')) p.clean.chop(1);
			p.type = PatternType::Prefix;
		} else if (trimmed.startsWith('*') && !trimmed.endsWith('*')) {
			p.clean = trimmed;
			while (p.clean.startsWith('*')) p.clean.remove(0, 1);
			p.type = PatternType::Suffix;
		} else if (trimmed.contains('*') || trimmed.contains('?')) {
			p.clean = trimmed;
			p.type = PatternType::Regex;
			p.regex = QRegularExpression(
				QRegularExpression::wildcardToRegularExpression(trimmed),
				QRegularExpression::CaseInsensitiveOption);
		} else {
			p.clean = trimmed;
			p.type = PatternType::Exact;
		}
		p.clean = NormalizeRussianText(p.clean);
		p.stem = RussianStem(p.clean);
		p.variants = GenerateWordVariants(p.clean);
		_spamPatterns.push_back(std::move(p));
	}
}

bool Settings::hideMessagesFromBlocked() const {
	return _hideMessagesFromBlocked;
}

void Settings::setHideMessagesFromBlocked(bool hide) {
	if (_hideMessagesFromBlocked != hide) {
		_hideMessagesFromBlocked = hide;
		QSettings s("MakuGram", "MakuGram");
		s.setValue("hideMessagesFromBlocked", hide);
		_hideMessagesFromBlockedChanges.fire_copy(hide);
	}
}

rpl::producer<bool> Settings::hideMessagesFromBlockedChanges() const {
	return _hideMessagesFromBlockedChanges.events();
}

bool Settings::quickBanInRequests() const {
	return _quickBanInRequests;
}

void Settings::setQuickBanInRequests(bool enabled) {
	if (_quickBanInRequests != enabled) {
		_quickBanInRequests = enabled;
		QSettings s("MakuGram", "MakuGram");
		s.setValue("quickBanInRequests", enabled);
		_quickBanInRequestsChanges.fire_copy(enabled);
	}
}

rpl::producer<bool> Settings::quickBanInRequestsChanges() const {
	return _quickBanInRequestsChanges.events();
}

bool Settings::massJoinRequests() const {
	return _massJoinRequests;
}

void Settings::setMassJoinRequests(bool enabled) {
	if (_massJoinRequests != enabled) {
		_massJoinRequests = enabled;
		QSettings s("MakuGram", "MakuGram");
		s.setValue("massJoinRequests", enabled);
		_massJoinRequestsChanges.fire_copy(enabled);
	}
}

rpl::producer<bool> Settings::massJoinRequestsChanges() const {
	return _massJoinRequestsChanges.events();
}

bool Settings::massBanSelectedMessages() const {
	return _massBanSelectedMessages;
}

void Settings::setMassBanSelectedMessages(bool enabled) {
	if (_massBanSelectedMessages != enabled) {
		_massBanSelectedMessages = enabled;
		QSettings s("MakuGram", "MakuGram");
		s.setValue("massBanSelectedMessages", enabled);
		_massBanSelectedMessagesChanges.fire_copy(enabled);
	}
}

rpl::producer<bool> Settings::massBanSelectedMessagesChanges() const {
	return _massBanSelectedMessagesChanges.events();
}

bool Settings::autoRefreshChannelSubscribers() const {
	return _autoRefreshChannelSubscribers;
}

void Settings::setAutoRefreshChannelSubscribers(bool enabled) {
	if (_autoRefreshChannelSubscribers != enabled) {
		_autoRefreshChannelSubscribers = enabled;
		QSettings s("MakuGram", "MakuGram");
		s.setValue("autoRefreshChannelSubscribers", enabled);
		_autoRefreshChannelSubscribersChanges.fire_copy(enabled);
	}
}

rpl::producer<bool> Settings::autoRefreshChannelSubscribersChanges() const {
	return _autoRefreshChannelSubscribersChanges.events();
}

bool Settings::alwaysZoomMediaToScreen() const {
	return _alwaysZoomMediaToScreen;
}

void Settings::setAlwaysZoomMediaToScreen(bool enabled) {
	if (_alwaysZoomMediaToScreen != enabled) {
		_alwaysZoomMediaToScreen = enabled;
		QSettings s("MakuGram", "MakuGram");
		s.setValue("alwaysZoomMediaToScreen", enabled);
		_alwaysZoomMediaToScreenChanges.fire_copy(enabled);
	}
}

rpl::producer<bool> Settings::alwaysZoomMediaToScreenChanges() const {
	return _alwaysZoomMediaToScreenChanges.events();
}

bool Settings::showExactTime() const {
	return _showExactTime;
}

void Settings::setShowExactTime(bool enabled) {
	if (_showExactTime != enabled) {
		_showExactTime = enabled;
		QSettings s("MakuGram", "MakuGram");
		s.setValue("showExactTime", enabled);
		_showExactTimeChanges.fire_copy(enabled);
	}
}

rpl::producer<bool> Settings::showExactTimeChanges() const {
	return _showExactTimeChanges.events();
}

bool Settings::spamFilterEnabled() const {
	return _spamFilterEnabled;
}

void Settings::setSpamFilterEnabled(bool enabled) {
	if (_spamFilterEnabled != enabled) {
		_spamFilterEnabled = enabled;
		QSettings s("MakuGram", "MakuGram");
		s.setValue("spamFilterEnabled", enabled);
		_spamFilterEnabledChanges.fire_copy(enabled);
	}
}

rpl::producer<bool> Settings::spamFilterEnabledChanges() const {
	return _spamFilterEnabledChanges.events();
}

bool Settings::filterSpamInSearch() const {
	return _filterSpamInSearch;
}

void Settings::setFilterSpamInSearch(bool enabled) {
	if (_filterSpamInSearch != enabled) {
		_filterSpamInSearch = enabled;
		QSettings s("MakuGram", "MakuGram");
		s.setValue("filterSpamInSearch", enabled);
		_filterSpamInSearchChanges.fire_copy(enabled);
	}
}

rpl::producer<bool> Settings::filterSpamInSearchChanges() const {
	return _filterSpamInSearchChanges.events();
}

QString Settings::spamKeywords() const {
	return _spamKeywords;
}

void Settings::setSpamKeywords(const QString &keywords) {
	if (_spamKeywords != keywords) {
		_spamKeywords = keywords;
		QSettings s("MakuGram", "MakuGram");
		s.setValue("spamKeywords", keywords);
		parseSpamKeywords();
		_spamKeywordsChanges.fire_copy(keywords);
	}
}

rpl::producer<QString> Settings::spamKeywordsChanges() const {
	return _spamKeywordsChanges.events();
}

const std::vector<QString> &Settings::spamKeywordsList() const {
	return _spamKeywordsList;
}

const std::vector<SpamPattern> &Settings::spamPatterns() const {
	return _spamPatterns;
}

bool Settings::showNewbieBadge() const {
	return _showNewbieBadge;
}

void Settings::setShowNewbieBadge(bool enabled) {
	if (_showNewbieBadge != enabled) {
		_showNewbieBadge = enabled;
		QSettings s("MakuGram", "MakuGram");
		s.setValue("showNewbieBadge", enabled);
		_showNewbieBadgeChanges.fire_copy(enabled);
	}
}

rpl::producer<bool> Settings::showNewbieBadgeChanges() const {
	return _showNewbieBadgeChanges.events();
}

int Settings::newbiePeriodDays() const {
	return _newbiePeriodDays;
}

void Settings::setNewbiePeriodDays(int days) {
	days = qBound(1, days, 36500);
	if (_newbiePeriodDays != days) {
		_newbiePeriodDays = days;
		QSettings s("MakuGram", "MakuGram");
		s.setValue("newbiePeriodDays", days);
		_newbiePeriodDaysChanges.fire_copy(days);
	}
}

rpl::producer<int> Settings::newbiePeriodDaysChanges() const {
	return _newbiePeriodDaysChanges.events();
}

bool Settings::showProfileDetails() const {
	return _showProfileDetails;
}

void Settings::setShowProfileDetails(bool enabled) {
	if (_showProfileDetails != enabled) {
		_showProfileDetails = enabled;
		QSettings s("MakuGram", "MakuGram");
		s.setValue("showProfileDetails", enabled);
		_showProfileDetailsChanges.fire_copy(enabled);
	}
}

rpl::producer<bool> Settings::showProfileDetailsChanges() const {
	return _showProfileDetailsChanges.events();
}

bool Settings::ghostMode() const {
	return _ghostMode;
}

void Settings::setGhostMode(bool enabled) {
	if (_ghostMode != enabled) {
		_ghostMode = enabled;
		QSettings s("MakuGram", "MakuGram");
		s.setValue("ghostMode", enabled);
		_ghostModeChanges.fire_copy(enabled);
		_ghostHideOnlineChanges.fire_copy(ghostHideOnline());
		_ghostMarkReadChanges.fire_copy(ghostMarkRead());
		_ghostHideStoriesViewChanges.fire_copy(ghostHideStoriesView());
		_hideTypingStatusChanges.fire_copy(hideTypingStatus());
	}
}

rpl::producer<bool> Settings::ghostModeChanges() const {
	return _ghostModeChanges.events();
}

bool Settings::ghostHideOnline() const {
	return _ghostMode || _ghostHideOnline;
}

void Settings::setGhostHideOnline(bool enabled) {
	if (_ghostHideOnline != enabled) {
		_ghostHideOnline = enabled;
		QSettings s("MakuGram", "MakuGram");
		s.setValue("ghostHideOnline", enabled);
		_ghostHideOnlineChanges.fire_copy(ghostHideOnline());
	}
}

rpl::producer<bool> Settings::ghostHideOnlineChanges() const {
	return _ghostHideOnlineChanges.events();
}

bool Settings::ghostMarkRead() const {
	return _ghostMode || _ghostMarkRead;
}

void Settings::setGhostMarkRead(bool enabled) {
	if (_ghostMarkRead != enabled) {
		_ghostMarkRead = enabled;
		QSettings s("MakuGram", "MakuGram");
		s.setValue("ghostMarkRead", enabled);
		_ghostMarkReadChanges.fire_copy(ghostMarkRead());
	}
}

rpl::producer<bool> Settings::ghostMarkReadChanges() const {
	return _ghostMarkReadChanges.events();
}

bool Settings::ghostHideStoriesView() const {
	return _ghostMode || _ghostHideStoriesView;
}

void Settings::setGhostHideStoriesView(bool enabled) {
	if (_ghostHideStoriesView != enabled) {
		_ghostHideStoriesView = enabled;
		QSettings s("MakuGram", "MakuGram");
		s.setValue("ghostHideStoriesView", enabled);
		_ghostHideStoriesViewChanges.fire_copy(ghostHideStoriesView());
	}
}

rpl::producer<bool> Settings::ghostHideStoriesViewChanges() const {
	return _ghostHideStoriesViewChanges.events();
}

bool Settings::hideTypingStatus() const {
	return _ghostMode || _hideTypingStatus;
}

void Settings::setHideTypingStatus(bool enabled) {
	if (_hideTypingStatus != enabled) {
		_hideTypingStatus = enabled;
		QSettings s("MakuGram", "MakuGram");
		s.setValue("hideTypingStatus", enabled);
		_hideTypingStatusChanges.fire_copy(hideTypingStatus());
	}
}

rpl::producer<bool> Settings::hideTypingStatusChanges() const {
	return _hideTypingStatusChanges.events();
}

bool Settings::bypassRestrictedContent() const {
	return _bypassRestrictedContent;
}

void Settings::setBypassRestrictedContent(bool enabled) {
	if (_bypassRestrictedContent != enabled) {
		_bypassRestrictedContent = enabled;
		QSettings s("MakuGram", "MakuGram");
		s.setValue("bypassRestrictedContent", enabled);
		_bypassRestrictedContentChanges.fire_copy(enabled);
	}
}

rpl::producer<bool> Settings::bypassRestrictedContentChanges() const {
	return _bypassRestrictedContentChanges.events();
}

bool Settings::showUnreadFilterButton() const {
	return _showUnreadFilterButton;
}

void Settings::setShowUnreadFilterButton(bool enabled) {
	if (_showUnreadFilterButton != enabled) {
		_showUnreadFilterButton = enabled;
		QSettings s("MakuGram", "MakuGram");
		s.setValue("showUnreadFilterButton", enabled);
		_showUnreadFilterButtonChanges.fire_copy(enabled);
	}
}

rpl::producer<bool> Settings::showUnreadFilterButtonChanges() const {
	return _showUnreadFilterButtonChanges.events();
}

bool Settings::unreadOnlyActive() const {
	return _unreadOnlyActive;
}

void Settings::setUnreadOnlyActive(bool active) {
	if (_unreadOnlyActive != active) {
		_unreadOnlyActive = active;
		_unreadOnlyActiveChanges.fire_copy(active);
	}
}

rpl::producer<bool> Settings::unreadOnlyActiveChanges() const {
	return _unreadOnlyActiveChanges.events();
}

bool Settings::showArchiveButtonInTopBar() const {
	return _showArchiveButtonInTopBar;
}

void Settings::setShowArchiveButtonInTopBar(bool enabled) {
	if (_showArchiveButtonInTopBar != enabled) {
		_showArchiveButtonInTopBar = enabled;
		QSettings s("MakuGram", "MakuGram");
		s.setValue("showArchiveButtonInTopBar", enabled);
		_showArchiveButtonInTopBarChanges.fire_copy(enabled);
	}
}

rpl::producer<bool> Settings::showArchiveButtonInTopBarChanges() const {
	return _showArchiveButtonInTopBarChanges.events();
}

bool Settings::quickMassDeleteMyMessages() const {
	return _quickMassDeleteMyMessages;
}

void Settings::setQuickMassDeleteMyMessages(bool enabled) {
	if (_quickMassDeleteMyMessages != enabled) {
		_quickMassDeleteMyMessages = enabled;
		QSettings s("MakuGram", "MakuGram");
		s.setValue("quickMassDeleteMyMessages", enabled);
		_quickMassDeleteMyMessagesChanges.fire_copy(enabled);
	}
}

rpl::producer<bool> Settings::quickMassDeleteMyMessagesChanges() const {
	return _quickMassDeleteMyMessagesChanges.events();
}

bool Settings::searchUserMessagesInChat() const {
	return _searchUserMessagesInChat;
}

void Settings::setSearchUserMessagesInChat(bool enabled) {
	if (_searchUserMessagesInChat != enabled) {
		_searchUserMessagesInChat = enabled;
		QSettings s("MakuGram", "MakuGram");
		s.setValue("searchUserMessagesInChat", enabled);
		_searchUserMessagesInChatChanges.fire_copy(enabled);
	}
}

rpl::producer<bool> Settings::searchUserMessagesInChatChanges() const {
	return _searchUserMessagesInChatChanges.events();
}

bool Settings::compactChatList() const {
	return _compactChatList;
}

void Settings::setCompactChatList(bool enabled) {
	if (_compactChatList != enabled) {
		_compactChatList = enabled;
		QSettings s("MakuGram", "MakuGram");
		s.setValue("compactChatList", enabled);
		_compactChatListChanges.fire_copy(enabled);
		if (enabled && MakuGram::ChatGrid::IsEnabled()) {
			MakuGram::ChatGrid::SetEnabled(false);
		}
	}
}

rpl::producer<bool> Settings::compactChatListChanges() const {
	return _compactChatListChanges.events();
}

bool Settings::disableReactionNotifications() const {
	return _disableReactionNotifications;
}

void Settings::setDisableReactionNotifications(bool enabled) {
	if (_disableReactionNotifications != enabled) {
		_disableReactionNotifications = enabled;
		QSettings s("MakuGram", "MakuGram");
		s.setValue("disableReactionNotifications", enabled);
		_disableReactionNotificationsChanges.fire_copy(enabled);
	}
}

rpl::producer<bool> Settings::disableReactionNotificationsChanges() const {
	return _disableReactionNotificationsChanges.events();
}

bool Settings::liveWallpapersEnabled() const {
	return _liveWallpapersEnabled;
}

void Settings::setLiveWallpapersEnabled(bool enabled) {
	if (_liveWallpapersEnabled != enabled) {
		_liveWallpapersEnabled = enabled;
		QSettings s("MakuGram", "MakuGram");
		s.setValue("liveWallpapersEnabled", enabled);
		_liveWallpapersEnabledChanges.fire_copy(enabled);
		_liveWallpapersChanges.fire_copy(true);
	}
}

rpl::producer<bool> Settings::liveWallpapersEnabledChanges() const {
	return _liveWallpapersEnabledChanges.events();
}

bool Settings::liveWallpapersKeepPlayingMinimized() const {
	return _liveWallpapersKeepPlayingMinimized;
}

void Settings::setLiveWallpapersKeepPlayingMinimized(bool enabled) {
	if (_liveWallpapersKeepPlayingMinimized != enabled) {
		_liveWallpapersKeepPlayingMinimized = enabled;
		QSettings s("MakuGram", "MakuGram");
		s.setValue("liveWallpapersKeepPlayingMinimized", enabled);
		_liveWallpapersKeepPlayingMinimizedChanges.fire_copy(enabled);
	}
}

rpl::producer<bool> Settings::liveWallpapersKeepPlayingMinimizedChanges() const {
	return _liveWallpapersKeepPlayingMinimizedChanges.events();
}

QString Settings::liveWallpapersDir() const {
	auto base = qEnvironmentVariable("APPDATA");
	if (base.isEmpty()) {
		base = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);
	}
	const auto dir = QDir::cleanPath(base + u"/MakuGram/LiveWallpaper"_q);
	QDir().mkpath(dir);
	return dir;
}

qint64 Settings::liveWallpapersCacheSizeBytes() const {
	const auto dir = QDir(liveWallpapersDir());
	if (!dir.exists()) {
		return 0;
	}
	qint64 total = 0;
	const auto entries = dir.entryInfoList(QDir::Files | QDir::NoDotAndDotDot);
	for (const auto &info : entries) {
		total += info.size();
	}
	return total;
}

qint64 Settings::liveWallpapersUnusedCacheSizeBytes() const {
	const auto dir = QDir(liveWallpapersDir());
	if (!dir.exists()) {
		return 0;
	}
	QSet<QString> activePaths;
	for (auto it = _liveWallpapers.constBegin(); it != _liveWallpapers.constEnd(); ++it) {
		if (!it.value().filePath.isEmpty()) {
			activePaths.insert(
				QDir::cleanPath(QFileInfo(it.value().filePath).absoluteFilePath()).toLower());
		}
	}
	qint64 unused = 0;
	const auto entries = dir.entryInfoList(QDir::Files | QDir::NoDotAndDotDot);
	for (const auto &info : entries) {
		const auto clean = QDir::cleanPath(info.absoluteFilePath()).toLower();
		if (!activePaths.contains(clean)) {
			unused += info.size();
		}
	}
	return unused;
}

qint64 Settings::clearUnusedLiveWallpapers() {
	const auto dir = QDir(liveWallpapersDir());
	if (!dir.exists()) {
		return 0;
	}
	QSet<QString> activePaths;
	for (auto it = _liveWallpapers.constBegin(); it != _liveWallpapers.constEnd(); ++it) {
		if (!it.value().filePath.isEmpty()) {
			activePaths.insert(
				QDir::cleanPath(QFileInfo(it.value().filePath).absoluteFilePath()).toLower());
		}
	}
	qint64 freed = 0;
	const auto entries = dir.entryInfoList(QDir::Files | QDir::NoDotAndDotDot);
	for (const auto &info : entries) {
		const auto clean = QDir::cleanPath(info.absoluteFilePath()).toLower();
		if (!activePaths.contains(clean)) {
			const auto sz = info.size();
			if (QFile::remove(info.absoluteFilePath())) {
				freed += sz;
			}
		}
	}
	return freed;
}

void RemoveFileWithRetry(const QString &absPath, int attempt = 0) {
	if (absPath.isEmpty() || !QFileInfo::exists(absPath)) {
		return;
	}
	if (QFile::remove(absPath) || !QFileInfo::exists(absPath)) {
		return;
	}
	if (attempt < 5) {
		const auto delayMs = (attempt + 1) * 150;
		QTimer::singleShot(delayMs, [absPath, next = attempt + 1] {
			RemoveFileWithRetry(absPath, next);
		});
	}
}

void Settings::clearAllLiveWallpapers() {
	_liveWallpapers.clear();
	SaveLiveWallpapers(_liveWallpapers);
	_liveWallpapersChanges.fire_copy(true);
	const auto dir = QDir(liveWallpapersDir());
	if (dir.exists()) {
		const auto entries = dir.entryInfoList(QDir::Files | QDir::NoDotAndDotDot);
		for (const auto &info : entries) {
			RemoveFileWithRetry(info.absoluteFilePath());
		}
	}
}

bool Settings::removeLiveWallpaperFileFromCache(const QString &filePath) {
	if (filePath.isEmpty()) {
		return false;
	}
	const auto absPath = QDir::cleanPath(QFileInfo(filePath).absoluteFilePath());
	const auto targetLower = absPath.toLower();
	bool changed = false;
	for (auto it = _liveWallpapers.begin(); it != _liveWallpapers.end(); ) {
		const auto entryPath = QDir::cleanPath(
			QFileInfo(it.value().filePath).absoluteFilePath()).toLower();
		if (entryPath == targetLower) {
			it = _liveWallpapers.erase(it);
			changed = true;
		} else {
			++it;
		}
	}
	if (changed) {
		SaveLiveWallpapers(_liveWallpapers);
		_liveWallpapersChanges.fire_copy(true);
	}
	if (!QFileInfo::exists(absPath)) {
		return true;
	}
	if (QFile::remove(absPath) || !QFileInfo::exists(absPath)) {
		return true;
	}
	RemoveFileWithRetry(absPath, 0);
	return true;
}

std::optional<LiveWallpaperEntry> Settings::ownLiveWallpaperForChat(
		uint64 accountUserId,
		uint64 peerId) const {
	if (peerId == 0) {
		return std::nullopt;
	}
	const auto key = LiveWallpaperChatKey(accountUserId, peerId);
	const auto it = _liveWallpapers.constFind(key);
	if (it != _liveWallpapers.constEnd() && QFileInfo::exists(it.value().filePath)) {
		return it.value();
	}
	return std::nullopt;
}

std::optional<LiveWallpaperEntry> Settings::globalLiveWallpaper() const {
	const auto it = _liveWallpapers.constFind(u"global"_q);
	if (it != _liveWallpapers.constEnd() && QFileInfo::exists(it.value().filePath)) {
		return it.value();
	}
	return std::nullopt;
}

std::optional<LiveWallpaperEntry> Settings::liveWallpaperForChat(
		uint64 accountUserId,
		uint64 peerId) const {
	if (!_liveWallpapersEnabled) {
		return std::nullopt;
	}
	if (const auto own = ownLiveWallpaperForChat(accountUserId, peerId)) {
		return own;
	}
	return globalLiveWallpaper();
}

void Settings::setLiveWallpaperForChat(
		uint64 accountUserId,
		uint64 peerId,
		const LiveWallpaperEntry &entry) {
	if (peerId == 0 || entry.filePath.isEmpty()) {
		return;
	}
	const auto key = LiveWallpaperChatKey(accountUserId, peerId);
	_liveWallpapers.insert(key, ClampLiveWallpaperEntry(entry));
	SaveLiveWallpapers(_liveWallpapers);
	_liveWallpapersChanges.fire_copy(true);
}

void Settings::removeLiveWallpaperForChat(uint64 accountUserId, uint64 peerId) {
	if (peerId == 0) {
		return;
	}
	const auto key = LiveWallpaperChatKey(accountUserId, peerId);
	if (!_liveWallpapers.contains(key)) {
		return;
	}
	_liveWallpapers.remove(key);
	SaveLiveWallpapers(_liveWallpapers);
	_liveWallpapersChanges.fire_copy(true);
}

void Settings::setGlobalLiveWallpaper(const LiveWallpaperEntry &entry) {
	if (entry.filePath.isEmpty()) {
		return;
	}
	const auto key = u"global"_q;
	_liveWallpapers.insert(key, ClampLiveWallpaperEntry(entry));
	SaveLiveWallpapers(_liveWallpapers);
	_liveWallpapersChanges.fire_copy(true);
}

void Settings::removeGlobalLiveWallpaper() {
	const auto key = u"global"_q;
	if (!_liveWallpapers.contains(key)) {
		return;
	}
	_liveWallpapers.remove(key);
	SaveLiveWallpapers(_liveWallpapers);
	_liveWallpapersChanges.fire_copy(true);
}

rpl::producer<bool> Settings::liveWallpapersChanges() const {
	return _liveWallpapersChanges.events();
}

bool Settings::disableStories() const {
	return _disableStories || _streamerMode;
}

void Settings::setDisableStories(bool enabled) {
	if (_disableStories != enabled) {
		_disableStories = enabled;
		QSettings s("MakuGram", "MakuGram");
		s.setValue("disableStories", enabled);
		_disableStoriesChanges.fire_copy(disableStories());
	}
}

rpl::producer<bool> Settings::disableStoriesChanges() const {
	return _disableStoriesChanges.events();
}

bool Settings::disableNewsFeed() const {
	return _disableNewsFeed;
}

void Settings::setDisableNewsFeed(bool enabled) {
	if (_disableNewsFeed != enabled) {
		_disableNewsFeed = enabled;
		QSettings s("MakuGram", "MakuGram");
		s.setValue("disableNewsFeed", enabled);
		_disableNewsFeedChanges.fire_copy(enabled);
	}
}

rpl::producer<bool> Settings::disableNewsFeedChanges() const {
	return _disableNewsFeedChanges.events();
}

bool Settings::showProxyInMenu() const {
	return _showProxyInMenu;
}

void Settings::setShowProxyInMenu(bool enabled) {
	if (_showProxyInMenu != enabled) {
		_showProxyInMenu = enabled;
		QSettings s("MakuGram", "MakuGram");
		s.setValue("showProxyInMenu", enabled);
		_showProxyInMenuChanges.fire_copy(enabled);
	}
}

rpl::producer<bool> Settings::showProxyInMenuChanges() const {
	return _showProxyInMenuChanges.events();
}

bool Settings::quickAccountSwitch() const {
	return _quickAccountSwitch;
}

void Settings::setQuickAccountSwitch(bool enabled) {
	if (_quickAccountSwitch != enabled) {
		_quickAccountSwitch = enabled;
		QSettings s("MakuGram", "MakuGram");
		s.setValue("quickAccountSwitch", enabled);
		_quickAccountSwitchChanges.fire_copy(enabled);
	}
}

rpl::producer<bool> Settings::quickAccountSwitchChanges() const {
	return _quickAccountSwitchChanges.events();
}

void Settings::recordActiveAccount(uint64 userId) {
	if (!userId) {
		return;
	}
	if (_activeAccountId != 0 && _activeAccountId != userId) {
		_previousAccountId = _activeAccountId;
		QSettings s("MakuGram", "MakuGram");
		s.setValue(
			"quickSwitchPrevAccountId",
			QVariant::fromValue(qulonglong(_previousAccountId)));
	}
	_activeAccountId = userId;
}

bool Settings::switchToPreviousAccount() {
	if (!_quickAccountSwitch) {
		return false;
	}
	auto &domain = Core::App().domain();
	if (!domain.started()) {
		return false;
	}
	const auto current = &domain.active();
	const auto currentId = current->sessionExists()
		? current->session().userId().bare
		: uint64(0);
	if (currentId) {
		if (_activeAccountId == 0) {
			_activeAccountId = currentId;
		} else if (_activeAccountId != currentId) {
			_previousAccountId = _activeAccountId;
			_activeAccountId = currentId;
		}
	}
	Main::Account *target = nullptr;
	Main::Account *fallback = nullptr;
	for (const auto &account : domain.orderedAccounts()) {
		if (account.get() == current || !account->sessionExists()) {
			continue;
		}
		const auto uid = account->session().userId().bare;
		if (!fallback) {
			fallback = account.get();
		}
		if (_previousAccountId != 0 && uid == _previousAccountId) {
			target = account.get();
			break;
		}
	}
	if (!target) {
		target = fallback;
	}
	if (!target) {
		return false;
	}
	const auto targetId = target->session().userId().bare;
	if (currentId) {
		_previousAccountId = currentId;
		_activeAccountId = targetId;
		QSettings s("MakuGram", "MakuGram");
		s.setValue(
			"quickSwitchPrevAccountId",
			QVariant::fromValue(qulonglong(_previousAccountId)));
	}
	QTimer::singleShot(0, [targetId] {
		auto &dom = Core::App().domain();
		if (!dom.started()) {
			return;
		}
		for (const auto &account : dom.orderedAccounts()) {
			if (account->sessionExists()
				&& account->session().userId().bare == targetId) {
				if (const auto window = Core::App().separateWindowFor(
						not_null(account.get()))) {
					window->activate();
				} else {
					dom.maybeActivate(account.get());
				}
				break;
			}
		}
	});
	return true;
}

bool Settings::showAdminLogButtonInTopBar() const {
	return _showAdminLogButtonInTopBar;
}

void Settings::setShowAdminLogButtonInTopBar(bool enabled) {
	if (_showAdminLogButtonInTopBar != enabled) {
		_showAdminLogButtonInTopBar = enabled;
		QSettings s("MakuGram", "MakuGram");
		s.setValue("showAdminLogButtonInTopBar", enabled);
		_showAdminLogButtonInTopBarChanges.fire_copy(enabled);
	}
}

rpl::producer<bool> Settings::showAdminLogButtonInTopBarChanges() const {
	return _showAdminLogButtonInTopBarChanges.events();
}

bool Settings::showMakuGramInMenu() const {
	return _showMakuGramInMenu;
}

void Settings::setShowMakuGramInMenu(bool enabled) {
	if (_showMakuGramInMenu != enabled) {
		_showMakuGramInMenu = enabled;
		QSettings s("MakuGram", "MakuGram");
		s.setValue("showMakuGramInMenu", enabled);
		_showMakuGramInMenuChanges.fire_copy(enabled);
	}
}

rpl::producer<bool> Settings::showMakuGramInMenuChanges() const {
	return _showMakuGramInMenuChanges.events();
}

bool Settings::showFavoriteChannelsInMenu() const {
	return _showFavoriteChannelsInMenu;
}

void Settings::setShowFavoriteChannelsInMenu(bool enabled) {
	if (_showFavoriteChannelsInMenu != enabled) {
		_showFavoriteChannelsInMenu = enabled;
		QSettings s("MakuGram", "MakuGram");
		s.setValue("showFavoriteChannelsInMenu", enabled);
		_showFavoriteChannelsInMenuChanges.fire_copy(enabled);
	}
}

rpl::producer<bool> Settings::showFavoriteChannelsInMenuChanges() const {
	return _showFavoriteChannelsInMenuChanges.events();
}

std::vector<FavoriteChannelEntry> LoadAccountFavoriteEntries(
		const QString &prefix,
		uint64 accountUserId) {
	QSettings s("MakuGram", "MakuGram");
	const auto listKey = u"%1Order_%2"_q.arg(prefix).arg(accountUserId);
	const auto datesKey = u"%1Dates_%2"_q.arg(prefix).arg(accountUserId);
	const auto order = s.value(listKey).toStringList();
	QMap<QString, qint64> dates;
	LoadHiddenDates(datesKey, dates);

	std::vector<FavoriteChannelEntry> result;
	result.reserve(order.size());
	for (const auto &clean : order) {
		if (clean.isEmpty()) {
			continue;
		}
		if (int(result.size()) >= kMaxFavoriteChannels) {
			break;
		}
		QString displayId;
		if (clean.startsWith(u"p:"_q)) {
			displayId = clean;
		} else {
			bool ok = false;
			const auto isNumeric = (clean.toULongLong(&ok) > 0 && ok);
			displayId = isNumeric ? clean : ('@' + clean);
		}
		result.push_back({
			.identifier = displayId,
			.addedAt = dates.value(clean, 0),
		});
	}
	return result;
}

bool AddAccountFavoriteEntry(
		const QString &prefix,
		uint64 accountUserId,
		const QString &identifier) {
	const auto clean = NormalizeHiddenIdentifierKey(identifier);
	if (clean.isEmpty()) {
		return false;
	}
	QSettings s("MakuGram", "MakuGram");
	const auto listKey = u"%1Order_%2"_q.arg(prefix).arg(accountUserId);
	const auto datesKey = u"%1Dates_%2"_q.arg(prefix).arg(accountUserId);
	auto order = s.value(listKey).toStringList();
	if (order.contains(clean) || order.size() >= kMaxFavoriteChannels) {
		return false;
	}
	order.append(clean);
	QMap<QString, qint64> dates;
	LoadHiddenDates(datesKey, dates);
	if (!dates.contains(clean)) {
		dates[clean] = QDateTime::currentSecsSinceEpoch();
	}
	s.setValue(listKey, order);
	SaveHiddenDates(datesKey, dates);
	return true;
}

bool RemoveAccountFavoriteEntry(
		const QString &prefix,
		uint64 accountUserId,
		const QString &identifier) {
	const auto clean = NormalizeHiddenIdentifierKey(identifier);
	if (clean.isEmpty()) {
		return false;
	}
	QSettings s("MakuGram", "MakuGram");
	const auto listKey = u"%1Order_%2"_q.arg(prefix).arg(accountUserId);
	const auto datesKey = u"%1Dates_%2"_q.arg(prefix).arg(accountUserId);
	auto order = s.value(listKey).toStringList();
	if (order.removeAll(clean) <= 0) {
		return false;
	}
	QMap<QString, qint64> dates;
	LoadHiddenDates(datesKey, dates);
	dates.remove(clean);
	s.setValue(listKey, order);
	SaveHiddenDates(datesKey, dates);
	return true;
}

bool MoveAccountFavoriteEntry(
		const QString &prefix,
		uint64 accountUserId,
		int fromIndex,
		int toIndex) {
	QSettings s("MakuGram", "MakuGram");
	const auto listKey = u"%1Order_%2"_q.arg(prefix).arg(accountUserId);
	auto order = s.value(listKey).toStringList();
	if (fromIndex < 0
		|| toIndex < 0
		|| fromIndex >= order.size()
		|| toIndex >= order.size()
		|| fromIndex == toIndex) {
		return false;
	}
	order.move(fromIndex, toIndex);
	s.setValue(listKey, order);
	return true;
}

void SetAccountFavoriteEntries(
		const QString &prefix,
		uint64 accountUserId,
		const QStringList &orderedIdentifiers) {
	QSettings s("MakuGram", "MakuGram");
	const auto listKey = u"%1Order_%2"_q.arg(prefix).arg(accountUserId);
	const auto datesKey = u"%1Dates_%2"_q.arg(prefix).arg(accountUserId);
	QMap<QString, qint64> dates;
	LoadHiddenDates(datesKey, dates);
	QStringList next;
	const auto now = QDateTime::currentSecsSinceEpoch();
	for (const auto &raw : orderedIdentifiers) {
		if (next.size() >= kMaxFavoriteChannels) {
			break;
		}
		const auto clean = NormalizeHiddenIdentifierKey(raw);
		if (!clean.isEmpty() && !next.contains(clean)) {
			next.append(clean);
			if (!dates.contains(clean)) {
				dates[clean] = now;
			}
		}
	}
	for (auto it = dates.begin(); it != dates.end(); ) {
		if (!next.contains(it.key())) {
			it = dates.erase(it);
		} else {
			++it;
		}
	}
	s.setValue(listKey, next);
	SaveHiddenDates(datesKey, dates);
}

std::vector<FavoriteChannelEntry> Settings::favoriteChannelsEntries(uint64 accountUserId) const {
	return LoadAccountFavoriteEntries(u"favoriteChannels"_q, accountUserId);
}

bool Settings::addFavoriteChannel(uint64 accountUserId, const QString &identifier) {
	if (!AddAccountFavoriteEntry(u"favoriteChannels"_q, accountUserId, identifier)) {
		return false;
	}
	_favoriteChannelsChanges.fire(true);
	return true;
}

void Settings::removeFavoriteChannel(uint64 accountUserId, const QString &identifier) {
	if (RemoveAccountFavoriteEntry(u"favoriteChannels"_q, accountUserId, identifier)) {
		_favoriteChannelsChanges.fire(true);
	}
}

void Settings::moveFavoriteChannel(uint64 accountUserId, int fromIndex, int toIndex) {
	if (MoveAccountFavoriteEntry(u"favoriteChannels"_q, accountUserId, fromIndex, toIndex)) {
		_favoriteChannelsChanges.fire(true);
	}
}

void Settings::setFavoriteChannels(uint64 accountUserId, const QStringList &orderedIdentifiers) {
	SetAccountFavoriteEntries(u"favoriteChannels"_q, accountUserId, orderedIdentifiers);
	_favoriteChannelsChanges.fire(true);
}

rpl::producer<bool> Settings::favoriteChannelsChanges() const {
	return _favoriteChannelsChanges.events();
}

bool Settings::showFavoriteChatsInMenu() const {
	return _showFavoriteChatsInMenu;
}

void Settings::setShowFavoriteChatsInMenu(bool enabled) {
	if (_showFavoriteChatsInMenu != enabled) {
		_showFavoriteChatsInMenu = enabled;
		QSettings s("MakuGram", "MakuGram");
		s.setValue("showFavoriteChatsInMenu", enabled);
		_showFavoriteChatsInMenuChanges.fire_copy(enabled);
	}
}

rpl::producer<bool> Settings::showFavoriteChatsInMenuChanges() const {
	return _showFavoriteChatsInMenuChanges.events();
}

std::vector<FavoriteChannelEntry> Settings::favoriteChatsEntries(uint64 accountUserId) const {
	return LoadAccountFavoriteEntries(u"favoriteChats"_q, accountUserId);
}

bool Settings::addFavoriteChat(uint64 accountUserId, const QString &identifier) {
	if (!AddAccountFavoriteEntry(u"favoriteChats"_q, accountUserId, identifier)) {
		return false;
	}
	_favoriteChatsChanges.fire(true);
	return true;
}

void Settings::removeFavoriteChat(uint64 accountUserId, const QString &identifier) {
	if (RemoveAccountFavoriteEntry(u"favoriteChats"_q, accountUserId, identifier)) {
		_favoriteChatsChanges.fire(true);
	}
}

void Settings::moveFavoriteChat(uint64 accountUserId, int fromIndex, int toIndex) {
	if (MoveAccountFavoriteEntry(u"favoriteChats"_q, accountUserId, fromIndex, toIndex)) {
		_favoriteChatsChanges.fire(true);
	}
}

void Settings::setFavoriteChats(uint64 accountUserId, const QStringList &orderedIdentifiers) {
	SetAccountFavoriteEntries(u"favoriteChats"_q, accountUserId, orderedIdentifiers);
	_favoriteChatsChanges.fire(true);
}

rpl::producer<bool> Settings::favoriteChatsChanges() const {
	return _favoriteChatsChanges.events();
}

bool Settings::hideWalletButton() const {
	return _hideWalletButton;
}

void Settings::setHideWalletButton(bool enabled) {
	if (_hideWalletButton != enabled) {
		_hideWalletButton = enabled;
		QSettings s("MakuGram", "MakuGram");
		s.setValue("hideWalletButton", enabled);
		_hideWalletButtonChanges.fire_copy(enabled);
	}
}

rpl::producer<bool> Settings::hideWalletButtonChanges() const {
	return _hideWalletButtonChanges.events();
}

bool Settings::hideMyProfileButton() const {
	return _hideMyProfileButton;
}

void Settings::setHideMyProfileButton(bool enabled) {
	if (_hideMyProfileButton != enabled) {
		_hideMyProfileButton = enabled;
		QSettings s("MakuGram", "MakuGram");
		s.setValue("hideMyProfileButton", enabled);
		_hideMyProfileButtonChanges.fire_copy(enabled);
	}
}

rpl::producer<bool> Settings::hideMyProfileButtonChanges() const {
	return _hideMyProfileButtonChanges.events();
}

bool Settings::hideAddAccountButton() const {
	return _hideAddAccountButton;
}

void Settings::setHideAddAccountButton(bool enabled) {
	if (_hideAddAccountButton != enabled) {
		_hideAddAccountButton = enabled;
		QSettings s("MakuGram", "MakuGram");
		s.setValue("hideAddAccountButton", enabled);
		_hideAddAccountButtonChanges.fire_copy(enabled);
	}
}

rpl::producer<bool> Settings::hideAddAccountButtonChanges() const {
	return _hideAddAccountButtonChanges.events();
}

bool Settings::hideCreateGroupButton() const {
	return _hideCreateGroupButton;
}

void Settings::setHideCreateGroupButton(bool enabled) {
	if (_hideCreateGroupButton != enabled) {
		_hideCreateGroupButton = enabled;
		QSettings s("MakuGram", "MakuGram");
		s.setValue("hideCreateGroupButton", enabled);
		_hideCreateGroupButtonChanges.fire_copy(enabled);
	}
}

rpl::producer<bool> Settings::hideCreateGroupButtonChanges() const {
	return _hideCreateGroupButtonChanges.events();
}

bool Settings::hideCreateChannelButton() const {
	return _hideCreateChannelButton;
}

void Settings::setHideCreateChannelButton(bool enabled) {
	if (_hideCreateChannelButton != enabled) {
		_hideCreateChannelButton = enabled;
		QSettings s("MakuGram", "MakuGram");
		s.setValue("hideCreateChannelButton", enabled);
		_hideCreateChannelButtonChanges.fire_copy(enabled);
	}
}

rpl::producer<bool> Settings::hideCreateChannelButtonChanges() const {
	return _hideCreateChannelButtonChanges.events();
}

bool Settings::hideContactsButton() const {
	return _hideContactsButton;
}

void Settings::setHideContactsButton(bool enabled) {
	if (_hideContactsButton != enabled) {
		_hideContactsButton = enabled;
		QSettings s("MakuGram", "MakuGram");
		s.setValue("hideContactsButton", enabled);
		_hideContactsButtonChanges.fire_copy(enabled);
	}
}

rpl::producer<bool> Settings::hideContactsButtonChanges() const {
	return _hideContactsButtonChanges.events();
}

bool Settings::hideCallsButton() const {
	return _hideCallsButton;
}

void Settings::setHideCallsButton(bool enabled) {
	if (_hideCallsButton != enabled) {
		_hideCallsButton = enabled;
		QSettings s("MakuGram", "MakuGram");
		s.setValue("hideCallsButton", enabled);
		_hideCallsButtonChanges.fire_copy(enabled);
	}
}

rpl::producer<bool> Settings::hideCallsButtonChanges() const {
	return _hideCallsButtonChanges.events();
}

bool Settings::hideNightModeButton() const {
	return _hideNightModeButton;
}

void Settings::setHideNightModeButton(bool enabled) {
	if (_hideNightModeButton != enabled) {
		_hideNightModeButton = enabled;
		QSettings s("MakuGram", "MakuGram");
		s.setValue("hideNightModeButton", enabled);
		_hideNightModeButtonChanges.fire_copy(enabled);
	}
}

rpl::producer<bool> Settings::hideNightModeButtonChanges() const {
	return _hideNightModeButtonChanges.events();
}

bool Settings::hidePhoneNumberInSettings() const {
	return _hidePhoneNumberInSettings || _streamerMode;
}

void Settings::setHidePhoneNumberInSettings(bool enabled) {
	if (_hidePhoneNumberInSettings != enabled) {
		_hidePhoneNumberInSettings = enabled;
		QSettings s("MakuGram", "MakuGram");
		s.setValue("hidePhoneNumberInSettings", enabled);
		_hidePhoneNumberInSettingsChanges.fire_copy(hidePhoneNumberInSettings());
	}
}

rpl::producer<bool> Settings::hidePhoneNumberInSettingsChanges() const {
	return _hidePhoneNumberInSettingsChanges.events();
}

rpl::producer<bool> Settings::hidePhoneNumberInSettingsValue() const {
	return rpl::single(hidePhoneNumberInSettings())
		| rpl::then(_hidePhoneNumberInSettingsChanges.events());
}

bool Settings::forwardWithoutAuthor() const {
	return _forwardWithoutAuthor;
}

void Settings::setForwardWithoutAuthor(bool enabled) {
	if (_forwardWithoutAuthor != enabled) {
		_forwardWithoutAuthor = enabled;
		QSettings s("MakuGram", "MakuGram");
		s.setValue("forwardWithoutAuthor", enabled);
		_forwardWithoutAuthorChanges.fire_copy(enabled);
	}
}

rpl::producer<bool> Settings::forwardWithoutAuthorChanges() const {
	return _forwardWithoutAuthorChanges.events();
}

bool Settings::showMediaResolution() const {
	return _showMediaResolution;
}

void Settings::setShowMediaResolution(bool enabled) {
	if (_showMediaResolution != enabled) {
		_showMediaResolution = enabled;
		QSettings s("MakuGram", "MakuGram");
		s.setValue("showMediaResolution", enabled);
		_showMediaResolutionChanges.fire_copy(enabled);
	}
}

rpl::producer<bool> Settings::showMediaResolutionChanges() const {
	return _showMediaResolutionChanges.events();
}

bool Settings::fullscreenMediaSelection() const {
	return _fullscreenMediaSelection;
}

void Settings::setFullscreenMediaSelection(bool enabled) {
	if (_fullscreenMediaSelection != enabled) {
		_fullscreenMediaSelection = enabled;
		QSettings s("MakuGram", "MakuGram");
		s.setValue("fullscreenMediaSelection", enabled);
		_fullscreenMediaSelectionChanges.fire_copy(enabled);
	}
}

rpl::producer<bool> Settings::fullscreenMediaSelectionChanges() const {
	return _fullscreenMediaSelectionChanges.events();
}

bool Settings::expandMediaSendDialog() const {
	return _expandMediaSendDialog;
}

void Settings::setExpandMediaSendDialog(bool enabled) {
	if (_expandMediaSendDialog != enabled) {
		_expandMediaSendDialog = enabled;
		QSettings s("MakuGram", "MakuGram");
		s.setValue("expandMediaSendDialog", enabled);
		_expandMediaSendDialogChanges.fire_copy(enabled);
	}
}

rpl::producer<bool> Settings::expandMediaSendDialogChanges() const {
	return _expandMediaSendDialogChanges.events();
}

bool Settings::increaseMessageSelectLimit() const {
	return _increaseMessageSelectLimit;
}

void Settings::setIncreaseMessageSelectLimit(bool enabled) {
	if (_increaseMessageSelectLimit != enabled) {
		_increaseMessageSelectLimit = enabled;
		QSettings s("MakuGram", "MakuGram");
		s.setValue("increaseMessageSelectLimit", enabled);
		_increaseMessageSelectLimitChanges.fire_copy(enabled);
	}
}

rpl::producer<bool> Settings::increaseMessageSelectLimitChanges() const {
	return _increaseMessageSelectLimitChanges.events();
}

bool Settings::videoVolumeWheel() const {
	return _videoVolumeWheel;
}

void Settings::setVideoVolumeWheel(bool enabled) {
	if (_videoVolumeWheel != enabled) {
		_videoVolumeWheel = enabled;
		QSettings s("MakuGram", "MakuGram");
		s.setValue("videoVolumeWheel", enabled);
		_videoVolumeWheelChanges.fire_copy(enabled);
	}
}

rpl::producer<bool> Settings::videoVolumeWheelChanges() const {
	return _videoVolumeWheelChanges.events();
}

bool Settings::sendMediaHighQuality() const {
	return _sendMediaHighQuality;
}

void Settings::setSendMediaHighQuality(bool enabled) {
	if (_sendMediaHighQuality != enabled) {
		_sendMediaHighQuality = enabled;
		QSettings s("MakuGram", "MakuGram");
		s.setValue("sendMediaHighQuality", enabled);
		_sendMediaHighQualityChanges.fire_copy(enabled);
		auto way = Core::App().settings().sendFilesWay();
		way.setSendLargePhotos(enabled);
		Core::App().settings().setSendFilesWay(way);
		Core::App().saveSettingsDelayed();
	}
}

rpl::producer<bool> Settings::sendMediaHighQualityChanges() const {
	return _sendMediaHighQualityChanges.events();
}

bool Settings::streamerMode() const {
	return _streamerMode;
}

void Settings::setStreamerMode(bool enabled) {
	if (_streamerMode != enabled) {
		_streamerMode = enabled;
		QSettings s("MakuGram", "MakuGram");
		s.setValue("streamerMode", enabled);
		_streamerModeChanges.fire_copy(enabled);
		_hidePhoneNumberInSettingsChanges.fire_copy(hidePhoneNumberInSettings());
		_showProfileDetailsChanges.fire_copy(showProfileDetails());
		_disableStoriesChanges.fire_copy(disableStories());
	}
}

rpl::producer<bool> Settings::streamerModeChanges() const {
	return _streamerModeChanges.events();
}

rpl::producer<bool> Settings::streamerModeValue() const {
	return rpl::single(_streamerMode) | rpl::then(_streamerModeChanges.events());
}

bool Settings::currencyConverter() const {
	return _currencyConverter;
}

void Settings::setCurrencyConverter(bool enabled) {
	if (_currencyConverter != enabled) {
		_currencyConverter = enabled;
		QSettings s("MakuGram", "MakuGram");
		s.setValue("currencyConverter", enabled);
		_currencyConverterChanges.fire_copy(enabled);
	}
}

rpl::producer<bool> Settings::currencyConverterChanges() const {
	return _currencyConverterChanges.events();
}

QString Settings::currencyConverterTargets() const {
	return _currencyConverterTargets;
}

void Settings::setCurrencyConverterTargets(const QString &targets) {
	if (_currencyConverterTargets != targets) {
		_currencyConverterTargets = targets;
		QSettings s("MakuGram", "MakuGram");
		s.setValue("currencyConverterTargets", targets);
		_currencyConverterTargetsChanges.fire_copy(targets);
	}
}

rpl::producer<QString> Settings::currencyConverterTargetsChanges() const {
	return _currencyConverterTargetsChanges.events();
}

void Settings::parseHiddenUsers() {
	ParseHiddenList(_hiddenUsersRaw, _hiddenUsers);
}

bool Settings::hiddenUsersEnabled() const {
	return _hiddenUsersEnabled;
}

void Settings::setHiddenUsersEnabled(bool enabled) {
	if (_hiddenUsersEnabled != enabled) {
		_hiddenUsersEnabled = enabled;
		QSettings s("MakuGram", "MakuGram");
		s.setValue("hiddenUsersEnabled", enabled);
		notifyHiddenUsersPeersUpdated();
		_hiddenUsersEnabledChanges.fire_copy(enabled);
		_hiddenUsersChanges.fire(true);
	}
}

rpl::producer<bool> Settings::hiddenUsersEnabledChanges() const {
	return _hiddenUsersEnabledChanges.events();
}

QString Settings::hiddenUsersRaw() const {
	return _hiddenUsersRaw;
}

void Settings::setHiddenUsersRaw(const QString &raw) {
	if (_hiddenUsersRaw != raw) {
		_hiddenUsersRaw = raw;
		parseHiddenUsers();
		QSettings s("MakuGram", "MakuGram");
		s.setValue("hiddenUsersRaw", raw);
		notifyHiddenUsersPeersUpdated();
		_hiddenUsersChanges.fire(true);
	}
}

QStringList Settings::hiddenUsersList() const {
	return _hiddenUsers;
}

std::vector<HiddenUserEntry> Settings::hiddenUsersEntries() const {
	return BuildHiddenEntries(_hiddenUsers, _hiddenUsersAddedAt);
}

void Settings::addHiddenUser(const QString &usernameOrId) {
	const auto cleanKey = NormalizeHiddenIdentifierKey(usernameOrId);
	if (cleanKey.isEmpty() || _hiddenUsers.contains(cleanKey)) {
		return;
	}
	if (!_hiddenUsersAddedAt.contains(cleanKey)) {
		_hiddenUsersAddedAt[cleanKey] = QDateTime::currentSecsSinceEpoch();
		SaveHiddenDates(u"hiddenUsersDates"_q, _hiddenUsersAddedAt);
	}
	bool ok = false;
	const auto formatted = (cleanKey.toULongLong(&ok) > 0 && ok)
		? cleanKey
		: ('@' + cleanKey);
	auto raw = _hiddenUsersRaw.trimmed();
	if (!raw.isEmpty()) {
		raw += '\n';
	}
	raw += formatted;
	setHiddenUsersRaw(raw);
}

void Settings::removeHiddenUser(const QString &usernameOrId) {
	const auto clean = NormalizeHiddenIdentifierKey(usernameOrId);
	if (clean.isEmpty()) {
		return;
	}
	if (_hiddenUsersAddedAt.remove(clean) > 0) {
		SaveHiddenDates(u"hiddenUsersDates"_q, _hiddenUsersAddedAt);
	}
	const auto list = _hiddenUsersRaw.split(
		QRegularExpression(u"[\\s,;\\n]+"_q),
		Qt::SkipEmptyParts);
	QStringList remaining;
	for (const auto &item : list) {
		if (NormalizeHiddenIdentifierKey(item) != clean) {
			remaining.append(item.trimmed());
		}
	}
	setHiddenUsersRaw(remaining.join(u"\n"_q));
}

void Settings::toggleUserHidden(const PeerData *peer) {
	if (!peer) {
		return;
	}
	const auto bareId = QString::number(peer->id.value);
	const auto userRawId = QString::number(peer->id.value & PeerId::kChatTypeMask);
	const auto uname = peer->rawUsername().trimmed().toLower();
	const auto rawName = peer->rawName().trimmed();
	if (isUserHidden(peer)) {
		QStringList matchKeys = { userRawId, bareId };
		if (!uname.isEmpty()) {
			matchKeys.append(uname);
		}
		for (const auto &u : peer->usernames()) {
			const auto cleanU = NormalizeHiddenIdentifierKey(u);
			if (!cleanU.isEmpty() && !matchKeys.contains(cleanU)) {
				matchKeys.append(cleanU);
			}
		}
		bool datesChanged = false;
		for (const auto &k : matchKeys) {
			datesChanged |= (_hiddenUsersAddedAt.remove(k) > 0);
		}
		if (datesChanged) {
			SaveHiddenDates(u"hiddenUsersDates"_q, _hiddenUsersAddedAt);
		}
		const auto list = _hiddenUsersRaw.split(
			QRegularExpression(u"[\\s,;\\n]+"_q),
			Qt::SkipEmptyParts);
		QStringList remaining;
		for (const auto &item : list) {
			const auto clean = NormalizeHiddenIdentifierKey(item);
			if (matchKeys.contains(clean)) {
				continue;
			}
			remaining.append(item.trimmed());
		}
		if (!rawName.isEmpty()) {
			_hiddenNames.removeAll(rawName);
		}
		setHiddenUsersRaw(remaining.join(u"\n"_q));
	} else {
		if (!rawName.isEmpty() && !_hiddenNames.contains(rawName)) {
			_hiddenNames.append(rawName);
		}
		const auto identifier = !uname.isEmpty()
			? ('@' + uname)
			: QString::number(peer->id.value & PeerId::kChatTypeMask);
		addHiddenUser(identifier);
	}

	const_cast<PeerData*>(peer)->invalidateEmptyUserpic();
	const_cast<PeerData*>(peer)->session().changes().peerUpdated(
		const_cast<PeerData*>(peer),
		Data::PeerUpdate::Flag::Name
			| Data::PeerUpdate::Flag::Photo
			| Data::PeerUpdate::Flag::Username);
}

bool Settings::isMentionHidden(const QString &usernameOrName, uint64 userId) const {
	if (!_hiddenUsersEnabled || _hiddenUsers.isEmpty()) {
		return false;
	}
	if (userId != 0) {
		const auto idStr = QString::number(userId);
		const auto rawStr = QString::number(userId & PeerId::kChatTypeMask);
		for (const auto &entry : _hiddenUsers) {
			if (entry == idStr || entry == rawStr) {
				return true;
			}
		}
	}
	if (!usernameOrName.isEmpty()) {
		auto clean = usernameOrName.trimmed().toLower();
		if (clean.startsWith('@')) {
			clean.remove(0, 1);
		}
		for (const auto &entry : _hiddenUsers) {
			auto u = entry.trimmed().toLower();
			if (u.startsWith('@')) {
				u.remove(0, 1);
			}
			if (u == clean) {
				return true;
			}
		}
		for (const auto &name : _hiddenNames) {
			if (name.trimmed().toLower() == clean) {
				return true;
			}
		}
	}
	return false;
}

const QStringList &Settings::hiddenNamesList() const {
	return _hiddenNames;
}

bool Settings::isUserHidden(const PeerData *peer) const {
	if (!_hiddenUsersEnabled || !peer || _hiddenUsers.isEmpty()) {
		return false;
	}
	const auto bareId = QString::number(peer->id.value);
	const auto userRawId = QString::number(peer->id.value & PeerId::kChatTypeMask);
	const auto uname = peer->rawUsername().trimmed().toLower();

	for (const auto &entry : _hiddenUsers) {
		if (entry == userRawId || entry == bareId) {
			return true;
		}
		if (!uname.isEmpty() && entry == uname) {
			return true;
		}
		for (const auto &u : peer->usernames()) {
			auto cleanU = u.trimmed().toLower();
			if (cleanU.startsWith('@')) {
				cleanU.remove(0, 1);
			}
			if (entry == cleanU) {
				return true;
			}
		}
	}
	return false;
}

rpl::producer<bool> Settings::hiddenUsersChanges() const {
	return _hiddenUsersChanges.events();
}

void Settings::parseFullHiddenUsers() {
	ParseHiddenList(_fullHiddenUsersRaw, _fullHiddenUsers);
}

bool Settings::fullHiddenUsersEnabled() const {
	return _fullHiddenUsersEnabled;
}

void Settings::setFullHiddenUsersEnabled(bool enabled) {
	if (_fullHiddenUsersEnabled != enabled) {
		_fullHiddenUsersEnabled = enabled;
		QSettings s("MakuGram", "MakuGram");
		s.setValue("fullHiddenUsersEnabled", enabled);
		notifyHiddenUsersPeersUpdated();
		_fullHiddenUsersEnabledChanges.fire_copy(enabled);
		_fullHiddenUsersChanges.fire(true);
	}
}

rpl::producer<bool> Settings::fullHiddenUsersEnabledChanges() const {
	return _fullHiddenUsersEnabledChanges.events();
}

QString Settings::fullHiddenUsersRaw() const {
	return _fullHiddenUsersRaw;
}

void Settings::setFullHiddenUsersRaw(const QString &raw) {
	if (_fullHiddenUsersRaw != raw) {
		_fullHiddenUsersRaw = raw;
		parseFullHiddenUsers();
		QSettings s("MakuGram", "MakuGram");
		s.setValue("fullHiddenUsersRaw", raw);
		notifyHiddenUsersPeersUpdated();
		_fullHiddenUsersChanges.fire(true);
	}
}

QStringList Settings::fullHiddenUsersList() const {
	return _fullHiddenUsers;
}

std::vector<HiddenUserEntry> Settings::fullHiddenUsersEntries() const {
	return BuildHiddenEntries(_fullHiddenUsers, _fullHiddenUsersAddedAt);
}

void Settings::addFullHiddenUser(const QString &usernameOrId) {
	const auto cleanKey = NormalizeHiddenIdentifierKey(usernameOrId);
	if (cleanKey.isEmpty() || _fullHiddenUsers.contains(cleanKey)) {
		return;
	}
	if (!_fullHiddenUsersAddedAt.contains(cleanKey)) {
		_fullHiddenUsersAddedAt[cleanKey] = QDateTime::currentSecsSinceEpoch();
		SaveHiddenDates(u"fullHiddenUsersDates"_q, _fullHiddenUsersAddedAt);
	}
	bool ok = false;
	const auto formatted = (cleanKey.toULongLong(&ok) > 0 && ok)
		? cleanKey
		: ('@' + cleanKey);
	auto raw = _fullHiddenUsersRaw.trimmed();
	if (!raw.isEmpty()) {
		raw += '\n';
	}
	raw += formatted;
	setFullHiddenUsersRaw(raw);
}

void Settings::removeFullHiddenUser(const QString &usernameOrId) {
	const auto clean = NormalizeHiddenIdentifierKey(usernameOrId);
	if (clean.isEmpty()) {
		return;
	}
	if (_fullHiddenUsersAddedAt.remove(clean) > 0) {
		SaveHiddenDates(u"fullHiddenUsersDates"_q, _fullHiddenUsersAddedAt);
	}
	const auto list = _fullHiddenUsersRaw.split(
		QRegularExpression(u"[\\s,;\\n]+"_q),
		Qt::SkipEmptyParts);
	QStringList remaining;
	for (const auto &item : list) {
		if (NormalizeHiddenIdentifierKey(item) != clean) {
			remaining.append(item.trimmed());
		}
	}
	setFullHiddenUsersRaw(remaining.join(u"\n"_q));
}

void Settings::toggleUserFullHidden(const PeerData *peer) {
	if (!peer || peer->isSelf()) {
		return;
	}
	const auto bareId = QString::number(peer->id.value);
	const auto userRawId = QString::number(peer->id.value & PeerId::kChatTypeMask);
	const auto uname = peer->rawUsername().trimmed().toLower();
	if (isUserFullHidden(peer)) {
		QStringList matchKeys = { userRawId, bareId };
		if (!uname.isEmpty()) {
			matchKeys.append(uname);
		}
		for (const auto &u : peer->usernames()) {
			const auto cleanU = NormalizeHiddenIdentifierKey(u);
			if (!cleanU.isEmpty() && !matchKeys.contains(cleanU)) {
				matchKeys.append(cleanU);
			}
		}
		bool datesChanged = false;
		for (const auto &k : matchKeys) {
			datesChanged |= (_fullHiddenUsersAddedAt.remove(k) > 0);
		}
		if (datesChanged) {
			SaveHiddenDates(u"fullHiddenUsersDates"_q, _fullHiddenUsersAddedAt);
		}
		const auto list = _fullHiddenUsersRaw.split(
			QRegularExpression(u"[\\s,;\\n]+"_q),
			Qt::SkipEmptyParts);
		QStringList remaining;
		for (const auto &item : list) {
			const auto clean = NormalizeHiddenIdentifierKey(item);
			if (matchKeys.contains(clean)) {
				continue;
			}
			remaining.append(item.trimmed());
		}
		setFullHiddenUsersRaw(remaining.join(u"\n"_q));
	} else {
		const auto identifier = !uname.isEmpty()
			? ('@' + uname)
			: QString::number(peer->id.value & PeerId::kChatTypeMask);
		addFullHiddenUser(identifier);
	}
}

bool Settings::isUserFullHidden(const PeerData *peer) const {
	if (!_fullHiddenUsersEnabled || !peer || peer->isSelf() || _fullHiddenUsers.isEmpty()) {
		return false;
	}
	const auto bareId = QString::number(peer->id.value);
	const auto userRawId = QString::number(peer->id.value & PeerId::kChatTypeMask);
	const auto uname = peer->rawUsername().trimmed().toLower();

	for (const auto &entry : _fullHiddenUsers) {
		if (entry == userRawId || entry == bareId) {
			return true;
		}
		if (!uname.isEmpty() && entry == uname) {
			return true;
		}
		for (const auto &u : peer->usernames()) {
			auto cleanU = u.trimmed().toLower();
			if (cleanU.startsWith('@')) {
				cleanU.remove(0, 1);
			}
			if (entry == cleanU) {
				return true;
			}
		}
	}
	return false;
}

rpl::producer<bool> Settings::fullHiddenUsersChanges() const {
	return _fullHiddenUsersChanges.events();
}

int Settings::hiddenUsersVersion() const {
	return _hiddenUsersVersion;
}

void Settings::notifyHiddenUsersPeersUpdated() {
	++_hiddenUsersVersion;
	if (!Core::IsAppLaunched()) {
		return;
	}
	auto &domain = Core::App().domain();
	if (!domain.started()) {
		return;
	}
	for (const auto &account : domain.orderedAccounts()) {
		if (!account->sessionExists()) {
			continue;
		}
		auto &session = account->session();
		session.data().enumerateUsers([&](not_null<UserData*> user) {
			session.changes().peerUpdated(
				user,
				Data::PeerUpdate::Flag::Name | Data::PeerUpdate::Flag::Photo);
		});
	}
}

bool Settings::contextMenuHidden(ContextMenuFlag flag) const {
	return (_contextMenuHiddenMask & (uint64(1) << uint32(flag))) != 0;
}

void Settings::setContextMenuHidden(ContextMenuFlag flag, bool hidden) {
	const auto bit = (uint64(1) << uint32(flag));
	const auto updated = hidden
		? (_contextMenuHiddenMask | bit)
		: (_contextMenuHiddenMask & ~bit);
	if (_contextMenuHiddenMask != updated) {
		_contextMenuHiddenMask = updated;
		QSettings s("MakuGram", "MakuGram");
		s.setValue("contextMenuHiddenMask", QVariant::fromValue(qulonglong(_contextMenuHiddenMask)));
		_contextMenuHiddenChanges.fire_copy(_contextMenuHiddenMask);
	}
}

int Settings::hiddenTextActionsCount() const {
	constexpr ContextMenuFlag kTextFlags[] = {
		ContextMenuFlag::TextUndo,
		ContextMenuFlag::TextRedo,
		ContextMenuFlag::TextCut,
		ContextMenuFlag::TextCopy,
		ContextMenuFlag::TextPaste,
		ContextMenuFlag::TextDelete,
		ContextMenuFlag::TextSelectAll,
	};
	int count = 0;
	for (const auto f : kTextFlags) {
		if (contextMenuHidden(f)) {
			++count;
		}
	}
	return count;
}

rpl::producer<uint64> Settings::contextMenuHiddenChanges() const {
	return _contextMenuHiddenChanges.events();
}

bool Settings::promoteFormattingMenu() const {
	return _promoteFormattingMenu;
}

void Settings::setPromoteFormattingMenu(bool enabled) {
	if (_promoteFormattingMenu != enabled) {
		_promoteFormattingMenu = enabled;
		QSettings s("MakuGram", "MakuGram");
		s.setValue("promoteFormattingMenu", enabled);
		_promoteFormattingMenuChanges.fire_copy(enabled);
	}
}

rpl::producer<bool> Settings::promoteFormattingMenuChanges() const {
	return _promoteFormattingMenuChanges.events();
}

bool Settings::showGhostModeInMenu() const {
	return _showGhostModeInMenu;
}

void Settings::setShowGhostModeInMenu(bool enabled) {
	if (_showGhostModeInMenu != enabled) {
		_showGhostModeInMenu = enabled;
		QSettings s("MakuGram", "MakuGram");
		s.setValue("showGhostModeInMenu", enabled);
		_showGhostModeInMenuChanges.fire_copy(enabled);
	}
}

rpl::producer<bool> Settings::showGhostModeInMenuChanges() const {
	return _showGhostModeInMenuChanges.events();
}

bool Settings::showStreamerModeInMenu() const {
	return _showStreamerModeInMenu;
}

void Settings::setShowStreamerModeInMenu(bool enabled) {
	if (_showStreamerModeInMenu != enabled) {
		_showStreamerModeInMenu = enabled;
		QSettings s("MakuGram", "MakuGram");
		s.setValue("showStreamerModeInMenu", enabled);
		_showStreamerModeInMenuChanges.fire_copy(enabled);
	}
}

rpl::producer<bool> Settings::showStreamerModeInMenuChanges() const {
	return _showStreamerModeInMenuChanges.events();
}

bool Settings::isAllGhostModeEnabled() const {
	return _ghostHideOnline
		&& _ghostMarkRead
		&& _ghostHideStoriesView
		&& _hideTypingStatus;
}

void Settings::setAllGhostMode(bool enabled) {
	setGhostHideOnline(enabled);
	setGhostMarkRead(enabled);
	setGhostHideStoriesView(enabled);
	setHideTypingStatus(enabled);
	setGhostMode(enabled);
}

bool Settings::replyPrivatelyEnabled() const {
	return _replyPrivatelyEnabled;
}

void Settings::setReplyPrivatelyEnabled(bool enabled) {
	if (_replyPrivatelyEnabled != enabled) {
		_replyPrivatelyEnabled = enabled;
		QSettings s("MakuGram", "MakuGram");
		s.setValue("replyPrivatelyEnabled", enabled);
		_replyPrivatelyEnabledChanges.fire_copy(enabled);
	}
}

rpl::producer<bool> Settings::replyPrivatelyEnabledChanges() const {
	return _replyPrivatelyEnabledChanges.events();
}

bool Settings::showChannelForwards() const {
	return _showChannelForwards;
}

void Settings::setShowChannelForwards(bool enabled) {
	if (_showChannelForwards != enabled) {
		_showChannelForwards = enabled;
		QSettings s("MakuGram", "MakuGram");
		s.setValue("showChannelForwards", enabled);
		_showChannelForwardsChanges.fire_copy(enabled);
	}
}

rpl::producer<bool> Settings::showChannelForwardsChanges() const {
	return _showChannelForwardsChanges.events();
}

bool Settings::recentReadPostsEnabled() const {
	return _recentReadPostsEnabled;
}

void Settings::setRecentReadPostsEnabled(bool enabled) {
	if (_recentReadPostsEnabled != enabled) {
		_recentReadPostsEnabled = enabled;
		QSettings s("MakuGram", "MakuGram");
		s.setValue("recentReadPostsEnabled", enabled);
		_recentReadPostsEnabledChanges.fire_copy(enabled);
	}
}

rpl::producer<bool> Settings::recentReadPostsEnabledChanges() const {
	return _recentReadPostsEnabledChanges.events();
}

int Settings::recentReadPostsRetentionHours() const {
	return _recentReadPostsRetentionHours;
}

void Settings::setRecentReadPostsRetentionHours(int hours) {
	if (hours != 24 && hours != 72 && hours != 168) {
		hours = 168;
	}
	if (_recentReadPostsRetentionHours != hours) {
		_recentReadPostsRetentionHours = hours;
		QSettings s("MakuGram", "MakuGram");
		s.setValue("recentReadPostsRetentionHours", hours);
		_recentReadPostsRetentionHoursChanges.fire_copy(hours);
	}
}

rpl::producer<int> Settings::recentReadPostsRetentionHoursChanges() const {
	return _recentReadPostsRetentionHoursChanges.events();
}

void BlurImageStrong(QImage &image) {
	if (image.isNull() || image.width() <= 0 || image.height() <= 0) {
		return;
	}
	const auto origSize = image.size();
	const auto minDim = std::min(origSize.width(), origSize.height());
	const auto smallDim = std::clamp(minDim / 16, 2, 6);
	const auto midDim = std::clamp(minDim / 4, 8, 20);
	image = image.scaled(smallDim, smallDim, Qt::IgnoreAspectRatio, Qt::SmoothTransformation)
		.scaled(midDim, midDim, Qt::IgnoreAspectRatio, Qt::SmoothTransformation)
		.scaled(origSize, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
}

} // namespace MakuGram

int MaxSelectedItemsLimit() {
	return MakuGram::Settings::instance().increaseMessageSelectLimit()
		? ExpandedMaxSelectedItems
		: DefaultMaxSelectedItems;
}
