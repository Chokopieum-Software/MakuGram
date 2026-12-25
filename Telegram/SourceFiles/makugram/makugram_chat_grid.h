#pragma once

#include "ui/rp_widget.h"

#include <QtCore/QtGlobal>
#include <QtGui/QColor>
#include <rpl/producer.h>
#include <vector>

class QPainter;

namespace Data {
class Folder;
}

namespace Main {
class Session;
}

namespace Window {
class SessionController;
}

namespace MakuGram::ChatGrid {

[[nodiscard]] bool IsEnabled();
void SetEnabled(bool enabled, Main::Session *session = nullptr);

[[nodiscard]] int Columns();
void SetColumns(int columns);
[[nodiscard]] int EffectiveColumns();
void SetTemporaryMinColumns(int minColumns);

[[nodiscard]] bool ShowDivider();
void SetShowDivider(bool show);

[[nodiscard]] bool ShowTypingInMiniatures();
void SetShowTypingInMiniatures(bool enabled);
[[nodiscard]] rpl::producer<bool> ShowTypingInMiniaturesChanges();

[[nodiscard]] bool HideSavedMessagesButton();
void SetHideSavedMessagesButton(bool hidden);
[[nodiscard]] rpl::producer<bool> HideSavedMessagesButtonChanges();

[[nodiscard]] bool HideLeftSelectChats();
void SetHideLeftSelectChats(bool hidden);

void PaintTypingDotsBadge(
	QPainter &p,
	int avatarX,
	int avatarY,
	int avatarSize,
	const QColor &borderColor,
	crl::time now,
	bool topRight = false);

[[nodiscard]] std::vector<quint64> FavoritePeers(quint64 accountUserId);
void SetFavoritePeers(quint64 accountUserId, const std::vector<quint64> &peers);
[[nodiscard]] bool IsFavoritePeer(quint64 accountUserId, quint64 peerId);
void AddFavoritePeer(quint64 accountUserId, quint64 peerId);
void RemoveFavoritePeer(quint64 accountUserId, quint64 peerId);

[[nodiscard]] rpl::producer<> Changes();

[[nodiscard]] int CellSize();
[[nodiscard]] int MinColumnWidth();
[[nodiscard]] int DesiredColumnWidth();
[[nodiscard]] int ColumnsForWidth(int width);

void ShowChatGridConfigBox(not_null<Window::SessionController*> controller);
void ShowQuickSearchBox(not_null<Window::SessionController*> controller);

class GridWidget final : public Ui::RpWidget {
public:
	GridWidget(
		QWidget *parent,
		not_null<Window::SessionController*> controller);
	~GridWidget() override;

	void setFolder(Data::Folder *folder);
	void scheduleRebuild();

private:
	struct Impl;
	std::unique_ptr<Impl> _impl;
};

[[nodiscard]] GridWidget *CreateGridWidget(
	QWidget *parent,
	not_null<Window::SessionController*> controller);

}
