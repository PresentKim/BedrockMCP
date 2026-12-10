#include "spyglass/capture.h"

#include <chrono>
#include <exception>
#include <format>
#include <memory>
#include <mutex>
#include <utility>

#include "spyglass/error.h"
#include "spyglass/network.h"
#include "spyglass/reflect.h"
#include "spyglass/signature.h"

namespace spyglass {
namespace {

double now()
{
    using namespace std::chrono;
    return duration<double>(steady_clock::now().time_since_epoch()).count();
}

struct State {
    explicit State(std::string client) : client{client}, store{std::move(client)} {}

    std::string client;
    Store store;
    Settings settings;

    std::mutex mutex;
    std::uint64_t total{0};
    std::uint64_t failed{0};
    double started{-1.0};
    bool running{true};
    std::size_t packet_classes{0};
    bool installed{false};
};

// Created once and never destroyed: packet hooks may still run while the process exits.
std::atomic<State *> g_state{nullptr};

}  // namespace

void install(const Settings &settings)
{
    if (g_state.load() != nullptr) {
        return;
    }
    try {
        sweep_captures();
    }
    catch (...) {
    }

    auto *const state = new State{client_name()};
    state->settings = settings;
    g_state.store(state);

    try {
        const auto classes = install_network_hook();
        const std::lock_guard lock{state->mutex};
        state->packet_classes = classes;
        state->installed = classes > 0;
        if (classes == 0) {
            report_error("no packet class was hooked");
        }
    }
    catch (const std::exception &e) {
        report_error(std::format("packet hook: {}", e.what()));
    }
}

Status status()
{
    Status out;
    out.errors = errors();
    auto *const state = g_state.load();
    if (state == nullptr) {
        return out;
    }
    {
        const std::lock_guard lock{state->mutex};
        out.installed = state->installed;
        out.running = state->running;
        out.packet_classes = state->packet_classes;
        out.total = state->total;
        out.failed = state->failed;
    }
    out.client = state->client;
    out.reflection = reflection_enabled() && reflection_ctx() != nullptr;
    out.path = state->store.path();
    out.written = state->store.written();
    out.dropped = state->store.dropped();
    out.stored_bytes = state->store.stored_bytes();
    return out;
}

void restart()
{
    auto *const state = g_state.load();
    if (state == nullptr) {
        return;
    }
    const std::lock_guard lock{state->mutex};
    state->store.restart();
    state->total = 0;
    state->failed = 0;
    state->started = -1.0;
    state->running = true;
}

void set_running(const bool running)
{
    auto *const state = g_state.load();
    if (state == nullptr) {
        return;
    }
    const std::lock_guard lock{state->mutex};
    state->running = running;
}

bool wants_fields(const int id, const Direction direction)
{
    auto *const state = g_state.load();
    if (state == nullptr || !state->settings.eager_fields || decode_mode(id) != DecodeMode::Eager ||
        !reflection_enabled()) {
        return false;
    }
    const std::lock_guard lock{state->mutex};
    return state->running;
}

void record(Incoming incoming, const Direction direction)
{
    auto *const state = g_state.load();
    if (state == nullptr) {
        return;
    }
    {
        const std::lock_guard lock{state->mutex};
        if (!state->running) {
            return;
        }
    }

    std::vector<std::uint8_t> blob;
    pack(blob, incoming.body, incoming.error, incoming.fields);

    const std::lock_guard lock{state->mutex};
    if (!state->running) {
        return;
    }
    if (state->started < 0.0) {
        state->started = now();
    }

    const auto elapsed = now() - state->started;
    const Entry entry{
        .time = static_cast<std::uint64_t>(elapsed * 1e6),
        .body_length = static_cast<std::uint32_t>(incoming.body.size()),
        .blob_length = static_cast<std::uint32_t>(blob.size()),
        .unread = incoming.unread,
        .id = static_cast<std::int16_t>(incoming.id),
        .sub_id = incoming.sub_id,
        .flags = static_cast<std::uint8_t>((direction == Direction::Outbound ? kOutbound : 0U) |
                                           (incoming.decoded ? kDecoded : 0U) |
                                           (incoming.error.is_null() ? 0U : kHasError) |
                                           (incoming.fields.is_null() ? 0U : kHasFields)),
    };
    if (!state->store.push(entry, std::move(blob))) {
        return;
    }
    ++state->total;
    if (!incoming.decoded) {
        ++state->failed;
    }
}

ClientFields client_fields(const std::uint64_t number)
{
    auto *const state = g_state.load();
    if (state == nullptr) {
        return {.error = "packet capture is not installed"};
    }
    if (!reflection_enabled()) {
        return {.error = "client reflection is off: it is used only on the client line this build was checked "
                         "against, and it turns off after a fault"};
    }
    if (reflection_ctx() == nullptr) {
        return {.error = "the client has not read a packet yet, so its reflection data is not known"};
    }

    Entry entry;
    std::string body;
    if (!state->store.read(number, entry, body)) {
        return {.error = std::format("packet #{} is not in the capture (yet)", number)};
    }
    if ((entry.flags & kHasFields) != 0) {
        return {.error = "the fields were decoded as the packet arrived; packet_get shows them as client fields"};
    }
    if (decode_mode(entry.id) == DecodeMode::Eager) {
        return {.error = "this packet needs the live registries to decode; set packet_eager_fields in config.json "
                         "to decode such packets as they arrive"};
    }
    if ((entry.flags & kDecoded) == 0) {
        return {.error = "the client failed to read this packet, so there are no fields to show"};
    }

    std::string fault;
    auto fields = decode_body_guarded(entry.id, body, &fault);
    if (!fault.empty()) {
        return {.error = fault};
    }
    if (fields.is_null()) {
        return {.error = "the client's reflection data has no schema for this packet"};
    }
    return {.ok = true, .fields = std::move(fields)};
}

}  // namespace spyglass
