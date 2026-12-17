# Porting to a new game build

Most of BedrockMCP works on any build, but a few parts depend on addresses or layouts of one exact `Minecraft.Windows.exe`. This page lists them and how each was found, so the next build can be done the same way.

Keep a copy of each build's executable outside `%LOCALAPPDATA%` (for example `C:\Users\<you>\re-inputs\mcbe-win-<version>\`), because the game's own folder is protected and REA refuses ReFS drives. Read the file version from the PE version resource; the profiles below select on it.

Supported builds: release 1.26.60.5, 1.26.62.1, 1.26.63.1, 1.26.65.1, 1.26.70.3, 1.26.71.1 and Minecraft Preview 1.26.70.26. Release 1.26.70.3 was ported from the files alone and then checked in game (see "Release 1.26.70.3" below). Release 1.26.71.1 was ported the same way and checked in game (see "Release 1.26.71.1" below).

| Part | Where it lives | What changes per build |
| --- | --- | --- |
| Mouse injection | `config.json` `feed_signature` (`preview_feed_signature` in Preview), built-in fallbacks in `src/payload/config.cpp`, `src/payload/feed.cpp` | The byte pattern and arguments of `MouseDevice::feed` |
| Gamepad (`gamepad`) | `src/payload/builds.hpp` `kGamepad`, layouts in `src/payload/gamepad.cpp` | GameInput poll RVA and the two instructions that reach the controllers; controller, queue and event layouts |
| JSON UI tools and F3/F5 overlay | `third_party/conduit/src/minecraft/versions/bedrock_*.hpp`, `compatibility.cpp`; hover factory signature in `experimental/legacy_reload.cpp` | RVAs of the reload, frame, screen and renderer functions, tables and masks; struct offsets |
| Packet capture | `third_party/spyglass/src/spyglass/signature.h` `kSignatures` | The `MinecraftPackets::createPacket` pattern |
| Client reflection fields | `third_party/spyglass/src/bedrock/`, entt commit and `MINECRAFT_VERSION_*` in `CMakeLists.txt` | The client's entt version and cereal schema layouts |
| Packet decoding | `tools/packetlog/go.mod` (gophertunnel), `capture.go` | Protocol version, capture format |
| Live options (`options_get` live, `options_set`) | `src/payload/builds.hpp` `kOptions` | `OptionRegistry::get` RVA, registry and Option layouts |
| Direct chat (`send_chat`) | `src/payload/builds.hpp` `kChat` | Tick hook, chat send and command RVAs, model offsets |
| Ore UI tools (`ore_*`, `main_menu`, `open_play_screen`, server tools) | `src/payload/builds.hpp` `kCohtml` | `cohtml.WindowsDesktop.dll` view vtable and the view-to-context offsets; route, facet and command names in `data/gui/dist/hbui` |

## Workflow for a new build

1. Copy the new `Minecraft.Windows.exe` next to the old ones and carry every address of the last profile: `python tools/port_rvas.py OLD.exe NEW.exe --profile 1.26.71.1`. It reads the addresses from `builds.hpp` and the Conduit profile, so nothing is typed by hand.
2. Add the new entries to `src/payload/builds.hpp` (`kChat`, `kOptions`, `kGamepad`) and a Conduit profile under `third_party/conduit/src/minecraft/versions/`, confirming each carried value by a second path as described below.
3. Check every address against the files, without the game: `python tools/verify_profiles.py C:\Users\<you>\re-inputs`. Each function address must hold the bytes the payload compares at run time, every other address must fall inside the file, and the built-in `MouseDevice::feed` patterns are searched in `.text`. `python -m unittest discover -s tools/tests` tests the parser itself.
4. In game, `node tools/smoke.mjs` runs the read-only checks (ping, `health`, state, screenshot, `ui_screen`, `screen_stack`, `options_get`, packet capture, `chat_log`) through the relay and never launches the game; `health` names any part that is not ready and why.

A build whose version has no entry but whose code is identical to a known one (a re-signed or re-packaged executable) is used automatically: direct chat, live options and the gamepad fall back to the first profile whose prologues all match, and `payload.log` names the profile used. Conduit still needs an exact profile.

## Release 1.26.71.1

The code is 1.26.70.3 at new addresses, apart from the embedded JavaScript engine and a small number of other functions. With RIP-relative operands and relative call and branch targets masked, 1,011 of the 1,053,512 `.pdata` functions of 1.26.70.3 have no identical counterpart in 1.26.71.1 (1,101 of 1,053,616 the other way). None of the functions below is among them: `port_rvas.py 1.26.70.3 1.26.71.1` matched each one strictly over its full length, so the struct offsets in their code are unchanged and the Conduit profile reuses `bedrock126703.layout`. Every address was confirmed by a second path on the file (no running game).

- feed (0xf4a630): the built-in 1.26.70 pattern matches once, and the whole function matches 1.26.70.3.
- Live options: `get` 0x2a8aca0 sits at slots `+0x08` and `+0xd8` of the registry vtables (0x103df550 base, 0x10463a30 derived). `isValidOption` (base `+0xd0`) reads `cmp edx, 0x344` and `[rcx+rax*8+0x20]`, `saveIfNeeded` (derived `+0xa8`) reads the path at `+0x1a70`, and `elevateSaveRequestMode` (derived `+0x120`) writes the field `0x1a94`.
- Direct chat: `_sendChatMessage` 0x1685fa0 is the only caller of `sendChatMessage` 0x160eff0 and one of two callers of the command function 0x772d4e0; it reads the model at `controller+0xd48` and `controller+0xbf0`. `ScreenController::tick` 0x39fd2f0 sits in 74 vtable slots, as many as in 1.26.70.3.
- Gamepad: the poll 0x8e3c80 has one vtable slot (0x10296040). The flag check at `+0x31f` (0x8e3f9f) reads 0x139d4138 and the array load at `+0x32c` (0x8e3fac) reads 0x139d4118; the references carried from 1.26.70.3 (8 of 8 and 25 of 28) give the same two addresses. The device callback (0x8e1870) and the static initializer (0xf5dbb0) also match over their full length, so the controller, queue and event layouts hold.
- Conduit tables (`bedrock_1_26_71_1.hpp`): all 13 tables were carried through code references, then compared with 1.26.70.3 slot by slot up to their end (1,258 slots, every function the same). The profile's functions sit at the slots the hooks use: owner `+0x10`/`+0x60`/`+0x68`/`+0x3c8`, callable `+0x10`, service `+0x08`/`+0x28`, scene stack `+0x128`/`+0x160`, render context `+0x28`/`+0x38`/`+0x40`/`+0x80`/`+0xa8`/`+0x100` and font `+0x30`.
- Short getters: `port_rvas.py` cannot carry clientOwnerGetter (0x281020), clientCacheGetter (0x2b4e0e0) and sceneNameGetter (0xef7fc0), because they have no unwind entry. They are read from the client table slots `+0x1c8` (`[rcx+0x1d0]`) and `+0x6c0` (`[rcx+0x240]`) and the scene stack slot `+0x128` (compares `[rcx+0x20]` with `[rcx+0x28]`).
- Return addresses: the frameCaller byte pattern is unique and ends at 0x8dccb4. primaryScreenNameCaller 0x798c85b follows `call [rax+0x160]` in the function that calls client `+0x668`. viewRender (0x644c420) has one caller, the legacy scene render (slot `+0x98`), right after the render context constructor (0x6218080), which installs the table 0x10530f50.
- Component masks: factory 0x139cfbb8 and binding 0x13aa7c10 are both read as `mov rcx,[rip+mask]; mov rax,[reg+0xb0]; test rax,rcx`.
- Hover types: the factory (0x5e6a9c0, type call at `+0x71c`) and the destructor (0x5e639a0) each match once in the searched range, and the getter, its `type` key and the accessor pass the checks in `installHoverTypeHooks`.
- cohtml: `cohtml.WindowsDesktop.dll` and `v8.dll` are byte for byte the 1.26.65.1 files, so `kCohtml` covers this build. The router, facet and leave-game names listed under "Ore UI views" are in the installed bundle, and `vanillaPreStartCommandGroup` is absent, as in 1.26.70.3.
- Packet capture: `createPacket` (0x2b8a550, max id `0x170`) is the only match of the release pattern.
- Packet decoding: the functions that use the protocol number 2259 in 1.26.70.3 use it here too, so gophertunnel v1.64.0 stays.
- Client reflection fields are off on this build, because `reflection_enabled` requires the 1.26.70 line. With the version check widened to 1.26.71, `packet_get` on a `CommandRequest` faults with 0xc0000005, so this line needs its own entt commit and headers as described under "Client reflection fields".

Checked in game on 1.26.71.1 (2026-12-16): `payload.log` selects the 1.26.71.1 profiles, `conduit.log` shows `automatic_backend_armed` and `native_hover_types_installed`, and `health` reports every part ready; `node tools/smoke.mjs` passes; `ui_screen`, `ui_tree` and `ui_at` work on `start_screen` and `hud_screen`; `capture_stable_window` returns the window while it is in the foreground; `send_chat`, `gamepad` (`lb`, `rb`), feed `look` and `click`, `options_get`, `options_set` and the `ui_overlay` panel work in a local world; `open_play_screen`, `server_list` and `main_menu` work; a local world is captured with no client decode failures. A plain chat message in a local world produces no `Text` packet, as in 1.26.70.3. Not checked: joining a remote server, and the hover inspector's drawing.

The game stopped responding once while leaving a local world, after about 20 `send_chat` calls; 22 more exits, 17 of them after `send_chat`, did not repeat it. The UI thread waited at 0x112bacf (`Wait for previous frame`) for a mutex while the render thread waited at 0x487a10d (`GraphicsTasks - Render`) without a timeout. The cause is unknown.

## Release 1.26.70.3

The executable is built without assertions, like 1.26.65.1, so `port_rvas.py 1.26.65.1 1.26.70.3` matched far more than it did for Preview, but its struct layouts are the Preview 1.26.70.26 ones. Every address below was confirmed by a second path on the file (no running game).

- feed (0xf256c0) is the eight-argument Preview shape, and its bytes are already decrypted on disk. The default `feed_signature` is now that pattern; the payload also tries the built-in 1.26.70 and pre-1.26.70 patterns after the configured one, so a `config.json` written by an older build keeps working.
- Live options (`k126703`): `get` 0x2a65c70 matched byte for byte; `isValidOption` reads `cmp edx, 0x344` and `[rcx+rax*8+0x20]`, `elevateSaveRequestMode` sits at `+0x120` (field `0x1a94`), and `saveIfNeeded` reads the path at `+0x1a70`: the Preview layout.
- Direct chat: `_sendChatMessage` 0x1661010 (prefix match) still reads the model at `controller+0xd48` and calls `sendChatMessage` 0x15ea060 and the command function 0x77082b0. Like Preview, no controller calls the model tick any more (65 had 37 reads of `controller+0xbf0` around `ScreenController::tick` callers, 70.3 has 19), so the payload hooks `ScreenController::tick` 0x39d7e40 (strict prefix match of 0x4b47f30) and reads the model at `+0xbf0`. A wrapper that loose-matched the old model-tick wrapper calls 0x63de800, which is an unrelated 0x30d0-byte function; do not use it.
- Conduit (`bedrock_1_26_70_3.hpp`): loader 0x119d290, frame 0x11e0ca0, uiReloadCallback 0x1412e00, serviceMethod 0xd98530, setClip, fill, drawText, spriteDraw and the resource constructor matched by bytes. The owner, scene stack, service, render context and font tables came through their slots and references and were checked against those matches (owner `+0x60`/`+0x10`, render context `+0x28`/`+0x80`/`+0xa8`). The `ClientInstance` table is the reordered Preview one: `+0x1c8` reads `[rcx+0x1d0]`, `+0x6c0` reads `[rcx+0x240]`, `+0x660`/`+0x668` read `[rcx+0x5f8]`. The completion (callable `+0x10`, 0x1253d60) passes `owner+0x9f8` to a walker reading `[node+0x40]`, and `cmp qword [rsi+0xa00], 1` occurs once. frameCaller is the Preview byte pattern (0x8b7d74). primaryScreenNameCaller (0x7966e2b) is the return after `call [rax+0x160]` in the function that calls client `+0x668` and compares the name with `hud_screen`. viewRender (0x6427070) is the call after the render context constructor (0x61f2bd0) in the legacy scene render (`UIScene - render`, slot `+0x98`). Both component masks are read as `mov rcx,[rip+mask]; mov rax,[reg+0xb0]; test rax,rcx`.
- Hover types: the factory has the Preview prologue, but its type call sits at `+0x71c` (Preview `+0x6cf`, 1.26.6x `+0x723`), so `installHoverTypeHooks` now takes the one call in the factory's first 0x1000 bytes that is followed by `90 83 f8 17 0f 87`.
- cohtml: `cohtml.WindowsDesktop.dll` is byte for byte the 1.26.65.1 file, so `kCohtml` covers it.
- Ore UI: the `vanillaPreStartCommandGroup` (and `goToMainMenu`) is gone from the executable and the bundle. The bundle also gained an Ore UI `/main-menu` route (`routes.json`, prerequisites `main-scene-stack`, `flux-if-possible`, `background`), but the title screen of 1.26.70.3 is still the legacy `start_screen`. `main_menu` keeps the old command where it exists; otherwise it accepts either `start_screen` or `/main-menu`, goes back to `/main-menu` with `core:router:go` when it is in the router history, or pushes it. From a world, leaving it already lands on `start_screen`; from the Play screen it returned to `start_screen` in game. The router, facet and server names the other tools use are unchanged.
- Packet capture: `createPacket` (0x2b65520, max id `0x170`) matches the spyglass v0.4.0 release pattern byte for byte (no stack cookie, unlike Preview). The packet walk goes up to id 512, so the new ids are covered.
- Packet decoding: protocol 2259, gophertunnel v1.64.0.

Checked in game on 1.26.70.3 (2026-12-10): the payload injects with `feed_ready` true; `conduit.log` shows `automatic_backend_armed` and `native_hover_types_installed`; `ui_screen`, `ui_tree`, `ui_at` (hover type path), `ui_reload` and `ui_overlay` (F3 shows `client_version 1.26.70.3`) work on `start_screen` and `hud_screen`; `options_get` live and `options_set` (audio_music, read back live and in `options.txt`, range check) work; `send_chat` sends chat and commands; feed `look` and `click` work in a world and `move`/`click` in menus; `open_play_screen`, `server_list` and `main_menu` (from the Play screen and from a world) work. spyglass v0.4.0 captures a local world with no client decode failures and gophertunnel v1.64.0 decodes the fields, but a plain chat message in a local world produced no `Text` packet (a `/me` command produced `CommandRequest` and `Text`); check that on a remote server. Joining a remote server was not tested. New creative worlds in 1.26.70 start with cheats off, so use a command that needs no cheats (`/me`) or turn cheats on to test commands.

## Carrying addresses with port_rvas.py

`tools/port_rvas.py OLD.exe NEW.exe name=0xRVA ...` carries each address from one build to the next:

- A function start is matched by its bytes with RIP-relative displacements and relative call and branch operands masked, first over the whole function, then over shorter prefixes, then again with every 32-bit displacement and every branch operand masked ("loose"). The output lists struct displacements that differ between the two matches, which is how moved struct fields show up.
- An address inside a function (a return address) is carried at the same offset once its function matches.
- Data is carried through the code that references it: each referencing function in the old build is matched and the same instruction in the new build is decoded. A vtable that no matched function references is carried through its slots: the slot functions are matched and the new `.rdata` is searched for their pointers.

From 1.26.65.1 to Preview 1.26.70.26 it carried only part of the addresses directly. Preview is built with assertions on (calls to an assert reporter, assert strings with full C++ names), outlines loops into new functions and moved struct fields, so many functions no longer match even with the loose mask. The assert strings help instead: a string such as `ClientInstance::getClientSceneStack()` has one code reference, in the function it names. Treat every carried value as a candidate and confirm it by a second path (a vtable slot the game calls, a constructor that installs a table, a getter body that reads the field).

## Editions

The relay drives release and Preview at once. Both run `Minecraft.Windows.exe`, so the injector tells them apart by package family (`Microsoft.MinecraftUWP_*` and `Microsoft.MinecraftWindowsBeta_*`, `--edition release|preview`, `--find` prints the pid). Every relay tool takes an optional `edition` (default `release`, or `BEDROCK_EDITION`); the relay strips it and forwards to the payload of that edition. The payload detects Preview from its own package family and then listens on `preview_port` (18082 instead of 18080), reads `%APPDATA%\Minecraft Bedrock Preview` and opens `minecraft-preview:` deep links.

## Ore UI views

The game's `v8.dll` exports the V8 embedder API (and most internals), and `cohtml.WindowsDesktop.dll` runs each view's JS on the game's UI thread, entering the isolate with `Isolate::Scope` and no `Locker`. The payload therefore runs scripts from the Conduit frame hook (`ui::on_ui_thread`): `Isolate::Enter`, `Context::Enter`, `HandleScope`, `TryCatch`, `Script::Compile`, `Script::Run`, resolved by their mangled names.

An idle view runs no JS and the game makes no calls into it (no `View::Advance`, no events), so no hook sees its context. The payload finds the views instead:

1. `View::Advance` is the cohtml function the game calls through `[view+0x20]->vtable[0x30]` in its per-view UI update (1.26.65.1 `0x52ce141`, found from a stack recorded on `v8::Context::Enter` after a click). In cohtml it is `0x4cf40`, referenced once in `.rdata`, at `0x6040a8`, so the ViewImpl vtable is `0x604078`.
2. With a view pointer and a context captured from a `Context::Enter` call, a pointer scan from the view found the context's global handle slot at `*(*(view + 0x108) + 0x10)`.
3. At run time the payload scans committed private read-write memory for the vtable address. A destroyed view no longer carries it (the destructor chain rewrites the vtable pointer), and every script run re-checks it on the UI thread, where views are created and destroyed.

Preview 1.26.70.26 ships the same `cohtml.WindowsDesktop.dll` byte for byte, so `kCohtml` covers it unchanged.

`check_cohtml` accepts only the cohtml build whose `TimeDateStamp`, `SizeOfImage`, vtable slot and `Advance` prologue match. For a new cohtml, repeat steps 1 and 2: record stacks on `Context::Enter` after a click to find the game's `Advance` call, then scan from a view for the slot that holds the captured context.

Names the tools rely on, all from the Ore UI bundle (`index-*.js`, `routes.json`):

- Router: `engine.trigger("core:router:push" | "core:router:replace" | "core:router:go", ...)`, and `core:router:requestState` answered by `core:router:changed` (only while an Ore UI route is showing). Play tabs are `/play/all`, `/play/servers`, `/play/realms`, `/play/friends`.
- Commands: `window.__commands__[group][name].callable()`; `vanillaGameplayLeaveGameCommandGroup.leaveGame` and `vanillaPreStartCommandGroup.goToMainMenu`. Calling `goToMainMenu` while a world is loaded only covers it with the start screen, so `main_menu` leaves first.
- Facets: `engine.trigger("facet:request", name, id, {})` answers with `facet:updated:<id>`. Requesting under the facet's own name fails with `facet-is-already-active` while the UI holds it, so the payload uses a private id and discards it after use. `vanilla.externalServerWorldList` (`addExternalServerWorld(name, address, port)` returns null or an error code 0-6, `removeExternalServerWorld(id)`), `vanilla.networkWorldJoiner` (`joinExternalServer(id)`). `vanilla.inGame.isInGame` stays false inside a world, so a loaded world is detected by its `gameplay.html` view.
- A mouse click does not focus an Ore UI `<input>`; `ore_click` calls `focus()` on it, after which posted `WM_CHAR` input lands.

## Live options

The game keeps every option in an `OptionRegistry`, an array of `unique_ptr<Option>` at `registry+0x10` indexed by option id (`0x339` entries in 1.26.65.1; `isValidOption` and `_registerOption` both compare against that count). There is no map by save name, so the payload walks the array and compares each option's save name.

How the 1.26.65.1 layout was found:

1. Save names such as `gfx_viewdistance` are copied inline with `movups` in the registration function, so `lea` searches miss them; search RIP-relative references to the string data instead. They lead to the registration function (`0x5b0c2c0`) and to `_registerOption` (`0x5af8ba0`), which stores into the array.
2. `OptionRegistry::get(out, id)` (`0x5af9150`) is a short function in the registry vtable at slots `+0x08` and `+0xd8`: `push rsi; sub rsp,20h; mov rsi,rdx; mov edx,r8d; call ...; mov [rsi],rax`. It returns through a hidden out pointer. The payload hooks it to capture the registry objects, because no global holds them; it picks the one whose path string at `registry+0x1a08` is the active `options.txt` (the game writes it with `/` separators).
3. The Option classes have one vtable per type; find them from the `_purecall` slots of the base vtable. Slot `+0x20` is load from a `std::string const&` (it only reads and copies the string, so a DLL-owned string is safe).
4. `Option+0x8` is the Impl: `+0x188` save name (`std::string`), `+0x1d4` type (0 bool, 2 float, 4 string, 5 int, 6 enum, 8 string list; 1 and 3 are per-input-mode and have an empty `+0x20`), `+0x238` override source (a shared option from another profile; follow it), `+0x260` a save-request functor whose second word (`+0x268`) is the owning registry.
5. Values live in the Option itself: bool `+0x10`; float value `+0x18`, min `+0x10`, max `+0x14`; int and enum value `+0x18`, max `+0x10`, min `+0x14`; string `+0x10`.
6. To save, call the registry vtable `+0x118` (`elevateSaveRequestMode`, argument 1) and `+0xa8` (`saveIfNeeded`), from the UI thread.

Preview 1.26.70.26 (`k1267026`): `get` matched byte for byte (0x2efdf00). The array moved to `registry+0x20` and holds `0x345` options. `_registerOption` no longer stores into the array inline, so read the count from `isValidOption` (registry base vtable `+0xd0`, `cmp edx, 0x344`). `saveIfNeeded` (Options vtable `+0xa8`) reads the same fields in the same order in both builds, which shifts the path to `+0x1a70`; `elevateSaveRequestMode` is the same leaf function but now sits at `+0x120`. Option and Impl offsets are unchanged.

The string loader neither clamps nor converts units: `gfx_viewdistance` is 46 chunks live and 736 blocks in `options.txt`, and loading `"736"` stored 736 chunks. `options_set` therefore checks numbers against the option's own range before loading. Keybinds are not options; they are `KeyboardRemappingLayout` objects at `registry+0x1ab8`.

## Direct chat and commands

The chat screen's Enter button (`button.send`) calls `ChatScreenController::_sendChatMessage` (`0x4ff5e00`), which branches on a leading `/`:

- Chat: `MinecraftScreenModel::sendChatMessage(model, std::string const&)` (`0x2680900`). It copies the text into a `TextPacket` and sends it.
- Command: `0x683060(std::string const& command, NotNullNonOwnerPtr<IClientInstance>)`, keeping the `/`. The pointer argument is passed by value (a 0x18-byte `{handle, control, instance}` the callee releases), so the payload copies `model+0x48..0x58` and increments the control block's use count at `+8` first, as the game's own two call sites do.

Both must run on the UI thread with a live screen model. The payload hooks the screen model tick (`0x4d5c2e0`, `rcx` is the `ClientInstanceScreenModel`; `HudScreenController::tick` calls it every tick) and sends one queued message after the original returns. To find these again: start from the `button.send` name hash (`0x9c96df27`) handler, or from `ChatScreenController` code that compares the text with `"/cls"` (the dev-console check at controller `+0xdb3`); the command function then leads to `MinecraftCommands` and the `CommandRequestPacket` constructor (`0x4198950`, packet id `0x4d`).

Preview 1.26.70.26: `_sendChatMessage` (0x17f64a0) matched by prefix, and its two call sites give `sendChatMessage` (0x17768d0) and the command function (0x888d8b0). The screen controllers there no longer call a model tick at all, so the payload hooks the base `ScreenController::tick` (0x409cbc0, old 0x4b47f30, `rcx` is the controller) and takes the model from `controller+0xbf0`, the field the old controllers passed to the model tick and that `_sendChatMessage` still reads (`Chat::tick_model`).

On the builds that hook `ScreenController::tick`, menu and toast controllers tick in a world too, and their model is a smaller class: `sendChatMessage` reads `model+0x198` and `+0x1a8`, past its end, and crashes. The payload therefore sends only from a model whose vtable is `Chat::model_vtable`, the `ClientInstanceScreenModel` that the HUD, pause and chat screens share (1.26.71.1 0x10339f20, 1.26.70.3 0x10311cf0, Preview 1.26.70.26 0x12e8e490). Its constructor (0x1605b60, 0x15e0bd0, 0x1767820) lies about 0x9000 to 0xf100 before `sendChatMessage`, installs that table and fills `+0x190` to `+0x1a8`. Both chat functions also call a client instance virtual (`Chat::local_player_slot`) and dereference the result, which is null until the player has spawned, so the payload calls it first and leaves the text queued while it returns null. The slot is in the first calls of `sendChatMessage`: the result is read at `+0x200`.

## MouseDevice::feed

`feed` is the seven-argument `MouseDevice::feed(this, buttonId, buttonData, x, y, dx, dy, forceMotionlessPointer)`. Its prologue pushes eight registers, spills the four register arguments and reads the three stack arguments at `rsp+0xb0`, `0xb8`, `0xc0` and `0xc8` (`movzx ... word [rsp+0xc0]` and so on). That run of bytes, starting at the function's first byte, is the signature in `config.json`; regenerate it with `find_feed_signature.py`.

- Preview 1.26.70.26 `feed` (0xfeb640) reads one more stack argument: an int at `rsp+0xc8`, stored in the event at `+0x34` (the old build stored 0 there), with `forceMotionlessPointer` moved to `rsp+0xd0`. The payload always passes 0 for both trailing arguments, which is the same event on either build. Its signature is `preview_feed_signature`.
- The wheel is `buttonId` 4 with the signed delta in `buttonData` (the game's own wheel caller, 1.26.70.3 RVA 0x8c0d8f, clamps it to -128..127 first). `buttonData` is effectively 8 bits, so the payload sends one call of ±`WHEEL_DELTA` per notch rather than a summed delta.
- The game decrypts `feed` lazily, so the payload retries the scan every 500 ms instead of failing at startup.
- The `MouseDevice` instance is static. Every caller loads it with `lea rcx, [rip+disp]` within 0x40 bytes before `call feed`; `find_static_instance` takes the address most callers use. If that vote stops working (an inlined caller, a different register), the MinHook detour in the same file captures `this` from the first real mouse event.
- The payload hooks `feed` with MinHook and drops the game's own calls while another process has focus, because the game's input poll also passes on real mouse readings then. `mouse_filter.hpp` decides; the payload's own calls go to the trampoline and skip it. Events from a mouse message the payload posted pass, and so does the release of a button pressed with focus.
- A separately injected spyglass DLL (its overlay) hooks `feed` too and replaces its first bytes with a jump. `find_patched_feed` therefore scans for the signature without its first 16 bytes, accepting a match that starts with `E9` or `FF 25`. A spyglass DLL injected after the payload meets the payload's jump there. spyglass documents its own recipe for `feed` in `src/spyglass/signature.h` upstream; reuse it to confirm the function.

## Gamepad

The game reads gamepads in one GameInput poll that the game thread runs every frame, focused or not and with no controller attached. The poll turns each reading into events and appends them to ring buffers in static controller objects. The payload hooks the poll, lets it run, then appends its own events to every queue of controller 0 the same way, so the write happens on the thread that owns the queues. The addresses below are from release 1.26.70.3; 1.26.71.1 is the only other build with an entry, and `port_rvas.py` finds no match for the poll in 1.26.65.1 or Preview 1.26.70.26.

How to find them again:

- Poll (0x8bed40, `void(void* self)`, vtable slot at 0x1026de40): it calls `IGameInput::GetCurrentReading` (interface at `self+0x120`, vtable `+0x20`) with `GameInputKindGamepad` (0x40000), then `GetGamepadState` on the reading (vtable `+0x90`). The table of `GameInputGamepadButtons` masks and the game's button ids sits just after its vtable (0x1026de68).
- Controller array: inside the poll, `cmp byte [rip+enabled], 1` (0x8bf05f, flag 0x139ac138) precedes `mov r9, [rip+controllers]` (0x8bf06c, array 0x139ac118), followed by `shl rcx, 4` and a load, because the array is the storage of a `std::vector<std::shared_ptr<...>>`. `kGamepad` stores both instructions, and the payload takes the two addresses from their operands. A static initializer (0xf38c40) creates four controllers.
- Controller object: begin and end of its queue vector at `+0x08` and `+0x10`, connected byte at `+0x20`, id at `+0x24`. The device callback (0x8bc930) connects a controller by emptying its queues, appending a type 5 event and setting the byte; the poll clears the byte when the device goes away, and in a world the game then shows `gamepad_disconnected_screen`. When the byte is 0, the payload makes the same connect writes before a press or a stick or trigger move, and skips releases. The game uses that first press only to close the screen. On a PC with no XInput controller the byte was 1 at start and dropped to 0 a few minutes later; which device caused that is unknown.
- Queue (0x79f8 bytes): 600 events of 0x34 bytes from `+0x08`, the first used index at `+0x79e8`, the last used one at `+0x79f0`, which is 600 when the queue is empty. The append is inlined several times in the poll: it compares the last index with 600 and multiplies it by 0x34. A full queue drops its oldest event.
- Event: type at `+0`, control id at `+4`, payload from `+8`, controller id at `+0x30`. Type 0 is a button (int state 1 or 0 at `+8`, 1 at `+0xc`), type 1 a stick (int 1 moved or 2 released at `+8`, floats x and y at `+0xc` and `+0x10`), type 2 a trigger (float at `+8`), type 5 a connection change (byte 1 or 0 at `+4`). Sticks and triggers use id 0 for left and 1 for right.
- Button ids: a 0, b 1, x 2, y 3, dpad up 4, down 5, left 6, right 7, left stick 8, right stick 9, left shoulder 10, right shoulder 11, view 12, menu 13.

The poll applies the stick deadzone before it writes an event, so injected stick values bypass it. Check a port in a test world: `lb` and `rb` each produce one `MobEquipment` packet with the neighboring slot, and `PlayerAuthInput` reports `InputMode` 3 after gamepad input.

## Conduit profile (JSON UI tools, F3/F5 overlay)

Each supported build has a profile in `third_party/conduit/src/minecraft/versions/` and an entry in `compatibility.cpp` keyed on the exact PE file version. A build without a profile loads no Conduit hooks; the rest of the payload still works.

Upstream Conduit (`docs/reverse-engineering/1.26.6x-compatibility-profile.md` in Conduit-BE/Client) records each port. The method that carried 1.26.60.5 to 1.26.62.1, 1.26.63.1 and 1.26.65.1:

1. Take the previous profile's functions and bound each one with the PE unwind table (`.pdata`).
2. Disassemble both builds with Capstone and compare instruction bytes after masking RIP-relative displacements and relative call and branch operands. When a function matches over its full length, its layout is unchanged and only the address moved.
3. Match vtables in `.rdata` by resolving several function pointers at the same slot offsets in both images. From 1.26.63.1 to 1.26.65.1 the matched vtables moved by exactly `0x1000` and kept their slots.
4. Resolve the scene-name getter through the scene stack table slot `+0x128`.
5. Find the factory and binding component masks through the RIP-relative references from their component constructors.
6. Record the return addresses the hooks check (the frame caller and the primary screen-name caller) from the call sites.

Before hooking, Conduit checks each entry's prologue in committed executable memory (`matchesMainExecutableCode`), so a wrong address fails closed. After porting, check `%LOCALAPPDATA%\BedrockMCP\conduit.log` for `automatic_backend_armed`, call `ui_screen` on the title screen and `ui_reload` after a visible pack edit.

The F3/F5 renderer RVAs (`viewRenderRva`, `flushTextRva`, `drawTextRva`, `fillRva`, `setClipRva`, `textWidthRva`, the context and font vtables) are in the same profile and are found the same way.

### Preview 1.26.70.26

How each part of `bedrock_1_26_70_26.hpp` was found where `port_rvas.py` did not carry it directly. Vtable slot offsets of the owner (`MinecraftGame`), service, context, callable, scene stack and render context tables did not move; the `ClientInstance` table was reordered.

- Owner table: carried through its slots; `+0x60` is the loader and `+0x10` the frame. `ownerService` 0x848 and `ownerContext` 0x230 come from the loader body.
- callableTable: the `lea rax,[rip+X]` the loader stores into its local callable; completion is `callableTable+0x10`.
- uiReloadCallback: the code that loads the string `button.reload_ui_definitions` registers it; the `lea rax,[rip+table]` just before the string is a callable table whose `+0x10` is the callback. The callback's call after its guard check is the reload action (0x2429200), which shows the client slots (owner getter `+0x1c8`, cache getter `+0x6c0`), the owner slots (`+0x60`, `+0x68`) and the service slot (`+0x28`).
- clientTable (`ClientInstance`): scan `.rdata` for a table whose `+0x1c8` and `+0x6c0` slots are both `mov rax,[rcx+disp32]; ret`; confirm that old client slot functions match into it at shifted slots, and that the functions named by the assert strings `ClientInstance::getClientSceneStack()` and its `const` variant (both read `[rcx+0x5f8]`) sit at `+0x660` and `+0x668`. The getter bodies give `clientOwner` 0x1d0 and `clientCache` 0x240; the game's own screen selector calls `+0x668`, so that is `playerStackSlot`.
- `ownerClientMap` 0x9f8 and `clientMapValue` 0x40: the completion passes `owner+0x9f8` to an outlined map walker that reads `[node+0x40]`; `ownerClientCount` 0xa00 from an owner method doing `cmp qword [rsi+0xa00], 1`.
- frameCaller: the byte pattern `48 8b 86 ?? ?? 00 00 48 8b 48 48 48 8b 01 48 8b 40 10 ff 15 ?? ?? ?? ?? e8` is unique in both builds; the return address is the trailing `e8`.
- Scene stack: the string `SceneStack UI destroy group` is used once, in the `SceneStack` constructor, which installs the table and now keeps the scene vector at `+0x20` (`stackScenes`). Slot `+0x160` is the screen-name accessor, `+0x128` the empty check.
- primaryScreenNameCaller: the only function that references both `hud_screen` and `pause_screen`; it calls client `+0x668`, then stack `+0x160`, and the return address follows that call.
- `ownerFrontendStack` 0x1d68: `MinecraftGame::getMainSceneStack()` (named by its assert string) reads it, at owner slot `+0x3c8`.
- legacySceneTable: the string `UIScene - render` is used by the render function at slot `+0x98`. visualTree, factory and binding component tables: carried through their constructors and destructors.
- Component masks are thread-safe statics read as `mov reg,[rip+mask]; mov rax,[control+0xb0]; test rax,reg`; Preview reads them in outlined getters (factory 0xe75fb0, binding 0x6b49490), found from the callers of the component constructors.
- Renderer: match `fill` and `drawText` by bytes, find their pointers in `.rdata` and subtract the old slot offsets to get the render context table; read flushText `+0x38`, drawImage `+0x40`, setClip `+0xa8` and textureGetter `+0x100` from it. viewRender is the caller of the context constructor that then calls the function containing the flush (`or r8, 1<<32; call [[ctx]+0x38]`). textWidth is font table slot `+0x30`.
- Hover types: the control factory frame grew, so `installHoverTypeHooks` also accepts the Preview factory prologue (`... 48 81 ec 38 0a 00 00 ... 66 0f 7f b5 a0 09 00 00`), whose type call sits at `+0x6cf`.

Check in game with `ui_screen` (controls and bindings counted), `ui_tree`, `ui_reload`, and `ui_overlay` for the renderer.

## Packet capture

The payload captures packets with code ported from spyglass v0.4.0 (`third_party/spyglass`, see its README). It depends on a single pattern, `MinecraftPackets::createPacket`, whose head bounds-checks the packet id and dispatches through a jump table; the hook then creates one packet per id and swaps the read and write slots of every packet vtable. `packet_capture` (status) reports whether the pattern was found and how many packet classes were hooked.

To support a new build:

1. Find `createPacket` in the new executable from the string `readNoHeader failed! packetId: {}`: it has one `lea` reference inside a small error helper, whose single caller is the `NetworkSystem` packet loop, and `createPacket` is the callee that starts with `cmp edx, <max id>` and a jump table (the full recipe is in `signature.h`).
2. Compare its first 48 bytes with `kSignatures`. For 1.26.65.1 it matched the release pattern (`createPacket` at RVA `0x23764d0`, max id `0x169`), and for 1.26.70.3 too (`0x2b65520`, max id `0x170`). If no pattern matches, add one cut from the new bytes; each pattern must match exactly once in `.text`.
3. Inject and check that `packet_capture` reports hooked classes and that the packet count grows while you play.

Checked in game on 1.26.70.3 (2026-12-10): no overlay at startup and no spyglass DLL loaded; 243 packet classes hooked; a local world captured about 20k packets with no client decode failures and no drops; client reflection decoded CommandRequest, Text, LevelChunk and StartGame, while PlayerAuthInput (registry-dependent) reports that it needs `packet_eager_fields` (not tested with it on); `packet_session`, `packet_wait`, pause, resume and restart work. In a local world each packet shows twice (out and in), because client and server share the process.

Preview 1.26.70.26 has no pattern yet: `createPacket` (0x3020eb0, max id `0x170`) now opens with a stack cookie, so neither the release pattern nor upstream's 1.26.70.21 preview pattern matches. Cutting a pattern from its bytes is the next step there.

### Client reflection fields

`packet_get` also shows a packet's fields as the client decodes them, by walking the client's cereal reflection data (entt meta). The headers in `third_party/spyglass/src/bedrock/` mirror the client's layouts for the line set by `MINECRAFT_VERSION_*` in `CMakeLists.txt` (1.26.70), and entt is pinned to the commit spyglass uses for that line; `reflect.cpp` checks the entt type hashes at compile time. Reflection therefore runs only on a client whose file version has the same major.minor.patch, and a structured exception handler turns it off for the session after any fault. spyglass v0.4.0's 1.26.60 build (entt 4.0) crashed 1.26.65.1 in `decode_fields` (`entt::meta_type::from_void`) while a server sent its resource pack list, which is why this is gated per line. For a new line, take the entt commit and header changes from the spyglass release that supports it, update the version definitions, and check `packet_get` on a few packets of a local world and of a server.

## Packet decoding

`tools/packetlog` decodes capture bodies with gophertunnel. When the game's protocol number changes (`bedrock-protocol-docs` releases list it; 1.26.60 to 1.26.65 is 2225), update `github.com/sandertv/gophertunnel` in `go.mod` to a release whose `minecraft/protocol/info.go` has that `CurrentProtocol`, then `go test ./...`. Packets gophertunnel does not know show `gophertunnel_error` or `gophertunnel_unread`; the client's own decode result in the capture is unaffected. 1.26.70 (Preview 1.26.70.26 and release 1.26.70.3) speaks protocol 2259 (the constant the `LoginPacket` constructor stores); gophertunnel v1.64.0 has it.

`capture.go` reads capture format version 2 (`SPYGCAP\0`, `.cap` blobs and 32-byte `.index` entries), which `third_party/spyglass/src/spyglass/store.cpp` writes. If that format changes, change `kVersion` there and the reader together.

## Packet hooks without createPacket

Commit `1dedf03` hooked the plaintext packet path directly, before spyglass replaced it. If the vtable walk ever stops working on a build, these 1.26.65.1 functions are the places to start (all checked against LeviLamina 26.60.8 and Endstone headers):

- `NetworkSystem::send` (`0x2360650`) writes the varuint header (`id | recipient << 10 | sender << 12`) into the stream at `this+0x190`, calls the packet's vtable `+0x28` (`writeWithSerializationMode`), then calls `NetworkSystem::_sendInternal` (`0x23830c0`, arguments `NetworkIdentifier const&, Packet const&, std::string const& data`), which every sent packet passes through, in local worlds for both the client and the in-process server.
- `NetworkSystem::_sortAndPacketizeEvents` (`0x237dc90`, found from its own name string) receives one packet at a time through `connection->mPeer (+0x118)` vtable `+0x40`, which is `PacketTraceNetworkPeer::_receivePacket` (`0x226b2b0`, the outermost peer for both local and remote connections; `0` means data). The receive buffer is `NetworkSystem+0x150`.
- `LoopbackPacketSender::sendToServer` (`0x2360d40`, vtable `0x14f1395d0`) is only used by the client, which tells the client `NetworkSystem` from the server one in a local world.
- Packet vtable: `+0x08` getId, `+0x10` getName (returns the class name string; packet classes have no RTTI, so find a packet's vtable from `lea` references to the function that returns its name), `+0x28` writeWithSerializationMode, `+0x48` read with reflection context (`NetworkSystem+0x230`).
