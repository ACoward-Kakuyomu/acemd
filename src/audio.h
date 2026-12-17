#pragma once

#include "analog_audio.h"

#include "core/audio/Psg.h"
#include <ymfm_opn.h>

#include <array>
#include <cstdint>
#include <limits>
#include <optional>
#include <span>
#include <vector>

namespace acemd {

struct PcmFrame {
    std::int16_t left{}, right{};
    bool operator==(const PcmFrame&) const = default;
};

class Audio final : private ymfm::ymfm_interface {
public:
    static constexpr unsigned sampleRate = 48'000;
    static constexpr unsigned fmDivider = 7;
    static constexpr unsigned psgDivider = 15;

    Audio() = default;
    Audio(const Audio&) = delete;
    Audio& operator=(const Audio&) = delete;

    void reset(std::uint32_t masterHz);
    void resetFm(std::uint64_t tick);
    void advanceTo(std::uint64_t tick);
    std::uint8_t readFm(unsigned offset, std::uint64_t tick);
    void writeFm(unsigned offset, std::uint8_t value, std::uint64_t tick);
    void writePsg(std::uint8_t value, std::uint64_t tick);
    void setCdLevel(PcmFrame pcm, PcmFrame cdda, std::uint64_t tick);
    void setAnalogSettings(AnalogSettings settings) noexcept { analog_.select(settings, lastPcm_ == 0); }
    std::span<const PcmFrame> frames() const noexcept { return frames_; }
    void clearFrames() noexcept { frames_.clear(); }

private:
    friend class StateCodec;

    static constexpr auto never = std::numeric_limits<std::uint64_t>::max();
    static constexpr unsigned fmPeriod = ymfm::opna_registers::OPERATORS
        * ymfm::opna_registers::DEFAULT_PRESCALE * fmDivider;

    void ymfm_set_timer(std::uint32_t timer, std::int32_t clocks) override;
    void ymfm_set_busy_end(std::uint32_t clocks) override;
    bool ymfm_is_busy() override;
    void accumulateFm(std::uint64_t tick) noexcept;
    void accumulatePsg(std::uint64_t tick);
    void accumulateCd(std::uint64_t tick) noexcept;
    void produceSample(std::uint64_t tick);

    std::optional<ymfm::ym2612> fm_;
    smsgg::Psg psg_;
    AnalogAudio analog_{sampleRate};
    std::vector<PcmFrame> frames_;
    std::array<std::uint64_t, 2> timers_{never, never};
    std::array<std::int32_t, 2> fmLevel_{};
    std::array<std::int64_t, 2> fmArea_{};
    std::array<double, 2> psgArea_{};
    std::array<std::int32_t, 2> pcmLevel_{}, cddaLevel_{};
    std::array<std::int64_t, 2> pcmArea_{}, cddaArea_{};
    std::uint64_t now_{};
    std::uint64_t busyUntil_{};
    std::uint64_t nextFm_{};
    std::uint64_t nextPcm_{};
    std::uint64_t fmIntegratedTo_{};
    std::uint64_t cdIntegratedTo_{};
    std::uint64_t psgCycles_{};
    std::uint64_t lastPcm_{};
    std::uint64_t lastPsgSample_{};
    std::uint32_t masterHz_{};
    std::uint32_t pcmRemainder_{};
};

} // namespace acemd
