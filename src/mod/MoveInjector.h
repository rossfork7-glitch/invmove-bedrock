#pragma once

#include <string>

namespace invmove {

// Movement inputs to add on top of whatever the game itself registered this tick.
struct Injection {
    bool up{};
    bool down{};
    bool left{};
    bool right{};
    bool jump{};
    bool sneak{};
    bool sprint{};

    // One-tick edges, so jump/sneak presses and releases register like real key events.
    bool jumpPressed{};
    bool jumpReleased{};
    bool sneakPressed{};
    bool sneakReleased{};

    [[nodiscard]] bool anyHeld() const { return up || down || left || right || jump || sneak || sprint; }
    [[nodiscard]] bool any() const { return anyHeld() || jumpReleased || sneakReleased; }
    [[nodiscard]] bool movesHorizontally() const { return up != down || left != right; }
};

// Works out what to inject for this client tick: which screen is open, whether a
// text box is selected, and which movement keys are physically held.
// Call once per tick, from the game's input update.
[[nodiscard]] Injection computeInjection();

// Called by the UI hooks when a text box is selected or deselected.
void onTextEditSelected(void const* textEdit, bool selected);

// Forget all per-session state (screens, held keys, text boxes).
void resetInjector();

// True while a screen you are allowed to move in is open (as of the last update).
[[nodiscard]] bool inAllowedScreen();

// Troubleshooting: every screen name the game reports right now, as one line.
[[nodiscard]] std::string describeScreens();

// Troubleshooting: the screen computeInjection last saw, and whether it was allowed.
[[nodiscard]] std::string lastScreenInfo();

} // namespace invmove
