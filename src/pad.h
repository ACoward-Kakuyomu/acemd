#pragma once

#include <cstdint>

namespace acemd {

enum class PadKind { three, six };
enum class PadButton : std::uint16_t {
    up = 1 << 0, down = 1 << 1, left = 1 << 2, right = 1 << 3,
    b = 1 << 4, c = 1 << 5, a = 1 << 6, start = 1 << 7,
    z = 1 << 8, y = 1 << 9, x = 1 << 10, mode = 1 << 11
};

constexpr std::uint16_t padBit(PadButton button) noexcept
{
    return static_cast<std::uint16_t>(button);
}

class PadPort {
public:
    void reset() noexcept;
    void setKind(PadKind kind) noexcept;
    PadKind kind() const noexcept { return kind_; }
    void setButtons(std::uint16_t buttons) noexcept { buttons_ = buttons; }
    void writeData(std::uint8_t value, std::uint64_t tick, std::uint64_t timeout) noexcept;
    void writeControl(std::uint8_t value, std::uint64_t tick, std::uint64_t timeout) noexcept;
    std::uint8_t control() const noexcept { return control_; }
    std::uint8_t data(std::uint64_t tick, std::uint64_t timeout) const noexcept;

private:
    friend class StateCodec;

    bool th() const noexcept;
    unsigned phaseAt(std::uint64_t tick, std::uint64_t timeout) const noexcept;
    void updateTh(bool before, std::uint64_t tick, std::uint64_t timeout) noexcept;

    PadKind kind_ = PadKind::six;
    std::uint16_t buttons_{};
    std::uint8_t control_{};
    std::uint8_t latch_ = 0x7f;
    unsigned phase_{};
    std::uint64_t lastEdge_{};
};

} // namespace acemd
