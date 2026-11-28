#pragma once

#include "ui/widgets/menu/menu_add_action_callback.h"

class HistoryItem;
class PeerData;

namespace Ui {
class PopupMenu;
} // namespace Ui

namespace Window {
class SessionController;
} // namespace Window

namespace NightGram::Ui {

void AddMessageActions(
	not_null<::Ui::PopupMenu*> menu,
	HistoryItem *item,
	Window::SessionController *controller);

void AddPeerActions(
	not_null<PeerData*> peer,
	const ::Ui::Menu::MenuCallback &addAction);

} // namespace NightGram::Ui
