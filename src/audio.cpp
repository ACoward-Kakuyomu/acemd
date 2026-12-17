#include "audio.h"

#include <algorithm>
#include <cmath>

namespace acemd {
namespace {

// ymfm models the ladder offset of each of the six discrete YM2612 channels.
constexpr int fmSilence = 4 * 128 * 64 / 65;

} // namespace

void Audio::reset(std::uint32_t masterHz)
{
    frames_.clear();
    analog_.reset();
    psg_.restoreState({});
    fmArea_ = {};
    psgArea_ = {};
    pcmLevel_ = cddaLevel_ = {};
    pcmArea_ = cddaArea_ = {};
    cdIntegratedTo_ = 0;
    now_ = fmIntegratedTo_ = psgCycles_ = lastPcm_ = lastPsgSample_ = 0;
    masterHz_ = masterHz;
    nextFm_ = never;
    timers_.fill(never);
    // A PCM interval ends at ceil(n * masterHz / sampleRate) on the master clock.
    nextPcm_ = (masterHz + sampleRate - 1) / sampleRate;
    pcmRemainder_ = (masterHz + sampleRate - 1) % sampleRate;
    resetFm(0);
}

void Audio::resetFm(std::uint64_t tick)
{
    advanceTo(tick);
    accumulateFm(tick);
    fmLevel_ = {};
    timers_.fill(never);
    busyUntil_ = tick;
    // ymfm reset clears the FM engine; reconstruct the chip to also reset its DAC and address latch.
    fm_.emplace(static_cast<ymfm::ymfm_interface&>(*this));
    fm_->reset();
    nextFm_ = tick + std::min<std::uint64_t>(fmPeriod, never - tick);
}

void Audio::advanceTo(std::uint64_t tick)
{
    while (true) {
        const auto event = std::min({timers_[0], timers_[1], nextFm_, nextPcm_});
        if (event > tick || event == never)
            break;
        now_ = event;
        for (unsigned timer = 0; timer < timers_.size(); ++timer) {
            if (timers_[timer] == event) {
                timers_[timer] = never;
                m_engine->engine_timer_expired(timer);
            }
        }
        if (nextFm_ == event) {
            accumulateFm(event);
            ymfm::ym2612::output_data native{};
            fm_->generate(&native);
            fmLevel_ = {native.data[0] - fmSilence, native.data[1] - fmSilence};
            nextFm_ = event + std::min<std::uint64_t>(fmPeriod, never - event);
        }
        if (nextPcm_ == event)
            produceSample(event);
    }
    now_ = tick;
}

std::uint8_t Audio::readFm(unsigned offset, std::uint64_t tick)
{
    advanceTo(tick);
    return fm_->read(offset);
}

void Audio::writeFm(unsigned offset, std::uint8_t value, std::uint64_t tick)
{
    advanceTo(tick);
    fm_->write(offset, value);
}

void Audio::writePsg(std::uint8_t value, std::uint64_t tick)
{
    advanceTo(tick);
    accumulatePsg(tick);
    psg_.write(value);
}

void Audio::setCdLevel(PcmFrame pcm, PcmFrame cdda, std::uint64_t tick)
{
    advanceTo(tick);
    accumulateCd(tick);
    pcmLevel_ = {pcm.left, pcm.right};
    cddaLevel_ = {cdda.left, cdda.right};
}

void Audio::accumulateCd(std::uint64_t tick) noexcept
{
    const auto elapsed = static_cast<std::int64_t>(tick - cdIntegratedTo_);
    for (unsigned side = 0; side < pcmArea_.size(); ++side) {
        pcmArea_[side] += pcmLevel_[side] * elapsed;
        cddaArea_[side] += cddaLevel_[side] * elapsed;
    }
    cdIntegratedTo_ = tick;
}

void Audio::ymfm_set_timer(std::uint32_t timer, std::int32_t clocks)
{
    timers_[timer] = clocks < 0 ? never
        : now_ + std::min(static_cast<std::uint64_t>(clocks) * fmDivider, never - now_);
}

void Audio::ymfm_set_busy_end(std::uint32_t clocks)
{
    busyUntil_ = now_ + std::min(static_cast<std::uint64_t>(clocks) * fmDivider, never - now_);
}

bool Audio::ymfm_is_busy()
{
    return now_ < busyUntil_;
}

void Audio::accumulateFm(std::uint64_t tick) noexcept
{
    const auto elapsed = static_cast<std::int64_t>(tick - fmIntegratedTo_);
    for (unsigned side = 0; side < 2; ++side)
        fmArea_[side] += fmLevel_[side] * elapsed;
    fmIntegratedTo_ = tick;
}

void Audio::accumulatePsg(std::uint64_t tick)
{
    const auto cycles = tick / psgDivider;
    const auto area = psg_.advance(cycles - psgCycles_);
    psgArea_[0] += area.left;
    psgArea_[1] += area.right;
    psgCycles_ = cycles;
}

void Audio::produceSample(std::uint64_t tick)
{
    accumulateFm(tick);
    accumulatePsg(tick);
    accumulateCd(tick);
    const auto duration = static_cast<std::int64_t>(tick - lastPcm_);
    std::array<std::int16_t, 2> output{};
    if (analog_.bypassed()) {
        for (unsigned side = 0; side < 2; ++side) {
            const auto fm = fmArea_[side] * 3 / (4 * duration);
            const auto psg = std::lround(psgArea_[side] * 4096 / static_cast<double>(psgCycles_ - lastPsgSample_));
            output[side] = static_cast<std::int16_t>(
                std::clamp<std::int64_t>(fm + psg + (pcmArea_[side] + cddaArea_[side]) / duration, -32768, 32767));
        }
    } else {
        AnalogAudio::Stereo fm, psg, pcm, cd, cdda;
        for (unsigned side = 0; side < 2; ++side) {
            fm[side] = fmArea_[side] * 3.0 / (4.0 * duration);
            psg[side] = psgArea_[side] * 4096 / static_cast<double>(psgCycles_ - lastPsgSample_);
            pcm[side] = static_cast<double>(pcmArea_[side]) / duration;
            cd[side] = static_cast<double>((pcmArea_[side] + cddaArea_[side]) / duration);
            cdda[side] = static_cast<double>(cddaArea_[side]) / duration;
        }
        const auto filtered = analog_.process(fm, psg, pcm, cd, cdda);
        for (unsigned side = 0; side < 2; ++side)
            output[side] = static_cast<std::int16_t>(std::lround(std::clamp(filtered[side], -32768.0, 32767.0)));
    }
    frames_.push_back({output[0], output[1]});
    fmArea_ = {};
    psgArea_ = {};
    pcmArea_ = cddaArea_ = {};
    lastPcm_ = tick;
    lastPsgSample_ = psgCycles_;

    auto delta = masterHz_ / sampleRate;
    pcmRemainder_ += masterHz_ % sampleRate;
    if (pcmRemainder_ >= sampleRate) {
        pcmRemainder_ -= sampleRate;
        ++delta;
    }
    nextPcm_ = tick + std::min<std::uint64_t>(delta, never - tick);
}

} // namespace acemd
