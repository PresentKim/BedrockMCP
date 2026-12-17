#include <windows.h>

#include <aclapi.h>
#include <appmodel.h>
#include <sddl.h>
#include <tlhelp32.h>

#include <cstdint>
#include <cwchar>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <vector>
#include <iostream>
#include <string>

namespace fs = std::filesystem;

namespace {

constexpr wchar_t kGameExe[] = L"Minecraft.Windows.exe";
constexpr wchar_t kReleaseFamily[] = L"Microsoft.MinecraftUWP_";
constexpr wchar_t kPreviewFamily[] = L"Microsoft.MinecraftWindowsBeta_";

int fail(const char* what)
{
    std::cerr << what << " failed (error " << GetLastError() << ")\n";
    return 1;
}

std::wstring package_family(DWORD pid)
{
    HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!process)
        return {};
    wchar_t family[PACKAGE_FAMILY_NAME_MAX_LENGTH + 1] = {};
    UINT32 length = PACKAGE_FAMILY_NAME_MAX_LENGTH + 1;
    const bool ok = GetPackageFamilyName(process, &length, family) == ERROR_SUCCESS;
    CloseHandle(process);
    return ok ? family : L"";
}

// A terminated process stays in the process list while a driver holds one of its threads.
bool has_exited(DWORD pid)
{
    HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!process)
        return false;
    DWORD code = STILL_ACTIVE;
    GetExitCodeProcess(process, &code);
    CloseHandle(process);
    return code != STILL_ACTIVE;
}

DWORD find_process(const wchar_t* name, const std::wstring& family_prefix)
{
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE)
        return 0;
    PROCESSENTRY32W entry{sizeof(entry)};
    DWORD pid = 0;
    for (BOOL ok = Process32FirstW(snap, &entry); ok; ok = Process32NextW(snap, &entry))
    {
        if (_wcsicmp(entry.szExeFile, name) == 0 && !has_exited(entry.th32ProcessID) &&
            (family_prefix.empty() || package_family(entry.th32ProcessID).rfind(family_prefix, 0) == 0))
        {
            pid = entry.th32ProcessID;
            break;
        }
    }
    CloseHandle(snap);
    return pid;
}

// The first module whose name starts with `prefix` (case-insensitive), or "".
std::wstring loaded_module(DWORD pid, const std::wstring& prefix)
{
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPMODULE, pid);
    if (snap == INVALID_HANDLE_VALUE)
        return {};
    MODULEENTRY32W entry{sizeof(entry)};
    std::wstring found;
    for (BOOL ok = Module32FirstW(snap, &entry); ok; ok = Module32NextW(snap, &entry))
    {
        if (_wcsnicmp(entry.szModule, prefix.c_str(), prefix.size()) == 0)
        {
            found = entry.szModule;
            break;
        }
    }
    CloseHandle(snap);
    return found;
}

std::wstring hex64(std::uint64_t value)
{
    wchar_t text[17];
    swprintf(text, 17, L"%016llx", static_cast<unsigned long long>(value));
    return text;
}

// Copy the DLL to %LOCALAPPDATA%\BedrockMCP\bin\<stem>-<content hash>.dll and record its
// folder in "<copy>.home", so the game locks the copy and the build output can be rebuilt
// while the game runs. Copies no game holds any more are removed. Returns "" on failure.
fs::path shadow_copy(const fs::path& dll)
{
    std::ifstream in(dll, std::ios::binary);
    if (!in)
        return {};
    const std::vector<char> bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    std::uint64_t hash = 1469598103934665603ull; // FNV-1a
    for (char c : bytes)
        hash = (hash ^ static_cast<unsigned char>(c)) * 1099511628211ull;
    wchar_t base[MAX_PATH] = {};
    if (!GetEnvironmentVariableW(L"LOCALAPPDATA", base, MAX_PATH))
        return {};
    const fs::path dir = fs::path(base) / L"BedrockMCP" / L"bin";
    std::error_code ec;
    fs::create_directories(dir, ec);
    const std::wstring stem = dll.stem().wstring();
    const fs::path copy = dir / (stem + L"-" + hex64(hash) + dll.extension().wstring());
    const std::wstring keep_home = copy.wstring() + L".home";
    for (const auto& old : fs::directory_iterator(dir, ec))
    {
        const std::wstring path = old.path().wstring();
        if (path != copy.wstring() && path != keep_home && old.path().filename().wstring().rfind(stem + L"-", 0) == 0)
            fs::remove(old.path(), ec); // fails while a game still has that copy loaded
    }
    if (!fs::exists(copy, ec))
    {
        const fs::path partial = copy.wstring() + L".partial";
        {
            std::ofstream out(partial, std::ios::binary | std::ios::trunc);
            out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
            if (!out)
                return {};
        }
        fs::rename(partial, copy, ec);
        if (ec)
            return {};
    }
    const std::u8string home = dll.parent_path().u8string();
    std::ofstream(fs::path(keep_home), std::ios::binary | std::ios::trunc) << std::string(home.begin(), home.end());
    return copy;
}

bool has_module(DWORD pid, const std::wstring& module_name)
{
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPMODULE, pid);
    if (snap == INVALID_HANDLE_VALUE)
        return false;
    MODULEENTRY32W entry{sizeof(entry)};
    bool found = false;
    for (BOOL ok = Module32FirstW(snap, &entry); ok; ok = Module32NextW(snap, &entry))
    {
        if (_wcsicmp(entry.szModule, module_name.c_str()) == 0)
        {
            found = true;
            break;
        }
    }
    CloseHandle(snap);
    return found;
}

// Packaged processes can only load DLLs that ALL APPLICATION PACKAGES may read.
bool grant_app_packages_read(const fs::path& path)
{
    PSID sid = nullptr;
    if (!ConvertStringSidToSidW(L"S-1-15-2-1", &sid))
        return false;

    PACL old_dacl = nullptr;
    PSECURITY_DESCRIPTOR sd = nullptr;
    PACL new_dacl = nullptr;
    bool ok = false;
    if (GetNamedSecurityInfoW(path.c_str(), SE_FILE_OBJECT, DACL_SECURITY_INFORMATION, nullptr,
                              nullptr, &old_dacl, nullptr, &sd) == ERROR_SUCCESS)
    {
        EXPLICIT_ACCESSW access{};
        access.grfAccessPermissions = GENERIC_READ | GENERIC_EXECUTE;
        access.grfAccessMode = GRANT_ACCESS;
        access.grfInheritance = NO_INHERITANCE;
        access.Trustee.TrusteeForm = TRUSTEE_IS_SID;
        access.Trustee.TrusteeType = TRUSTEE_IS_WELL_KNOWN_GROUP;
        access.Trustee.ptstrName = static_cast<LPWSTR>(sid);
        if (SetEntriesInAclW(1, &access, old_dacl, &new_dacl) == ERROR_SUCCESS)
        {
            ok = SetNamedSecurityInfoW(const_cast<LPWSTR>(path.c_str()), SE_FILE_OBJECT,
                                       DACL_SECURITY_INFORMATION, nullptr, nullptr, new_dacl,
                                       nullptr) == ERROR_SUCCESS;
        }
    }
    LocalFree(new_dacl);
    LocalFree(sd);
    LocalFree(sid);
    return ok;
}

} // namespace

int wmain(int argc, wchar_t** argv)
{
    std::wstring family_prefix;
    bool find_only = false;
    bool find_all = false;
    bool no_copy = false;
    fs::path dll;
    for (int i = 1; i < argc; ++i)
    {
        const std::wstring arg = argv[i];
        if (arg == L"--find")
            find_only = true;
        else if (arg == L"--find-all")
            find_all = true;
        else if (arg == L"--no-copy")
            no_copy = true;
        else if (arg == L"--edition" && i + 1 < argc)
        {
            const std::wstring edition = argv[++i];
            if (edition == L"release")
                family_prefix = kReleaseFamily;
            else if (edition == L"preview")
                family_prefix = kPreviewFamily;
            else
            {
                std::wcerr << L"Unknown edition: " << edition << L" (release or preview)\n";
                return 1;
            }
        }
        else
            dll = fs::absolute(arg);
    }

    if (find_all)
    {
        // One snapshot for both editions, for the relay's poll: "release <pid>" and "preview <pid>".
        std::wcout << L"release " << find_process(kGameExe, kReleaseFamily) << L"\npreview "
                   << find_process(kGameExe, kPreviewFamily) << L"\n";
        return 0;
    }
    DWORD pid = find_process(kGameExe, family_prefix);
    if (find_only)
    {
        std::wcout << pid << L"\n";
        return 0;
    }

    wchar_t self[MAX_PATH];
    GetModuleFileNameW(nullptr, self, MAX_PATH);
    if (dll.empty())
        dll = fs::path(self).parent_path() / L"bedrock_mcp.dll";
    if (!fs::exists(dll))
    {
        std::wcerr << L"DLL not found: " << dll.wstring() << L"\n";
        return 1;
    }

    if (pid == 0)
    {
        std::wcerr << kGameExe << L" is not running\n";
        return 1;
    }
    std::wcout << L"Found " << kGameExe << L" (pid " << pid << L")\n";

    // Any build of the payload already in the game counts: a second copy would hook the game
    // twice and fight over the port.
    const std::wstring stem = dll.stem().wstring();
    if (const std::wstring loaded = loaded_module(pid, stem); !loaded.empty())
    {
        std::wcout << L"Already injected (" << loaded << L"); restart the game to load another build\n";
        return 0;
    }

    if (!no_copy)
    {
        if (fs::path copy = shadow_copy(dll); !copy.empty())
            dll = copy;
        else
            std::wcerr << L"Warning: could not copy the DLL to %LOCALAPPDATA%\\BedrockMCP\\bin; loading it in place\n";
    }

    if (!grant_app_packages_read(dll))
        std::wcerr << L"Warning: could not grant ALL APPLICATION PACKAGES read on the DLL\n";

    HANDLE process = OpenProcess(PROCESS_CREATE_THREAD | PROCESS_QUERY_INFORMATION |
                                     PROCESS_VM_OPERATION | PROCESS_VM_WRITE | PROCESS_VM_READ,
                                 FALSE, pid);
    if (!process)
        return fail("OpenProcess");

    const std::wstring dll_path = dll.wstring();
    const size_t bytes = (dll_path.size() + 1) * sizeof(wchar_t);
    void* remote = VirtualAllocEx(process, nullptr, bytes, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (!remote)
        return fail("VirtualAllocEx");
    if (!WriteProcessMemory(process, remote, dll_path.c_str(), bytes, nullptr))
        return fail("WriteProcessMemory");

    auto load_library = reinterpret_cast<LPTHREAD_START_ROUTINE>(
        GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "LoadLibraryW"));
    HANDLE thread = CreateRemoteThread(process, nullptr, 0, load_library, remote, 0, nullptr);
    if (!thread)
        return fail("CreateRemoteThread");
    WaitForSingleObject(thread, INFINITE);
    CloseHandle(thread);
    VirtualFreeEx(process, remote, 0, MEM_RELEASE);
    CloseHandle(process);

    if (!has_module(pid, dll.filename().wstring()))
    {
        std::wcerr << L"LoadLibraryW ran but the DLL is not loaded in the game\n";
        return 1;
    }
    std::wcout << L"Injected " << dll_path << L"\n";
    return 0;
}
