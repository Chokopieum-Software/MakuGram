#pragma once

#include "base/basic_types.h"

namespace Window {
class SessionController;
} // namespace Window

namespace MakuGram::ChannelTools {

void ShowChannelToolsBox(not_null<Window::SessionController*> controller);
void ShowPhotoMetadataSearchBox(not_null<Window::SessionController*> controller);
void ShowVideoMetadataSearchBox(not_null<Window::SessionController*> controller);
void ShowReactionSearchBox(not_null<Window::SessionController*> controller);
void ShowForwardCommentSearchBox(not_null<Window::SessionController*> controller);
void ShowDeadChannelsBox(not_null<Window::SessionController*> controller);
void ShowAdminPeersBox(not_null<Window::SessionController*> controller);

} // namespace MakuGram::ChannelTools
