#include "tool_descriptions.hpp"

std::unordered_map<std::string, std::string> tool_descriptions()
{
    return {
        {"ping", "Check that the MCP server inside Minecraft is alive; returns the pid and payload version"},
        {"health", "Which parts work on this game build and why the others do not: payload version, edition, "
                   "game build, and for mouse feed, gamepad, JSON UI (Conduit), live options, direct chat, Ore UI and "
                   "packet capture whether each is ready, plus config errors and warnings and the input queue. "
                   "Call it first when a tool reports something unavailable. Also returns structuredContent."},
        {"input_reset", "Drop every queued input task and release keys, mouse buttons and gamepad buttons, sticks "
                        "and triggers left held. Use it when movement keeps going, a key seems stuck, or the queue is full."},
        {"click_text", "Click the first visible element whose text or name matches 'text', looking in Ore UI "
                       "views first (text, as ore_click) and then in legacy JSON UI controls (name, as ui_click). "
                       "'index' picks among several matches. Needs feed_ready. Use it when you do not know which "
                       "UI system the screen uses."},
        {"chat_log", "Chat, system messages and command output from the packet capture, one line each: '#number "
                     "+seconds dir [type] source: message (parameters)' and '[command ok|error] message "
                     "(parameters)'. 'last' newest lines (default 30); 'after' a packet number to read only newer "
                     "ones; the last line gives the 'after' for the next call. Use it to read command results "
                     "without a screenshot. Needs packet capture."},
        {"state", "Report window title, client size, focus state, feed_ready and gamepad_ready. "
                  "feed_ready must be true before mouse (feed) works; it turns true a moment after "
                  "the game first runs MouseDevice::feed (the game decrypts it on first use). gamepad_ready must "
                  "be true before gamepad works; health says why it is not."},
        {"ui_reload", "Reload the legacy JSON UI definitions from the active resource packs, the same as "
                      "Ctrl+R in game (Conduit). Edit the pack's ui/*.json files first, then call this. "
                      "With 'diff' (default true) it lists visible controls that moved, resized, appeared "
                      "or disappeared, as client-pixel rects; content log lines written during the reload "
                      "(JSON UI errors) are appended. Ore UI screens are not affected. Saving a ui/*.json "
                      "file also reloads automatically, see ui_auto_reload."},
        {"wait_for_screen", "Wait until the active legacy JSON UI screen name contains 'name' (e.g. "
                            "'chest', 'inventory_screen') and/or no longer contains 'leave' (e.g. the screen "
                            "you just clicked away from). Ore UI screens and loading report the name 'none'. "
                            "'timeout_ms' defaults to 10000, max 30000. Returns the screen name."},
        {"ui_click", "Click a visible legacy JSON UI control by name: exact name first, then names "
                     "containing it; 'index' picks among several matches (default 0). Moves and clicks "
                     "with feed at the control's center, so it needs feed_ready, and returns the control, "
                     "its rect and path. Does not check whether another control covers that point."},
        {"ui_screenshot", "Screenshot with numbered colored boxes over visible legacy JSON UI controls and a "
                          "legend (number: path [type] rect in client pixels). Select with 'filter' (name "
                          "contains), 'type' (exact, e.g. button), 'max_depth' (default 64), 'limit' "
                          "(default 60, controls in tree order); 'width'/'height' as in screenshot."},
        {"ui_overlay", "Turn Conduit's in-game F3 diagnostics panel ('panel') and F5 hover inspector "
                       "('inspector') on or off; omit a field to keep it. A panel turned on here stays "
                       "visible without window focus, so it shows in screenshot. The inspector follows the "
                       "real mouse cursor and draws only while the game window has focus; use ui_at "
                       "instead when the game is in the background."},
        {"ui_auto_reload", "Report or set ('enabled') automatic JSON UI reload when a ui/*.json file under the "
                           "watched folders changes (default: the game's Users folder; config.json "
                           "ui_watch_dirs overrides it). Returns the last automatic reload result."},
        {"options_get", "Game options by save name (the keys of options.txt, e.g. gfx_viewdistance, "
                        "gfx_guiscale_offset, audio_main). 'source' live (default) reads the running game's option "
                        "registry: value, type, range, and 'shared' when the option follows another profile's value; "
                        "file reads options.txt, which also has keybinds (keyboard_type_0_key.*) that live does not "
                        "list. 'filter' keeps keys containing any comma-separated term; 'limit' lines (default 300)."},
        {"send_chat", "Send chat or run a command immediately, without opening the chat screen and without "
                      "focus: 'text' starting with '/' runs as a command (e.g. '/time set day'), anything else is "
                      "sent as a chat message. It calls the same functions the chat screen calls on Enter, from the "
                      "game's own tick, so it needs a world or server to be open. Exact builds 1.26.65.1, 1.26.70.3, "
                      "1.26.71.1 and Preview 1.26.70.26; the keyboard-based 'chat' tool works on any build."},
        {"options_set", "Set a game option by save name in the running game and save options.txt. 'value' is "
                        "a string in the units options_get (source live) shows, which can differ from options.txt "
                        "(gfx_viewdistance is chunks live, blocks in the file): bool 0/1, an integer or number "
                        "inside the shown range (out-of-range values are refused), or text. Returns the value "
                        "before and after. Keybinds and per-input-mode options are not settable. Exact builds "
                        "1.26.65.1, 1.26.70.3, 1.26.71.1 and Preview 1.26.70.26."},
        {"packet_capture", "The payload's own packet capture (ported from spyglass, no overlay): 'status' (default) "
                           "reports whether the hooks are installed, the capture file, packet and drop counts, "
                           "whether client reflection is available, and hook errors; 'restart' starts a new "
                           "capture and resets packet numbers to 1; 'pause' and 'resume' stop and continue "
                           "recording without losing the capture."},
        {"packet_info", "Summary of the live packet capture (the payload records every packet the game writes or "
                        "reads, including the in-process server's in a local world): packet count, packets the "
                        "client failed to decode, and counts per direction and packet type. Packet numbers in all "
                        "packet_* tools are capture order; 'in' means the game read it, 'out' means the game wrote "
                        "it. packet_capture with action 'restart' starts a new capture and resets the numbers."},
        {"packet_find", "List captured packets, oldest first: '#number +seconds dir Name id len' plus the "
                        "client's decode failure and reason, and fields decoded with gophertunnel as JSON. "
                        "Filters: 'name' (comma-separated substrings, e.g. 'Text,ResourcePack'), 'id' (e.g. "
                        "'9,0x0b'), 'dir' (in/out), 'failed' (client failed to decode), 'unread' (client left "
                        "bytes unread), 'from'/'to' packet numbers. 'last' N shows only the newest N matches; "
                        "'limit' (default 50); 'fields' (default true); 'max_json' chars per packet (default "
                        "800, 0 for all). Login, SubClientLogin and ServerToClientHandshake carry identity "
                        "tokens, so their fields are hidden unless 'reveal_secrets' is true."},
        {"packet_get", "One packet in full: gophertunnel fields as indented JSON, the client's error with call "
                       "stack when it failed to decode, a hex dump of the body without the varuint header "
                       "('max_hex' bytes, default 2048, 0 for all), and with 'client_fields' (default true) the "
                       "fields as the client itself decodes them through its reflection data (release 1.26.70 "
                       "only; registry-dependent packets need packet_eager_fields in config.json). Packets with "
                       "identity tokens (Login, SubClientLogin, ServerToClientHandshake) show only their header "
                       "unless 'reveal_secrets' is true; do not reveal them in a shared transcript."},
        {"packet_wait", "Wait until a packet matching the filters (as in packet_find) is captured after packet "
                        "'after' (default: the newest when the call starts) and return it. 'timeout_ms' default "
                        "10000, max 30000; on timeout the error says which number to pass as 'after' to keep "
                        "waiting without missing packets. Call it before the action that should trigger the "
                        "packet only if the action is queued first; otherwise pass 'after' from packet_info."},
        {"packet_session", "action 'start' marks the newest packet under 'session' (default 'default'); action "
                           "'stop' returns the packets captured since that mark, with the same filters and "
                           "options as packet_find, and forgets the mark. Use it around an action to see "
                           "exactly what it sent and received."},
        {"packet_failures", "Packets the client failed to decode, grouped by direction, packet and the client's "
                            "reason, with the first and last packet number of each group. Use packet_get on one "
                            "of them for the call stack and bytes."},
        {"packet_packs", "Rebuild the resource packs a server sent (ResourcePackDataInfo and ResourcePackChunkData "
                         "in the capture, optionally between 'from' and 'to') into zips and extracted folders "
                         "under 'out' (default %LOCALAPPDATA%\\BedrockMCP\\packs\\<time>). Uses the content key "
                         "from ResourcePacksInfo for encrypted packs (decryption is untested). Packs a server offers "
                         "by DownloadURL (CDN) never travel as packets; they are listed, and fetched from that URL "
                         "only with 'download' true (the URLs are signed and expire). The payload must be "
                         "injected before joining the server so the capture holds the transfer."},
        {"content_log", "Last 'lines' (default 40, max 500) lines of the game's newest content log "
                        "(%APPDATA%\\Minecraft Bedrock[ Preview]\\logs\\ContentLog*.txt), optionally only lines "
                        "containing 'filter' (e.g. '[UI]', 'error')."},
        {"ui_screen", "Name of the active legacy JSON UI screen with its control, binding and factory "
                      "counts (Conduit diagnostics). Fails on Ore UI screens; use ore_tree there."},
        {"ore_tree", "Visible elements of every open Ore UI view (index.html in menus, gameplay.html in a "
                     "world; the Play screen, server forms, settings and other HTML screens): tag, classes, text "
                     "or label, and rect in client pixels (x,y wxh, the same units as move/click), 'covered' when "
                     "another element is on top. 'filter' keeps elements whose text or classes contain it; 'limit' "
                     "lines per view (default 150). Legacy JSON UI screens (start_screen, hud_screen, pause "
                     "screen) are not here: use ui_tree for those."},
        {"ore_click", "Click a visible Ore UI element by 'text' (its own text, aria-label, placeholder or input "
                      "value; exact match first, then contains) or CSS 'selector', 'index' among matches (default "
                      "0). Clicks its center with feed, so it needs feed_ready. A mouse click does not focus Ore UI "
                      "text fields, so when the element is or holds an input the tool also focuses it; then 'type' "
                      "writes into it."},
        {"ore_eval", "Run JavaScript in every open Ore UI view whose URL contains 'view' (e.g. 'index.html', "
                     "'gameplay.html'; omit for all) and return each view's result as JSON. The script's completion "
                     "value is the result, so end it with an expression. 'engine' (Coherent) and "
                     "window.__commands__ (native command groups) are available. Runs synchronously on the game's "
                     "UI thread; promises are not awaited."},
        {"ore_navigate", "Push (or with 'replace', replace) an Ore UI route through the same router event the "
                         "UI uses, e.g. /play/all, /play/servers, /play/servers/add, /play/realms, "
                         "/oreui-settings. Prefer open_play_screen and main_menu for those flows."},
        {"ore_command", "Call a native Ore UI command: window.__commands__[group][name].callable(...args). Omit "
                        "'group' to list every group with its commands."},
        {"screen_stack", "Whether a world is loaded, the active legacy JSON UI screen, and the game's screen "
                         "stack from the Ore UI router (legacy screens appear as /__bedrock__/<name>). The router "
                         "answers only while an Ore UI route is showing."},
        {"main_menu", "Go back to the main menu without restarting: in a world it leaves the world (saving a "
                      "local world, like Save & Quit) and waits until it has unloaded, then shows the main menu; out "
                      "of a world it closes whatever screens are open. Returns when the main menu shows (the legacy "
                      "start_screen up to 1.26.65, the Ore UI /main-menu route from 1.26.70)."},
        {"open_play_screen", "Open a tab of the Play screen directly: 'worlds' (your worlds), 'servers' (saved and "
                             "featured servers), 'realms' or 'friends'. Works from any menu, not from inside a world "
                             "(call main_menu first)."},
        {"server_list", "Saved external servers (the Servers tab list) with id, name, message of the day and player "
                        "count. Use an id with join_server."},
        {"join_server", "Join a saved external server by its id from server_list, through the same function the "
                        "Servers tab's Join button calls. Not from inside a world (call main_menu first). "
                        "Asynchronous: wait, then check with screenshot or screen_stack."},
        {"ui_tree", "Control tree of the active legacy JSON UI screen: name [type], rect in client "
                    "pixels (x,y wxh, the same units as move/click), effective layer. 'filter' keeps "
                    "controls whose name contains it and prints their full path; 'max_depth' (default "
                    "64), 'limit' lines (default 400), 'include_hidden' (default false). Types are "
                    "known only for controls created after the payload was injected; call ui_reload "
                    "to rebuild them."},
        {"ui_at", "The topmost visible legacy JSON UI control at client point (x,y) (the same pixels "
                  "as move/click): name [type], rect, layer and the path from the screen root."},
        {"screenshot", "Capture the game's client area as a PNG, scaled to fit within width x height "
                       "(default 1280x720, keeps aspect, never upscales; use width:0,height:0 for full "
                       "size). Works without focus. The image is the client area (no title bar); the "
                       "result's text line gives the exact formula to map image coordinates to "
                       "move/click client coordinates. 'format' jpeg (with 'quality', default 80) is several "
                       "times smaller than png; 'region' {x,y,width,height} in client pixels captures only that "
                       "rect, for reading small text. Input tools take 'screenshot_after_ms' to act and look in "
                       "one call."},
        {"key", "Press a key by name or configured action (e.g. 'forward','chat','w'; press/down/up). "
                "Keyboard uses PostMessage and works WITHOUT focus, in menus and in-world (movement). "
                "'left'/'right' are the strafe actions (a/d); use 'arrowleft'/'arrowright' for arrow keys. "
                "An unknown key name is an error, not a silent no-op. In menus, Escape and Backspace go back."},
        {"hold_key", "Hold a key down for 'duration' milliseconds (1-10000), then release it. 'key' is "
                     "a name or configured action (e.g. 'forward','sprint'). Runs as one queued task. "
                     "To hold several keys at once, use 'batch' instead."},
        {"type", "Type a Unicode string into the focused text field. Keyboard, works without window focus. "
                 "An Ore UI text field must be focused first: click it with ore_click, which focuses it."},
        {"chat", "Send a chat message or /command. 'via' auto (default) uses direct chat (as send_chat) where this "
                 "build supports it and otherwise opens chat and types (keyboard, no focus needed); 'direct' or "
                 "'keyboard' forces one. Read replies and command output with chat_log."},
        {"click", "Mouse button (left/right/middle; click/down/up). IMPORTANT: the game reads mouse "
                  "buttons via GameInput and IGNORES 'post' clicks - use method 'feed' for "
                  "clicks that register. The click lands at the last 'move' position. Needs feed_ready. "
                  "Input is applied asynchronously in FIFO order, so 'ok' means queued (pass 'wait' or "
                  "'screenshot_after_ms' to return after it ran); after a click "
                  "that triggers a heavy transition, wait then re-check with screenshot/state, do not "
                  "retry."},
        {"move", "Move the mouse to client (x,y). Use method 'feed' to position without focus; the "
                 "next 'click' lands here. Needs feed_ready (see state)."},
        {"look", "Relative camera look for in-world (dx,dy) through feed. Works without focus. A local world "
                 "opens the pause menu when the window loses focus unless the option pause_menu_on_focus_lost "
                 "is 0. Needs feed_ready."},
        {"scroll", "Scroll the mouse wheel by 'amount' notches (positive is wheel up: previous hotbar "
                   "slot, list moves up) at the last 'move' position. Method 'feed' reaches menus and the "
                   "in-world hotbar without focus; 'post' is ignored by the game. Needs feed_ready. A "
                   "notch is occasionally lost; when the exact hotbar slot matters, use number keys."},
        {"gamepad", "Gamepad input as controller 0, with no controller attached and without focus. Give exactly one "
                    "of 'button' (with 'action'), 'stick' (with 'x' and 'y') or 'trigger' (with 'value'). 'view' and "
                    "'menu' are the buttons also called back and start. In menus the dpad moves the selection, a "
                    "confirms and b goes back; in a world the left stick moves, the right stick looks, a jumps, lb/rb "
                    "change the hotbar slot and y opens the inventory (default bindings). Sticks, triggers and "
                    "buttons sent with 'down' stay until released; input_reset releases them all. Stick values "
                    "skip the game's deadzone, so small ones count. Gamepad input switches the game to its gamepad UI "
                    "mode; a mouse 'move' switches it back. While the game shows gamepad_disconnected_screen, the "
                    "first press only reconnects the controller and closes that screen. Use 'batch' to time or "
                    "combine inputs. Needs gamepad_ready (see state); exact builds 1.26.70.3 and 1.26.71.1 only."},
        {"wait", "Sleep for 'ms' milliseconds (0-10000; other values are an error)."},
        {"open_uri", "Open a raw minecraft: deep link through the shell. Deep links often fail to reach a "
                     "running game; prefer main_menu, open_play_screen, add_server and connect_server."},
        {"add_server", "Add an external server to the Servers tab list. 'port' defaults to 19132. The default "
                       "method 'oreui' calls the game's own add function in process and returns the refusal "
                       "reason (empty name, invalid address or port, already saved) or the new list; 'deeplink' "
                       "opens minecraft://?addExternalServer=name|host:port instead."},
        {"connect_server", "Join a server by address, skipping the menus. 'port' defaults to 19132. The default "
                           "method 'oreui' joins through the Servers tab's join function in process: it reuses a "
                           "saved entry named host:port, or adds one, joins and removes it again. Not from inside a "
                           "world (call main_menu first). 'deeplink' opens minecraft://connect/?serverUrl=host&"
                           "serverPort=port instead. The join is asynchronous: wait, then check with screenshot."},
        {"batch", "Run several input actions as one queued task, back to back with no HTTP round-trip "
                  "between them, for precise timing (double-tap to fly, holding two keys at once). "
                  "'actions' is an array of objects, each a 'tool' name plus that tool's args: "
                  "{\"tool\":\"key|type|click|move|look|scroll|gamepad|wait\", ...}. Example (fly): [{\"tool\":"
                  "\"key\",\"key\":\"jump\",\"action\":\"down\"},{\"tool\":\"wait\",\"ms\":30},{\"tool\""
                  ":\"key\",\"key\":\"jump\",\"action\":\"up\"},{\"tool\":\"wait\",\"ms\":120},{\"tool\":"
                  "\"key\",\"key\":\"jump\",\"action\":\"down\"}]. Every action is checked before any runs "
                  "(unknown tool, missing or mistyped field, 'ms' outside 0-10000); the error names the action "
                  "index. Returns ok once queued."},
    };
}
