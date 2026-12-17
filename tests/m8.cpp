#include "cd_audio.h"
#include "machine.h"

#include <algorithm>
#include <iostream>
#include <stdexcept>

using namespace acemd;

void require(bool condition, const char* message)
{
    if (!condition)
        throw std::runtime_error(message);
}

struct Fixture {
    std::vector<std::uint8_t> bios;
    std::filesystem::path cue;
};

Fixture writeFixture(const std::filesystem::path& directory)
{
    std::filesystem::create_directories(directory);
    const auto cue = directory / "audio.cue";
    std::ofstream cueFile(cue);
    cueFile << "FILE audio.bin BINARY\nTRACK 01 MODE1/2352\nINDEX 01 00:00:00\n"
        "TRACK 02 AUDIO\nINDEX 01 00:00:01\n";
    cueFile.close();
    require(static_cast<bool>(cueFile), "Write audio fixture CUE");
    std::ofstream bin(directory / "audio.bin", std::ios::binary);
    CdSector sector{};
    sector[13] = 2;
    sector[15] = 1;
    sector[16] = 0xc0;
    sector[17] = 0x40;
    sector[18] = 0xff;
    bin.write(reinterpret_cast<const char*>(sector.data()), sector.size());
    for (unsigned frame = 0; frame < CdAudio::framesPerSector; ++frame) {
        const bool high = (frame / 84) % 2 == 0;
        sector[frame * 4] = sector[frame * 4 + 2] = 0;
        sector[frame * 4 + 1] = high ? 0x10 : 0xf0;
        sector[frame * 4 + 3] = high ? 0xf8 : 8;
    }
    for (unsigned i = 0; i < 24; ++i)
        bin.write(reinterpret_cast<const char*>(sector.data()), sector.size());
    bin.close();
    require(static_cast<bool>(bin), "Write audio fixture BIN");

    constexpr unsigned gate = 0xff8000, pcm = 0xff0000;
    std::vector<std::uint16_t> sub(0x80);
    sub[1] = 0x2000;
    sub[3] = 0x100;
    const auto move = [](auto& code, unsigned address, std::uint16_t value, bool byte = false) {
        code.insert(code.end(), {static_cast<std::uint16_t>(byte ? 0x13fc : 0x33fc), value,
            static_cast<std::uint16_t>(address >> 16), static_cast<std::uint16_t>(address)});
    };
    const auto reg = [&](unsigned index, std::uint16_t value) {
        move(sub, gate + 5, static_cast<std::uint16_t>(index), true);
        move(sub, gate + 7, value, true);
    };
    move(sub, pcm + 15, 1, true);
    move(sub, pcm + 0x2006, 0xab5d);
    move(sub, pcm + 0x2006, 0, true); // The even byte lane must be ignored.
    move(sub, gate + 0x36, 4);
    reg(10, 0x84);
    move(sub, gate + 0x42, 0x0300);
    move(sub, gate + 0x46, 2);
    move(sub, gate + 0x4a, 10);
    move(sub, gate + 5, 5, true);
    sub.insert(sub.end(), {0x0c39, 2, 0xff, 0x8007, 0x66ee}); // Wait for HEAD1 of sector 0.
    move(sub, gate + 4, 0x0400);
    reg(1, 2);
    reg(2, 2);
    reg(3, 0);
    reg(4, 0x34);
    reg(5, 9);
    reg(6, 0);
    sub.insert(sub.end(), {0x0839, 7, 0xff, 0x8004, 0x67f6});  // Wait for DMA completion.
    for (const auto [address, value] : std::array<std::pair<std::uint16_t, std::uint16_t>, 4>{
             {{0x2001, 0xc0}, {0x2003, 0x40}, {0x2005, 0xff}, {0x2007, 0x5d}}}) {
        sub.insert(sub.end(), {0x0c39, value, 0xff, address, 0x66fe});
    }
    move(sub, pcm + 15, 0xc0, true);
    move(sub, pcm + 1, 64, true);
    move(sub, pcm + 3, 1, true);
    move(sub, pcm + 13, 0x10, true);
    move(sub, pcm + 17, 0xfe, true);
    move(sub, gate + 0x34, 0x2000); // Fade CD-DA to half gain.
    move(sub, gate + 15, 0x8d, true);
    sub.insert(sub.end(), {0x4e72, 0x2700});

    std::vector<std::uint16_t> main(0x100);
    main[0] = 0xff;
    main[1] = 0xfffc;
    main[3] = 0x200;
    for (unsigned i = 0; i < sub.size(); ++i) {
        if (sub[i] != 0)
            move(main, 0x20000 + 2 * i, sub[i]);
    }
    move(main, 0xa12000, 1);
    main.insert(main.end(), {0x0c39, 0x8d, 0xa1, 0x200f, 0x66f6});
    move(main, 0xff0000, 0x8d, true);
    main.insert(main.end(), {0x4e72, 0x2700});
    std::vector<std::uint8_t> bios(CdBios::size);
    for (unsigned i = 0; i < main.size(); ++i) {
        bios[2 * i] = static_cast<std::uint8_t>(main[i] >> 8);
        bios[2 * i + 1] = static_cast<std::uint8_t>(main[i]);
    }
    std::ofstream file(directory / "audio-bios.bin", std::ios::binary);
    file.write(reinterpret_cast<const char*>(bios.data()), bios.size());
    file.close();
    require(static_cast<bool>(file), "Write audio fixture BIOS");
    return {std::move(bios), cue};
}

void testMachine(const Fixture& fixture)
{
    Machine whole(CdBios::fromBytes(fixture.bios), DiscImage::load(fixture.cue));
    Machine split(CdBios::fromBytes(fixture.bios), DiscImage::load(fixture.cue));
    const std::uint64_t ticks = whole.clockHz() / 2;
    whole.runUntil(ticks);
    for (unsigned i = 1; i <= 17; ++i)
        split.runUntil(ticks * i / 17);
    const auto samples = whole.audioFrames();
    require(samples.size() == ticks * Audio::sampleRate / whole.clockHz()
        && std::ranges::equal(samples, split.audioFrames()) && whole.diagnostics() == split.diagnostics(),
        "Chunked CD, PCM and MD clocks produce identical host frames");
    require(whole.diagnostics().cd->dmaBytes == 3 && whole.workRam().front() == 0x8d,
        "CDC transfers odd byte count into the selected PCM bank and honors byte lanes");
    require(samples.front() == PcmFrame{} && samples.back() == PcmFrame{128, 0}
        && std::ranges::find(samples, PcmFrame{2176, -1024}) != samples.end()
        && std::ranges::find(samples, PcmFrame{-1920, 1024}) != samples.end(),
        "PCM and faded signed CD-DA mix, with silence before play and CD-DA mute at lead-out");
    split.reset();
    split.runUntil(ticks);
    require(std::ranges::equal(samples, split.audioFrames()), "Reset clears CD audio scheduling and mixer state");
}

void testMdMix()
{
    Audio md;
    Audio mixed;
    for (auto* audio : {&md, &mixed}) {
        audio->reset(53'693'175);
        audio->writePsg(0x84, 0);
        audio->writePsg(0x04, 0);
        audio->writePsg(0x90, 0);
    }
    mixed.setCdLevel({128, 256}, {1024, -2048}, 0);
    md.advanceTo(15'000);
    mixed.advanceTo(15'000);
    require(std::ranges::any_of(md.frames(), [](auto frame) { return frame.left != 0; }), "Active PSG reference");
    require(std::ranges::equal(md.frames(), mixed.frames(), [](auto base, auto sum) {
        return sum.left == base.left + 1152 && sum.right == base.right - 1792;
    }), "CD sources add to Mega Drive audio at the same 48 kHz boundaries");
}

int main(int argc, char** argv)
{
    try {
        if (argc == 3 && std::string_view(argv[1]) == "--write-fixture") {
            writeFixture(argv[2]);
            return 0;
        }
        Rf5c164 pcm;
        pcm.write(7, 2);
        pcm.write(0x1000, 0xa0);
        pcm.write(0x1001, 0x20);
        pcm.write(0x1002, 0xff);
        pcm.write(7, 1);
        require(pcm.read(0x1000) == 0, "Wave RAM bank isolation");
        pcm.write(7, 2);
        require(pcm.read(0x1000) == 0xa0, "Wave RAM bank selection");
        pcm.write(7, 0xc0);
        pcm.write(0, 32);
        pcm.write(1, 0x31);
        pcm.write(3, 8);
        pcm.write(4, 1);
        pcm.write(5, 0x20);
        pcm.write(6, 0x20);
        pcm.write(8, 0xfe);
        require(pcm.sample() == PcmFrame{32, 96} && pcm.sample() == PcmFrame{-32, -96}, "PCM sign, envelope and stereo pan");
        require(pcm.sample() == PcmFrame{-32, -96} && pcm.read(0x10) == 1 && pcm.read(0x11) == 0x20,
            "PCM marker reloads loop address");
        pcm.write(7, 0xc1);
        pcm.write(0, 32);
        pcm.write(1, 0x20);
        pcm.write(6, 0x20);
        pcm.write(8, 0xfc);
        require(pcm.sample() == PcmFrame{-32, -32}, "PCM mixes two channels");
        pcm.write(8, 0xff);
        require(!pcm.playing() && pcm.sample() == PcmFrame{} && pcm.read(0x10) == 0, "Channel disable resets address");

        CdAudio cdda;
        CdSector sector{};
        for (unsigned i = 0; i < sector.size(); i += 4) {
            sector[i + 1] = 0x40;
            sector[i + 3] = 0xc0;
        }
        cdda.load(sector);
        require(cdda.sample() == PcmFrame{16384, -16384}, "CD-DA little endian signed stereo");
        cdda.setGain(0x200);
        for (unsigned i = 0; i < 512; ++i)
            cdda.sample();
        require(cdda.sample() == PcmFrame{8192, -8192}, "CD-DA fader approaches half gain at 1 step per frame");
        cdda.mute();
        require(!cdda.pending(), "Mute discards pending frames");
        testMdMix();
        testMachine(writeFixture("m8-local-test"));
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
