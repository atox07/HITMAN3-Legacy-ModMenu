# HITMAN 3 Legacy Mod Menu

An offline plugin for the Windows x64 launch build of HITMAN 3 (3.10.0.0), targeting [ZHMModSDK v1.0.0](https://github.com/OrfeasZ/ZHMModSDK/releases/tag/v1.0.0).

## First build

- F7 toggles a window owned by the game. Use windowed or borderless mode so Windows can display it over the game.
- In a mission, the panel lists active NPC entries, their state and their character set and outfit variation numbers.
- Select an unconscious NPC to wake them on the next gameplay frame. Hidden bodies and NPCs being dragged or dumped are skipped.
- An optional toggle suppresses the game's focus-loss pause.

Player invincibility, guard invisibility, noclip, inventory grants, player model swaps and copying an NPC's exact disguise are pending. The 2022 SDK signatures for player lookup, outfit equip and item creation did not match the 3.10.0.0 executable that was inspected.

## Build and install

1. Open **Actions → Build mod DLL → Run workflow**.
2. Download the **HITMAN3-Legacy-ModMenu-x64** artifact from the completed run.
3. With the game closed, copy the artifact's `Retail/mods/LegacyModMenu.dll` into the game's `Retail/mods` directory. The v1.0.0 `dinput8.dll` and `ZHMModSDK.dll` belong directly in the game's `Retail` directory.
4. Launch the game, enter an offline mission and press **F7**. Remove `LegacyModMenu.dll` to uninstall this plugin.

The game executable and SDK binaries are not included. The workflow pins the SDK source revision. Source and plugin are distributed under GPL-3.0-only.
