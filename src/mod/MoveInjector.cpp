#include "mod/MoveInjector.h"

#include <mutex>
#include <string>
#include <string_view>
#include <unordered_set>
#include <vector>

#include "ll/api/service/TargetedBedrock.h"

#include "mc/client/game/ClientInstance.h"
#include "mc/client/gui/screens/AbstractScene.h"
#include "mc/client/input/KeyboardRemappingLayout.h"
#include "mc/client/input/Keymapping.h"
#include "mc/client/options/IOptionRegistry.h"

#include "mod/InvMove.h"
#include "mod/Platform.h"

namespace invmove {
namespace {

enum class ScreenKind {
    Gameplay, // no menu open
    Allowed,  // a screen you may move in
    Other,    // anything else: chat, pause, settings, unknown screens
};

struct Binds {
    std::vector<int> forward, back, left, right, jump, sneak, sprint;
};

struct Held {
    bool up{}, down{}, left{}, right{}, jump{}, sneak{}, sprint{};
};

struct State {
    // Written from UI hooks, read from the input tick.
    std::mutex                      textMutex;
    std::unordered_set<void const*> selectedTextEdits;

    // Only touched from the input tick.
    Binds       binds;
    bool        bindsLoaded = false;
    std::string lastScreen;
    ScreenKind  lastKind = ScreenKind::Gameplay;
    Held        carry{}; // keys held when the last screen closed, until released
    bool        prevJump  = false;
    bool        prevSneak = false;
};

State& state() {
    static State instance;
    return instance;
}

bool containsAny(std::string_view name, std::vector<std::string> const& needles) {
    for (auto const& needle : needles) {
        if (!needle.empty() && name.find(needle) != std::string_view::npos) {
            return true;
        }
    }
    return false;
}

// The top screen, skipping overlays such as toasts that don't take input.
std::string activeScreenName(ClientInstance const& client, Config const& config) {
    // The game's own answer is right unless an overlay (e.g. a toast) is on top.
    std::string top = client.getTopScreenName();
    if (!top.empty() && !containsAny(top, config.overlayScreens)) {
        return top;
    }
    // Walk the stack from the top and take the first real screen. The callback's return
    // value doesn't reliably stop the walk, so ignore everything after the first match.
    std::string found;
    client.forEachScreenConst(
        [&](AbstractScene const& scene) -> bool {
            if (found.empty()) {
                std::string name = scene.getScreenName();
                if (!containsAny(name, config.overlayScreens)) {
                    found = std::move(name);
                }
            }
            return true;
        },
        true
    );
    return found.empty() ? top : found;
}

ScreenKind classify(std::string_view name, Config const& config) {
    if (containsAny(name, config.gameplayScreens)) {
        return ScreenKind::Gameplay;
    }
    if (containsAny(name, config.blockedScreens)) {
        return ScreenKind::Other;
    }
    if (config.allowAllScreens || containsAny(name, config.allowedScreens)) {
        return ScreenKind::Allowed;
    }
    return ScreenKind::Other;
}

std::vector<int>
readBind(KeyboardRemappingLayout const& layout, std::string_view action, std::vector<int> const& fallback) {
    std::vector<int> keys;
    for (int key : layout.getKeymappingByAction(action).mKeys.get()) {
        if (key > 0 && key < 255) { // skip unbound (0) and mouse buttons (negative)
            keys.push_back(key);
        }
    }
    return keys.empty() ? fallback : keys;
}

void refreshBinds(ClientInstance const& client, Config const& config) {
    auto const& fb = config.fallbackKeys;
    Binds       binds{fb.forward, fb.back, fb.left, fb.right, fb.jump, fb.sneak, fb.sprint};

    if (config.useGameKeybinds) {
        if (auto layout = client.getOptions().getCurrentKeyboardRemapping()) {
            binds.forward = readBind(*layout, "key.forward", fb.forward);
            binds.back    = readBind(*layout, "key.back", fb.back);
            binds.left    = readBind(*layout, "key.left", fb.left);
            binds.right   = readBind(*layout, "key.right", fb.right);
            binds.jump    = readBind(*layout, "key.jump", fb.jump);
            binds.sneak   = readBind(*layout, "key.sneak", fb.sneak);
            binds.sprint  = readBind(*layout, "key.sprint", fb.sprint);
        }
    }

    auto& st       = state();
    st.binds       = std::move(binds);
    st.bindsLoaded = true;
}

Held readHeld(Binds const& binds, Config const& config) {
    using platform::isAnyKeyDown;
    return Held{
        .up     = isAnyKeyDown(binds.forward),
        .down   = isAnyKeyDown(binds.back),
        .left   = isAnyKeyDown(binds.left),
        .right  = isAnyKeyDown(binds.right),
        .jump   = config.allowJump && isAnyKeyDown(binds.jump),
        .sneak  = config.allowSneak && isAnyKeyDown(binds.sneak),
        .sprint = config.allowSprint && isAnyKeyDown(binds.sprint),
    };
}

Held intersect(Held const& a, Held const& b) {
    return Held{
        .up     = a.up && b.up,
        .down   = a.down && b.down,
        .left   = a.left && b.left,
        .right  = a.right && b.right,
        .jump   = a.jump && b.jump,
        .sneak  = a.sneak && b.sneak,
        .sprint = a.sprint && b.sprint,
    };
}

bool isTyping() {
    auto&            st = state();
    std::scoped_lock lock(st.textMutex);
    return !st.selectedTextEdits.empty();
}

void clearTextEdits() {
    auto&            st = state();
    std::scoped_lock lock(st.textMutex);
    st.selectedTextEdits.clear();
}

} // namespace

Injection computeInjection() {
    auto& mod    = InvMove::getInstance();
    auto& config = mod.getConfig();
    auto& st     = state();

    auto client = ll::service::getClientInstance();
    if (!config.enabled || !client) {
        return {};
    }

    std::string screen = activeScreenName(*client, config);
    if (screen != st.lastScreen) {
        if (config.logScreenNames) {
            mod.getSelf().getLogger().info("Screen: {}", screen);
        }
        st.lastScreen = screen;
        clearTextEdits(); // boxes on the old screen are gone
    }

    ScreenKind kind    = classify(screen, config);
    bool       focused = platform::isGameWindowFocused();
    Held       want{};

    if (kind == ScreenKind::Allowed) {
        // You can't change keybinds while a container is open, so reading them on open is enough.
        if (st.lastKind != ScreenKind::Allowed || !st.bindsLoaded) {
            refreshBinds(*client, config);
        }
        if (focused && !(config.pauseWhileTyping && isTyping())) {
            want = readHeld(st.binds, config);
        }
        st.carry = want;
    } else if (kind == ScreenKind::Gameplay && config.keepMovingAfterClose && focused && st.bindsLoaded) {
        // Back in game: keep any key that was held through the close until it's let go.
        st.carry = intersect(st.carry, readHeld(st.binds, config));
        want     = st.carry;
    } else {
        st.carry = {};
    }
    st.lastKind = kind;

    Injection out{
        .up            = want.up,
        .down          = want.down,
        .left          = want.left,
        .right         = want.right,
        .jump          = want.jump,
        .sneak         = want.sneak,
        .sprint        = want.sprint,
        .jumpPressed   = want.jump && !st.prevJump,
        .jumpReleased  = !want.jump && st.prevJump,
        .sneakPressed  = want.sneak && !st.prevSneak,
        .sneakReleased = !want.sneak && st.prevSneak,
    };
    st.prevJump  = want.jump;
    st.prevSneak = want.sneak;
    return out;
}

void onTextEditSelected(void const* textEdit, bool selected) {
    auto&            st = state();
    std::scoped_lock lock(st.textMutex);
    if (selected) {
        st.selectedTextEdits.insert(textEdit);
    } else {
        st.selectedTextEdits.erase(textEdit);
    }
}

void resetInjector() {
    auto& st = state();
    clearTextEdits();
    st.bindsLoaded = false;
    st.lastScreen.clear();
    st.lastKind  = ScreenKind::Gameplay;
    st.carry     = {};
    st.prevJump  = false;
    st.prevSneak = false;
}

} // namespace invmove

namespace invmove {

std::string describeScreens() {
    auto client = ll::service::getClientInstance();
    if (!client) {
        return "no client";
    }
    std::string stack;
    client->forEachScreenConst(
        [&](AbstractScene const& scene) -> bool {
            if (!stack.empty()) stack += ", ";
            stack += scene.getScreenName();
            return true;
        },
        true
    );
    return "stack=[" + stack + "] top='" + client->getTopScreenName() + "' screen='" + client->getScreenName() + "'";
}

bool inAllowedScreen() { return state().lastKind == ScreenKind::Allowed; }

std::string lastScreenInfo() {
    auto& st = state();
    char const* kind = st.lastKind == ScreenKind::Gameplay ? "gameplay"
                     : st.lastKind == ScreenKind::Allowed  ? "allowed"
                                                           : "other";
    return "'" + st.lastScreen + "' (" + kind + ")";
}

} // namespace invmove
