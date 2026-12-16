---
name: bedrock-mcp
description: Drive Minecraft Bedrock (Windows) through the bedrock MCP server - see the screen, read legacy JSON UI and Ore UI screens, click and type, move between menus, worlds and servers without deep links, play in a world, run commands, change options, and inspect packets. Use whenever a task involves operating, testing or debugging the running Minecraft Bedrock client through mcp__bedrock__* tools (screenshot, ui_tree, ore_tree, main_menu, connect_server, send_chat, packet_find, ...).
---

# Bedrock MCP

The bedrock MCP server runs inside `Minecraft.Windows.exe` (injected payload). Tools appear as `mcp__bedrock__<name>`; this file uses the bare names. Through the relay (`http://127.0.0.1:18081/mcp`) the game is launched and injected on the first call; when a tool answers that Minecraft is starting or being injected, wait the seconds it names and call again (`game_status` reports progress). Every tool takes an optional `edition`: `"release"` (Minecraft, the default) or `"preview"` (Minecraft Preview); both can run at once. In Preview the `packet_*` tools have no capture yet (`packet_capture` reports why).

## Work loop

0. Once per session (and whenever a tool says something is unavailable): `health` lists which parts work on this game build (mouse feed, JSON UI, live options, direct chat, Ore UI, packet capture) and why the others do not.
1. Look: `screenshot` (default 1280x720; its text line gives the image-to-client formula) and the screen readers below.
2. Act with the tool for the screen type.
3. Verify. Input tools answer `ok` when the action is queued, not when it took effect. Pass `screenshot_after_ms` (for example 500) to any input tool to get a screenshot of the result in the same call, or `wait: true` to return once it ran; otherwise check with `screenshot`, `wait_for_screen`, `screen_stack` or a screen reader. Do not repeat an action before checking.

`screenshot` takes `format: "jpeg"` (much smaller) and a `region` in client pixels for reading small text.

All coordinates for `move`, `click`, `ui_*` and `ore_*` are client pixels of the game window (see `state` for the size).

## Two UI systems

| Screen | System | Read | Click |
| --- | --- | --- | --- |
| Main menu (`start_screen`; the 1.26.70 bundle also has an Ore UI `/main-menu` route), HUD (`hud_screen`), "exit Minecraft?" dialog, and other screens `ui_screen` can name | Legacy JSON UI | `ui_screen`, `ui_tree`, `ui_at`, `ui_screenshot` | `ui_click` |
| Play screen (Worlds, Realms, Servers tabs), server add form, friends drawer, other HTML screens | Ore UI | `ore_tree` | `ore_click` |

Which system a given screen uses can change between game versions, so check instead of assuming. Tell them apart: `ui_screen` names a legacy screen, or fails / reports `none` on an Ore UI screen. `screen_stack` shows whether a world is loaded, the legacy screen name, and (while an Ore UI route is showing) the whole screen stack, where legacy screens appear as `/__bedrock__/<name>`.

`ore_tree` lists visible elements of every open Ore UI view (`index.html` in menus, `gameplay.html` in a world) with their text and rects. Use `filter` to narrow it. An element marked `covered` has something on top of it.

## Navigation (no deep links)

- `main_menu`: back to the main menu from anywhere. In a world it leaves the world the way Save & Quit does and waits until it unloads. Use it instead of restarting the game or pressing Escape repeatedly.
- `open_play_screen` with `tab`: `worlds` (the player's worlds), `servers` (saved and featured servers), `realms`, `friends`. Works from any menu; inside a world call `main_menu` first.
- Open a world: `open_play_screen` `worlds`, then `ore_tree` to find its name, then `ore_click` with `text` set to the world name. Wait about 10-20 s and confirm `ui_screen` is `hud_screen`.
- Servers: `server_list` (id, name, motd), `join_server` with an `id`, `connect_server` with `host` and `port` (reuses a saved entry named `host:port` or adds a temporary one and removes it after the join starts), `add_server` with `name`, `host`, `port` (returns the refusal reason or the new list). All of them refuse inside a world; call `main_menu` first. Joins are asynchronous: wait, then check. A failed join shows a `/disconnected...` route in `screen_stack`; `main_menu` clears it.
- `ore_navigate` pushes any Ore UI route (`/play/servers/add`, `/play/all`, `/oreui-settings`); prefer the tools above when they cover the case.
- Avoid `open_uri` and `method: "deeplink"`: deep links often never reach the running game.

## Clicking

- Legacy JSON UI: `ui_click` with a control `name` from `ui_tree` (exact match first, then substring; `index` picks among matches).
- Ore UI: `ore_click` with `text` (element text, aria-label, placeholder or input value) or a CSS `selector`, plus `index`.
- Not sure which system: `click_text` looks for the text in Ore UI first, then for a JSON UI control name.
- Anything else (world, panorama, a spot from a screenshot): `move` to client x,y, then `click`. Mouse tools need `feed_ready: true` in `state`.

## Typing and keys

- Ore UI text field: `ore_click` on the input (it focuses the field; a plain mouse click does not), then `type`. Check the value with `ore_tree` or `ore_eval`.
- Chat or commands: `chat` (or `send_chat`) with a `message` starting with `/` runs a command; `chat` uses direct chat where the build supports it and falls back to the keyboard. Read the replies and command output with `chat_log` (pass the `after` it returns to read only newer lines).
- `key`: names are letters, digits, single punctuation characters, `f1`-`f24`, `space`, `enter`, `escape`, `tab`, `backspace`, `shift`, `ctrl`, `alt`, `arrowup`/`arrowdown`/`arrowleft`/`arrowright`, `home`, `end`, `pageup`, `pagedown`, `numpad0`-`numpad9`, `vk:<code>`, or a configured action: `forward`, `back`, `left`, `right`, `jump`, `sneak`, `sprint`, `chat`, `command`, `inventory`, `drop`, `pause`. `left`/`right` are strafe (a/d), not arrow keys. An unknown name is an error.
- Escape and Backspace go back in menus. Escape on the main menu opens "Do you want to exit Minecraft?": dismiss it by finding its cancel control with `ui_tree` and `ui_click`, or with `main_menu`; never confirm it unless asked to quit.
- `hold_key` holds one key for `duration` ms. For several keys at once or exact timing use `batch` (for example double-tap jump to fly).

## Gamepad

`gamepad` sends input as controller 0 without a controller attached and without focus. It works only on the builds its description names; `state` shows `gamepad_ready`, and `health` says why it is not.

- `button`: `a`, `b`, `x`, `y`, `dpad_up`, `dpad_down`, `dpad_left`, `dpad_right`, `ls`, `rs`, `lb`, `rb`, `view`, `menu`, with `action` `press` (default), `down` or `up`.
- `stick` `left` or `right` with `x` and `y` from -1 to 1 (`y` 1 is up); `trigger` `left` or `right` with `value` from 0 to 1. Both stay where they are set until `0` releases them, so move for a set time with a `batch`: stick, `wait`, stick `0,0`.
- Injected stick values skip the game's deadzone handling, so small values move or turn slowly instead of doing nothing.
- Menus: the dpad moves the selection, `a` confirms, `b` goes back. World (default bindings): left stick moves, right stick looks, `a` jumps, `lb`/`rb` change the hotbar slot (`lb` is the previous one), `y` opens the inventory.
- Gamepad input switches the game to its gamepad UI mode (button hints, a crosshair cursor in the inventory, a different layout on some screens). A mouse `move` switches back, so `move` once before reading rects for `click`.

## In a world

- No tool moves focus to the game window, so the user can keep working in other windows. Single-player opens the pause menu when the window loses focus unless the option `pause_menu_on_focus_lost` is `0` (`options_get` shows it); with it off, movement and `look` in a local world work without focus. If it is on and the user wants unfocused play, ask before turning it off with `options_set`. Servers keep running without focus either way.
- Move with `hold_key` (`forward`, `sprint` + `forward` in `batch`), turn with `look`, hotbar with number keys, or `scroll` (positive is the previous slot; a notch is occasionally lost, so prefer number keys or `gamepad` `lb`/`rb` when the exact slot matters).
- Commands: `send_chat` with `/gamemode creative`, `/tp`, `/time set day`, and so on.

## Options, UI development, packets

- `options_get` (filter by save name, e.g. `gfx_viewdistance`) and `options_set` (value in the units `options_get` shows; it saves options.txt).
- Resource pack JSON UI work: edit `ui/*.json`, then `ui_reload` (with a diff of moved controls and content log errors), or rely on `ui_auto_reload`; `content_log` shows errors; `ui_overlay` shows the F3 panel.
- Ore UI scripting: `ore_eval` runs JS in each view (`view` filters by URL); `engine` and `window.__commands__` are available; `ore_command` with no `group` lists native command groups.
- Packets (the payload's own capture): `packet_capture` (status, restart, pause, resume), `packet_info`, `packet_find`, `packet_get` (adds the client's reflection-decoded fields on release 1.26.70), `packet_wait`, `packet_session` around an action, `packet_failures`, `packet_packs`. Captures contain login tokens: the tools hide Login and handshake packets unless `reveal_secrets` is true; do not reveal them.

## Recovering

- A key, stick or movement keeps going, or the input queue is full: `input_reset`.
- Wrong screen or stuck dialog: `main_menu`.
- `gamepad_disconnected_screen`: press any `gamepad` button; that press reconnects the controller and closes the screen, so repeat it if you wanted its action too.
- `feed is not ready`: wait a few seconds and retry; `state` shows `feed_ready`.
- `ore_*` says no view or unknown cohtml build: Ore UI tools exist only for the cohtml build that game 1.26.65.1, 1.26.70.3, 1.26.71.1 and Preview 1.26.70.26 ship; fall back to `screenshot` plus `move`/`click`.
- `the game's UI thread did not run a frame`: the game is minimized or loading; wait, or ask the user to restore the window.
- Build-specific tools (`send_chat`, `options_set`, `ore_*`, `main_menu`, server tools) say so in their error on another game build.
