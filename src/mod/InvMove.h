#pragma once

#include "ll/api/mod/NativeMod.h"

#include "mod/Config.h"

namespace invmove {

class InvMove {
public:
    static InvMove& getInstance();

    InvMove() : mSelf(*ll::mod::NativeMod::current()) {}

    [[nodiscard]] ll::mod::NativeMod& getSelf() const { return mSelf; }

    [[nodiscard]] Config const& getConfig() const { return mConfig; }

    bool load();
    bool enable();
    bool disable();

private:
    ll::mod::NativeMod& mSelf;
    Config              mConfig;
};

} // namespace invmove
