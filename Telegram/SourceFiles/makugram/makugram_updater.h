/*
This file is part of MakuGram,
a custom Telegram Desktop client fork.
*/
#pragma once

#include <QtCore/QString>

namespace Window {
class SessionController;
} // namespace Window

namespace MakuGram {

inline constexpr auto kVersion = "1.1.3";
inline constexpr auto kGitHubRepo = "MarkAdderly/MakuGram";

void CheckForUpdates(Window::SessionController *controller, bool silent = false);
void CleanOldUpdateFiles();

} // namespace MakuGram
