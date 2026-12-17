#pragma once

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace acemd {

enum class AnalogProfile : std::uint8_t {
    legacy, md1Early, md1Late, md1Va4, md2Early, mcd1Pcm, md2Va3, mcd2Sources
};
enum class AnalogOutput : std::uint8_t { md, cdRca, cdRcaCable };
struct AnalogSettings {
    AnalogProfile md{}, cd{};
    AnalogOutput output{};
    bool operator==(const AnalogSettings&) const = default;
};

constexpr bool isCdProfile(AnalogProfile profile) noexcept
{
    return profile == AnalogProfile::mcd1Pcm || profile == AnalogProfile::mcd2Sources;
}
std::array<bool, 3> availableAnalogOutputs(AnalogSettings settings) noexcept;
AnalogOutput resolveAnalogOutput(AnalogSettings settings) noexcept;
std::string_view analogProfileId(AnalogProfile profile) noexcept;
std::optional<AnalogProfile> findAnalogProfile(std::string_view id) noexcept;
std::optional<AnalogOutput> findAnalogOutput(std::string_view id) noexcept;
std::string encodeAnalogSettings(AnalogSettings settings);
AnalogSettings decodeAnalogSettings(std::string_view value) noexcept;

struct LowPass1 {
    double b, a;
    static LowPass1 fromRc(double sampleRate, double resistance, double capacitance);
    double process(double input, double& history) const noexcept;
};

struct LowPass2 {
    double b, a1, a2;
    static LowPass2 fromSallenKey(double sampleRate, double r1, double r2, double cf, double cg);
    double process(double input, double& first, double& second) const noexcept;
};

class AnalogAudio {
public:
    using Stereo = std::array<double, 2>;
    explicit AnalogAudio(unsigned sampleRate);
    void select(AnalogSettings settings, bool immediate) noexcept;
    void reset() noexcept;
    bool bypassed() const noexcept
    {
        return !remaining_ && selected_.md == AnalogProfile::legacy && selected_.cd == AnalogProfile::legacy;
    }
    Stereo process(Stereo fm, Stereo psg = {}, Stereo pcm = {}, Stereo cd = {}, Stereo cdda = {}) noexcept;

private:
    friend class StateCodec;

    struct CdSendCompensation {
        explicit CdSendCompensation(double sampleRate);
        double process(double input, double& first, double& second) const noexcept;
        double b0, b1, b2, a1, a2;
    };

    using Weights = std::array<double, static_cast<unsigned>(AnalogProfile::mcd2Sources)>;
    Weights targetWeights() const noexcept;
    std::array<LowPass1, 3> outputFilters_;
    LowPass2 md2Fm_, mcdPcm_;
    LowPass2 va3Fm_;
    LowPass1 va3Mix_, va3Expansion_, mcd2CddaDc_;
    CdSendCompensation cdSend_;
    const unsigned fadeSamples_;
    AnalogSettings selected_{};
    std::array<Stereo, 8> history_{};
    std::array<Stereo, 4> secondOrderHistory_{};
    std::array<Stereo, 2> cdSendHistory_{};
    Weights weights_{};
    unsigned remaining_{};
};

} // namespace acemd
