#pragma once

namespace invmove::hooks {

// Hooks the game's movement-input update (required) and text-box selection (optional).
// Returns false if the required hook couldn't be installed.
bool install();

void uninstall();

} // namespace invmove::hooks
