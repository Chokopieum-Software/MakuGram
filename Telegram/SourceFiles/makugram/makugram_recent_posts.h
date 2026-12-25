#pragma once

#include "data/data_msg_id.h"

#include <QtCore/QDateTime>
#include <QtCore/QString>
#include <optional>
#include <vector>

class HistoryItem;

namespace HistoryView {
class ElementDelegate;
}

namespace Window {
class SessionController;
}

namespace MakuGram::RecentPosts {

void RecordViewedPost(not_null<HistoryItem*> item);
void RemovePostFromHistory(not_null<HistoryItem*> item);
void RemovePostFromHistory(quint64 accountUserId, FullMsgId id);
void RemoveChannelFromHistory(quint64 accountUserId, quint64 channelPeerId);
void PruneExpiredForAllAccounts();
void OpenRecentReadPostsSection(not_null<Window::SessionController*> controller);
[[nodiscard]] QString StorageFilePath(quint64 accountUserId);
[[nodiscard]] std::optional<QDateTime> ViewedDateTimeForPost(
	not_null<const HistoryItem*> item);

void RegisterRecentPostsDelegate(const HistoryView::ElementDelegate *delegate);
void UnregisterRecentPostsDelegate(const HistoryView::ElementDelegate *delegate);
[[nodiscard]] bool IsRecentPostsDelegate(const HistoryView::ElementDelegate *delegate);

void SetPendingMediaPlaylist(std::vector<FullMsgId> items);
void ClearPendingMediaPlaylist();
[[nodiscard]] std::vector<FullMsgId> TakePendingMediaPlaylist(FullMsgId forItem);

}
