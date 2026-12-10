#include "spyglass/store.h"

#include <chrono>
#include <cstring>
#include <format>
#include <random>
#include <system_error>
#include <utility>

#include <Windows.h>

#include "spyglass/error.h"

namespace spyglass {
namespace {

constexpr std::string_view kMagic = "SPYGCAP";
constexpr std::string_view kPrefix = "bedrock_mcp_";
constexpr std::string_view kExtension = ".cap";
constexpr std::string_view kIndexExtension = ".index";
constexpr std::string_view kAlphabet = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789";
constexpr std::uint32_t kVersion = 2;
constexpr int kRandomChars = 6;
constexpr std::intptr_t kNoLock = -1;
constexpr unsigned long kLockRegion = 0x40000000;
constexpr auto kIdle = std::chrono::milliseconds{50};

// A byte far past any real capture is locked while the game runs, so a sweep from another game
// process can tell a live capture from one a crash left behind.
std::intptr_t take_lock(const std::filesystem::path &path)
{
    auto *const handle = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                     nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (handle == INVALID_HANDLE_VALUE) {
        return kNoLock;
    }
    OVERLAPPED at{};
    at.OffsetHigh = kLockRegion;
    if (LockFileEx(handle, LOCKFILE_EXCLUSIVE_LOCK | LOCKFILE_FAIL_IMMEDIATELY, 0, 1, 0, &at) == 0) {
        CloseHandle(handle);
        return kNoLock;
    }
    return reinterpret_cast<std::intptr_t>(handle);
}

void drop_lock(std::intptr_t &lock)
{
    if (lock == kNoLock) {
        return;
    }
    CloseHandle(reinterpret_cast<HANDLE>(lock));
    lock = kNoLock;
}

void put(std::vector<std::uint8_t> &out, const std::uint32_t value)
{
    const auto at = out.size();
    out.resize(at + sizeof(value));
    std::memcpy(out.data() + at, &value, sizeof(value));
}

void put(std::vector<std::uint8_t> &out, const std::string_view value)
{
    put(out, static_cast<std::uint32_t>(value.size()));
    out.insert(out.end(), value.begin(), value.end());
}

}  // namespace

void pack(std::vector<std::uint8_t> &blob, const std::string_view body, const nlohmann::ordered_json &error,
          const nlohmann::ordered_json &fields)
{
    blob.assign(body.begin(), body.end());
    for (const auto *document : {&error, &fields}) {
        if (document->is_null()) {
            continue;
        }
        const auto at = blob.size();
        put(blob, std::uint32_t{0});
        nlohmann::ordered_json::to_msgpack(*document, blob);
        const auto length = static_cast<std::uint32_t>(blob.size() - at - sizeof(std::uint32_t));
        std::memcpy(blob.data() + at, &length, sizeof(length));
    }
}

void sweep_captures()
{
    std::error_code ec;
    const auto directory = std::filesystem::temp_directory_path(ec);
    if (ec) {
        return;
    }
    for (const auto &item : std::filesystem::directory_iterator{directory, ec}) {
        const auto name = item.path().filename().string();
        if (!name.starts_with(kPrefix) || item.path().extension() != kExtension) {
            continue;
        }
        auto lock = take_lock(item.path());
        if (lock == kNoLock) {
            continue;
        }
        drop_lock(lock);
        std::filesystem::remove(item.path(), ec);
        std::filesystem::remove(std::filesystem::path{item.path()}.replace_extension(kIndexExtension), ec);
    }
}

Store::Store(std::string client) : client_{std::move(client)}
{
    restart();
    thread_ = std::thread{[this] { run(); }};
}

Store::~Store()
{
    running_.store(false, std::memory_order_relaxed);
    ready_.notify_all();
    thread_.detach();

    const std::lock_guard lock{files_mutex_};
    writer_.close();
    index_writer_.close();
    drop_lock(lock_);

    std::error_code ec;
    std::filesystem::remove(path_, ec);
    std::filesystem::remove(index_path_, ec);
}

void Store::restart()
{
    const std::scoped_lock lock{files_mutex_, queue_mutex_};

    queue_.clear();
    queued_bytes_ = 0;
    written_.store(0, std::memory_order_relaxed);
    dropped_.store(0, std::memory_order_relaxed);
    stored_bytes_.store(0, std::memory_order_relaxed);
    offset_ = 0;
    failure_.clear();

    writer_.close();
    index_writer_.close();
    writer_.clear();
    index_writer_.clear();
    drop_lock(lock_);

    std::error_code ec;
    if (!path_.empty()) {
        std::filesystem::remove(path_, ec);
        std::filesystem::remove(index_path_, ec);
    }

    const auto directory = std::filesystem::temp_directory_path(ec);
    if (ec) {
        failure_ = std::format("no temporary directory: {}", ec.message());
        report_error(failure_);
        return;
    }

    std::random_device source;
    std::uniform_int_distribution<std::size_t> pick{0, kAlphabet.size() - 1};
    for (auto attempt = 0; attempt < 64 && !writer_.is_open(); ++attempt) {
        std::string name{kPrefix};
        for (auto character = 0; character < kRandomChars; ++character) {
            name += kAlphabet[pick(source)];
        }
        path_ = directory / (name + std::string{kExtension});
        index_path_ = directory / (name + std::string{kIndexExtension});
        if (std::filesystem::exists(path_, ec)) {
            continue;
        }
        writer_.open(path_, std::ios::binary | std::ios::trunc);
    }

    index_writer_.open(index_path_, std::ios::binary | std::ios::trunc);
    if (!writer_ || !index_writer_) {
        failure_ = std::format("could not open {}", path_.string());
        report_error(failure_);
        return;
    }
    lock_ = take_lock(path_);

    std::vector<std::uint8_t> header;
    header.assign(kMagic.begin(), kMagic.end());
    header.push_back(0);
    put(header, kVersion);
    put(header, client_);
    writer_.write(reinterpret_cast<const char *>(header.data()), static_cast<std::streamsize>(header.size()));
    writer_.flush();
    offset_ = header.size();
}

bool Store::push(Entry entry, std::vector<std::uint8_t> blob)
{
    bool idle = false;
    {
        const std::lock_guard lock{queue_mutex_};
        if (!failure_.empty() || queue_.size() >= options_.queue_records ||
            queued_bytes_ + blob.size() > options_.queue_bytes) {
            dropped_.fetch_add(1, std::memory_order_relaxed);
            return false;
        }
        idle = queue_.empty();
        queued_bytes_ += blob.size();
        queue_.emplace_back(entry, std::move(blob));
    }
    if (idle) {
        ready_.notify_one();
    }
    return true;
}

void Store::run()
{
    std::deque<std::pair<Entry, std::vector<std::uint8_t>>> batch;
    while (running_.load(std::memory_order_relaxed)) {
        {
            std::unique_lock lock{queue_mutex_};
            ready_.wait_for(lock, kIdle,
                            [this] { return !queue_.empty() || !running_.load(std::memory_order_relaxed); });
            batch.swap(queue_);
            queued_bytes_ = 0;
        }
        if (batch.empty()) {
            continue;
        }

        const std::lock_guard files{files_mutex_};
        for (auto &[entry, blob] : batch) {
            const auto length = static_cast<std::uint32_t>(blob.size());
            entry.offset = offset_ + sizeof(length);
            writer_.write(reinterpret_cast<const char *>(&length), sizeof(length));
            writer_.write(reinterpret_cast<const char *>(blob.data()), static_cast<std::streamsize>(blob.size()));
            writer_.write(reinterpret_cast<const char *>(&length), sizeof(length));
            index_writer_.write(reinterpret_cast<const char *>(&entry), sizeof(entry));
            offset_ += (2 * sizeof(length)) + blob.size();
        }
        writer_.flush();
        index_writer_.flush();
        if (!writer_ || !index_writer_) {
            const std::lock_guard lock{queue_mutex_};
            if (failure_.empty()) {
                failure_ = std::format("could not write {}", path_.string());
                report_error(failure_);
            }
        }

        stored_bytes_.store(offset_, std::memory_order_relaxed);
        written_.fetch_add(batch.size(), std::memory_order_release);
        batch.clear();
    }
}

bool Store::read(const std::uint64_t number, Entry &entry, std::string &body) const
{
    std::filesystem::path path;
    std::filesystem::path index_path;
    {
        const std::lock_guard lock{files_mutex_};
        if (number == 0 || number > written_.load(std::memory_order_acquire)) {
            return false;
        }
        path = path_;
        index_path = index_path_;
    }

    std::ifstream index{index_path, std::ios::binary};
    index.seekg(static_cast<std::streamoff>((number - 1) * sizeof(Entry)));
    index.read(reinterpret_cast<char *>(&entry), sizeof(entry));
    if (index.gcount() != sizeof(entry)) {
        return false;
    }

    std::ifstream data{path, std::ios::binary};
    body.resize(entry.body_length);
    data.seekg(static_cast<std::streamoff>(entry.offset));
    data.read(body.data(), static_cast<std::streamsize>(body.size()));
    return data.gcount() == static_cast<std::streamsize>(body.size());
}

std::uint64_t Store::written() const
{
    return written_.load(std::memory_order_acquire);
}

std::uint64_t Store::dropped() const
{
    return dropped_.load(std::memory_order_relaxed);
}

std::uint64_t Store::stored_bytes() const
{
    return stored_bytes_.load(std::memory_order_relaxed);
}

std::filesystem::path Store::path() const
{
    const std::lock_guard lock{files_mutex_};
    return path_;
}

std::string Store::failure() const
{
    const std::lock_guard lock{queue_mutex_};
    return failure_;
}

}  // namespace spyglass
