# HITMAN 3 Legacy Mod Menu

An offline plugin for the Windows x64 launch build of HITMAN 3 (3.10.0.0), targeting [ZHMModSDK v1.0.0](https://github.com/OrfeasZ/ZHMModSDK/releases/tag/v1.0.0).

## In-game menu

- **F7** opens or closes the DirectX 12 overlay. **Esc** closes it.
- The **Giocatore** tab includes an invincibility toggle backed by the native `ZHitman5` setter. It becomes available when the matching player object has been captured in a mission.
- **Munizioni infinite** changes the native limited-ammo flag while active and restores the original flag when switched off.
- **Noclip** suppresses normal movement and updates the player's world transform. Close the menu to use WASD, Space and Ctrl. Hold Shift to accelerate.
- In a mission, the panel lists active NPC entries, their state and their character set and outfit variation numbers.
- Select an unconscious NPC to wake them on the next gameplay frame. Hidden bodies and NPCs being dragged or dumped are skipped.
- In **NPC**, select a living NPC and press **Rendi bersaglio** to add a native elimination objective to the active offline contract. NPCs without a repository ID cannot be registered.
- An optional toggle suppresses the game's focus-loss pause.

- **L’IA ignora 47** enables the launch build’s AI visibility flag for 47 until it is switched off or the mission changes.
- **Travestiti con l’aspetto esatto dell’NPC** uses the NPC variant when taking clothes through the game’s interaction. It also checks eligible bodies whose outfit normally lacks a variant for 47.
- In **NPC**, **Apri NPC in Spooner** selects the whole character and activates the free camera. Use **Sposta**, **Ruota** or **Ripristina trasformazione** on the NPC. The NPC's AI can resume its routine after moving.
- **Fai cadere arma principale** uses the engine's world drop for the selected NPC's main weapon. The NPC can pick up another weapon.
- **Attacca 47 (armato)** gives the selected active actor a native combat goal against 47. The command clears the current action and arms the NPC with a Bartoli 75R. Civilian actors get a guard outfit available in the mission so they use the native guard role. The AI then receives the discovered-player combat goal.
- **Attacca 47 (disarmato)** drops the NPC's primary weapon and sends the same combat goal. The NPC's AI still controls the response and can choose to look for another weapon. Turn off **L'IA ignora 47** before issuing either attack order.
- **Genera bodyguard** creates a new actor near 47 with the selected NPC's outfit, up to four per mission. It requests a pistol and assigns the game's walking escort goal. When the native hit receiver reports a projectile hitting 47, armed escorts receive a combat goal against that shot's NPC source. It returns to its escort goal when the threat clears. These AI controls are experimental on the launch build.
- **Usa modello NPC** in the **NPC** tab copies the selected NPC’s appearance while retaining 47’s current disguise role.
- **Spooner** is an experimental editor. Enable **Freecam**, then hold the right mouse button to look around. Use WASD, Space and Ctrl to fly and Shift for faster movement. Click a prop or a mission NPC, or pick one at the center. The outline follows the selection. Freecam holds the player movement flag until you leave the camera. **Sposta** and **Ruota** work on entities whose spatial transform the engine can edit. Leaving the tab or closing F7 restores the game camera.
- Selecting an NPC in Spooner opens its controls in the same panel. **Dai pistola** requests a Bartoli 75R. **Rendi bodyguard** recruits the selected NPC in place and assigns the native walking escort goal regardless of civilian or guard role. Recruitment clears active AI goals and resets the current weapon action. Recruits start unarmed. Give them a weapon to enable retaliation. Issuing **Attacca 47** removes the selected NPC from the escort.
- **Inventario** reads the catalogue from the installed game’s `Runtime` packages. Search by name, type or ID, then choose **Aggiungi all’inventario** or **Genera a terra**. The engine can reject internal entries that lack a usable item resource.

## Build and install

1. Open **Actions → Build mod DLL → Run workflow** and select the `main` branch.
2. Download the **HITMAN3-Legacy-ModMenu-x64** artifact from the completed run.
3. With the game closed, merge the artifact's `Retail` directory into the game's `Retail` directory. Copy `dinput8.dll` and `ZHMModSDK.dll` beside `HITMAN3.exe`, and copy `LegacyModMenu.dll` into `Retail/mods`. Replace the previous versions of these files.
4. Launch the game, enter an offline mission and press **F7**. Remove `LegacyModMenu.dll` to uninstall this plugin.

## Diagnostics

Open `%TEMP%\HITMAN3-LegacyLoader.log` to see where the proxy looks for the SDK and the plugin and to capture Windows loader errors. The proxy resets this log at startup.

Open `%TEMP%\HITMAN3-LegacyModMenu.log` to see plugin initialization, F7 events and panel creation. This file is reset when the SDK calls the plugin's initialization hook.

The workflow builds the loader and plugin from a pinned ZHMModSDK revision and the patch in `patches/loader-diagnostics.patch`. The overlay uses Dear ImGui and ImGuizmo, and the item catalogue uses JSON for Modern C++. Their licenses are included in the artifact. The game executable is not included. Source and binaries are distributed under GPL-3.0-only.
