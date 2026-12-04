# Changelog

All notable changes to this project will be documented in this file.

The format is based on [Keep a Changelog](https://keepachangelog.com/en/1.0.0/),
and this project adheres to [Semantic Versioning](https://semver.org/spec/v2.0.0.html).

## [Unreleased]

## [1.0.1] - 2026-12-03

### Changed

- Rebuilt for LeviLamina 26.60.13 (Minecraft 1.26.60.05). Needs LeviLamina 26.60.13 or newer.

## [1.0.0] - 2026-11-30

### Added

- Walk, sprint and jump while the inventory or a container screen is open (LeviLamina 26.60.10, Minecraft 1.26.60.x client)
- Vanilla-style sprinting in menus, including a sprint you open the screen with
- Movement is sent to the server too, so it doesn't pull you back
- Uses your keybinds from the game's Controls settings
- Pauses while a text box (creative search, anvil name) is selected
- Keeps walking after you close a screen while the key is still held
- `config.json` with per-input toggles, screen allow/block lists, screen-name logging and a troubleshooting log
