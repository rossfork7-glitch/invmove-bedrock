#include "mod/InvMove.h"

#include "ll/api/Config.h"
#include "ll/api/mod/RegisterHelper.h"

#include "mod/Hooks.h"

namespace invmove {

InvMove& InvMove::getInstance() {
    static InvMove instance;
    return instance;
}

bool InvMove::load() {
    auto& logger = getSelf().getLogger();
    auto  path   = getSelf().getConfigDir() / "config.json";
    try {
        if (!ll::config::loadConfig(mConfig, path)) {
            // Missing, outdated or partial config: write it back with every option filled in.
            ll::config::saveConfig(mConfig, path);
        }
    } catch (...) {
        logger.error("Couldn't read {}, using defaults", path.string());
        mConfig = Config{};
    }
    return true;
}

bool InvMove::enable() {
    auto& logger = getSelf().getLogger();
    if (!mConfig.enabled) {
        logger.info("Disabled in config.json");
        return true;
    }
    if (!hooks::install()) {
        logger.error("Couldn't hook the game's movement input. This game version may not be supported.");
        return false;
    }
    logger.info("Ready: you can now move with inventories open");
    return true;
}

bool InvMove::disable() {
    hooks::uninstall();
    return true;
}

} // namespace invmove

LL_REGISTER_MOD(invmove::InvMove, invmove::InvMove::getInstance());
