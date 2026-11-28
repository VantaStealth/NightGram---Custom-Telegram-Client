#include "nightgram/nightgram_infra.h"

#include "ayu/ayu_settings.h"
#include "nightgram/automator/automator_engine.h"
#include "nightgram/nightgram_settings.h"
#include "nightgram/transfer/transfer_manager.h"

namespace NightGram {

void Init() {
	Settings::Load();

	const auto &ng = Settings::Instance();
	if (ng.autoEnableLocalPremium()) {
		AyuSettings::getInstance().setLocalPremium(true);
	}
	if (ng.hideAllAdsAndPromos()) {
		AyuSettings::getInstance().setDisableAds(true);
	}

	Automator::Engine::Instance().init();
	Transfer::TransferManager::Instance().init();
}

} // namespace NightGram
