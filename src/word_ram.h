#pragma once

#include <cstdint>

namespace acemd {

inline constexpr unsigned wordRamSize = 0x40000;
inline constexpr unsigned wordRamMask = wordRamSize - 1;

inline void writeWordRamDot(std::uint8_t& packed, unsigned shift, unsigned dot, unsigned priority) noexcept
{
    const auto mask = 15u << shift;
    if (priority == 0 || (priority == 1 && !(packed & mask)) || (priority == 2 && dot))
        packed = static_cast<std::uint8_t>((packed & ~mask) | (dot << shift));
}

} // namespace acemd
