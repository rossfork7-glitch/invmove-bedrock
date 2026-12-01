# InvMove for Bedrock

A [LeviLamina](https://github.com/LiteLDev/LeviLamina) client mod for Minecraft Bedrock on Windows. It works like the Java InvMove mod: you can keep walking, sprinting and jumping while your inventory or a container (chest, furnace, crafting table, ...) is open.

Built for **LeviLamina 26.60.10**, which targets the **Minecraft 1.26.60.x** Windows client.

## What it does

- Passes **W A S D**, **jump** and **sprint** through while an allowed screen is open. **Sneak** is off by default, because Shift-clicking items would make you sneak.
- **Sprint works like vanilla**: start it with your sprint key (or open the screen while already sprinting) and it lasts until you stop moving forward.
- Uses **your own keybinds** from Settings → Controls. If it can't read them, it uses the defaults.
- **Pauses while you type** in a text box, such as creative search or an anvil name.
- Never moves you in chat, the pause menu, signs, books, command blocks or other text screens.
- **Keeps you walking after you close a screen** if you're still holding the key, so you don't stop and have to press it again.
- Only reads keys while the game window has focus.

It works through the game's own movement input and tells the server the same keys, so normal physics apply and the server agrees with where you are.

## Install

With LeviLauncher, find **InvMove** in the mod list and install it into an instance that has LeviLamina 26.60.10 or later (26.60.x).

With lip:

```bash
lip install github.com/rossfork7-glitch/invmove-bedrock
```

Or by hand:

1. Install LeviLamina on the client with LeviLauncher ([guide](https://docs.levimc.org/LeviLamina/user_guides/install_on_client/)).
2. Download `invmove-bedrock-client-windows-x64.zip` from the [releases](https://github.com/rossfork7-glitch/invmove-bedrock/releases) and copy its `InvMove` folder into the instance's `mods/` folder, next to the other LeviLamina mods.
3. Start the game. The log should say `Ready: you can now move with inventories open`.

## Build

Building needs Windows. The easiest way is GitHub Actions:

1. Push this folder to a GitHub repository.
2. The **build** workflow runs on every push. Download the `InvMove-…-client-windows-x64` artifact from the run.

To build locally on Windows, install [xmake](https://xmake.io) and LLVM (clang-cl), then run:

```bash
xmake repo -u
```

```bash
xmake f -y -p windows -a x64 -m release --target_type=client
```

```bash
xmake
```

The mod is written to `bin/InvMove/`.

## Configuration

The first launch writes `mods/InvMove/config/config.json`:

| Option | Default | What it does |
| --- | --- | --- |
| `enabled` | `true` | Master switch |
| `allowJump` / `allowSprint` / `allowSneak` | `true` / `true` / `false` | Which inputs pass through |
| `keepMovingAfterClose` | `true` | Keep moving after closing a screen while the key is held |
| `pauseWhileTyping` | `true` | Stop while a text box is selected |
| `useGameKeybinds` | `true` | Read your binds from Controls; otherwise use `fallbackKeys` (Windows virtual-key codes) |
| `allowAllScreens` | `false` | Move on every screen not in `blockedScreens` |
| `logScreenNames` | `false` | Log each screen you open. Use this to find names for the lists. |
| `debugLog` | `false` | Log what the mod sees every few seconds, plus per-tick movement. For troubleshooting. |
| `allowedScreens` | containers | A screen counts as allowed if its name contains one of these |
| `blockedScreens` | chat, pause, sign, ... | Never move on these. They're checked first. |

If a screen you expect to work doesn't, set `logScreenNames` to `true`, open the screen, and add part of the logged name to `allowedScreens`.

## How it works

While a screen is open, Bedrock stops delivering movement keys and clears the player's movement input every tick. InvMove puts the physically held keys back at each stage, all on the game's main thread:

- **Every frame** (`ScreenView::render`) it works out which screen is on top, whether a text box is selected, and which keys are held, and writes them into the player's raw move input.
- **Each input tick** it adds them in `ClientInputUpdateSystem::extractRawHIDInput` and `inputHandlerUpdatePlayerState`, and again in `RotateAndSetVelocitySystem::doTick`, right before the input becomes walking velocity.
- **Every input packet** sent to the server (`LoopbackPacketSender::sendToServer`, `PlayerAuthInputPacket`) gets the same keys, so the server simulates the same movement and doesn't pull you back.
- **Sprinting**: the game drops the sprint speed bonus while a screen is open, so while you sprint in a menu InvMove sets the cached movement speed to vanilla's 1.3x for that tick's movement only and tells the server you're sprinting.

Text-box selection is tracked by hooking `ScreenView::_fireSelectedStateChangeEvent` and `TextEditComponent::handleFocusSet`.

## Notes

- Some servers' anticheats flag moving with a container open. Turn the mod off (`"enabled": false`) on servers that don't allow it.
- Tested in single-player. Multiplayer servers with strict movement checks may still correct you.
- Only keyboard input is passed through. Controllers and touch aren't affected.

## License

CC0-1.0
