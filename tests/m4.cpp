#include "machine.h"

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <iostream>
#include <stdexcept>
#include <vector>

namespace {

constexpr std::uint32_t ntsc = 53'693'175;
constexpr std::uint32_t pal = 53'203'424;

void require(bool condition, const char* message)
{
    if (!condition)
        throw std::runtime_error(message);
}

void fm(acemd::Audio& audio, unsigned address, unsigned value, std::uint64_t tick = 0)
{
    const unsigned bank = (address & 0x100) ? 2 : 0;
    audio.writeFm(bank, static_cast<std::uint8_t>(address), tick);
    audio.writeFm(bank + 1, static_cast<std::uint8_t>(value), tick);
}

void timerTest()
{
    acemd::Audio audio;
    audio.reset(ntsc);
    fm(audio, 0x24, 0xff);
    fm(audio, 0x25, 3);
    fm(audio, 0x26, 0xff);
    fm(audio, 0x27, 0x0f);
    require(audio.readFm(0, 0) == 0x80, "YM2612 status must assert BUSY");
    require((audio.readFm(0, 1007) & 3) == 0, "Timer A expired early");
    require(audio.readFm(0, 1008) == 0x81, "Timer A did not expire on the input clock boundary");
    require(audio.readFm(0, 1343) == 0x81 && audio.readFm(0, 1344) == 1, "YM2612 BUSY duration");
    require((audio.readFm(0, 16127) & 3) == 1 && (audio.readFm(0, 16128) & 3) == 3, "Timer B period");
    fm(audio, 0x27, 0x30, 16129);
    require((audio.readFm(0, 50000) & 3) == 0, "Timer status reset and stop");
}

void sampleTest()
{
    acemd::Audio audio;
    audio.reset(ntsc);
    audio.advanceTo(ntsc);
    require(audio.frames().size() == 48000, "NTSC PCM rate");
    require(std::ranges::all_of(audio.frames(), [](auto p) { return p.left == 0 && p.right == 0; }), "Reset silence");
    audio.reset(pal);
    audio.advanceTo(pal);
    require(audio.frames().size() == 48000, "PAL PCM rate");

    audio.reset(ntsc);
    fm(audio, 0x1b6, 0x80); // Channel 6 left.
    fm(audio, 0x2a, 0xff);
    fm(audio, 0x2b, 0x80);
    audio.advanceTo(30000);
    const auto positive = audio.frames().back();
    require(positive.left > 1000 && positive.right == 0, "DAC level or stereo panning");
    fm(audio, 0x2a, 0, 30000);
    audio.advanceTo(60000);
    require(audio.frames().back().left < -1000 && audio.frames().back().right == 0, "DAC negative step");
    audio.resetFm(60000);
    audio.advanceTo(90000);
    require(audio.frames().back() == acemd::PcmFrame{}, "FM reset retained DAC output");

    audio.reset(ntsc);
    for (const unsigned slot : {0u, 4u, 8u, 12u}) {
        fm(audio, 0x30 + slot, 1);
        fm(audio, 0x40 + slot, 0x10);
        fm(audio, 0x50 + slot, 0x1f);
        fm(audio, 0x80 + slot, 0x0f);
    }
    fm(audio, 0xb0, 7);
    fm(audio, 0xb4, 0xc0);
    fm(audio, 0xa4, 0x22);
    fm(audio, 0xa0, 0x69);
    fm(audio, 0x28, 0xf0);
    audio.advanceTo(ntsc / 20);
    require(std::ranges::any_of(audio.frames(), [](auto p) { return p.left > 500 && p.left == p.right; })
        && std::ranges::any_of(audio.frames(), [](auto p) { return p.left < -500; }), "Key-on did not generate FM PCM");

    auto psgTone = [](acemd::Audio& chip) {
        chip.reset(ntsc);
        chip.writePsg(0x8e, 0);
        chip.writePsg(0x0f, 0); // Tone period 254.
        chip.writePsg(0x90, 0);
    };
    acemd::Audio split;
    psgTone(audio);
    psgTone(split);
    for (std::uint64_t tick = 123; tick < 1000000; tick += 1789)
        split.advanceTo(tick);
    split.advanceTo(1000000);
    audio.advanceTo(1000000);
    require(std::ranges::equal(audio.frames(), split.frames()), "PCM changed with run partitioning");
    require(std::ranges::any_of(audio.frames(), [](auto p) { return p.left > 500 && p.left == p.right; })
        && std::ranges::any_of(audio.frames(), [](auto p) { return p.left < -500; }), "PSG tone did not oscillate");
}

std::vector<std::uint8_t> syntheticRom()
{
    std::vector<std::uint8_t> rom(0x1600);
    rom[1] = 0xff; rom[2] = 0xff; rom[3] = 0xfc; // Initial stack at $fffffc.
    rom[6] = 2; // Entry at $0200.
    std::copy_n("SEGA MEGA DRIVE ", 16, rom.begin() + 0x100);
    rom[0x1f0] = 'U';
    unsigned pc = 0x200;
    auto word = [&](unsigned value) {
        rom[pc++] = static_cast<std::uint8_t>(value >> 8);
        rom[pc++] = static_cast<std::uint8_t>(value);
    };
    auto address = [&](unsigned value) { word(value >> 16); word(value); };
    auto write = [&](unsigned dest, unsigned value, bool byte = true) {
        word(byte ? 0x13fc : 0x33fc); // MOVE immediate to absolute long.
        word(value);
        address(dest);
    };
    write(0xc00010, 0x008e, false);
    write(0xc00013, 0x0f);
    write(0xc00015, 0x92);
    write(0xa11100, 0x0100, false);
    auto upload = [&](unsigned dest, std::initializer_list<unsigned> bytes) {
        for (const auto byte : bytes)
            write(0xa00000 + dest++, byte);
    };
    upload(0, {0xc3, 0x00, 0x01}); // JP $0100.
    upload(0x38, {0xf5, 0x3e, 0x56, 0x32, 0x13, 0x80, 0xf1, 0xfb, 0xed, 0x4d}); // IM1 handler.
    upload(0x100, {0x31, 0xf0, 0x1f, 0xed, 0x56, 0xfb}); // LD SP,$1ff0; IM 1; EI.
    unsigned zpc = 0x106;
    auto zwrite = [&](unsigned dest, unsigned value) {
        upload(zpc, {0x3e, value, 0x32, dest & 0xff, dest >> 8});
        zpc += 5;
    };
    auto zfm = [&](unsigned reg, unsigned value) {
        const unsigned port = (reg & 0x100) ? 0x4002 : 0x4000;
        zwrite(port, reg & 0xff);
        zwrite(port + 1, value);
    };
    zfm(0x24, 0xff); zfm(0x25, 3); zfm(0x26, 0xff); zfm(0x27, 0x0f);
    upload(zpc, {0x3a, 0x00, 0x40, 0xe6, 3, 0xfe, 3, 0x20, 0xf7}); // Wait for both timer flags.
    zpc += 9;
    zwrite(0x8012, 3);
    zwrite(0x7f11, 0x9f); // Silence the tone set by the 68000.
    zwrite(0x7f13, 0xae); zwrite(0x7f15, 0x0f); zwrite(0x7f17, 0xb5); // Tone on PSG channel 2.
    zfm(0x1b6, 0x80); zfm(0x2b, 0x80);
    const auto loop = zpc;
    for (const auto level : {0xf0, 0x10}) {
        zfm(0x2a, level);
        upload(zpc, {0x06, 0xff, 0x10, 0xfe}); // LD B,$ff; DJNZ to self.
        zpc += 4;
    }
    upload(zpc, {0xc3, loop & 0xff, loop >> 8});
    for (unsigned bit = 0; bit < 9; ++bit)
        write(0xa06000, (0x1fe >> bit) & 1); // Z80 $8000 window points to $ff0000.

    write(0xa11200, 1);
    write(0xa04000, 0x2b);
    write(0xa04001, 0);
    word(0x13f9); // MOVE.B absolute long to absolute long.
    address(0xa04000);
    address(0xff0001);
    write(0xa11100, 0, false);
    write(0xff0000, 0xa4);
    word(0x4e72); word(0x2700);
    return rom;
}

void machineTest()
{
    acemd::Machine one(acemd::Cartridge::fromBytes(syntheticRom()));
    acemd::Machine split(acemd::Cartridge::fromBytes(syntheticRom()));
    one.runUntil(900000);
    for (std::uint64_t tick = 13; tick < 900000; tick += 4321)
        split.runUntil(tick);
    split.runUntil(900000);
    const auto ram = one.workRam();
    require(one.diagnostics().mainStatus == acemd::CpuStatus::stopped && !one.diagnostics().soundFault
        && ram[0] == 0xa4, "M4 synthetic ROM did not boot");
    require(ram[1] == 0x80, "68000 did not read BUSY over the Z80 window");
    require(ram[0x12] == 3, "Z80 did not observe both YM2612 timers");
    require(ram[0x13] == 0x56, "Z80 did not service VBlank IRQ");
    const auto frames = one.audioFrames();
    require(frames.size() == 804 && std::ranges::equal(frames, split.audioFrames()), "Machine PCM rate or determinism");
    require(std::ranges::any_of(frames.first(15), [](auto p) { return p.left == p.right && p.right > 500; }),
        "68000 PSG writes were not audible");
    const auto final = frames.last(400);
    require(std::ranges::any_of(final, [](auto p) { return p.right > 300 && p.left - p.right > 3000; })
        && std::ranges::any_of(final, [](auto p) { return p.right < -300 && p.left - p.right < -3000; }),
        "Z80 did not generate mixed DAC and PSG PCM");
}
}

#ifdef _WIN32
int wmain(int argc, wchar_t** argv)
#else
int main(int argc, char** argv)
#endif
{
    try {
        const auto mode = argc > 1 ? std::filesystem::path(argv[1]) : std::filesystem::path{};
        if (mode == "audio") {
            timerTest();
            sampleTest();
        } else if (mode == "machine") {
            machineTest();
        } else if (mode == "--write-rom" && argc == 3) {
            const auto rom = syntheticRom();
            std::ofstream output(argv[2], std::ios::binary);
            output.write(reinterpret_cast<const char*>(rom.data()), rom.size());
            output.close();
            require(static_cast<bool>(output), "Could not save the M4 synthetic ROM");
        } else {
            return 2;
        }
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
