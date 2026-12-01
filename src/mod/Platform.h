#pragma once

#include <vector>

// Thin wrappers around Win32 so <Windows.h> never meets the Minecraft headers.
namespace invmove::platform {

// True when the foreground window belongs to this process (the game has focus).
[[nodiscard]] bool isGameWindowFocused();

// True when any of the given virtual-key codes is physically held down.
// Codes outside 1..254 (e.g. Bedrock's negative mouse-button codes) are ignored.
[[nodiscard]] bool isAnyKeyDown(std::vector<int> const& keys);

} // namespace invmove::platform
