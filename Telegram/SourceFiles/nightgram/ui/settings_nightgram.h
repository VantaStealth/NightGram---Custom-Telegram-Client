#pragma once

#include "settings/settings_common_session.h"

namespace Settings {

class NightGramSection : public Section<NightGramSection> {
public:
	NightGramSection(
		QWidget *parent,
		not_null<Window::SessionController*> controller);

	[[nodiscard]] rpl::producer<QString> title() override;

private:
	void setupContent();

};

} // namespace Settings
