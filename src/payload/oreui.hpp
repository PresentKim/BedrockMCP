#pragma once

#include <string>

// Ore UI (Coherent Gameface) access through the V8 embedder API that v8.dll exports. Each view's
// context is captured as a weak global when cohtml enters it; scripts then run in every captured
// context from the game's UI thread, which is the thread cohtml runs JS on.
namespace oreui {

struct Result {
    bool ok = false;
    std::string text;
};

void init();

// "installed" when ready, else why not (unsupported build, still installing, ...).
std::string status();

// Evaluates `script` (a JS expression or statements whose completion value is the result) once in
// every open Ore UI view whose URL contains `view`. The text is a JSON array of {view, url, value}
// or {view, url, error}.
Result eval(const std::string& script, const std::string& view);

struct Element {
    bool ok = false;
    std::string text;
    int x = 0;
    int y = 0;
    bool field = false;
};

// Visible Ore UI elements with their rects in client pixels (the same units as move/click).
Result tree(const std::string& filter, int limit, int client_width, int client_height);

// Center of the index-th visible element whose text or label matches `text` (exact first, then
// contains), or that matches the CSS `selector`. `field` tells whether it is or holds a text field.
// With `focus`, it focuses that text field instead: a mouse click does not focus Ore UI inputs.
Element find(const std::string& text, const std::string& selector, int index, int client_width,
             int client_height, bool focus = false);

// Pushes an Ore UI route ("/play/servers") through the same router event the UI uses.
Result navigate(const std::string& route, bool replace);

// Calls window.__commands__[group][name].callable(...args), the native command bindings Ore UI uses.
Result command(const std::string& group, const std::string& name, const std::string& args_json);

// The game's screen stack as the Ore UI router reports it; legacy screens appear as /__bedrock__/<name>.
Result screen_stack();

// Leaves the world (vanillaGameplayLeaveGameCommandGroup.leaveGame) or, outside a world, asks for the
// main menu (vanillaPreStartCommandGroup.goToMainMenu), then waits for the start screen.
Result main_menu();

// Opens a tab of the Play screen: worlds, servers, realms or friends.
Result open_play(const std::string& tab);

// Saved external servers, and adding and joining them through the vanilla.externalServerWorldList and
// vanilla.networkWorldJoiner facets the Servers tab uses.
Result servers();
Result add_server(const std::string& name, const std::string& host, int port);
Result join_server(const std::string& id);
Result connect_server(const std::string& host, int port);

} // namespace oreui
