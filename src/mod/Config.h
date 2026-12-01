#pragma once

#include <string>
#include <vector>

namespace invmove {

// Virtual-key codes used when a game keybind can't be read. These match
// Bedrock's default keyboard layout (W A S D, Space, Shift, Ctrl).
struct FallbackKeys {
    std::vector<int> forward{87};
    std::vector<int> back{83};
    std::vector<int> left{65};
    std::vector<int> right{68};
    std::vector<int> jump{32};
    std::vector<int> sneak{16};
    std::vector<int> sprint{17};
};

struct Config {
    int version = 1;

    // Master switch.
    bool enabled = true;

    // Which movement inputs are passed through while a screen is open.
    bool allowJump   = true;
    bool allowSprint = true;
    // Off by default: Shift-clicking items would otherwise make you sneak.
    bool allowSneak = false;

    // Keep walking after closing a screen while the movement key is still held,
    // instead of stopping until you press it again.
    bool keepMovingAfterClose = true;

    // Stop injecting movement while a text box (creative search, anvil name, ...) is selected.
    bool pauseWhileTyping = true;

    // Read your bindings from the game's Controls settings. If false, or a binding
    // can't be read, fallbackKeys is used instead.
    bool useGameKeybinds = true;

    // Allow movement on every screen that isn't in blockedScreens, not just the
    // ones matched by allowedScreens.
    bool allowAllScreens = false;

    // Log the name of each screen you open. Use it to find names for the lists below.
    bool logScreenNames = false;

    // Log what the mod sees (hook calls, screen, input flags) every few seconds. For troubleshooting.
    bool debugLog = false;

    // A screen is matched when its name contains one of these strings.
    std::vector<std::string> allowedScreens{
        "inventory", "chest",     "shulker", "barrel",      "craft",     "furnace",  "smoker",
        "brewing",   "enchant",   "anvil",   "grindstone",  "stonecutter", "smithing", "loom",
        "cartography", "beacon",  "hopper",  "dispenser",   "dropper",   "horse",    "trade",
        "container"
    };

    // Never move on these, even if they also match allowedScreens. Checked first.
    std::vector<std::string> blockedScreens{
        "chat", "pause", "sign", "book", "command_block", "structure", "jigsaw",
        "start_screen", "progress", "death", "settings", "store"
    };

    // Screens that sit on top of others without taking input. They are skipped
    // when working out which screen is really open.
    std::vector<std::string> overlayScreens{"toast_screen", "debug_screen", "perf_turtle"};

    // The in-game screen (no menu open).
    std::vector<std::string> gameplayScreens{"hud_screen"};

    FallbackKeys fallbackKeys{};
};

} // namespace invmove
