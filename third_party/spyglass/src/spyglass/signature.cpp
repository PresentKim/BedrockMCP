#include "spyglass/signature.h"

#include <cstdint>
#include <cstring>
#include <format>
#include <stdexcept>
#include <string>
#include <vector>

#include <Windows.h>

#include <appmodel.h>
#include <winver.h>

namespace spyglass {
namespace {

struct Pattern {
    std::vector<std::uint8_t> bytes;
    std::vector<bool> exact;
};

int hex_digit(const char c)
{
    if (c >= '0' && c <= '9') {
        return c - '0';
    }
    if (c >= 'a' && c <= 'f') {
        return c - 'a' + 10;
    }
    if (c >= 'A' && c <= 'F') {
        return c - 'A' + 10;
    }
    return -1;
}

Pattern parse(const std::string_view text)
{
    Pattern out;
    for (std::size_t i = 0; i < text.size();) {
        if (text[i] == ' ') {
            ++i;
            continue;
        }
        if (text[i] == '?') {
            out.bytes.push_back(0);
            out.exact.push_back(false);
            i += i + 1 < text.size() && text[i + 1] == '?' ? 2 : 1;
            continue;
        }
        const auto high = hex_digit(text[i]);
        const auto low = i + 1 < text.size() ? hex_digit(text[i + 1]) : -1;
        if (high < 0 || low < 0) {
            throw std::runtime_error{"malformed pattern"};
        }
        out.bytes.push_back(static_cast<std::uint8_t>((high << 4) | low));
        out.exact.push_back(true);
        i += 2;
    }
    if (out.bytes.empty() || !out.exact.front()) {
        throw std::runtime_error{"malformed pattern"};
    }
    return out;
}

bool is_preview()
{
    UINT32 length = 0;
    if (GetCurrentPackageFullName(&length, nullptr) != ERROR_INSUFFICIENT_BUFFER) {
        return false;
    }
    std::wstring package(length, L'\0');
    if (GetCurrentPackageFullName(&length, package.data()) != ERROR_SUCCESS) {
        return false;
    }
    return package.find(L"MinecraftWindowsBeta") != std::wstring::npos;
}

}  // namespace

std::span<const std::byte> client_text()
{
    auto *const base = reinterpret_cast<const std::byte *>(GetModuleHandleW(nullptr));
    const auto *const dos = reinterpret_cast<const IMAGE_DOS_HEADER *>(base);
    const auto *const nt = reinterpret_cast<const IMAGE_NT_HEADERS64 *>(base + dos->e_lfanew);
    const auto *section = IMAGE_FIRST_SECTION(nt);
    for (WORD i = 0; i < nt->FileHeader.NumberOfSections; ++i, ++section) {
        if (std::memcmp(section->Name, ".text", 6) == 0) {
            return {base + section->VirtualAddress, section->Misc.VirtualSize};
        }
    }
    return {};
}

void *find(const std::string_view text)
{
    const auto pattern = parse(text);
    const auto region = client_text();
    if (region.empty()) {
        throw std::runtime_error{"Minecraft.Windows.exe has no .text section"};
    }

    const auto *const data = reinterpret_cast<const std::uint8_t *>(region.data());
    const auto size = pattern.bytes.size();
    const std::uint8_t *found = nullptr;
    std::size_t matches = 0;
    for (std::size_t at = 0; at + size <= region.size(); ++at) {
        if (data[at] != pattern.bytes[0]) {
            continue;
        }
        auto same = true;
        for (std::size_t k = 1; k < size && same; ++k) {
            same = !pattern.exact[k] || data[at + k] == pattern.bytes[k];
        }
        if (same) {
            found = data + at;
            ++matches;
        }
    }

    if (matches == 0) {
        throw std::runtime_error{"pattern not found, this client build is unsupported"};
    }
    if (matches > 1) {
        throw std::runtime_error{std::format("pattern matches {} places, refusing to guess", matches)};
    }
    return const_cast<std::uint8_t *>(found);
}

std::optional<std::array<unsigned, 4>> client_version()
{
    auto *const self = GetModuleHandleW(nullptr);
    // MAKEINTRESOURCEW(16) is RT_VERSION, which expands to the narrow form without UNICODE.
    auto *const found = FindResourceW(self, MAKEINTRESOURCEW(VS_VERSION_INFO), MAKEINTRESOURCEW(16));
    auto *const loaded = found != nullptr ? LoadResource(self, found) : nullptr;
    auto *const block = loaded != nullptr ? LockResource(loaded) : nullptr;

    VS_FIXEDFILEINFO *info = nullptr;
    UINT size = 0;
    if (block == nullptr || VerQueryValueW(block, L"\\", reinterpret_cast<void **>(&info), &size) == 0 ||
        size < sizeof(VS_FIXEDFILEINFO)) {
        return std::nullopt;
    }

    return std::array<unsigned, 4>{HIWORD(info->dwFileVersionMS), LOWORD(info->dwFileVersionMS),
                                   HIWORD(info->dwFileVersionLS), LOWORD(info->dwFileVersionLS)};
}

std::string client_name()
{
    std::string name = "Windows";
    if (const auto version = client_version()) {
        name += std::format(" {}.{}.{}.{}", (*version)[0], (*version)[1], (*version)[2], (*version)[3]);
    }
    if (is_preview()) {
        name += " preview";
    }
    return name;
}

}  // namespace spyglass
