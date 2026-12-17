#include "audio.h"

#include <algorithm>
#include <cmath>
#include <complex>
#include <iostream>
#include <numbers>
#include <stdexcept>

namespace {

using namespace acemd;

void require(bool result, const char* error)
{
    if (!result)
        throw std::runtime_error(error);
}

void response(double capacitance, double expectedB, double expectedA)
{
    constexpr double r = 10'000;
    const double cutoff = 1 / (2 * std::numbers::pi * r * capacitance);
    for (const double rate : {44'100, 48'000, 96'000, 192'000}) {
        const auto filter = LowPass1::fromRc(rate, r, capacitance);
        if (rate == 48'000)
            require(std::abs(filter.a - expectedA) < 1e-10 && std::abs(filter.b - expectedB) < 1e-10,
                "48 kHz coefficients differ from the reference");
        const auto gain = [&](double frequency) {
            const auto z = std::polar(1.0, -2 * std::numbers::pi * frequency / rate);
            return std::abs(filter.b * (1.0 + z) / (1.0 + filter.a * z));
        };
        require(std::abs(filter.a) < 1 && std::abs(gain(0) - 1) < 1e-10
            && std::abs(gain(cutoff) - std::sqrt(0.5)) < 1e-10 && gain(rate / 2) < 1e-10,
            "Incorrect low-pass response");
        double history = 0;
        double area = filter.process(1, history);
        for (int i = 0; i < 4096; ++i)
            area += filter.process(0, history);
        require(std::abs(area - 1) < 1e-10, "Impulse response did not settle with unity gain");
    }
}

void routing()
{
    constexpr unsigned ntsc = 53'693'175;
    constexpr unsigned end = 634'891;
    Audio bypass, early, late, split;
    for (auto* audio : {&bypass, &early, &late, &split})
        audio->reset(ntsc);
    early.setAnalogSettings({AnalogProfile::md1Early});
    for (auto* audio : {&late, &split})
        audio->setAnalogSettings({AnalogProfile::md1Late});
    for (auto* audio : {&bypass, &early, &late, &split}) {
        audio->setCdLevel({16000, -16000}, {-1234, 2345}, 10);
        audio->setCdLevel({0, 0}, {4321, -7654}, 32183);
        audio->advanceTo(45'000);
    }
    require(!std::ranges::equal(early.frames(), bypass.frames())
        && !std::ranges::equal(late.frames(), bypass.frames()), "CD return missed the headphone filter");
    require(std::ranges::equal(split.frames(), late.frames()), "Identical CD returns yielded different output");
    for (auto* audio : {&bypass, &early, &late, &split}) {
        audio->clearFrames();
        audio->setCdLevel({}, {}, 45'000);
        audio->writePsg(0x84, 45'000);
        audio->writePsg(0x04, 45'000);
        audio->writePsg(0x90, 45'000);
    }
    split.advanceTo(125'567);
    for (auto* audio : {&bypass, &early, &late, &split})
        audio->advanceTo(end);
    require(!std::ranges::equal(bypass.frames(), late.frames())
        && !std::ranges::equal(early.frames(), late.frames()), "PSG ignored the selected pole");
    require(std::ranges::equal(split.frames(), late.frames()), "Filter depends on the host block size");

    for (auto* audio : {&bypass, &late}) {
        audio->reset(ntsc);
        audio->writeFm(2, 0xb6, 0);
        audio->writeFm(3, 0x80, 0); // Channel 6 left.
        audio->writeFm(0, 0x2a, 0);
        audio->writeFm(1, 0xff, 0);
        audio->writeFm(0, 0x2b, 0);
        audio->writeFm(1, 0x80, 0);
        audio->advanceTo(45'000);
    }
    const auto direct = bypass.frames().front();
    const auto filtered = late.frames().front();
    require(direct.left > filtered.left && filtered.left > 0 && !direct.right && !filtered.right,
        "YM2612 DAC mode did not pass through exactly the left MD output path");
}

void switching()
{
    AnalogAudio circuit(Audio::sampleRate);
    circuit.select({AnalogProfile::md1Late}, false);
    require(std::abs(circuit.process({1, 0})[0] - 1) < 0.005, "Profile switch is abrupt");
    for (int i = 0; i < 300; ++i) {
        const auto output = circuit.process({1, 0});
        require(output[1] == 0, "Analog filter history leaked to the other channel");
    }
    circuit.select({}, false);
    for (int i = 0; i < 240; ++i)
        circuit.process({1, 0});
    require(circuit.bypassed(), "Switching to compatibility mode did not finish");
}

void cdSendResponse()
{
    constexpr auto cable = AnalogOutput::cdRcaCable;
    constexpr std::array frequencies{1000.0, 4000.0, 8000.0, 12000.0, 16000.0, 19118.0, 20000.0};
    constexpr std::array expectedDb{0.2168, 2.4008, 5.0656, 6.4174, 6.9489, 7.0437, 7.0375};
    for (unsigned rate : {44'100, 48'000}) {
        for (auto cd : {AnalogProfile::mcd1Pcm, AnalogProfile::mcd2Sources}) {
            AnalogAudio mdOutput(rate), cableOutput(rate);
            mdOutput.select({.cd = cd}, true);
            cableOutput.select({.cd = cd, .output = cable}, true);
            const AnalogAudio::Stereo pcm{1, 0}, cdda{0, -1}, mix{1, -1};
            constexpr unsigned length = 1'024;
            std::array<AnalogAudio::Stereo, length> md{}, rca{};
            md.front() = mdOutput.process({}, {}, pcm, mix, cdda);
            rca.front() = cableOutput.process({}, {}, pcm, mix, cdda);
            double dc = md.front()[0];
            for (unsigned i = 1; i < length; ++i) {
                md[i] = mdOutput.process({});
                rca[i] = cableOutput.process({});
                dc += md[i][0];
            }
            require(std::abs(dc - 1) < 1e-10, "CD send did not converge to unity DC gain");
            for (unsigned tone = 0; tone < frequencies.size(); ++tone) {
                const auto z = std::polar(1.0, -2 * std::numbers::pi * frequencies[tone] / rate);
                for (unsigned side = 0; side < 2; ++side) {
                    std::complex<double> fromMd{}, fromRca{}, phase{1};
                    for (unsigned i = 0; i < length; ++i) {
                        fromMd += md[i][side] * phase;
                        fromRca += rca[i][side] * phase;
                        phase *= z;
                    }
                    const auto measuredDb = 20 * std::log10(std::abs(fromMd / fromRca));
                    require(std::abs(measuredDb - expectedDb[tone]) < 0.15,
                        "CD send versus RCA does not match the nominal analog response");
                }
            }
        }
    }
}

void experimentalRouting()
{
    constexpr double rate = Audio::sampleRate;
    const auto md2Fm = LowPass2::fromSallenKey(rate, 10'000, 10'000, 5.6e-9, 1e-9);
    const auto cdPcm = LowPass2::fromSallenKey(rate, 4'700, 4'700, 2.2e-9, 8.2e-9);
    const auto md2Out = LowPass1::fromRc(rate, 7'500, 5.6e-9);
    const auto md1Out = LowPass1::fromRc(rate, 10'000, 5.6e-9);
    require(std::abs(md2Fm.b - 0.136949170910) < 1e-10 && std::abs(md2Fm.a2 - 0.508527758404) < 1e-10
        && std::abs(cdPcm.b - 0.093105843564) < 1e-10 && std::abs(cdPcm.a2 + 0.250514633122) < 1e-10,
        "Experimental LP2 coefficients differ from the reference");
    const auto checkResponse = [&](LowPass2 filter, double f0, double q) {
        const auto z = std::polar(1.0, -2 * std::numbers::pi * f0 / rate);
        const auto gain = std::abs(filter.b * (1.0 + z) * (1.0 + z) /
            (1.0 + filter.a1 * z + filter.a2 * z * z));
        require(std::abs(gain - q) < 1e-10, "Sallen-Key response at f0 is incorrect");
    };
    checkResponse(md2Fm, 6725.523865760, 1.183215956620);
    checkResponse(cdPcm, 7972.674014766, 0.258984885141);

    const auto impulse = [](AnalogSettings settings, double fm, double psg, double pcm, double cdda) {
        AnalogAudio circuit(rate);
        circuit.select(settings, true);
        const auto output = circuit.process({fm, 0}, {psg, 0}, {pcm, 0}, {pcm + cdda, 0}, {cdda, 0});
        require(output[1] == 0, "A dedicated path leaked into the silent stereo channel");
        return output[0];
    };
    const auto equal = [](double a, double b) { return std::abs(a - b) < 1e-12; };
    const auto md2 = AnalogProfile::md2Early;
    const auto mcd1 = AnalogProfile::mcd1Pcm;
    constexpr double cdSend = 1.813796170363143;
    require(equal(impulse({md2}, 1, 0, 0, 0), md2Fm.b * md2Out.b)
        && equal(impulse({md2}, 0, 1, 0, 0), md2Out.b)
        && equal(impulse({md2}, 0, 0, 1, 0), md2Out.b)
        && equal(impulse({md2}, 0, 0, 0, 1), md2Out.b), "Incorrect MD2 dedicated or common route");
    require(equal(impulse({.cd = mcd1}, 0, 0, 1, 0), cdSend * cdPcm.b)
        && equal(impulse({.cd = mcd1}, 1, 2, 1, 4), 3 + cdSend * (4 + cdPcm.b)),
        "Mega CD PCM stage filtered the other sources or mixed PCM twice");
    require(equal(impulse({AnalogProfile::md1Va4}, 1, 1, 1, 1), 4 * md1Out.b),
        "MD1 VA4 expansion sound missed the common headphone stage");

    constexpr double va3Mix = 0.178765027020368;
    const auto va3 = AnalogProfile::md2Va3;
    require(equal(impulse({va3}, 1, 0, 0, 0), 0.020509588287567)
        && equal(impulse({va3}, 0, 1, 0, 0), va3Mix)
        && equal(impulse({va3}, 0, 0, 1, 0), va3Mix)
        && equal(impulse({va3}, 0, 0, 0, 1), va3Mix), "Incorrect VA3 FM or common mix route");

    const auto mcd2 = AnalogProfile::mcd2Sources;
    constexpr double cdDa = 0.999778417900206;
    require(equal(impulse({.cd = mcd2}, 1, 2, 0, 0), 3)
        && equal(impulse({.cd = mcd2}, 0, 0, 1, 0), cdSend * cdPcm.b)
        && equal(impulse({.cd = mcd2}, 0, 0, 0, 1), cdSend * cdDa)
        && equal(impulse({.cd = mcd2}, 0, 0, 1, -1), cdSend * (cdPcm.b - cdDa)),
        "Mega CD 2 source filters were applied after mixing or routed incorrectly");

    AnalogAudio cdBoard(rate);
    cdBoard.select({.cd = mcd2}, true);
    AnalogAudio::Stereo settled{};
    for (int i = 0; i < 48'000; ++i)
        settled = cdBoard.process({}, {}, {1, 0}, {1, 1}, {0, 1});
    require(equal(settled[0], 1) && std::abs(settled[1]) < 1e-8,
        "Mega CD 2 AC coupling did not reject CD-DA DC independently of PCM");

    const auto va3Expansion = LowPass1::fromRc(rate, 4'100, 3.3e-9);
    const auto md1 = AnalogProfile::md1Va4;
    const auto rca = AnalogOutput::cdRca;
    const auto cable = AnalogOutput::cdRcaCable;
    const auto cdReturn = cdSend * (3 * cdPcm.b + 4 * cdDa);
    require(equal(impulse({md1, mcd2}, 1, 2, 3, 4), (3 + cdReturn) * md1Out.b)
        && equal(impulse({va3, mcd2}, 0, 0, 3, 4), cdReturn * va3Mix),
        "The MD output must filter the return after the individual CD stages");
    require(equal(impulse({md1, mcd2, rca}, 1, 2, 3, 4), (3 + cdReturn) * md1Out.b)
        && equal(impulse({md1, mcd2, cable}, 1, 2, 3, 4), 3 * md1Out.b + 3 * cdPcm.b + 4 * cdDa),
        "MD1 must use its stereo output or send only MD audio over the mixing cable");
    require(equal(impulse({md2, mcd1, rca}, 1, 2, 3, 4), (md2Fm.b + 2 + cdSend * (3 * cdPcm.b + 4)) * md2Out.b)
        && equal(impulse({va3, mcd2, rca}, 0, 2, 3, 4), 2 * va3Expansion.b + 3 * cdPcm.b + 4 * cdDa)
        && equal(impulse({va3, mcd2, cable}, 0, 2, 3, 4), (2 + cdReturn) * va3Mix),
        "MD2 expansion and stereo outputs must use their own paths");
    require(equal(impulse({md1, AnalogProfile::legacy, cable}, 1, 2, 3, 4), 3 * md1Out.b + 7)
        && equal(impulse({va3, AnalogProfile::legacy, rca}, 0, 2, 3, 4), 2 * va3Expansion.b + 7)
        && equal(impulse({AnalogProfile::legacy, mcd2, cable}, 1, 2, 3, 4), 3 + 3 * cdPcm.b + 4 * cdDa),
        "The unfiltered device must pass through the signal with unity gain");

    const AnalogSettings settings{va3, mcd2, rca};
    require(decodeAnalogSettings(encodeAnalogSettings(settings)) == settings
        && decodeAnalogSettings(analogProfileId(mcd1)) == AnalogSettings{.cd = mcd1}
        && decodeAnalogSettings(analogProfileId(va3)) == AnalogSettings{.md = va3},
        "Independent settings did not round trip or import a previous selection");
}

void outputAvailability()
{
    using Profile = AnalogProfile;
    using Output = AnalogOutput;
    constexpr std::array<bool, 3> mdOnly{true, false, false};
    constexpr std::array<bool, 3> expansion{true, true, false};
    constexpr std::array<bool, 3> cable{true, false, true};
    constexpr std::array<bool, 3> all{true, true, true};
    for (auto cd : {Profile::mcd1Pcm, Profile::mcd2Sources, Profile::legacy}) {
        for (auto md : {Profile::md1Early, Profile::md1Late, Profile::md1Va4})
            require(availableAnalogOutputs({md, cd}) == cable, "MD1 output candidates");
    }
    for (auto md : {Profile::md2Early, Profile::md2Va3}) {
        require(availableAnalogOutputs({md, Profile::mcd1Pcm}) == mdOnly, "MD2 / Mega CD 1 output candidates");
        require(availableAnalogOutputs({md, Profile::mcd2Sources}) == expansion
            && availableAnalogOutputs({md, Profile::legacy}) == expansion, "MD2 expansion output candidates");
    }
    require(availableAnalogOutputs({Profile::legacy, Profile::mcd1Pcm}) == cable
        && availableAnalogOutputs({Profile::legacy, Profile::mcd2Sources}) == all
        && availableAnalogOutputs({}) == all, "Unfiltered output candidates");
    const AnalogSettings unfiltered{.output = Output::cdRcaCable};
    require(decodeAnalogSettings(encodeAnalogSettings(unfiltered)) == unfiltered
        && decodeAnalogSettings("md_filter_off|mcd_filter_off|cd-rca-cable") == unfiltered,
        "Filter off did not round trip or import the previous profile IDs");
    require(decodeAnalogSettings("md2_va3_stereo_experimental|mcd1_pcm_experimental|cd-rca").output == Output::md,
        "Previously saved unavailable output was retained");
    require(resolveAnalogOutput({Profile::md1Late, Profile::mcd2Sources, Output::cdRcaCable}) == Output::cdRcaCable
        && resolveAnalogOutput({Profile::md2Va3, Profile::mcd2Sources, Output::cdRca}) == Output::cdRca,
        "Valid outputs must survive a profile change");
}

} // namespace

int main()
{
    try {
        response(4.7e-9, 0.183895198867, -0.632209602265);
        response(5.6e-9, 0.158381906218, -0.683236187564);
        routing();
        switching();
        cdSendResponse();
        experimentalRouting();
        outputAvailability();
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
