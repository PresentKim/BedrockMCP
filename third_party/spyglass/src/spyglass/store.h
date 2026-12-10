#pragma once

#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>

// Capture files, format version 2 of spyglass v0.4.0 (src/spyglass/overlay/store.cpp upstream),
// which tools/packetlog reads:
//
// <name>.cap starts with "SPYGCAP\0", u32 version, u32 length and the client name, then holds
// one record per packet as u32 length, blob, u32 length. A blob is the packet body (payload
// without the varuint header) followed by an optional length-prefixed msgpack error document
// and an optional length-prefixed msgpack fields document.
// <name>.index holds one 32-byte Entry per packet in capture order.
//
// Unlike upstream this store only writes; readers open the files themselves.

namespace spyglass {

enum class Direction : int {
    Inbound = 0,
    Outbound = 1,
};

constexpr std::uint8_t kOutbound = 1U << 0U;
constexpr std::uint8_t kDecoded = 1U << 1U;
constexpr std::uint8_t kHasError = 1U << 2U;
constexpr std::uint8_t kHasFields = 1U << 3U;

struct Entry {
    std::uint64_t offset{0};
    std::uint64_t time{0};
    std::uint32_t body_length{0};
    std::uint32_t blob_length{0};
    std::uint32_t unread{0};
    std::int16_t id{-1};
    std::uint8_t sub_id{0};
    std::uint8_t flags{0};
};

static_assert(sizeof(Entry) == 32);

struct StoreOptions {
    std::size_t queue_bytes{16 * 1024 * 1024};
    std::size_t queue_records{4096};
};

void pack(std::vector<std::uint8_t> &blob, std::string_view body, const nlohmann::ordered_json &error,
          const nlohmann::ordered_json &fields);

// Deletes capture files in %TEMP% that no running game holds open.
void sweep_captures();

class Store {
public:
    explicit Store(std::string client);
    ~Store();

    Store(const Store &) = delete;
    Store &operator=(const Store &) = delete;

    bool push(Entry entry, std::vector<std::uint8_t> blob);

    [[nodiscard]] std::uint64_t written() const;
    [[nodiscard]] std::uint64_t dropped() const;
    [[nodiscard]] std::uint64_t stored_bytes() const;
    [[nodiscard]] std::filesystem::path path() const;
    [[nodiscard]] std::string failure() const;

    // Body of a written packet, read back from the capture; false when out of range.
    bool read(std::uint64_t number, Entry &entry, std::string &body) const;

    void restart();

private:
    void run();

    std::string client_;

    mutable std::mutex files_mutex_;
    std::ofstream index_writer_;
    std::ofstream writer_;
    std::filesystem::path path_;
    std::filesystem::path index_path_;
    std::intptr_t lock_{-1};

    mutable std::mutex queue_mutex_;
    std::condition_variable ready_;
    std::deque<std::pair<Entry, std::vector<std::uint8_t>>> queue_;
    std::string failure_;
    std::size_t queued_bytes_{0};
    StoreOptions options_;

    std::atomic_uint64_t written_{0};
    std::atomic_uint64_t dropped_{0};
    std::atomic_uint64_t stored_bytes_{0};
    std::atomic_bool running_{true};
    std::uint64_t offset_{0};
    std::thread thread_;
};

}  // namespace spyglass
