#include "spyglass/hook.h"

#include <cstdint>
#include <exception>
#include <format>
#include <mutex>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <vector>

#include <Windows.h>

#include "spyglass/error.h"

namespace spyglass {
namespace {

std::vector<VtableSwap> g_swapped;
std::unordered_map<void **, void *> g_originals;
std::mutex g_mutex;

bool write_slot(void **slot, void *value)
{
    DWORD previous = 0;
    if (VirtualProtect(slot, sizeof(void *), PAGE_READWRITE, &previous) == 0) {
        return false;
    }
    __atomic_store_n(slot, value, __ATOMIC_RELEASE);
    VirtualProtect(slot, sizeof(void *), previous, &previous);
    return true;
}

}  // namespace

VtableSwap::VtableSwap(const std::string_view name, void **slot, void *detour) : slot_{slot}, original_{*slot}
{
    if (!write_slot(slot, detour)) {
        slot_ = nullptr;
        throw std::runtime_error{std::format("{}: the vtable slot could not be made writable", name)};
    }
}

VtableSwap::~VtableSwap()
{
    if (slot_ != nullptr) {
        write_slot(slot_, original_);
    }
}

bool swap_vfunc(const std::string_view name, void **vtable, const std::size_t ordinal, void *detour)
{
    auto **const slot = vtable + ordinal;
    const std::lock_guard lock{g_mutex};
    const auto [entry, fresh] = g_originals.try_emplace(slot, nullptr);
    if (!fresh) {
        return true;
    }
    try {
        g_swapped.emplace_back(name, slot, detour);
        entry->second = g_swapped.back().original();
    }
    catch (const std::exception &e) {
        g_originals.erase(entry);
        report_error(e.what());
        return false;
    }
    return true;
}

void *vfunc_original(void **vtable, const std::size_t ordinal)
{
    const std::lock_guard lock{g_mutex};
    const auto entry = g_originals.find(vtable + ordinal);
    return entry == g_originals.end() ? nullptr : entry->second;
}

}  // namespace spyglass
