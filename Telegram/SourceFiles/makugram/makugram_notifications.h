#pragma once

#include <QtCore/QtGlobal>

namespace MakuGram::Notifications {

[[nodiscard]] bool Mute30mButtonEnabled();
void SetMute30mButtonEnabled(bool enabled);

[[nodiscard]] bool CopyButtonEnabled();
void SetCopyButtonEnabled(bool enabled);

[[nodiscard]] bool HideReplyButtonEnabled();
void SetHideReplyButtonEnabled(bool enabled);

[[nodiscard]] qint64 GlobalMuteRemainingSeconds();

void MuteAllFor30Minutes();
void CheckAndScheduleUnmute();
void OnDesktopNotifyManuallyEnabled();

}
