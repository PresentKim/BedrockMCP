#include "oreui.hpp"

#include <windows.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <set>
#include <thread>
#include <vector>

#include <nlohmann/json.hpp>

#include "ui.hpp"
#include "builds.hpp"

namespace oreui {
namespace {

using Json = nlohmann::json;

struct Local {
    void* slot;
};

using GetIsolateFn = void* (*)(void* context);
using ScopeFn = void (*)(void* self, void* isolate);
using MemberFn = void (*)(void* self);
using NewFromUtf8Fn = Local* (*)(Local* out, void* isolate, const char* data, int type, int length);
using CompileFn = Local* (*)(Local* out, Local context, Local source, void* origin);
using RunFn = Local* (*)(void* script, Local* out, Local context);
using ToStringFn = Local* (*)(void* value, Local* out, Local context);
using Utf8ValueFn = void (*)(void* self, void* isolate, Local value);

struct Api {
    GetIsolateFn context_isolate;
    ScopeFn handle_scope;
    MemberFn handle_scope_end;
    ScopeFn try_catch;
    MemberFn try_catch_end;
    NewFromUtf8Fn new_string;
    CompileFn compile;
    RunFn run;
    ToStringFn to_string;
    Utf8ValueFn utf8;
    MemberFn utf8_end;
    MemberFn isolate_enter;
    MemberFn isolate_exit;
    MemberFn context_enter;
    MemberFn context_exit;
    // Optional: stop a script that runs too long (see run_script).
    MemberFn terminate_execution;
    MemberFn cancel_terminate_execution;
};

using builds::kCohtml;

constexpr std::size_t kViewAdvance = 0x30;
constexpr std::size_t kViewScript = 0x108;
constexpr std::size_t kScriptContext = 0x10;
constexpr std::size_t kMaxViews = 16;

Api g_api{};
std::string g_status = "waiting for v8.dll and cohtml.WindowsDesktop.dll";
std::uintptr_t g_view_vtable = 0;
std::mutex g_views_mutex;
std::vector<std::uintptr_t> g_views;

template <typename T> bool resolve(HMODULE module, const char* name, T& out)
{
    out = reinterpret_cast<T>(GetProcAddress(module, name));
    return out != nullptr;
}

bool resolve_api(HMODULE v8)
{
    return resolve(v8, "?GetIsolate@Context@v8@@QEAAPEAVIsolate@2@XZ", g_api.context_isolate) &&
           resolve(v8, "??0HandleScope@v8@@QEAA@PEAVIsolate@1@@Z", g_api.handle_scope) &&
           resolve(v8, "??1HandleScope@v8@@QEAA@XZ", g_api.handle_scope_end) &&
           resolve(v8, "??0TryCatch@v8@@QEAA@PEAVIsolate@1@@Z", g_api.try_catch) &&
           resolve(v8, "??1TryCatch@v8@@QEAA@XZ", g_api.try_catch_end) &&
           resolve(v8, "?NewFromUtf8@String@v8@@SA?AV?$MaybeLocal@VString@v8@@@2@PEAVIsolate@2@PEBDW4NewStringType@2@H@Z",
                   g_api.new_string) &&
           resolve(v8,
                   "?Compile@Script@v8@@SA?AV?$MaybeLocal@VScript@v8@@@2@V?$Local@VContext@v8@@@2@V?$Local@VString@v8@@@"
                   "2@PEAVScriptOrigin@2@@Z",
                   g_api.compile) &&
           resolve(v8, "?Run@Script@v8@@QEAA?AV?$MaybeLocal@VValue@v8@@@2@V?$Local@VContext@v8@@@2@@Z", g_api.run) &&
           resolve(v8, "?ToString@Value@v8@@QEBA?AV?$MaybeLocal@VString@v8@@@2@V?$Local@VContext@v8@@@2@@Z",
                   g_api.to_string) &&
           resolve(v8, "??0Utf8Value@String@v8@@QEAA@PEAVIsolate@2@V?$Local@VValue@v8@@@2@@Z", g_api.utf8) &&
           resolve(v8, "??1Utf8Value@String@v8@@QEAA@XZ", g_api.utf8_end) &&
           resolve(v8, "?Enter@Isolate@v8@@QEAAXXZ", g_api.isolate_enter) &&
           resolve(v8, "?Exit@Isolate@v8@@QEAAXXZ", g_api.isolate_exit) &&
           resolve(v8, "?Enter@Context@v8@@QEAAXXZ", g_api.context_enter) &&
           resolve(v8, "?Exit@Context@v8@@QEAAXXZ", g_api.context_exit) &&
           ((resolve(v8, "?TerminateExecution@Isolate@v8@@QEAAXXZ", g_api.terminate_execution) &&
             resolve(v8, "?CancelTerminateExecution@Isolate@v8@@QEAAXXZ", g_api.cancel_terminate_execution)) ||
            true);
}

std::string check_cohtml(std::uint8_t* cohtml)
{
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(
        cohtml + reinterpret_cast<const IMAGE_DOS_HEADER*>(cohtml)->e_lfanew);
    const auto* vtable = reinterpret_cast<std::uint8_t* const*>(cohtml + kCohtml.view_vtable);
    if (nt->FileHeader.TimeDateStamp != kCohtml.timestamp || nt->OptionalHeader.SizeOfImage != kCohtml.image_size ||
        vtable[kViewAdvance / 8] != cohtml + kCohtml.advance ||
        std::memcmp(cohtml + kCohtml.advance, kCohtml.advance_prologue.data(), kCohtml.advance_prologue.size()) != 0)
        return "unknown cohtml.WindowsDesktop.dll build; Ore UI access exists only for the one shipped with 1.26.65.1, "
               "1.26.70.3, 1.26.71.1 and Preview 1.26.70.26";
    g_view_vtable = reinterpret_cast<std::uintptr_t>(vtable);
    return {};
}

void install_loop()
{
    for (int attempt = 0; attempt < 600; ++attempt)
    {
        HMODULE v8 = GetModuleHandleW(L"v8.dll");
        auto* cohtml = reinterpret_cast<std::uint8_t*>(GetModuleHandleW(L"cohtml.WindowsDesktop.dll"));
        if (v8 && cohtml)
        {
            if (!resolve_api(v8))
            {
                g_status = "v8.dll does not export the embedder functions this build expects";
                return;
            }
            const std::string error = check_cohtml(cohtml);
            g_status = error.empty() ? "installed" : error;
            return;
        }
        std::this_thread::sleep_for(std::chrono::seconds(1));
    }
    g_status = "v8.dll or cohtml.WindowsDesktop.dll never loaded";
}

bool read_pointer(std::uintptr_t at, std::uintptr_t& out)
{
    SIZE_T read = 0;
    return at && ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<void*>(at), &out, 8, &read) && read == 8;
}

std::vector<std::uintptr_t> scan_views()
{
    std::vector<std::uintptr_t> views;
    std::vector<std::uintptr_t> buffer(1 << 17);
    MEMORY_BASIC_INFORMATION info{};
    for (std::uintptr_t at = 0x10000; VirtualQuery(reinterpret_cast<void*>(at), &info, sizeof(info)) == sizeof(info);
         at = reinterpret_cast<std::uintptr_t>(info.BaseAddress) + info.RegionSize)
    {
        if (info.State != MEM_COMMIT || info.Type != MEM_PRIVATE || info.Protect != PAGE_READWRITE)
            continue;
        const auto base = reinterpret_cast<std::uintptr_t>(info.BaseAddress);
        for (std::size_t done = 0; done < info.RegionSize; done += buffer.size() * 8)
        {
            const std::size_t bytes = std::min(info.RegionSize - done, buffer.size() * 8);
            SIZE_T read = 0;
            if (!ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<void*>(base + done), buffer.data(), bytes,
                                   &read))
                break;
            for (std::size_t i = 0; i < read / 8; ++i)
                if (buffer[i] == g_view_vtable && views.size() < kMaxViews)
                    views.push_back(base + done + i * 8);
        }
    }
    return views;
}

// The context's global handle of a live view, or null. Call it on the UI thread.
void* context_slot(std::uintptr_t view)
{
    std::uintptr_t vtable = 0, script = 0, slot = 0, context = 0;
    if (read_pointer(view, vtable) && vtable == g_view_vtable && read_pointer(view + kViewScript, script) &&
        read_pointer(script + kScriptContext, slot) && read_pointer(slot, context) && context)
        return reinterpret_cast<void*>(slot);
    return nullptr;
}

// A script runs on the game's UI thread, so one that never returns (an endless loop in ore_eval)
// would freeze the game. A watchdog thread terminates it after this long.
constexpr auto kScriptTimeout = std::chrono::seconds(5);

std::string run_script(void* isolate, Local context, const std::string& source)
{
    struct Watchdog
    {
        std::mutex mutex;
        std::condition_variable cv;
        bool done = false;
        bool fired = false;
    } dog;
    std::thread watchdog;
    if (g_api.terminate_execution && g_api.cancel_terminate_execution)
        watchdog = std::thread([&dog, isolate] {
            std::unique_lock lock(dog.mutex);
            if (!dog.cv.wait_for(lock, kScriptTimeout, [&] { return dog.done; }))
            {
                dog.fired = true;
                g_api.terminate_execution(isolate);
            }
        });
    alignas(16) unsigned char scope[128] = {};
    alignas(16) unsigned char try_catch[256] = {};
    g_api.handle_scope(scope, isolate);
    g_api.try_catch(try_catch, isolate);
    std::string text;
    Local code{};
    Local script{};
    Local value{};
    Local string{};
    if (g_api.new_string(&code, isolate, source.data(), 0, static_cast<int>(source.size()))->slot &&
        g_api.compile(&script, context, code, nullptr)->slot && g_api.run(script.slot, &value, context)->slot &&
        g_api.to_string(value.slot, &string, context)->slot)
    {
        alignas(16) unsigned char utf8[64] = {};
        g_api.utf8(utf8, isolate, string);
        if (const char* chars = *reinterpret_cast<const char* const*>(utf8))
            text = chars;
        g_api.utf8_end(utf8);
    }
    if (watchdog.joinable())
    {
        {
            std::lock_guard lock(dog.mutex);
            dog.done = true;
        }
        dog.cv.notify_one();
        watchdog.join();
        if (dog.fired)
        {
            // Clear the termination so it cannot hit the game's own next script.
            g_api.cancel_terminate_execution(isolate);
            text = Json{{"view", "timeout"},
                        {"error", "the script ran longer than 5 seconds and was stopped"}}
                       .dump();
        }
    }
    g_api.try_catch_end(try_catch);
    g_api.handle_scope_end(scope);
    return text;
}

std::string run_in(void* slot, const std::string& source)
{
    void* isolate = g_api.context_isolate(slot);
    if (!isolate)
        return {};
    g_api.isolate_enter(isolate);
    g_api.context_enter(slot);
    std::string text = run_script(isolate, Local{slot}, source);
    g_api.context_exit(slot);
    g_api.isolate_exit(isolate);
    return text;
}

constexpr const char* kWrapper = R"JS((function(){
var g=globalThis;
var url=String(g.location&&g.location.href);
if(%VIEW%&&url.indexOf(%VIEW%)<0)return "";
if(g.__bmcpView===undefined)g.__bmcpView=Math.random().toString(36).slice(2,8);
var out={view:g.__bmcpView,url:url};
try{var v=(0,eval)(%SRC%);out.value=v===undefined?null:v;}catch(e){out.error=String(e&&e.stack||e);}
try{return JSON.stringify(out);}catch(e){return JSON.stringify({view:out.view,url:url,error:"result is not serializable: "+e});}
})())JS";

std::string replace_all(std::string text, const std::string& from, const std::string& to)
{
    for (std::size_t at = text.find(from); at != std::string::npos; at = text.find(from, at + to.size()))
        text.replace(at, from.size(), to);
    return text;
}

// Runs the script in every live view whose URL contains `view` (in the first one only with
// first_only). The cached view list is scanned again when no cached view answers.
Json run_everywhere(const std::string& source, const std::string& view, std::string& error, bool first_only = false)
{
    if (!g_view_vtable)
    {
        error = "Ore UI access is not available: " + g_status;
        return Json::array();
    }
    const std::string script =
        replace_all(replace_all(kWrapper, "%VIEW%", Json(view).dump()), "%SRC%", Json(source).dump());
    Json all = Json::array();
    std::size_t live = 0;
    auto run_all = [&] {
        std::vector<std::uintptr_t> views;
        {
            std::lock_guard lock(g_views_mutex);
            views = g_views;
        }
        std::set<std::string> seen;
        live = 0;
        return ui::on_ui_thread([&] {
            for (std::uintptr_t v : views)
            {
                void* slot = context_slot(v);
                if (!slot)
                    continue;
                ++live;
                Json result = Json::parse(run_in(slot, script), nullptr, false);
                if (result.is_object() && seen.insert(result.value("view", std::string())).second)
                    all.push_back(std::move(result));
                if (first_only && !all.empty())
                    break;
            }
        });
    };
    bool ran = run_all();
    if (ran && all.empty())
    {
        std::vector<std::uintptr_t> found = scan_views();
        {
            std::lock_guard lock(g_views_mutex);
            g_views = std::move(found);
        }
        ran = run_all();
    }
    if (!ran)
        error = "the game's UI thread did not run a frame within 3 seconds (minimized, loading, or a game "
                "build without a Conduit profile)";
    else if (all.empty())
        error = "no Ore UI view" + (view.empty() ? std::string() : " with a URL containing '" + view + "'") +
                " is open (" + std::to_string(live) + " live views)";
    return all;
}

Json first_value(const Json& all, std::string& error)
{
    for (const auto& result : all)
        if (result.contains("error"))
            error = result["error"].get<std::string>();
        else if (result.contains("value") && !result["value"].is_null())
            return result["value"];
    if (error.empty())
        error = "no view returned a value";
    return Json();
}

constexpr const char* kHelpers = R"JS(
var A=%ARGS%;
var sx=A.cw/(innerWidth||A.cw), sy=A.ch/(innerHeight||A.ch);
function own(el){var t="";for(var c=el.firstChild;c;c=c.nextSibling)if(c.nodeType===3)t+=c.nodeValue;return t.replace(/\s+/g," ").trim();}
function label(el){return own(el)||el.getAttribute("aria-label")||el.getAttribute("alt")||el.getAttribute("placeholder")||(el.tagName==="INPUT"||el.tagName==="TEXTAREA"?"["+(el.value||"")+"]":"");}
function shown(el){var s=getComputedStyle(el);return s.display!=="none"&&s.visibility!=="hidden"&&parseFloat(s.opacity)!==0;}
function onscreen(r){return r.width>0&&r.height>0&&r.right>0&&r.bottom>0&&r.left<innerWidth&&r.top<innerHeight;}
function interesting(el){var t=el.tagName;return own(el)!==""||el.hasAttribute("aria-label")||el.hasAttribute("role")||el.hasAttribute("tabindex")||t==="INPUT"||t==="TEXTAREA"||t==="BUTTON"||t==="A"||t==="SELECT";}
function rect(r){return {x:Math.round(r.left*sx),y:Math.round(r.top*sy),w:Math.round(r.width*sx),h:Math.round(r.height*sy)};}
function covered(el,r){var cx=r.left+r.width/2,cy=r.top+r.height/2;var top=document.elementFromPoint?document.elementFromPoint(cx,cy):null;return !!top&&top!==el&&!el.contains(top)&&!top.contains(el);}
function describe(el){var d=el.tagName.toLowerCase();if(el.id)d+="#"+el.id;var c=typeof el.className==="string"?el.className.trim().split(/\s+/).slice(0,3).join("."):"";if(c)d+="."+c;var role=el.getAttribute("role");if(role)d+=" role="+role;return d;}
function walk(el,depth,visit){if(!shown(el))return;var r=el.getBoundingClientRect();visit(el,r,depth);for(var c=el.firstElementChild;c;c=c.nextElementSibling)walk(c,depth+1,visit);}
)JS";

constexpr const char* kTree = R"JS((function(){
%HELPERS%
var f=(A.filter||"").toLowerCase(),lines=[],count=0;
if(!document.body)return "document has no body";
walk(document.body,0,function(el,r,depth){
  if(!onscreen(r)||!interesting(el))return;
  var l=label(el),d=describe(el);
  if(f&&(l+" "+d).toLowerCase().indexOf(f)<0)return;
  count++;
  if(lines.length>=A.limit)return;
  var q=rect(r);
  lines.push(d+(l?" \""+l.slice(0,80)+"\"":"")+" "+q.x+","+q.y+" "+q.w+"x"+q.h+(covered(el,r)?" covered":""));
});
return "viewport "+innerWidth+"x"+innerHeight+" css px, "+count+" elements"+(count>lines.length?" (first "+lines.length+")":"")+"\n"+lines.join("\n");
})())JS";

constexpr const char* kFind = R"JS((function(){
%HELPERS%
var q=(A.text||"").replace(/\s+/g," ").trim().toLowerCase(),exact=[],partial=[];
if(!document.body)return null;
if(A.selector){var all=document.querySelectorAll(A.selector);for(var i=0;i<all.length;i++){var r0=all[i].getBoundingClientRect();if(onscreen(r0)&&shown(all[i]))exact.push([all[i],r0]);}}
else walk(document.body,0,function(el,r){if(!onscreen(r))return;var l=label(el).toLowerCase();if(!l)return;if(l===q)exact.push([el,r]);else if(l.indexOf(q)>=0)partial.push([el,r]);});
var list=exact.concat(partial);
if(A.index>=list.length)return {found:list.length};
var el=list[A.index][0],r=list[A.index][1],c=rect(r);
var field=/^(INPUT|TEXTAREA)$/.test(el.tagName)?el:el.querySelector&&el.querySelector("input,textarea");
if(A.focus){if(!field)return {found:list.length,focused:false};field.focus();return {found:list.length,focused:document.activeElement===field};}
return {found:list.length,field:!!field,x:Math.round((r.left+r.width/2)*sx),y:Math.round((r.top+r.height/2)*sy),desc:describe(el)+" \""+label(el).slice(0,80)+"\" "+c.x+","+c.y+" "+c.w+"x"+c.h+(covered(el,r)?" (covered by another element)":"")};
})())JS";

std::string with_helpers(const char* body, const Json& args)
{
    return replace_all(replace_all(body, "%HELPERS%", kHelpers), "%ARGS%", args.dump());
}

// index.html outside a world, gameplay.html inside one; both carry engine and window.__commands__.
constexpr const char* kMainView = "/hbui/";

Json main_view_value(const std::string& source, std::string& error)
{
    Json all = run_everywhere(source, kMainView, error, true);
    return all.empty() ? Json() : first_value(all, error);
}

Json poll_main_view(const std::string& source, int timeout_ms, std::string& error)
{
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
    for (;;)
    {
        std::string attempt;
        Json value = main_view_value(source, attempt);
        if (!value.is_null())
            return value;
        if (std::chrono::steady_clock::now() >= deadline)
        {
            error = attempt;
            return Json();
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
}

// The router state lists the whole screen stack: legacy JSON UI screens appear as /__bedrock__/<name>.
// The game answers only while an Ore UI route is showing; under a legacy screen the reply waits.
Json router_state(std::string& error, int timeout_ms)
{
    const Json requested = main_view_value(
        "(function(){var R=globalThis.__bmcpRouter||(globalThis.__bmcpRouter={n:0});if(!R.on){R.on=1;"
        "engine.on(\"core:router:changed\",function(s){R.state=s;R.n++;});}R.want=R.n+1;"
        "engine.trigger(\"core:router:requestState\");return R.want;})()",
        error);
    if (requested.is_null())
        return Json();
    Json state = poll_main_view("(function(){var R=globalThis.__bmcpRouter;if(R.n<R.want)return null;var s=R.state;"
                                "return {length:s.length,location:s.location.pathname+s.location.search,"
                                "history:s.history.map(function(h){return h.pathname+h.search})};})()",
                                timeout_ms, error);
    if (state.is_null())
        error = "the router did not report its state; it answers only while an Ore UI route is showing";
    return state;
}

std::string describe_stack(const Json& state)
{
    std::string text = "current: " + state.value("location", std::string()) + "\nstack:";
    for (const auto& route : state.value("history", Json::array()))
        text += "\n  " + route.get<std::string>();
    return text;
}

// 1 while a world is loaded (its gameplay.html view exists), 0 when not, -1 when Ore UI is unreachable.
int in_world(std::string& error)
{
    if (!run_everywhere("1", "/hbui/gameplay.html", error, true).empty())
        return 1;
    return run_everywhere("1", kMainView, error, true).empty() ? -1 : 0;
}

std::atomic<int> g_facet_serial{0};

// Subscribes to a facet under a private id, so the UI's own subscription to the same facet is not
// disturbed, runs `body` with the facet value bound to `f`, then discards the subscription. When
// `settle` is set, it first waits for the facet's next update and returns `settle` evaluated on it.
Json with_facet(const std::string& name, const std::string& body, const std::string& settle, std::string& error)
{
    const std::string id = name + "#bedrock-mcp-" + std::to_string(g_facet_serial.fetch_add(1));
    const std::string ids = Json(id).dump();
    if (main_view_value("(function(N,I){var F=globalThis.__bmcpFacet||(globalThis.__bmcpFacet={});"
                        "var e=F[I]={n:0};engine.on(\"facet:updated:\"+I,function(v){e.value=v;e.n++;});"
                        "engine.on(\"facet:error:\"+I,function(x){e.error=String(x);});"
                        "engine.trigger(\"facet:request\",N,I,{});return 1;})(" +
                            Json(name).dump() + "," + ids + ")",
                        error)
            .is_null())
        return Json();
    const std::string entry = "globalThis.__bmcpFacet[" + ids + "]";
    Json ready = poll_main_view("(function(e){return e.error?{error:e.error}:e.value?{n:e.n}:null})(" + entry + ")",
                                2000, error);
    Json result;
    if (ready.is_object() && ready.contains("error"))
        error = "facet " + name + ": " + ready["error"].get<std::string>();
    else if (ready.is_null())
        error = "facet " + name + " did not answer";
    else
    {
        result = main_view_value("(function(f){" + body + "})(" + entry + ".value)", error);
        if (!settle.empty())
        {
            const std::string seen = std::to_string(ready.value("n", 0));
            Json settled = poll_main_view("(function(e){if(e.n<=" + seen + ")return null;var f=e.value;" + settle +
                                              "})(" + entry + ")",
                                          3000, error);
            if (!settled.is_null())
                result = Json{{"call", result}, {"after", settled}};
        }
    }
    std::string ignored;
    main_view_value("engine.trigger(\"facet:discard\"," + ids + "),delete " + entry + ",1", ignored);
    return result;
}

constexpr const char* kServers = "vanilla.externalServerWorldList";
constexpr const char* kJoiner = "vanilla.networkWorldJoiner";
constexpr const char* kListServers =
    "var l=f.externalServerWorlds,o=[];for(var i=0;i<l.length;i++)o.push({id:l[i].id,name:l[i].name,"
    "motd:l[i].msgOfTheDay,players:l[i].playerCount,capacity:l[i].capacity});return o;";
const char* const kAddErrors[] = {"the name is empty",   "the address is empty",
                                  "invalid IP address",  "invalid port number",
                                  "unknown error",       "id not found",
                                  "a server with this address and port is already saved"};

std::string add_error(const Json& code)
{
    const int c = code.get<int>();
    return c >= 0 && c < static_cast<int>(std::size(kAddErrors)) ? kAddErrors[c] : "error " + std::to_string(c);
}

Result join(const std::string& id, const std::string& label)
{
    std::string error;
    Json result = with_facet(kJoiner, "f.joinExternalServer(" + Json(id).dump() + ");return 1;",
                             "return {state:f.joinExternalServerTaskState,result:f.joinExternalServerResult};", error);
    if (result.is_null())
        return {false, error};
    return {true, "joining " + label + " (server id " + id + "); the join is asynchronous: wait, then check with "
                  "screenshot or screen_stack"};
}

Result refuse_in_world()
{
    std::string error;
    const int world = in_world(error);
    if (world < 0)
        return {false, error};
    if (world == 1)
        return {false, "the game is in a world; call main_menu first"};
    return {true, {}};
}

} // namespace

void init()
{
    std::thread(install_loop).detach();
}

Result eval(const std::string& script, const std::string& view)
{
    std::string error;
    Json all = run_everywhere(script, view, error);
    if (all.empty())
        return {false, error};
    return {true, all.dump(1)};
}

Result tree(const std::string& filter, int limit, int client_width, int client_height)
{
    std::string error;
    Json args{{"filter", filter}, {"limit", limit}, {"cw", client_width}, {"ch", client_height}};
    Json all = run_everywhere(with_helpers(kTree, args), "", error);
    if (all.empty())
        return {false, error};
    std::string text;
    for (const auto& view : all)
    {
        text += "== " + view.value("url", std::string()) + "\n";
        text += view.contains("error") ? "error: " + view["error"].get<std::string>()
                                       : view.value("value", Json("")).get<std::string>();
        text += "\n";
    }
    return {true, text};
}

Element find(const std::string& text, const std::string& selector, int index, int client_width, int client_height,
             bool focus)
{
    std::string error;
    Json args{{"text", text},        {"selector", selector},    {"index", index},
              {"cw", client_width},  {"ch", client_height},     {"focus", focus}};
    Json all = run_everywhere(with_helpers(kFind, args), "", error);
    if (all.empty())
        return {false, error};
    int found = 0;
    for (const auto& view : all)
    {
        if (view.contains("error"))
        {
            error = view["error"].get<std::string>();
            continue;
        }
        const Json& v = view.value("value", Json());
        if (!v.is_object())
            continue;
        if (v.contains("focused"))
            return {v["focused"].get<bool>(), v["focused"].get<bool>() ? "focused" : "the element has no text field"};
        if (v.contains("desc"))
            return {true, v["desc"].get<std::string>() + " in " + view.value("url", std::string()), v["x"].get<int>(),
                    v["y"].get<int>(), v.value("field", false)};
        found += v.value("found", 0);
    }
    if (!error.empty())
        return {false, error};
    return {false, "no visible Ore UI element " +
                       (selector.empty() ? "with text or label '" + text + "'" : "matching '" + selector + "'") +
                       (found ? " at index " + std::to_string(index) + " (" + std::to_string(found) + " matches)" : "")};
}

Result navigate(const std::string& route, bool replace)
{
    std::string error;
    Json value = main_view_value("engine.trigger(" + Json(replace ? "core:router:replace" : "core:router:push").dump() +
                                     "," + Json(route).dump() + "),\"sent\"",
                                 error);
    if (value.is_null())
        return {false, error};
    return {true, std::string(replace ? "replaced the route with " : "pushed ") + route};
}

Result command(const std::string& group, const std::string& name, const std::string& args_json)
{
    Json args = Json::parse(args_json.empty() ? "[]" : args_json, nullptr, false);
    if (!args.is_array())
        return {false, "args must be a JSON array"};
    std::string source = "(function(G,N,X){var c=window.__commands__;if(!c)return {error:\"window.__commands__ is missing\"};"
                         "if(!G)return {groups:Object.keys(c).map(function(k){return k+\": \"+Object.keys(c[k]).join(\", \")})};"
                         "var g=c[G];if(!g)return {error:\"no command group \"+G,groups:Object.keys(c)};"
                         "var m=g[N];if(!N||!m)return {error:N?\"no command \"+N+\" in \"+G:\"name is required\",commands:Object.keys(g)};"
                         "var r=m.callable.apply(m,X);return {called:G+\".\"+N,result:r===undefined?null:r};})(" +
                         Json(group).dump() + "," + Json(name).dump() + "," + args.dump() + ")";
    std::string error;
    Json value = main_view_value(source, error);
    if (value.is_null())
        return {false, error};
    if (value.contains("error"))
        return {false, value.dump(1)};
    return {true, value.dump(1)};
}

Result screen_stack()
{
    std::string error;
    const int world = in_world(error);
    const std::string where = world == 1 ? "in a world" : world == 0 ? "not in a world" : "world state unknown";
    const std::string legacy = "legacy JSON UI screen: " + ui::current_screen();
    Json state = router_state(error, 1000);
    if (state.is_null())
        return {true, where + "\n" + legacy + "\n" + error};
    return {true, where + "\n" + legacy + "\n" + describe_stack(state)};
}

namespace {

constexpr const char* kMainMenuRoute = "/main-menu";

bool is_main_menu(const std::string& route)
{
    return route.rfind(kMainMenuRoute, 0) == 0 && (route.size() == 10 || route[10] == '?' || route[10] == '/');
}

// True once the main menu shows: the Ore UI /main-menu route (1.26.70) or the legacy start_screen.
bool wait_for_main_menu(int timeout_ms)
{
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
    for (;;)
    {
        if (ui::current_screen() == "start_screen")
            return true;
        std::string error;
        Json state = router_state(error, 300);
        if (!state.is_null() && is_main_menu(state.value("location", std::string())))
            return true;
        if (std::chrono::steady_clock::now() >= deadline)
            return false;
        std::this_thread::sleep_for(std::chrono::milliseconds(250));
    }
}

} // namespace

Result main_menu()
{
    std::string error;
    const int world = in_world(error);
    if (world < 0)
        return {false, error};
    std::string done;
    if (world == 1)
    {
        Result left = command("vanillaGameplayLeaveGameCommandGroup", "leaveGame", "[]");
        if (!left.ok)
            return left;
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(60);
        while (in_world(error) != 0)
        {
            if (std::chrono::steady_clock::now() >= deadline)
                return {true, "asked the game to leave the world, but it was still loaded after 60 seconds; check "
                              "with screen_stack or screenshot"};
            std::this_thread::sleep_for(std::chrono::milliseconds(500));
        }
        done = "left the world; ";
    }
    // Up to 1.26.65 the main menu is the legacy start_screen, reached through the PreStart command
    // group. 1.26.70 removed that group and shows the main menu as the Ore UI route /main-menu.
    Result called = command("vanillaPreStartCommandGroup", "goToMainMenu", "[]");
    if (called.ok)
    {
        ui::Result reached = ui::wait_for_screen("start_screen", "", 5000);
        if (reached.ok)
            return {true, done + "the main menu (start_screen) is showing"};
        return {true, done + "asked for the main menu, but start_screen was not seen yet (" + reached.text +
                          "); check with screen_stack or screenshot"};
    }
    if (called.text.find("no command group") == std::string::npos)
        return {false, done + called.text};
    if (wait_for_main_menu(world == 1 ? 5000 : 0))
        return {true, done + "the main menu (" + std::string(kMainMenuRoute) + ") is showing"};
    Json state = router_state(error, 1000);
    if (state.is_null())
        return {false, done + error};
    // Go back to /main-menu when it is in the router history, so the menus above it close; otherwise push it.
    const Json history = state.value("history", Json::array());
    int index = -1;
    for (int i = 0; i < static_cast<int>(history.size()); ++i)
        if (history[i].is_string() && is_main_menu(history[i].get<std::string>()))
            index = i;
    Json sent;
    if (index >= 0)
        sent = main_view_value("engine.trigger(\"core:router:go\"," +
                                   std::to_string(index - static_cast<int>(history.size()) + 1) + "),\"sent\"",
                               error);
    if (sent.is_null())
    {
        Result moved = navigate(kMainMenuRoute, false);
        if (!moved.ok)
            return {false, done + moved.text};
    }
    if (wait_for_main_menu(5000))
        return {true, done + "the main menu (" + std::string(kMainMenuRoute) + ") is showing"};
    return {true, done + "asked for " + std::string(kMainMenuRoute) +
                      ", but it was not seen yet; check with screen_stack or screenshot"};
}

Result open_play(const std::string& tab)
{
    static const std::pair<const char*, const char*> kTabs[] = {
        {"worlds", "/play/all"}, {"servers", "/play/servers"}, {"realms", "/play/realms"}, {"friends", "/play/friends"}};
    const char* route = nullptr;
    for (const auto& [name, path] : kTabs)
        if (tab == name)
            route = path;
    if (!route)
        return {false, "tab must be worlds, servers, realms or friends"};
    if (Result refused = refuse_in_world(); !refused.ok)
        return refused;
    std::string error;
    Json state = router_state(error, 300);
    const bool on_play = !state.is_null() && state.value("location", std::string()).rfind("/play/", 0) == 0;
    Result moved = navigate(route, on_play);
    if (!moved.ok)
        return moved;
    return {true, "opened the " + tab + " tab (" + route + ")"};
}

Result servers()
{
    std::string error;
    Json list = with_facet(kServers, kListServers, "", error);
    if (list.is_null())
        return {false, error};
    return {true, list.dump(1)};
}

Result add_server(const std::string& name, const std::string& host, int port)
{
    std::string error;
    Json result = with_facet(kServers,
                             "var r=f.addExternalServerWorld(" + Json(name).dump() + "," + Json(host).dump() + "," +
                                 std::to_string(port) + ");return r===undefined||r===null?-1:r;",
                             std::string("return (function(){") + kListServers + "})();", error);
    if (result.is_null())
        return {false, error};
    const Json code = result.is_object() ? result.value("call", Json()) : result;
    if (code.is_number_integer() && code.get<int>() >= 0)
        return {false, "the game refused the server: " + add_error(code)};
    return {true, "added " + name + " (" + host + ":" + std::to_string(port) + ")" +
                      (result.is_object() ? "\nsaved servers:\n" + result.value("after", Json()).dump(1) : std::string())};
}

Result join_server(const std::string& id)
{
    if (Result refused = refuse_in_world(); !refused.ok)
        return refused;
    return join(id, "server");
}

Result connect_server(const std::string& host, int port)
{
    if (Result refused = refuse_in_world(); !refused.ok)
        return refused;
    const std::string name = host + ":" + std::to_string(port);
    auto find_id = [&](const Json& list) -> std::string {
        for (const auto& s : list)
            if (s.value("name", std::string()) == name)
                return s.value("id", std::string());
        return {};
    };
    std::string error;
    Json list = with_facet(kServers, kListServers, "", error);
    if (list.is_null())
        return {false, error};
    std::string id = find_id(list);
    if (!id.empty())
        return join(id, name);
    Result added = add_server(name, host, port);
    if (!added.ok)
        return {false, added.text + "\nsaved servers:\n" + list.dump(1) +
                           "\nuse join_server with an id when the address is already saved under another name"};
    list = with_facet(kServers, kListServers, "", error);
    id = find_id(list);
    if (id.empty())
        return {false, "added the server but could not find it in the list:\n" + list.dump(1)};
    Result joined = join(id, name);
    with_facet(kServers, "return f.removeExternalServerWorld(parseInt(" + Json(id).dump() + "))===null?1:0;", "", error);
    return joined;
}

std::string status()
{
    return g_status;
}

} // namespace oreui
