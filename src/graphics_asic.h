#pragma once

#include "word_ram.h"

#include <array>
#include <limits>
#include <span>

namespace acemd {

class GraphicsAsic {
public:
    static constexpr auto inactive = std::numeric_limits<std::uint64_t>::max();

    std::uint16_t read(unsigned offset) const noexcept;
    void write(unsigned offset, std::uint16_t value, std::uint64_t cycle) noexcept;
    void setWordRamAvailable(bool available, std::uint64_t cycle) noexcept;
    std::uint64_t nextEvent() const noexcept { return deadline_; }
    bool step(std::span<std::uint8_t, wordRamSize> ram, unsigned priority) noexcept;

private:
    friend class StateCodec;

    std::array<std::uint16_t, 8> registers_{}, activeRegisters_{};
    std::uint64_t deadline_{inactive}, lineCycles_{}, delay_{};
    unsigned trace_{}, imageDot_{}, remainingLines_{};
    bool busy_{}, ramAvailable_{};
};

} // namespace acemd
