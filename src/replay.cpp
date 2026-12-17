#include "replay.h"

#include <algorithm>
#include <stdexcept>

namespace acemd {
namespace {

constexpr std::array<std::uint8_t, 4> signature{'A', 'M', 'D', 1};
constexpr unsigned six = 1 << 12;
constexpr unsigned buttonMask = six - 1;
constexpr unsigned eventBytes = 12;

std::uint64_t take(std::span<const std::uint8_t>& in, unsigned bytes)
{
    if (bytes > in.size())
        throw std::runtime_error("Truncated legacy quick save");
    std::uint64_t value{};
    for (unsigned i = 0; i < bytes; ++i)
        value |= static_cast<std::uint64_t>(in[i]) << (i * 8);
    in = in.subspan(bytes);
    return value;
}

using Inputs = std::array<std::uint16_t, 2>;

Inputs readInputs(std::span<const std::uint8_t>& in)
{
    Inputs inputs{};
    for (auto& input : inputs) {
        const auto value = take(in, 2);
        if (value > (six | buttonMask))
            throw std::runtime_error("Invalid legacy quick-save input");
        input = static_cast<std::uint16_t>(value);
    }
    return inputs;
}

void apply(Machine& machine, const Inputs& inputs)
{
    for (unsigned port = 0; port < inputs.size(); ++port) {
        machine.setPadKind(port, inputs[port] & six ? PadKind::six : PadKind::three);
        machine.setPadButtons(port, inputs[port] & buttonMask);
    }
}

} // namespace

bool isLegacyState(std::span<const std::uint8_t> payload)
{
    return payload.size() >= signature.size() && std::ranges::equal(payload.first(signature.size()), signature);
}

void loadLegacyState(Machine& fresh, std::span<const std::uint8_t> payload, const std::function<bool()>& cancelled)
{
    if (!isLegacyState(payload))
        throw std::runtime_error("Unsupported legacy quick-save version");
    payload = payload.subspan(signature.size());
    const auto target = take(payload, 8);
    const auto size = take(payload, 4);
    const auto initial = readInputs(payload);
    auto battery = fresh.batteryRam();
    if (size != battery.size() || size > payload.size() || (payload.size() - size) % eventBytes)
        throw std::runtime_error("Invalid legacy quick-save data length");

    std::ranges::copy(payload.first(size), battery.begin());
    payload = payload.subspan(size);
    fresh.reset();
    apply(fresh, initial);
    std::uint64_t now = 0;
    const auto advance = [&](std::uint64_t tick) {
        while (now < tick) {
            if (cancelled && cancelled())
                throw std::runtime_error("Quick-save conversion cancelled");
            now += std::min<std::uint64_t>(tick - now, fresh.clockHz());
            fresh.runUntil(now);
            fresh.clearAudioFrames();
        }
    };
    while (!payload.empty()) {
        const auto tick = take(payload, 8);
        if (tick > target || tick < now)
            throw std::runtime_error("Invalid legacy quick-save input time");
        const auto inputs = readInputs(payload);
        advance(tick);
        apply(fresh, inputs);
    }
    advance(target);
}

} // namespace acemd
