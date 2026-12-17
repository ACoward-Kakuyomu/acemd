#include "graphics_asic.h"

#include <bit>
#include <utility>

namespace acemd {
namespace {

constexpr unsigned firstRegister = 0x58;
constexpr unsigned traceRegister = 0x66;
constexpr unsigned fractionBits = 11;

std::uint16_t readWord(std::span<const std::uint8_t, wordRamSize> ram, unsigned address) noexcept
{
    return static_cast<std::uint16_t>((ram[address & wordRamMask] << 8) | ram[(address + 1) & wordRamMask]);
}

} // namespace

std::uint16_t GraphicsAsic::read(unsigned offset) const noexcept
{
    if (offset == firstRegister)
        return static_cast<std::uint16_t>(registers_[0] | (busy_ ? 0x8000 : 0));
    if (offset == 0x64 && busy_)
        return static_cast<std::uint16_t>(remainingLines_);
    return registers_[(offset - firstRegister) / 2];
}

void GraphicsAsic::write(unsigned offset, std::uint16_t value, std::uint64_t cycle) noexcept
{
    constexpr std::array<std::uint16_t, 8> masks{7, 0xffff, 31, 0xfff8, 63, 511, 255, 0xfffe};
    const auto index = (offset - firstRegister) / 2;
    registers_[index] = value & masks[index];
    if (offset != traceRegister)
        return;

    activeRegisters_ = registers_;
    trace_ = registers_[7] * 4u;
    imageDot_ = registers_[3] * 8u + registers_[4];
    remainingLines_ = registers_[6];
    const unsigned width = registers_[5];
    const unsigned groups = (width + (registers_[4] & 3u) + 3) / 4;
    lineCycles_ = 3 * (4 + 2 * width + groups);
    delay_ = lineCycles_;
    busy_ = true;
    deadline_ = ramAvailable_ ? cycle + delay_ : inactive;
}

void GraphicsAsic::setWordRamAvailable(bool available, std::uint64_t cycle) noexcept
{
    if (ramAvailable_ == available)
        return;
    ramAvailable_ = available;
    if (!busy_)
        return;
    if (available) {
        deadline_ = cycle + delay_;
    } else {
        delay_ = deadline_ > cycle ? deadline_ - cycle : 0;
        deadline_ = inactive;
    }
}

bool GraphicsAsic::step(std::span<std::uint8_t, wordRamSize> ram, unsigned priority) noexcept
{
    if (remainingLines_) {
        const unsigned mode = activeRegisters_[0];
        const unsigned stampSize = (mode & 2) ? 32 : 16;
        const unsigned mapSize = (mode & 4) ? 4096 : 256;
        const unsigned stampsAcross = mapSize / stampSize;
        const unsigned mapBytes = stampsAcross * stampsAcross * 2;
        const unsigned mapBase = activeRegisters_[1] * 4u & ~(mapBytes - 1);
        const unsigned column = (activeRegisters_[2] + 1u) * 64;
        const unsigned coordinateMask = ((mode & 1) ? mapSize : 8192) - 1;

        unsigned x = static_cast<unsigned>(readWord(ram, trace_)) << (fractionBits - 3);
        unsigned y = static_cast<unsigned>(readWord(ram, trace_ + 2)) << (fractionBits - 3);
        const auto dx = std::bit_cast<std::int16_t>(readWord(ram, trace_ + 4));
        const auto dy = std::bit_cast<std::int16_t>(readWord(ram, trace_ + 6));
        trace_ = (trace_ + 8) & wordRamMask;
        unsigned destination = imageDot_;

        for (unsigned i = 0; i < activeRegisters_[5]; ++i) {
            const auto px = (x >> fractionBits) & coordinateMask;
            const auto py = (y >> fractionBits) & coordinateMask;
            unsigned dot = 0;
            if (px < mapSize && py < mapSize) {
                const auto entry = (py / stampSize) * stampsAcross + px / stampSize;
                const auto descriptor = readWord(ram, mapBase + entry * 2);
                const auto stamp = descriptor & (stampSize == 32 ? 0x7fcu : 0x7ffu);
                if (stamp != 0) {
                    const auto edge = stampSize - 1;
                    auto u = px & edge;
                    auto v = py & edge;
                    if (descriptor & 0x8000)
                        u = edge - u;
                    if (descriptor & 0x4000) {
                        u = edge - u;
                        v = edge - v;
                    }
                    if (descriptor & 0x2000) {
                        std::swap(u, v);
                        u = edge - u;
                    }
                    const auto cell = (u / 8) * (stampSize / 8) + v / 8;
                    const auto address = stamp * 128 + cell * 32 + (v % 8) * 4 + (u % 8) / 2;
                    dot = (ram[address] >> ((u & 1) ? 0 : 4)) & 15;
                }
            }
            writeWordRamDot(ram[(destination / 2) & wordRamMask], (destination & 1) ? 0 : 4, dot, priority);
            destination += ((destination & 7) == 7) ? column - 7 : 1;
            x += dx;
            y += dy;
        }

        imageDot_ = (imageDot_ + 8) & (2 * wordRamSize - 1);
        --remainingLines_;
    }
    if (remainingLines_) {
        deadline_ += lineCycles_;
        return false;
    }
    busy_ = false;
    registers_[6] = 0;
    deadline_ = inactive;
    return true;
}

} // namespace acemd
