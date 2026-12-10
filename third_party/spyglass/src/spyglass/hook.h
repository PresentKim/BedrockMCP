#pragma once

#include <cstddef>
#include <functional>
#include <string_view>
#include <utility>

#include "spyglass/detail.h"

namespace spyglass {

class VtableSwap {
public:
    VtableSwap(std::string_view name, void **slot, void *detour);
    ~VtableSwap();

    VtableSwap(VtableSwap &&other) noexcept
        : slot_{std::exchange(other.slot_, nullptr)}, original_{other.original_}
    {
    }

    VtableSwap &operator=(VtableSwap &&other) noexcept
    {
        if (this != &other) {
            slot_ = std::exchange(other.slot_, nullptr);
            original_ = other.original_;
        }
        return *this;
    }

    VtableSwap(const VtableSwap &) = delete;
    VtableSwap &operator=(const VtableSwap &) = delete;

    [[nodiscard]] void *original() const { return original_; }

private:
    void **slot_{nullptr};
    void *original_{nullptr};
};

bool swap_vfunc(std::string_view name, void **vtable, std::size_t ordinal, void *detour);

void *vfunc_original(void **vtable, std::size_t ordinal);

}  // namespace spyglass

#define SPYGLASS_CALL_ORIGINAL(fp, original, ...) std::invoke(spyglass::detail::fp_cast(fp, original), ##__VA_ARGS__)
