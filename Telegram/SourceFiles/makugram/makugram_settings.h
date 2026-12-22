/*
This file is part of MakuGram,
a custom Telegram Desktop client fork.
*/
#pragma once

#include "rpl/event_stream.h"
#include "rpl/producer.h"
#include <QtCore/QString>
#include <QtCore/QStringList>
#include <QtCore/QMap>
#include <QtCore/QRegularExpression>
#include <optional>
#include <vector>

class QImage;
class PeerData;

namespace MakuGram {

void BlurImageStrong(QImage &image);

enum class PatternType {
	Exact,
	Prefix,
	Suffix,
	Contains,
	Regex,
};

struct SpamPattern {
	QString raw;
	QString clean;
	QString stem;
	std::vector<QString> variants;
	PatternType type = PatternType::Exact;
	QRegularExpression regex;
};

struct HiddenUserEntry {
	QString identifier;
	qint64 addedAt = 0;
};

struct FavoriteChannelEntry {
	QString identifier;
	qint64 addedAt = 0;
};

struct LiveWallpaperEntry {
	QString filePath;
	double cropX = 0.0;
	double cropY = 0.0;
	double cropW = 1.0;
	double cropH = 1.0;
	int dimPercent = 20;
	bool stretch = false;

	bool operator==(const LiveWallpaperEntry &other) const = default;
};

inline constexpr auto kMaxFavoriteChannels = 10;

[[nodiscard]] QString NormalizeRussianText(const QString &text);
[[nodiscard]] QString RussianStem(const QString &word);
[[nodiscard]] std::vector<QString> GenerateWordVariants(const QString &clean);

class Settings final {
public:
	static Settings &instance();

	[[nodiscard]] bool hideMessagesFromBlocked() const;
	void setHideMessagesFromBlocked(bool hide);
	[[nodiscard]] rpl::producer<bool> hideMessagesFromBlockedChanges() const;

	[[nodiscard]] bool quickBanInRequests() const;
	void setQuickBanInRequests(bool enabled);
	[[nodiscard]] rpl::producer<bool> quickBanInRequestsChanges() const;

	[[nodiscard]] bool massJoinRequests() const;
	void setMassJoinRequests(bool enabled);
	[[nodiscard]] rpl::producer<bool> massJoinRequestsChanges() const;

	[[nodiscard]] bool massBanSelectedMessages() const;
	void setMassBanSelectedMessages(bool enabled);
	[[nodiscard]] rpl::producer<bool> massBanSelectedMessagesChanges() const;

	[[nodiscard]] bool autoRefreshChannelSubscribers() const;
	void setAutoRefreshChannelSubscribers(bool enabled);
	[[nodiscard]] rpl::producer<bool> autoRefreshChannelSubscribersChanges() const;

	[[nodiscard]] bool alwaysZoomMediaToScreen() const;
	void setAlwaysZoomMediaToScreen(bool enabled);
	[[nodiscard]] rpl::producer<bool> alwaysZoomMediaToScreenChanges() const;

	[[nodiscard]] bool showExactTime() const;
	void setShowExactTime(bool enabled);
	[[nodiscard]] rpl::producer<bool> showExactTimeChanges() const;

	[[nodiscard]] bool spamFilterEnabled() const;
	void setSpamFilterEnabled(bool enabled);
	[[nodiscard]] rpl::producer<bool> spamFilterEnabledChanges() const;

	[[nodiscard]] bool filterSpamInSearch() const;
	void setFilterSpamInSearch(bool enabled);
	[[nodiscard]] rpl::producer<bool> filterSpamInSearchChanges() const;

	[[nodiscard]] QString spamKeywords() const;
	void setSpamKeywords(const QString &keywords);
	[[nodiscard]] rpl::producer<QString> spamKeywordsChanges() const;
	[[nodiscard]] const std::vector<QString> &spamKeywordsList() const;
	[[nodiscard]] const std::vector<SpamPattern> &spamPatterns() const;

	[[nodiscard]] bool showNewbieBadge() const;
	void setShowNewbieBadge(bool enabled);
	[[nodiscard]] rpl::producer<bool> showNewbieBadgeChanges() const;

	[[nodiscard]] int newbiePeriodDays() const;
	void setNewbiePeriodDays(int days);
	[[nodiscard]] rpl::producer<int> newbiePeriodDaysChanges() const;

	[[nodiscard]] bool showProfileDetails() const;
	void setShowProfileDetails(bool enabled);
	[[nodiscard]] rpl::producer<bool> showProfileDetailsChanges() const;

	[[nodiscard]] bool ghostMode() const;
	void setGhostMode(bool enabled);
	[[nodiscard]] rpl::producer<bool> ghostModeChanges() const;

	[[nodiscard]] bool ghostHideOnline() const;
	void setGhostHideOnline(bool enabled);
	[[nodiscard]] rpl::producer<bool> ghostHideOnlineChanges() const;

	[[nodiscard]] bool ghostMarkRead() const;
	void setGhostMarkRead(bool enabled);
	[[nodiscard]] rpl::producer<bool> ghostMarkReadChanges() const;

	[[nodiscard]] bool ghostHideStoriesView() const;
	void setGhostHideStoriesView(bool enabled);
	[[nodiscard]] rpl::producer<bool> ghostHideStoriesViewChanges() const;

	[[nodiscard]] bool hideTypingStatus() const;
	void setHideTypingStatus(bool enabled);
	[[nodiscard]] rpl::producer<bool> hideTypingStatusChanges() const;

	[[nodiscard]] bool bypassRestrictedContent() const;
	void setBypassRestrictedContent(bool enabled);
	[[nodiscard]] rpl::producer<bool> bypassRestrictedContentChanges() const;

	[[nodiscard]] bool showUnreadFilterButton() const;
	void setShowUnreadFilterButton(bool enabled);
	[[nodiscard]] rpl::producer<bool> showUnreadFilterButtonChanges() const;

	[[nodiscard]] bool unreadOnlyActive() const;
	void setUnreadOnlyActive(bool active);
	[[nodiscard]] rpl::producer<bool> unreadOnlyActiveChanges() const;

	[[nodiscard]] bool showArchiveButtonInTopBar() const;
	void setShowArchiveButtonInTopBar(bool enabled);
	[[nodiscard]] rpl::producer<bool> showArchiveButtonInTopBarChanges() const;

	[[nodiscard]] bool quickMassDeleteMyMessages() const;
	void setQuickMassDeleteMyMessages(bool enabled);
	[[nodiscard]] rpl::producer<bool> quickMassDeleteMyMessagesChanges() const;

	[[nodiscard]] bool searchUserMessagesInChat() const;
	void setSearchUserMessagesInChat(bool enabled);
	[[nodiscard]] rpl::producer<bool> searchUserMessagesInChatChanges() const;

	[[nodiscard]] bool compactChatList() const;
	void setCompactChatList(bool enabled);
	[[nodiscard]] rpl::producer<bool> compactChatListChanges() const;

	[[nodiscard]] bool disableReactionNotifications() const;
	void setDisableReactionNotifications(bool enabled);
	[[nodiscard]] rpl::producer<bool> disableReactionNotificationsChanges() const;

	[[nodiscard]] bool liveWallpapersEnabled() const;
	void setLiveWallpapersEnabled(bool enabled);
	[[nodiscard]] rpl::producer<bool> liveWallpapersEnabledChanges() const;

	[[nodiscard]] bool liveWallpapersKeepPlayingMinimized() const;
	void setLiveWallpapersKeepPlayingMinimized(bool enabled);
	[[nodiscard]] rpl::producer<bool> liveWallpapersKeepPlayingMinimizedChanges() const;

	[[nodiscard]] QString liveWallpapersDir() const;
	[[nodiscard]] qint64 liveWallpapersCacheSizeBytes() const;
	[[nodiscard]] qint64 liveWallpapersUnusedCacheSizeBytes() const;
	qint64 clearUnusedLiveWallpapers();
	void clearAllLiveWallpapers();
	bool removeLiveWallpaperFileFromCache(const QString &filePath);
	[[nodiscard]] std::optional<LiveWallpaperEntry> liveWallpaperForChat(uint64 accountUserId, uint64 peerId) const;
	[[nodiscard]] std::optional<LiveWallpaperEntry> ownLiveWallpaperForChat(uint64 accountUserId, uint64 peerId) const;
	[[nodiscard]] std::optional<LiveWallpaperEntry> globalLiveWallpaper() const;
	void setLiveWallpaperForChat(uint64 accountUserId, uint64 peerId, const LiveWallpaperEntry &entry);
	void removeLiveWallpaperForChat(uint64 accountUserId, uint64 peerId);
	void setGlobalLiveWallpaper(const LiveWallpaperEntry &entry);
	void removeGlobalLiveWallpaper();
	[[nodiscard]] rpl::producer<bool> liveWallpapersChanges() const;

	[[nodiscard]] bool disableStories() const;
	void setDisableStories(bool enabled);
	[[nodiscard]] rpl::producer<bool> disableStoriesChanges() const;

	[[nodiscard]] bool disableNewsFeed() const;
	void setDisableNewsFeed(bool enabled);
	[[nodiscard]] rpl::producer<bool> disableNewsFeedChanges() const;

	[[nodiscard]] bool showProxyInMenu() const;
	void setShowProxyInMenu(bool enabled);
	[[nodiscard]] rpl::producer<bool> showProxyInMenuChanges() const;

	[[nodiscard]] bool quickAccountSwitch() const;
	void setQuickAccountSwitch(bool enabled);
	[[nodiscard]] rpl::producer<bool> quickAccountSwitchChanges() const;
	void recordActiveAccount(uint64 userId);
	bool switchToPreviousAccount();

	[[nodiscard]] bool showAdminLogButtonInTopBar() const;
	void setShowAdminLogButtonInTopBar(bool enabled);
	[[nodiscard]] rpl::producer<bool> showAdminLogButtonInTopBarChanges() const;

	[[nodiscard]] bool showMakuGramInMenu() const;
	void setShowMakuGramInMenu(bool enabled);
	[[nodiscard]] rpl::producer<bool> showMakuGramInMenuChanges() const;

	[[nodiscard]] bool showFavoriteChannelsInMenu() const;
	void setShowFavoriteChannelsInMenu(bool enabled);
	[[nodiscard]] rpl::producer<bool> showFavoriteChannelsInMenuChanges() const;

	[[nodiscard]] std::vector<FavoriteChannelEntry> favoriteChannelsEntries(uint64 accountUserId) const;
	bool addFavoriteChannel(uint64 accountUserId, const QString &identifier);
	void removeFavoriteChannel(uint64 accountUserId, const QString &identifier);
	void moveFavoriteChannel(uint64 accountUserId, int fromIndex, int toIndex);
	void setFavoriteChannels(uint64 accountUserId, const QStringList &orderedIdentifiers);
	[[nodiscard]] rpl::producer<bool> favoriteChannelsChanges() const;

	[[nodiscard]] bool showFavoriteChatsInMenu() const;
	void setShowFavoriteChatsInMenu(bool enabled);
	[[nodiscard]] rpl::producer<bool> showFavoriteChatsInMenuChanges() const;

	[[nodiscard]] std::vector<FavoriteChannelEntry> favoriteChatsEntries(uint64 accountUserId) const;
	bool addFavoriteChat(uint64 accountUserId, const QString &identifier);
	void removeFavoriteChat(uint64 accountUserId, const QString &identifier);
	void moveFavoriteChat(uint64 accountUserId, int fromIndex, int toIndex);
	void setFavoriteChats(uint64 accountUserId, const QStringList &orderedIdentifiers);
	[[nodiscard]] rpl::producer<bool> favoriteChatsChanges() const;

	[[nodiscard]] bool hideWalletButton() const;
	void setHideWalletButton(bool enabled);
	[[nodiscard]] rpl::producer<bool> hideWalletButtonChanges() const;

	[[nodiscard]] bool hideMyProfileButton() const;
	void setHideMyProfileButton(bool enabled);
	[[nodiscard]] rpl::producer<bool> hideMyProfileButtonChanges() const;

	[[nodiscard]] bool hideAddAccountButton() const;
	void setHideAddAccountButton(bool enabled);
	[[nodiscard]] rpl::producer<bool> hideAddAccountButtonChanges() const;

	[[nodiscard]] bool hideCreateGroupButton() const;
	void setHideCreateGroupButton(bool enabled);
	[[nodiscard]] rpl::producer<bool> hideCreateGroupButtonChanges() const;

	[[nodiscard]] bool hideCreateChannelButton() const;
	void setHideCreateChannelButton(bool enabled);
	[[nodiscard]] rpl::producer<bool> hideCreateChannelButtonChanges() const;

	[[nodiscard]] bool hideContactsButton() const;
	void setHideContactsButton(bool enabled);
	[[nodiscard]] rpl::producer<bool> hideContactsButtonChanges() const;

	[[nodiscard]] bool hideCallsButton() const;
	void setHideCallsButton(bool enabled);
	[[nodiscard]] rpl::producer<bool> hideCallsButtonChanges() const;

	[[nodiscard]] bool hideNightModeButton() const;
	void setHideNightModeButton(bool enabled);
	[[nodiscard]] rpl::producer<bool> hideNightModeButtonChanges() const;

	[[nodiscard]] bool hidePhoneNumberInSettings() const;
	void setHidePhoneNumberInSettings(bool enabled);
	[[nodiscard]] rpl::producer<bool> hidePhoneNumberInSettingsChanges() const;
	[[nodiscard]] rpl::producer<bool> hidePhoneNumberInSettingsValue() const;

	[[nodiscard]] bool forwardWithoutAuthor() const;
	void setForwardWithoutAuthor(bool enabled);
	[[nodiscard]] rpl::producer<bool> forwardWithoutAuthorChanges() const;

	[[nodiscard]] bool showMediaResolution() const;
	void setShowMediaResolution(bool enabled);
	[[nodiscard]] rpl::producer<bool> showMediaResolutionChanges() const;

	[[nodiscard]] bool fullscreenMediaSelection() const;
	void setFullscreenMediaSelection(bool enabled);
	[[nodiscard]] rpl::producer<bool> fullscreenMediaSelectionChanges() const;

	[[nodiscard]] bool expandMediaSendDialog() const;
	void setExpandMediaSendDialog(bool enabled);
	[[nodiscard]] rpl::producer<bool> expandMediaSendDialogChanges() const;

	[[nodiscard]] bool increaseMessageSelectLimit() const;
	void setIncreaseMessageSelectLimit(bool enabled);
	[[nodiscard]] rpl::producer<bool> increaseMessageSelectLimitChanges() const;

	[[nodiscard]] bool videoVolumeWheel() const;
	void setVideoVolumeWheel(bool enabled);
	[[nodiscard]] rpl::producer<bool> videoVolumeWheelChanges() const;

	[[nodiscard]] bool sendMediaHighQuality() const;
	void setSendMediaHighQuality(bool enabled);
	[[nodiscard]] rpl::producer<bool> sendMediaHighQualityChanges() const;

	[[nodiscard]] bool streamerMode() const;
	void setStreamerMode(bool enabled);
	[[nodiscard]] rpl::producer<bool> streamerModeChanges() const;
	[[nodiscard]] rpl::producer<bool> streamerModeValue() const;

	[[nodiscard]] bool currencyConverter() const;
	void setCurrencyConverter(bool enabled);
	[[nodiscard]] rpl::producer<bool> currencyConverterChanges() const;

	[[nodiscard]] QString currencyConverterTargets() const;
	void setCurrencyConverterTargets(const QString &targets);
	[[nodiscard]] rpl::producer<QString> currencyConverterTargetsChanges() const;

	[[nodiscard]] bool hiddenUsersEnabled() const;
	void setHiddenUsersEnabled(bool enabled);
	[[nodiscard]] rpl::producer<bool> hiddenUsersEnabledChanges() const;

	[[nodiscard]] QString hiddenUsersRaw() const;
	void setHiddenUsersRaw(const QString &raw);
	[[nodiscard]] QStringList hiddenUsersList() const;
	[[nodiscard]] std::vector<HiddenUserEntry> hiddenUsersEntries() const;
	void addHiddenUser(const QString &usernameOrId);
	void removeHiddenUser(const QString &usernameOrId);
	void toggleUserHidden(const PeerData *peer);
	[[nodiscard]] bool isUserHidden(const PeerData *peer) const;
	[[nodiscard]] bool isMentionHidden(const QString &usernameOrName, uint64 userId = 0) const;
	[[nodiscard]] const QStringList &hiddenNamesList() const;
	[[nodiscard]] rpl::producer<bool> hiddenUsersChanges() const;

	[[nodiscard]] bool fullHiddenUsersEnabled() const;
	void setFullHiddenUsersEnabled(bool enabled);
	[[nodiscard]] rpl::producer<bool> fullHiddenUsersEnabledChanges() const;

	[[nodiscard]] QString fullHiddenUsersRaw() const;
	void setFullHiddenUsersRaw(const QString &raw);
	[[nodiscard]] QStringList fullHiddenUsersList() const;
	[[nodiscard]] std::vector<HiddenUserEntry> fullHiddenUsersEntries() const;
	void addFullHiddenUser(const QString &usernameOrId);
	void removeFullHiddenUser(const QString &usernameOrId);
	void toggleUserFullHidden(const PeerData *peer);
	[[nodiscard]] bool isUserFullHidden(const PeerData *peer) const;
	[[nodiscard]] rpl::producer<bool> fullHiddenUsersChanges() const;
	[[nodiscard]] int hiddenUsersVersion() const;

	enum class ContextMenuFlag : uint32 {
		MsgReply = 0,
		MsgPin = 1,
		MsgForward = 2,
		MsgCopyLink = 3,
		MsgReport = 4,
		MsgSelect = 5,
		TextUndo = 6,
		TextRedo = 7,
		TextCut = 8,
		TextCopy = 9,
		TextPaste = 10,
		TextDelete = 11,
		TextSelectAll = 12,
		LeftNewWindow = 13,
		LeftMarkRead = 14,
		LeftBlock = 15,
		LeftClearHistory = 16,
		TopStoriesArchive = 17,
		TopBoost = 18,
		TopCreateTodo = 19,
		TopClearHistory = 20,
		TopExportHistory = 21,
		TopDirectMessages = 22,
		TopReport = 23,
		LeftAddToFolder = 24,
		FmtBold = 25,
		FmtItalic = 26,
		FmtUnderline = 27,
		FmtStrikeOut = 28,
		FmtBlockquote = 29,
		FmtMonospace = 30,
		FmtSpoiler = 31,
		FmtCreateLink = 32,
		FmtDate = 33,
		FmtClear = 34,
	};

	[[nodiscard]] bool contextMenuHidden(ContextMenuFlag flag) const;
	void setContextMenuHidden(ContextMenuFlag flag, bool hidden);
	[[nodiscard]] int hiddenTextActionsCount() const;
	[[nodiscard]] rpl::producer<uint64> contextMenuHiddenChanges() const;

	[[nodiscard]] bool promoteFormattingMenu() const;
	void setPromoteFormattingMenu(bool enabled);
	[[nodiscard]] rpl::producer<bool> promoteFormattingMenuChanges() const;

	[[nodiscard]] bool showGhostModeInMenu() const;
	void setShowGhostModeInMenu(bool enabled);
	[[nodiscard]] rpl::producer<bool> showGhostModeInMenuChanges() const;

	[[nodiscard]] bool showStreamerModeInMenu() const;
	void setShowStreamerModeInMenu(bool enabled);
	[[nodiscard]] rpl::producer<bool> showStreamerModeInMenuChanges() const;

	[[nodiscard]] bool isAllGhostModeEnabled() const;
	void setAllGhostMode(bool enabled);

	[[nodiscard]] bool replyPrivatelyEnabled() const;
	void setReplyPrivatelyEnabled(bool enabled);
	[[nodiscard]] rpl::producer<bool> replyPrivatelyEnabledChanges() const;

	[[nodiscard]] bool showChannelForwards() const;
	void setShowChannelForwards(bool enabled);
	[[nodiscard]] rpl::producer<bool> showChannelForwardsChanges() const;

	[[nodiscard]] bool recentReadPostsEnabled() const;
	void setRecentReadPostsEnabled(bool enabled);
	[[nodiscard]] rpl::producer<bool> recentReadPostsEnabledChanges() const;

	[[nodiscard]] int recentReadPostsRetentionHours() const;
	void setRecentReadPostsRetentionHours(int hours);
	[[nodiscard]] rpl::producer<int> recentReadPostsRetentionHoursChanges() const;

private:
	Settings();
	~Settings() = default;

	Settings(const Settings &) = delete;
	Settings &operator=(const Settings &) = delete;

	void parseSpamKeywords();
	void parseHiddenUsers();
	void parseFullHiddenUsers();
	void notifyHiddenUsersPeersUpdated();

	bool _hideMessagesFromBlocked = false;
	bool _quickBanInRequests = false;
	bool _massJoinRequests = true;
	bool _massBanSelectedMessages = true;
	bool _autoRefreshChannelSubscribers = true;
	bool _alwaysZoomMediaToScreen = true;
	bool _showExactTime = false;
	bool _spamFilterEnabled = false;
	bool _filterSpamInSearch = false;
	QString _spamKeywords;
	std::vector<QString> _spamKeywordsList;
	std::vector<SpamPattern> _spamPatterns;
	bool _showNewbieBadge = false;
	int _newbiePeriodDays = 90;
	bool _showProfileDetails = true;
	bool _ghostMode = false;
	bool _ghostHideOnline = false;
	bool _ghostMarkRead = false;
	bool _ghostHideStoriesView = false;
	bool _hideTypingStatus = false;
	bool _bypassRestrictedContent = false;
	bool _showUnreadFilterButton = true;
	bool _unreadOnlyActive = false;
	bool _showArchiveButtonInTopBar = false;
	bool _quickMassDeleteMyMessages = false;
	bool _searchUserMessagesInChat = true;
	bool _compactChatList = false;
	bool _disableReactionNotifications = false;
	bool _liveWallpapersEnabled = false;
	bool _liveWallpapersKeepPlayingMinimized = false;
	QMap<QString, LiveWallpaperEntry> _liveWallpapers;
	bool _disableStories = false;
	bool _disableNewsFeed = false;
	bool _showProxyInMenu = true;
	bool _quickAccountSwitch = false;
	bool _showAdminLogButtonInTopBar = false;
	uint64 _activeAccountId = 0;
	uint64 _previousAccountId = 0;
	bool _showMakuGramInMenu = false;
	bool _showFavoriteChannelsInMenu = false;
	bool _showFavoriteChatsInMenu = false;
	bool _hideWalletButton = false;
	bool _hideMyProfileButton = false;
	bool _hideAddAccountButton = false;
	bool _hideCreateGroupButton = false;
	bool _hideCreateChannelButton = false;
	bool _hideContactsButton = false;
	bool _hideCallsButton = false;
	bool _hideNightModeButton = false;
	bool _hidePhoneNumberInSettings = false;
	bool _forwardWithoutAuthor = true;
	bool _showMediaResolution = false;
	bool _fullscreenMediaSelection = false;
	bool _expandMediaSendDialog = false;
	bool _increaseMessageSelectLimit = true;
	bool _videoVolumeWheel = false;
	bool _sendMediaHighQuality = false;
	bool _streamerMode = false;
	bool _currencyConverter = false;
	QString _currencyConverterTargets = "USD,RUB,KZT";
	bool _hiddenUsersEnabled = true;
	QString _hiddenUsersRaw;
	QStringList _hiddenUsers;
	QStringList _hiddenNames;
	QMap<QString, qint64> _hiddenUsersAddedAt;
	bool _fullHiddenUsersEnabled = true;
	QString _fullHiddenUsersRaw;
	QStringList _fullHiddenUsers;
	QMap<QString, qint64> _fullHiddenUsersAddedAt;
	int _hiddenUsersVersion = 0;
	uint64 _contextMenuHiddenMask = 0;
	bool _promoteFormattingMenu = false;
	bool _showGhostModeInMenu = false;
	bool _showStreamerModeInMenu = false;
	bool _replyPrivatelyEnabled = false;
	bool _showChannelForwards = false;
	bool _recentReadPostsEnabled = false;
	int _recentReadPostsRetentionHours = 168;

	rpl::event_stream<bool> _hideMessagesFromBlockedChanges;
	rpl::event_stream<bool> _quickBanInRequestsChanges;
	rpl::event_stream<bool> _massJoinRequestsChanges;
	rpl::event_stream<bool> _massBanSelectedMessagesChanges;
	rpl::event_stream<bool> _autoRefreshChannelSubscribersChanges;
	rpl::event_stream<bool> _alwaysZoomMediaToScreenChanges;
	rpl::event_stream<bool> _showExactTimeChanges;
	rpl::event_stream<bool> _spamFilterEnabledChanges;
	rpl::event_stream<bool> _filterSpamInSearchChanges;
	rpl::event_stream<QString> _spamKeywordsChanges;
	rpl::event_stream<bool> _showNewbieBadgeChanges;
	rpl::event_stream<int> _newbiePeriodDaysChanges;
	rpl::event_stream<bool> _showProfileDetailsChanges;
	rpl::event_stream<bool> _ghostModeChanges;
	rpl::event_stream<bool> _ghostHideOnlineChanges;
	rpl::event_stream<bool> _ghostMarkReadChanges;
	rpl::event_stream<bool> _ghostHideStoriesViewChanges;
	rpl::event_stream<bool> _hideTypingStatusChanges;
	rpl::event_stream<bool> _bypassRestrictedContentChanges;
	rpl::event_stream<bool> _showUnreadFilterButtonChanges;
	rpl::event_stream<bool> _unreadOnlyActiveChanges;
	rpl::event_stream<bool> _showArchiveButtonInTopBarChanges;
	rpl::event_stream<bool> _quickMassDeleteMyMessagesChanges;
	rpl::event_stream<bool> _searchUserMessagesInChatChanges;
	rpl::event_stream<bool> _compactChatListChanges;
	rpl::event_stream<bool> _disableReactionNotificationsChanges;
	rpl::event_stream<bool> _liveWallpapersEnabledChanges;
	rpl::event_stream<bool> _liveWallpapersKeepPlayingMinimizedChanges;
	rpl::event_stream<bool> _liveWallpapersChanges;
	rpl::event_stream<bool> _disableStoriesChanges;
	rpl::event_stream<bool> _disableNewsFeedChanges;
	rpl::event_stream<bool> _showProxyInMenuChanges;
	rpl::event_stream<bool> _quickAccountSwitchChanges;
	rpl::event_stream<bool> _showAdminLogButtonInTopBarChanges;
	rpl::event_stream<bool> _showMakuGramInMenuChanges;
	rpl::event_stream<bool> _showFavoriteChannelsInMenuChanges;
	rpl::event_stream<bool> _favoriteChannelsChanges;
	rpl::event_stream<bool> _showFavoriteChatsInMenuChanges;
	rpl::event_stream<bool> _favoriteChatsChanges;
	rpl::event_stream<bool> _hideWalletButtonChanges;
	rpl::event_stream<bool> _hideMyProfileButtonChanges;
	rpl::event_stream<bool> _hideAddAccountButtonChanges;
	rpl::event_stream<bool> _hideCreateGroupButtonChanges;
	rpl::event_stream<bool> _hideCreateChannelButtonChanges;
	rpl::event_stream<bool> _hideContactsButtonChanges;
	rpl::event_stream<bool> _hideCallsButtonChanges;
	rpl::event_stream<bool> _hideNightModeButtonChanges;
	rpl::event_stream<bool> _hidePhoneNumberInSettingsChanges;
	rpl::event_stream<bool> _forwardWithoutAuthorChanges;
	rpl::event_stream<bool> _showMediaResolutionChanges;
	rpl::event_stream<bool> _fullscreenMediaSelectionChanges;
	rpl::event_stream<bool> _expandMediaSendDialogChanges;
	rpl::event_stream<bool> _increaseMessageSelectLimitChanges;
	rpl::event_stream<bool> _videoVolumeWheelChanges;
	rpl::event_stream<bool> _sendMediaHighQualityChanges;
	rpl::event_stream<bool> _streamerModeChanges;
	rpl::event_stream<bool> _currencyConverterChanges;
	rpl::event_stream<QString> _currencyConverterTargetsChanges;
	rpl::event_stream<bool> _hiddenUsersEnabledChanges;
	rpl::event_stream<bool> _hiddenUsersChanges;
	rpl::event_stream<bool> _fullHiddenUsersEnabledChanges;
	rpl::event_stream<bool> _fullHiddenUsersChanges;
	rpl::event_stream<uint64> _contextMenuHiddenChanges;
	rpl::event_stream<bool> _promoteFormattingMenuChanges;
	rpl::event_stream<bool> _showGhostModeInMenuChanges;
	rpl::event_stream<bool> _showStreamerModeInMenuChanges;
	rpl::event_stream<bool> _replyPrivatelyEnabledChanges;
	rpl::event_stream<bool> _showChannelForwardsChanges;
	rpl::event_stream<bool> _recentReadPostsEnabledChanges;
	rpl::event_stream<int> _recentReadPostsRetentionHoursChanges;
};

} // namespace MakuGram
