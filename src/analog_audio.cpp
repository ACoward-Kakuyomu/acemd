#include "analog_audio.h"

#include <algorithm>
#include <cmath>
#include <numbers>
#include <stdexcept>

namespace acemd {
namespace {

struct Profile {
    std::string_view id;
    double resistance, capacitance;
};

// Normalized MD1 headphone approximations, see the technical notes §3.
// Early VA0–VA2 family: S01/R01–R06, individual board routing unverified.
// Late VA3–VA6 family: S01/R01/R04, main pole only.
constexpr std::array profiles{
    Profile{"legacy", 0, 0},
    Profile{"md1_early_headphone_approx", 10'000, 4.7e-9},
    Profile{"md1_late_headphone_approx", 10'000, 5.6e-9},
    Profile{"md1_va4_headphone_experimental", 0, 0}, // Shares the late headphone pole.
    Profile{"md2_early_stereo_experimental", 7'500, 5.6e-9},
    Profile{"mcd1_pcm_experimental", 0, 0},
    Profile{"md2_va3_stereo_experimental", 0, 0},
    Profile{"mcd2_sources_experimental", 0, 0}
};
constexpr std::array<std::string_view, 3> outputs{"md", "cd-rca", "cd-rca-cable"};

double prewarp(double rate, double frequency)
{
    if (!std::isfinite(rate) || !(frequency > 0 && frequency < rate / 2))
        throw std::invalid_argument("Invalid analog low-pass frequency");
    return std::tan(std::numbers::pi * frequency / rate);
}

} // namespace

std::array<bool, 3> availableAnalogOutputs(AnalogSettings settings) noexcept
{
    const bool md1 = settings.md == AnalogProfile::md1Early || settings.md == AnalogProfile::md1Late
        || settings.md == AnalogProfile::md1Va4;
    const bool md2 = settings.md == AnalogProfile::md2Early || settings.md == AnalogProfile::md2Va3;
    return {true, !md1 && settings.cd != AnalogProfile::mcd1Pcm, !md2};
}

AnalogOutput resolveAnalogOutput(AnalogSettings settings) noexcept
{
    return availableAnalogOutputs(settings)[static_cast<unsigned>(settings.output)] ? settings.output : AnalogOutput::md;
}

std::string_view analogProfileId(AnalogProfile profile) noexcept
{
    return profiles[static_cast<unsigned>(profile)].id;
}

std::optional<AnalogProfile> findAnalogProfile(std::string_view id) noexcept
{
    for (unsigned i = 0; i < profiles.size(); ++i) {
        if (profiles[i].id == id)
            return static_cast<AnalogProfile>(i);
    }
    return std::nullopt;
}

std::optional<AnalogOutput> findAnalogOutput(std::string_view id) noexcept
{
    for (unsigned i = 0; i < outputs.size(); ++i) {
        if (outputs[i] == id)
            return static_cast<AnalogOutput>(i);
    }
    return std::nullopt;
}

std::string encodeAnalogSettings(AnalogSettings settings)
{
    std::string encoded{analogProfileId(settings.md)};
    encoded += '|';
    encoded += analogProfileId(settings.cd);
    encoded += '|';
    encoded += outputs[static_cast<unsigned>(settings.output)];
    return encoded;
}

AnalogSettings decodeAnalogSettings(std::string_view value) noexcept
{
    AnalogSettings settings;
    const auto first = value.find('|');
    if (first == value.npos) {
        const auto profile = findAnalogProfile(value).value_or(AnalogProfile::legacy);
        (isCdProfile(profile) ? settings.cd : settings.md) = profile;
        return settings;
    }
    const auto second = value.find('|', first + 1);
    if (second == value.npos)
        return settings;
    const auto md = findAnalogProfile(value.substr(0, first)).value_or(AnalogProfile::legacy);
    const auto cd = findAnalogProfile(value.substr(first + 1, second - first - 1)).value_or(AnalogProfile::legacy);
    if (!isCdProfile(md))
        settings.md = md;
    if (isCdProfile(cd))
        settings.cd = cd;
    settings.output = findAnalogOutput(value.substr(second + 1)).value_or(AnalogOutput::md);
    settings.output = resolveAnalogOutput(settings);
    return settings;
}

LowPass1 LowPass1::fromRc(double sampleRate, double resistance, double capacitance)
{
    constexpr auto pi = std::numbers::pi;
    const auto cutoff = 1.0 / (2 * pi * resistance * capacitance);
    if (resistance <= 0 || capacitance <= 0)
        throw std::invalid_argument("Invalid analog low-pass parameters");
    const auto k = prewarp(sampleRate, cutoff);
    return {k / (1 + k), (k - 1) / (1 + k)};
}

double LowPass1::process(double input, double& history) const noexcept
{
    const double output = b * input + history;
    history = b * input - a * output;
    return output;
}

LowPass2 LowPass2::fromSallenKey(double sampleRate, double r1, double r2, double cf, double cg)
{
    if (r1 <= 0 || r2 <= 0 || cf <= 0 || cg <= 0)
        throw std::invalid_argument("Invalid analog Sallen-Key components");
    const auto tau = std::sqrt(r1 * r2 * cf * cg);
    const auto q = tau / (cg * (r1 + r2));
    const auto k = prewarp(sampleRate, 1 / (2 * std::numbers::pi * tau));
    const auto norm = 1 / (1 + k / q + k * k);
    return {k * k * norm, 2 * (k * k - 1) * norm, (1 - k / q + k * k) * norm};
}

double LowPass2::process(double input, double& first, double& second) const noexcept
{
    const double output = b * input + first;
    first = 2 * b * input - a1 * output + second;
    second = b * input - a2 * output;
    return output;
}

AnalogAudio::CdSendCompensation::CdSendCompensation(double sampleRate)
{
    // IC5A/B on Mega CD and IC204A/B on Mega CD 2 share this circuit.
    // See docs/hardware/analog_audio_routing.md for the transfer function.
    constexpr double r = 4'700, g = 2'200, ci = 8.2e-9, cf = 1.2e-9;
    constexpr double parallel = r * g / (r + g);
    const auto matched = [sampleRate](double tau) { return std::exp(-1 / (sampleRate * tau)); };
    const double zero1 = matched(r * ci);
    const double zero2 = matched(parallel * cf);
    const double pole1 = matched(parallel * ci);

    // The raw matched-z fit overstates the upper treble. Match the magnitude at
    // 20 kHz (or below Nyquist at lower rates) by adjusting the upper pole.
    const double anchor = std::min(20'000.0, sampleRate * 0.46);
    const double omega = 2 * std::numbers::pi * anchor;
    const double sine = std::sin(std::numbers::pi * anchor / sampleRate);
    const double sineSquared = sine * sine;
    const auto analogMagnitude = [omega](double tau) { return std::hypot(1.0, omega * tau); };
    const auto digitalMagnitudeSquared = [sineSquared](double root) {
        const double dc = 1 - root;
        return 1 + 4 * root * sineSquared / (dc * dc);
    };
    const double target = analogMagnitude(r * ci) * analogMagnitude(parallel * cf)
        / (analogMagnitude(parallel * ci) * analogMagnitude(r * cf));
    const double upperMagnitudeSquared = digitalMagnitudeSquared(zero1) * digitalMagnitudeSquared(zero2)
        / (digitalMagnitudeSquared(pole1) * target * target);
    const double factor = (upperMagnitudeSquared - 1) / sineSquared;
    const double root = 1 + std::sqrt(1 + factor);
    const double pole2 = factor / (root * root);

    b0 = (1 - pole1) * (1 - pole2) / ((1 - zero1) * (1 - zero2));
    b1 = -b0 * (zero1 + zero2);
    b2 = b0 * zero1 * zero2;
    a1 = -(pole1 + pole2);
    a2 = pole1 * pole2;
}

double AnalogAudio::CdSendCompensation::process(double input, double& first, double& second) const noexcept
{
    const double output = b0 * input + first;
    first = b1 * input - a1 * output + second;
    second = b2 * input - a2 * output;
    return output;
}

AnalogAudio::AnalogAudio(unsigned sampleRate)
    : outputFilters_{LowPass1::fromRc(sampleRate, profiles[1].resistance, profiles[1].capacitance),
        LowPass1::fromRc(sampleRate, profiles[2].resistance, profiles[2].capacitance),
        LowPass1::fromRc(sampleRate, profiles[4].resistance, profiles[4].capacitance)},
      md2Fm_(LowPass2::fromSallenKey(sampleRate, 10'000, 10'000, 5.6e-9, 1e-9)),
      mcdPcm_(LowPass2::fromSallenKey(sampleRate, 4'700, 4'700, 2.2e-9, 8.2e-9)),
      // Nominal board values and routing are documented in docs/hardware/analog_audio_p2.md.
      va3Fm_(LowPass2::fromSallenKey(sampleRate, 10'000, 10'000, 5.6e-9, 1.2e-9)),
      va3Mix_(LowPass1::fromRc(sampleRate, 27'000, 1.8e-9)),
      va3Expansion_(LowPass1::fromRc(sampleRate, 4'100, 3.3e-9)),
      mcd2CddaDc_(LowPass1::fromRc(sampleRate, 4'700, 10e-6)),
      cdSend_(sampleRate),
      fadeSamples_(sampleRate / 200) // 5 ms, only for a host-initiated profile change.
{}

AnalogAudio::Weights AnalogAudio::targetWeights() const noexcept
{
    Weights weights{};
    for (const auto profile : {selected_.md, selected_.cd}) {
        if (profile != AnalogProfile::legacy)
            weights[static_cast<unsigned>(profile) - 1] = 1;
    }
    return weights;
}

void AnalogAudio::reset() noexcept
{
    history_ = {};
    secondOrderHistory_ = {};
    cdSendHistory_ = {};
    remaining_ = 0;
    weights_ = targetWeights();
}

void AnalogAudio::select(AnalogSettings settings, bool immediate) noexcept
{
    settings.output = resolveAnalogOutput(settings);
    if (selected_ == settings)
        return;
    const bool outputChanged = selected_.output != settings.output;
    selected_ = settings;
    if (immediate || outputChanged)
        reset();
    else
        remaining_ = fadeSamples_;
}

AnalogAudio::Stereo AnalogAudio::process(Stereo fm, Stereo psg, Stereo pcm, Stereo cd, Stereo cdda) noexcept
{
    if (remaining_) {
        const auto target = targetWeights();
        for (unsigned i = 0; i < weights_.size(); ++i)
            weights_[i] += (target[i] - weights_[i]) / remaining_;
        --remaining_;
    }
    Stereo output;
    const bool mdOutput = selected_.output == AnalogOutput::md;
    const bool expansionOut = selected_.output == AnalogOutput::cdRca;
    const double cdProfileWeight = weights_[4] + weights_[6];
    for (unsigned side = 0; side < output.size(); ++side) {
        const auto md = fm[side] + psg[side];
        const double mcdPcm = mcdPcm_.process(pcm[side], secondOrderHistory_[1][side], secondOrderHistory_[2][side]);
        // The CD-DA coupling capacitor removes the low-pass complement. Both CD boards share the PCM response.
        const double cddaDc = mcd2CddaDc_.process(cdda[side], history_[7][side]);
        const double cdMix = cd[side] + (mcdPcm - pcm[side]) * weights_[4]
            + (mcdPcm + (cdda[side] - cddaDc) - cd[side]) * weights_[6];
        const double md2 = md2Fm_.process(fm[side], history_[3][side], secondOrderHistory_[0][side]) + psg[side];
        const double va3 = va3Fm_.process(fm[side], history_[5][side], secondOrderHistory_[3][side]) + psg[side];
        const double md1LateWeight = weights_[1] + weights_[2];
        if (expansionOut) {
            const double va3Out = va3Expansion_.process(va3, history_[2][side]);
            output[side] = md + cdMix + (md2 - md) * weights_[3] + (va3Out - md) * weights_[5];
        } else {
            double cdReturn = 0;
            if (mdOutput) {
                const double compensated = cdSend_.process(cdMix, cdSendHistory_[0][side], cdSendHistory_[1][side]);
                cdReturn = cdMix + (compensated - cdMix) * cdProfileWeight;
            }
            const double dry = md + cdReturn;
            const double early = outputFilters_[0].process(dry, history_[0][side]);
            const double late = outputFilters_[1].process(dry, history_[1][side]);
            const double md2Out = outputFilters_[2].process(md2 + cdReturn, history_[4][side]);
            const double va3Out = va3Mix_.process(va3 + cdReturn, history_[6][side]);
            output[side] = dry + (early - dry) * weights_[0] + (late - dry) * md1LateWeight
                + (md2Out - dry) * weights_[3] + (va3Out - dry) * weights_[5];
            if (!mdOutput)
                output[side] += cdMix;
        }
    }
    if (bypassed())
        reset();
    return output;
}

} // namespace acemd
