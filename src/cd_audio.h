#pragma once

#include "audio.h"
#include "disc_image.h"

namespace acemd {

class Rf5c164 {
public:
    static constexpr unsigned sampleCycles = 384;
    bool playing() const noexcept { return enabled_ && active_; }
    std::uint8_t read(unsigned offset) const noexcept;
    void write(unsigned offset, std::uint8_t value) noexcept;
    void writeWave(unsigned offset, std::uint8_t value) noexcept { wave_[bank_ + (offset & 0xfff)] = value; }
    PcmFrame sample() noexcept;

private:
    friend class StateCodec;

    struct Channel {
        std::uint32_t position{};
        std::uint16_t increment{}, loop{};
        std::uint8_t start{}, envelope{}, pan{0xff};
    };
    std::array<std::uint8_t, 65536> wave_{};
    std::array<Channel, 8> channels_{};
    unsigned bank_{}, channel_{};
    std::uint8_t active_{};
    bool enabled_{};
};

class CdAudio {
public:
    static constexpr unsigned framesPerSector = CdSector{}.size() / 4;
    static constexpr unsigned rate = framesPerSector * sectorsPerSecond;
    void setGain(unsigned gain) noexcept;
    void load(const CdSector& sector) noexcept { sector_ = sector; index_ = 0; }
    void mute() noexcept { index_ = framesPerSector; }
    bool pending() const noexcept { return index_ < framesPerSector; }
    PcmFrame sample() noexcept;

private:
    friend class StateCodec;

    static constexpr unsigned unity = 0x400;
    CdSector sector_{};
    unsigned index_{framesPerSector}, gain_{unity}, target_{unity};
};

} // namespace acemd
