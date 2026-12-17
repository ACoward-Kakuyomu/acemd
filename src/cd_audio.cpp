#include "cd_audio.h"

#include <algorithm>
#include <bit>

namespace acemd {
namespace {

constexpr unsigned addressFractionBits = 11;

} // namespace

std::uint8_t Rf5c164::read(unsigned offset) const noexcept
{
    if (offset >= 0x1000)
        return wave_[bank_ + (offset & 0xfff)];
    if (offset >= 0x10 && offset < 0x20) {
        const auto& channel = channels_[(offset - 0x10) / 2];
        return static_cast<std::uint8_t>(channel.position >> (addressFractionBits + (offset & 1) * 8));
    }
    return 0;
}

void Rf5c164::write(unsigned offset, std::uint8_t value) noexcept
{
    if (offset >= 0x1000) {
        writeWave(offset, value);
        return;
    }
    auto& channel = channels_[channel_];
    switch (offset) {
    case 0: channel.envelope = value; break;
    case 1: channel.pan = value; break;
    case 2: channel.increment = static_cast<std::uint16_t>((channel.increment & 0xff00) | value); break;
    case 3: channel.increment = static_cast<std::uint16_t>((channel.increment & 0x00ff) | (value << 8)); break;
    case 4: channel.loop = static_cast<std::uint16_t>((channel.loop & 0xff00) | value); break;
    case 5: channel.loop = static_cast<std::uint16_t>((channel.loop & 0x00ff) | (value << 8)); break;
    case 6:
        channel.start = value;
        if (!(active_ & (1u << channel_)))
            channel.position = static_cast<std::uint32_t>(value) << (addressFractionBits + 8);
        break;
    case 7:
        enabled_ = (value & 0x80) != 0;
        if (value & 0x40)
            channel_ = value & 7;
        else
            bank_ = (value & 15) * 0x1000;
        break;
    case 8:
        active_ = static_cast<std::uint8_t>(~value);
        for (unsigned i = 0; i < channels_.size(); ++i) {
            if (value & (1u << i))
                channels_[i].position = static_cast<std::uint32_t>(channels_[i].start) << (addressFractionBits + 8);
        }
        break;
    }
}

PcmFrame Rf5c164::sample() noexcept
{
    int left = 0;
    int right = 0;
    if (!playing())
        return {};
    for (unsigned i = 0; i < channels_.size(); ++i) {
        if (!(active_ & (1u << i)))
            continue;
        auto& channel = channels_[i];
        auto raw = wave_[(channel.position >> addressFractionBits) & 0xffff];
        if (raw == 0xff) {
            channel.position = static_cast<std::uint32_t>(channel.loop) << addressFractionBits;
            raw = wave_[channel.loop];
            if (raw == 0xff)
                continue;
        } else {
            constexpr unsigned positionMask = (1u << (16 + addressFractionBits)) - 1;
            channel.position = (channel.position + channel.increment) & positionMask;
        }
        const int magnitude = raw & 0x7f;
        const int amplitude = (raw & 0x80 ? magnitude : -magnitude) * channel.envelope;
        left += amplitude * (channel.pan & 15) >> 5;
        right += amplitude * (channel.pan >> 4) >> 5;
    }
    return {static_cast<std::int16_t>(std::clamp(left, -32768, 32767)),
        static_cast<std::int16_t>(std::clamp(right, -32768, 32767))};
}

void CdAudio::setGain(unsigned gain) noexcept
{
    target_ = std::min(gain, unity);
}

PcmFrame CdAudio::sample() noexcept
{
    if (!pending())
        return {};
    const auto offset = index_++ * 4;
    const int multiplier = static_cast<int>(gain_ < 4 ? gain_ : gain_ & ~3u);
    const auto channel = [&](unsigned byte) {
        const auto raw = static_cast<std::uint16_t>(sector_[byte] | (sector_[byte + 1] << 8));
        return static_cast<std::int16_t>(std::bit_cast<std::int16_t>(raw) * multiplier / static_cast<int>(unity));
    };
    if (gain_ < target_)
        ++gain_;
    else if (gain_ > target_)
        --gain_;
    return {channel(offset), channel(offset + 2)};
}

} // namespace acemd
