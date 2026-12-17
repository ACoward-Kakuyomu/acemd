#include "pad.h"

namespace acemd {

void PadPort::reset() noexcept
{
    control_ = 0;
    latch_ = 0x7f;
    phase_ = 0;
    lastEdge_ = 0;
}

void PadPort::setKind(PadKind kind) noexcept
{
    if (kind != kind_) {
        kind_ = kind;
        phase_ = 0;
    }
}

bool PadPort::th() const noexcept
{
    return (control_ & 0x40) == 0 || (latch_ & 0x40) != 0;
}

unsigned PadPort::phaseAt(std::uint64_t tick, std::uint64_t timeout) const noexcept
{
    return kind_ == PadKind::six && tick - lastEdge_ < timeout ? phase_ : 0;
}

void PadPort::updateTh(bool before, std::uint64_t tick, std::uint64_t timeout) noexcept
{
    const bool after = th();
    if (before != after) {
        phase_ = (phaseAt(tick, timeout) + static_cast<unsigned>(after)) & 3;
        lastEdge_ = tick;
    }
}

void PadPort::writeData(std::uint8_t value, std::uint64_t tick, std::uint64_t timeout) noexcept
{
    const bool before = th();
    latch_ = value;
    updateTh(before, tick, timeout);
}

void PadPort::writeControl(std::uint8_t value, std::uint64_t tick, std::uint64_t timeout) noexcept
{
    const bool before = th();
    control_ = value;
    updateTh(before, tick, timeout);
}

std::uint8_t PadPort::data(std::uint64_t tick, std::uint64_t timeout) const noexcept
{
    const auto released = static_cast<unsigned>(~buttons_) & 0x0fff;
    const auto phase = phaseAt(tick, timeout);
    unsigned pins{};
    if (th())
        pins = 0x40 | (released & 0x30) | (phase == 3 ? (released >> 8) & 15 : released & 15);
    else
        pins = ((released >> 2) & 0x30) | (phase == 3 ? 15 : phase == 2 ? 0 : released & 3);

    const unsigned outputs = (control_ & 0x7f) | 0x80;
    return static_cast<std::uint8_t>((latch_ & outputs) | (pins & ~outputs));
}

} // namespace acemd
