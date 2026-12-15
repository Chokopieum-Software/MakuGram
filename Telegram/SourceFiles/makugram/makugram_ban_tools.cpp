/*
This file is part of MakuGram,
a custom Telegram Desktop client fork.
*/
#include "makugram/makugram_ban_tools.h"

#include "api/api_chat_participants.h"
#include "apiwrap.h"
#include "base/flat_set.h"
#include "base/timer.h"
#include "data/data_channel.h"
#include "data/data_chat.h"
#include "data/data_peer.h"
#include "data/data_session.h"
#include "data/data_user.h"
#include "history/history.h"
#include "history/history_item.h"
#include "main/main_session.h"
#include "makugram/makugram_lang.h"
#include "makugram/makugram_settings.h"
#include "ui/boxes/confirm_box.h"
#include "window/window_session_controller.h"
#include "styles/style_layers.h"

namespace MakuGram {
namespace {

constexpr auto kBanQueueIntervalMs = crl::time(120);

struct BanTarget {
	not_null<PeerData*> contextPeer;
	not_null<PeerData*> participant;
	ChatRestrictionsInfo currentRights;
};

struct BanQueueState : public std::enable_shared_from_this<BanQueueState> {
	explicit BanQueueState(not_null<Main::Session*> session)
	: session(base::make_weak(session)) {
	}

	void finish() {
		timer.cancel();
		timer.setCallback(nullptr);
		if (finishedCallback) {
			auto cb = std::move(finishedCallback);
			finishedCallback = nullptr;
			cb(bannedCount);
		}
	}

	void start(std::vector<BanTarget> items, Fn<void(int)> onFinished = nullptr) {
		targets = std::move(items);
		finishedCallback = std::move(onFinished);
		if (targets.empty()) {
			finish();
			return;
		}
		auto self = shared_from_this();
		timer.setCallback([self] {
			self->step();
		});
		step();
		if (index < targets.size() && session) {
			timer.callEach(kBanQueueIntervalMs);
		}
	}

	void step() {
		const auto strongSession = session.get();
		if (!strongSession || index >= targets.size()) {
			finish();
			return;
		}
		const auto &target = targets[index++];
		if (const auto channel = target.contextPeer->asChannel()) {
			if (channel->canBanMembers()) {
				strongSession->api().chatParticipants().kick(
					channel,
					target.participant,
					target.currentRights);
				++bannedCount;
			}
		} else if (const auto chat = target.contextPeer->asChat()) {
			if (chat->canBanMembers() && target.participant->isUser()) {
				strongSession->api().chatParticipants().kick(
					chat,
					target.participant);
				++bannedCount;
			}
		}
		if (index >= targets.size()) {
			finish();
		}
	}

	base::weak_ptr<Main::Session> session;
	std::vector<BanTarget> targets;
	std::size_t index = 0;
	int bannedCount = 0;
	Fn<void(int)> finishedCallback;
	base::Timer timer;
};

} // namespace

bool CanBanMessageAuthor(not_null<HistoryItem*> item) {
	if (!Settings::instance().massBanSelectedMessages()) {
		return false;
	}
	const auto peer = item->history()->peer;
	const auto from = item->from();
	if (!from || from->isSelf() || from == peer) {
		return false;
	}
	if (const auto chat = peer->asChat()) {
		if (!chat->canBanMembers() || !from->isUser()) {
			return false;
		}
		if (chat->creator == peerToUser(from->id)) {
			return false;
		}
		return true;
	} else if (const auto channel = peer->asChannel()) {
		if (!channel->canBanMembers()) {
			return false;
		}
		if (channel->mgInfo && channel->mgInfo->creator == from->asUser()) {
			return false;
		}
		return true;
	}
	return false;
}

void ConfirmBanMessageSenders(
		not_null<Window::SessionNavigation*> navigation,
		not_null<Main::Session*> session,
		const MessageIdsList &ids,
		Fn<void()> doneCallback) {
	if (!Settings::instance().massBanSelectedMessages()) {
		return;
	}
	const auto owner = &session->data();
	auto seen = base::flat_set<std::pair<PeerId, PeerId>>();
	auto targets = std::vector<BanTarget>();
	targets.reserve(ids.size());
	for (const auto &fullId : ids) {
		const auto item = owner->message(fullId);
		if (!item || !CanBanMessageAuthor(item)) {
			continue;
		}
		const auto peer = item->history()->peer;
		const auto from = item->from();
		if (seen.emplace(peer->id, from->id).second) {
			targets.push_back(BanTarget{
				.contextPeer = peer,
				.participant = from,
				.currentRights = ChatRestrictionsInfo(),
			});
		}
	}
	if (targets.empty()) {
		return;
	}

	const auto count = int(targets.size());
	const auto text = MakuGram::Tr::Get(
		QString::fromUtf8("Забанить %1 чел. БЕЗ удаления их сообщений?").arg(count),
		u"Ban %1 user(s) WITHOUT deleting their messages?"_q.arg(count));
	const auto confirmText = MakuGram::Tr::Get(
		QString::fromUtf8("Забанить (%1)").arg(count),
		u"Ban (%1)"_q.arg(count));

	const auto weakNav = base::make_weak(navigation);
	navigation->uiShow()->show(Ui::MakeConfirmBox({
		.text = text,
		.confirmed = [
			weakNav,
			session,
			targets = std::move(targets),
			doneCallback = std::move(doneCallback)
		](Fn<void()> close) mutable {
			close();
			if (doneCallback) {
				doneCallback();
			}
			auto queue = std::make_shared<BanQueueState>(session);
			queue->start(std::move(targets), [weakNav](int banned) {
				if (const auto nav = weakNav.get()) {
					nav->showToast(MakuGram::Tr::Get(
						QString::fromUtf8("Забанено пользователей: %1 (сообщения сохранены)").arg(banned),
						u"Banned %1 user(s) (messages kept)"_q.arg(banned)));
				}
			});
		},
		.confirmText = confirmText,
		.confirmStyle = &st::attentionBoxButton,
	}));
}

} // namespace MakuGram
