# BedrockMCP
An MCP server implementation for Minecraft (Windows), Inspired by [mcpelauncher-agent](https://github.com/bedrock-mc/mcpelauncher-agent).

## Features
- A DLL injected into `Minecraft.Windows.exe` (GDK build) that serves MCP over HTTP at `127.0.0.1:18080/mcp`.
- Screenshot capture via Windows.Graphics.Capture, falling back to reading the Direct3D 12 back buffer at `Present` where WGC is unavailable (Wine, such as [BedrockOnLinux](https://github.com/Wyze3306/BedrockOnLinux)).
- Mouse input through the game's `MouseDevice::feed` function, which registers clicks that SendInput and PostMessage do not.
- Keyboard input through PostMessage for menus and in-world movement.
- Gamepad input (`gamepad`: buttons, sticks, triggers) written into the game's own controller event queues from its GameInput poll, with no controller or virtual device attached (exact builds 1.26.70.3 and 1.26.71.1).
- Legacy JSON UI tooling from [Conduit Client](https://github.com/Conduit-BE/Client) (exact builds 1.26.60.5, 1.26.62.1, 1.26.63.1, 1.26.65.1, 1.26.70.3, 1.26.71.1 and Preview 1.26.70.26): reload the UI definitions (`ui_reload`, or Ctrl+R in game), read the active screen's control, binding and factory counts (`ui_screen`), its control tree with rects in client pixels (`ui_tree`), and the control at a point (`ui_at`). Ore UI screens have no control tree. In game, F3 toggles Conduit's diagnostics panel (screen name, control, binding and factory counts, FPS) and F5 toggles the hover inspector (name, type, rect and parents of the control under the cursor); `ui_overlay` toggles both from MCP.
- JSON UI helpers on top of the control tree: `ui_click` (click a control by name), `wait_for_screen`, `ui_screenshot` (numbered boxes over controls plus a legend), a before and after diff in `ui_reload`, automatic reload when a `ui/*.json` file changes (`ui_auto_reload`; `ui_auto_reload` and `ui_watch_dirs` in `config.json`), and `content_log` (the game's newest `ContentLog*.txt`, whose new lines are also appended to `ui_reload`).
- Packet capture inside the client, ported from [spyglass](https://github.com/EndstoneMC/spyglass) v0.4.0 without its overlay (release 1.26.40 to 1.26.71.1; no Preview pattern yet): `packet_capture` (status, restart, pause, resume), `packet_info`, `packet_find` (filters by name, id, direction, client decode failures, packet number range), `packet_get` (gophertunnel fields, client error with call stack, hex, and the client's own reflection-decoded fields on release 1.26.70), `packet_wait` (block until a matching packet arrives), `packet_session` (packets between a start and a stop call), `packet_failures` and `packet_packs` (rebuild resource packs a server sent). The payload writes the capture to `%TEMP%\bedrock_mcp_*.cap` (deleted when the game exits) and the tools read it with `tools/packetlog/packetlog.exe`, which decodes fields with gophertunnel; build it with `go build` in that folder. A capture includes the login packet with your identity tokens, so do not share it; the tools hide the fields and bytes of Login, SubClientLogin and ServerToClientHandshake unless `reveal_secrets` is true. `packet_capture: false` in `config.json` turns capture off; `packet_eager_fields: true` also decodes the registry-dependent packets (inventory, crafting, items) with the client's reflection data as they arrive.
- Game options: `options_get` reads every option from the running game (value, type, range) or from `options.txt`, and `options_set` changes one by save name, applies it at once and saves it (exact builds 1.26.65.1, 1.26.70.3, 1.26.71.1 and Preview 1.26.70.26).
- `send_chat` sends a chat message or runs a `/command` through the functions the chat screen calls on Enter, without opening chat (exact builds 1.26.65.1, 1.26.70.3, 1.26.71.1 and Preview 1.26.70.26).
- Ore UI (the HTML screens: Play, server forms, settings, in-world Ore UI) through the V8 API that the game's `v8.dll` exports, running scripts on the game's UI thread in each open view (the `cohtml.WindowsDesktop.dll` shipped with 1.26.65.1, which 1.26.70.3, 1.26.71.1 and Preview 1.26.70.26 ship unchanged): `ore_tree` (visible elements with text and rects in client pixels), `ore_click` (click by text or CSS selector; it also focuses text fields, so `type` writes into them), `ore_eval`, `ore_navigate` (router routes such as `/play/servers/add`) and `ore_command` (the native `window.__commands__` groups).
- Navigation without deep links: `main_menu` leaves the world (like Save & Quit) or closes open menus and returns to the main menu without a restart, `open_play_screen` opens the Worlds, Servers, Realms or Friends tab directly, `screen_stack` shows whether a world is loaded and the game's screen stack, `server_list` and `join_server` list and join saved servers. `add_server` and `connect_server` call the Servers tab's own functions in process by default; `method: "deeplink"` keeps the old deep links.
- Agent helpers: `health` (which parts work on this build and why not), `chat_log` (chat and command output from the packet capture), `click_text` (click by text in Ore UI or JSON UI), `input_reset` (drop queued input, release held keys, buttons, sticks and triggers). Every input tool takes `wait` (return once it ran) and `screenshot_after_ms` (attach a JPEG of the result); `screenshot` takes `format: "jpeg"` and a `region`. Arguments carry descriptions and ranges in the tool schemas.
- Tools: `screenshot`, `state`, `move`, `click`, `look`, `scroll` (menus and hotbar, through feed), `key`, `hold_key` (hold a key for a duration), `gamepad` (buttons, sticks and triggers of controller 0), `type`, `chat`, `batch` (several actions in one call for precise timing, e.g. double-tap to fly or holding two keys at once), `wait`, `open_uri`, `add_server` (add a server to the Servers tab), `connect_server` (join a server directly, no menu navigation), `ping`. An unknown key name in `key`, `hold_key` or `batch` is an error; `left`/`right` are the strafe actions, `arrowleft`/`arrowright` the arrow keys.

## Setup
Download the `bedrock-mcp` files from the latest release (`bedrock_mcp.dll`, `bedrock_mcp_injector.exe`, `packetlog.exe` for the `packet_*` tools, `relay.mjs`, `find_feed_signature.py`, `config.example.json` and the `skills` folder) and keep them in the same folder. The server reads `config.json` from that folder and creates it with defaults on first run, so copying `config.example.json` to `config.json` is optional (do it to customize port, auth, or keybinds).

Start Minecraft, then run the injector:

```powershell
.\bedrock_mcp_injector.exe
```

Register the server with Claude Code:

```powershell
claude mcp add --transport http bedrock http://127.0.0.1:18080/mcp
```

Other MCP clients take an `mcpServers` entry in their config JSON:

```json
{
  "mcpServers": {
    "bedrock": {
      "type": "http",
      "url": "http://127.0.0.1:18080/mcp"
    }
  }
}
```

If `auth_token` is set in `config.json`, pass it as a Bearer header:

```json
{
  "mcpServers": {
    "bedrock": {
      "type": "http",
      "url": "http://127.0.0.1:18080/mcp",
      "headers": { "Authorization": "Bearer YOUR_TOKEN" }
    }
  }
}
```

### Configuration

`config.json` sits next to the DLL and injector (the folder the injector loaded the DLL from). Every key is optional.

| Key | Default | Meaning |
| --- | --- | --- |
| `port` / `preview_port` | 18080 / 18082 | Port of the MCP endpoint in release / Preview |
| `auth_token` | `""` | Require `Authorization: Bearer <token>` |
| `input_mode` | `feed` | Default delivery for mouse input: `feed` or `postmessage` |
| `feed_signature` / `preview_feed_signature` | built in | Byte pattern of `MouseDevice::feed`; the built-in patterns are tried after it |
| `keybind_overrides` | `{}` | Action to key name, e.g. `{"jump": "space"}`; otherwise keybinds come from `options.txt` (re-read when it changes) |
| `options_path` | newest `options.txt` | The game's `options.txt` |
| `ui_auto_reload` | `true` | Reload JSON UI when a watched `ui/*.json` changes |
| `ui_watch_dirs` | the game's `Users` folder | Folders watched for `ui_auto_reload` |
| `packet_capture` | `true` | Record every packet the game reads or writes |
| `packet_eager_fields` | `false` | Decode registry-dependent packets with the client's reflection as they arrive |

A value of the wrong type keeps its default and shows under `config_warnings` in `state` and `health`. `docs/tools.md` lists every tool and its arguments; regenerate it with `node tools/gen_tools_doc.mjs` while the game runs.

### Always-on relay

`tools/relay.mjs` (Node 18+) keeps an MCP endpoint up at `127.0.0.1:18081/mcp` whether or not the game is running. It launches Minecraft when a tool is called while the game is closed, injects the payload whenever a new game process appears, and forwards tool calls once the payload answers. Until then, a call waits up to 20 seconds and returns an error that says what is happening and when to call again. It also adds a `game_status` tool, which shows the payload's `health` once it answers. Set `BEDROCK_RELAY_AUTOLAUNCH=0` to stop tool calls from starting the game; `game_status` with `launch: true` starts it.

```powershell
node tools\relay.mjs
```

Point the client at `http://127.0.0.1:18081/mcp` instead of port 18080. The relay uses the injector next to it (a release folder), else `build\relwithdebinfo\`; set `BEDROCK_MCP_INJECTOR` to use another one. It forwards the payload's `auth_token` from the `config.json` next to that injector (or `BEDROCK_MCP_TOKEN`), and `BEDROCK_RELAY_TOKEN` makes the relay itself require `Authorization: Bearer <token>`. Logs and the cached tool list are in `%LOCALAPPDATA%\BedrockMCP\`.

### Closing a client that does not exit

```powershell
powershell -ExecutionPolicy Bypass -File tools\stop-game.ps1
```

`stop-game.ps1` asks the game to close, ends it by force after 20 seconds (`-GraceSeconds 0` ends it at once) and checks that the process is gone. `-ProcessId` picks one process and `-Edition preview` picks Minecraft Preview. Exit code 2 means the process is already terminated but the kernel has not released its last thread. No further kill has an effect then, and Windows does not start a new client until the process leaves the list; `-StuckSeconds 600` waits for that.

To find the driver that holds the thread, leave `tools\trace-stuck-exit.ps1` running in an elevated PowerShell. It only watches, and when a client gets stuck it records a kernel CPU trace to `%LOCALAPPDATA%\BedrockMCP\stuck-exit\`.

### Agent skill

`skills/bedrock-mcp/SKILL.md` tells an AI agent how to use these tools: which tools read and click legacy JSON UI and Ore UI screens, how to move between menus, worlds and servers, key names, and how to recover. For Claude Code, copy the `skills/bedrock-mcp` folder to `%USERPROFILE%\.claude\skills\` (all projects) or to a project's `.claude\skills\`.

## Notes

* Both mouse and keyboard input work without window focus, and no tool moves focus to the game window, so you can keep working in other windows. The game locks the mouse to its window when play starts or resumes; the payload holds that lock back until the game window has focus. Without focus the game also ignores your real mouse, so moving it over other windows does not disturb the tools. Single-player opens the pause menu when the window loses focus; turn off "Show Pause Menu on Focus Lost" in the game's settings (or `options_set` `pause_menu_on_focus_lost` to `0`) and a local world keeps running in the background, so movement and `look` work while you use other windows.
* The mouse tools need `feed_ready: true` in `state`. It turns true without user input once the game has decrypted `MouseDevice::feed`; the payload then finds the static `MouseDevice` its callers pass.
* The Conduit hooks log to `%LOCALAPPDATA%\BedrockMCP\conduit.log`, and the overlay to `overlay.log` (factory rows while F3 is open). The overlay polls F3 and F5 every 15 ms, so synthetic key presses must be held briefly; the `key` tool's PostMessage presses do not reach it. Control types in `ui_tree` are known only for controls created after injection; `ui_reload` rebuilds them.
* Re-inject after each game restart.
* After a game update, regenerate `feed_signature` with `find_feed_signature.py` and place it in `config.json` (in the same folder as the DLL and injector). [docs/porting.md](docs/porting.md) lists every build-specific part (feed, the Conduit profile, packet capture, packet decoding) and how each was found.

### Security

The tools can run commands in the game, run scripts in its UI and write files, so both servers listen on 127.0.0.1 only and refuse requests a web page could make: the payload rejects a non-loopback `Host` and cross-site `Origin` (DNS rebinding), and the relay also requires `Content-Type: application/json`. Set `auth_token` if other local programs should not reach the tools. If `config.json` cannot be parsed, every tool except `ping` and `state` returns the parse error until it is fixed, so a typo never drops `auth_token`; keys with the wrong type keep their default and are listed under `config_warnings` in `state`. The payload logs to `%LOCALAPPDATA%\BedrockMCP\payload.log`.

## Build from source

Requirements: Visual Studio with the "C++ Clang tools for Windows" component and Windows SDK, CMake 4.3+, Ninja, and Git.

From Developer PowerShell for VS:

```powershell
cmake --preset relwithdebinfo
cmake --build --preset relwithdebinfo
```

Build outputs are generated in `build\relwithdebinfo\`. The injector loads a copy of the DLL from `%LOCALAPPDATA%\BedrockMCP\bin\` (named by its content hash; `--no-copy` loads it in place), so you can rebuild while the game runs; restart the game to load the new build, since a game that already has a build of the payload is not injected again. `ping` reports the payload version (`git describe`, stamped at configure time). For the packet tools, also run `go build` in `tools\packetlog`.

## Credits

* [Conduit Client](https://github.com/Conduit-BE/Client) (MIT), vendored in `third_party/conduit`
* [spyglass](https://github.com/EndstoneMC/spyglass) (MIT), packet capture ported into `third_party/spyglass` (see its README for what changed); `tools/packetlog` reads its capture format

Built with [Claude Code](https://claude.ai/code)