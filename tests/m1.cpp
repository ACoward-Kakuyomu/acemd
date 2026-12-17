#include "machine.h"

#include <algorithm>
#include <array>
#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <iostream>
#include <stdexcept>
#include <string_view>
#include <vector>

namespace {

void require(bool condition, const char* message)
{
    if (!condition)
        throw std::runtime_error(message);
}

template<class Callback>
void requireRejected(Callback callback)
{
    try {
        callback();
    } catch (const std::runtime_error&) {
        return;
    }
    throw std::runtime_error("invalid ROM was accepted");
}

struct Program {
    std::vector<std::uint8_t> rom = std::vector<std::uint8_t>(0x400, 0);
    std::size_t cursor = 0x200;

    explicit Program(char region = 'U')
    {
        rom[1] = 0xff;
        rom[2] = 0xff;
        rom[3] = 0xf0;
        rom[6] = 0x02;
        std::ranges::copy(std::string_view("SEGA GENESIS"), rom.begin() + 0x100);
        rom[0x1f0] = region;
    }

    void emit(std::initializer_list<std::uint16_t> words)
    {
        for (const auto word : words) {
            rom.at(cursor++) = static_cast<std::uint8_t>(word >> 8);
            rom.at(cursor++) = static_cast<std::uint8_t>(word);
        }
    }

    void storeByte(std::uint32_t address, std::uint8_t value)
    {
        emit({0x13fc, value, static_cast<std::uint16_t>(address >> 16), static_cast<std::uint16_t>(address)});
    }

    void copyByte(std::uint32_t source, std::uint32_t destination)
    {
        emit({0x13f9, static_cast<std::uint16_t>(source >> 16), static_cast<std::uint16_t>(source),
            static_cast<std::uint16_t>(destination >> 16), static_cast<std::uint16_t>(destination)});
    }

    void stop() { emit({0x4e72, 0x2700}); }
};

Program bootRom(std::uint8_t marker = 0x4d)
{
    Program program;
    program.emit({0x33fc, 0x1234, 0x00e0, 0x0008}); // MOVE.W to an early work RAM mirror.
    program.copyByte(0xff0008, 0xff0002);
    program.copyByte(0xff0009, 0xff0003);
    program.copyByte(0xa10001, 0xff0004);
    program.storeByte(0xff0000, marker);

    // Exercise BUSREQ word lanes, the Z80 RAM mirror and the serial bank register.
    program.emit({0x33fc, 0x0100, 0x00a1, 0x1100});
    program.copyByte(0xa11100, 0xff0005);
    program.emit({0x33fc, 0x3eff, 0x00a0, 0x0000}); // Only 0x3e goes to Z80 address 0.
    program.copyByte(0xa02000, 0xff0006);
    program.copyByte(0xa00001, 0xff0007);
    constexpr std::array<std::uint8_t, 7> soundCode{0x00, 0x3a, 0x00, 0x80, 0x32, 0x01, 0x80};
    for (std::size_t i = 0; i < soundCode.size(); ++i)
        program.storeByte(0xa00001 + static_cast<std::uint32_t>(i), soundCode[i]);
    program.storeByte(0xa00008, 0x76); // HALT.
    for (unsigned bit = 0; bit < 9; ++bit)
        program.storeByte(0xa06000, static_cast<std::uint8_t>((0x1fe >> bit) & 1));

    program.storeByte(0xa11200, 1);
    program.storeByte(0xa11101, 0); // Odd lane must leave the request asserted.
    program.copyByte(0xa11100, 0xff000a);
    program.storeByte(0xa11100, 0);
    program.copyByte(0xa11100, 0xff000b);
    program.storeByte(0xa00008, 0xff); // Blocked while Z80 owns the bus.
    program.stop();
    return program;
}

void testCartridge()
{
    using acemd::Cartridge;
    using acemd::Region;
    requireRejected([] { Cartridge::fromBytes(std::vector<std::uint8_t>(511)); });
    requireRejected([] { Cartridge::fromBytes(std::vector<std::uint8_t>(513)); });
    requireRejected([] { Cartridge::fromBytes(std::vector<std::uint8_t>(0x400002)); });
    auto valid = Program('E');
    require(Cartridge::fromBytes(valid.rom).region() == Region::europe, "Europe region");
    valid.rom[0x1f1] = 'U';
    require(Cartridge::fromBytes(valid.rom).region() == Region::northAmerica, "multi-region priority");
    std::ranges::copy(std::string_view("Europe"), valid.rom.begin() + 0x1f0);
    require(Cartridge::fromBytes(valid.rom).region() == Region::europe, "legacy spelled-out region");
    require(Cartridge::fromBytes(Program('J').rom).region() == Region::japan, "Japan region");
    require(Cartridge::fromBytes(Program('2').rom).region() == Region::japanPal, "numeric region");
    auto blank = Cartridge::fromBytes(std::vector<std::uint8_t>(512));
    require(blank.region() == Region::northAmerica && blank.read(512) == 0xff, "header fallback and ROM bounds");
}

void testBootAndTime()
{
    using acemd::Cartridge;
    using acemd::Machine;
    Machine whole(Cartridge::fromBytes(bootRom().rom));
    Machine split(Cartridge::fromBytes(bootRom().rom));
    Machine independent(Cartridge::fromBytes(bootRom(0x77).rom));
    require(whole.diagnostics().mainPc == 0x200, "68000 reset vector");

    whole.runUntil(30'001);
    for (std::uint64_t tick = 1; tick < 30'001; tick += 17)
        split.runUntil(tick);
    split.runUntil(30'001);
    const auto state = whole.diagnostics();
    require(state == split.diagnostics() && std::ranges::equal(whole.workRam(), split.workRam()),
        "tick partition changed the result");
    require(state.ticks == 30'001 && state.mainStatus == acemd::CpuStatus::stopped && !state.soundFault,
        "CPU diagnostics at end of ROM");
    const auto ram = whole.workRam();
    require(ram[0] == 0x4d && ram[1] == 0x4d && state.soundPc == 9,
        "Z80 did not copy the marker through the 68000 bank window");
    require(ram[2] == 0x12 && ram[3] == 0x34 && ram[4] == 0xa0, "68k RAM mirroring, byte lanes or version port");
    require((ram[5] & 1) == 0 && ram[6] == 0x3e && ram[7] == 0 && (ram[10] & 1) == 0 && (ram[11] & 1) == 1,
        "Z80 RAM or BUSREQ lanes");

    require(independent.diagnostics().ticks == 0 && independent.workRam()[0] == 0, "shared instance state");
    independent.runUntil(30'001);
    require(independent.workRam()[1] == 0x77 && whole.workRam()[1] == 0x4d, "shared CPU bus");
    split.reset();
    require(split.diagnostics().ticks == 0 && split.workRam()[0] == 0, "reset state");
    split.runUntil(30'001);
    require(state == split.diagnostics() && std::ranges::equal(ram, split.workRam()), "reboot is not deterministic");
}

void testFrameDeadline()
{
    for (const auto region : {'U', 'E'}) {
        Program program(region);
        program.stop();
        acemd::Machine machine(acemd::Cartridge::fromBytes(std::move(program.rom)));
        const auto first = machine.nextVideoFrameTick();
        require(first == 224 * acemd::Vdp::ticksPerLine + 1, "Incorrect first frame deadline");
        machine.runUntil(first - 1);
        require(machine.frame().number == 0 && machine.nextVideoFrameTick() == first, "Frame deadline moved before its scanline");
        machine.runUntil(first);
        require(machine.frame().number == 1, "Frame was not completed at the deadline");
        const auto second = machine.nextVideoFrameTick();
        require(second - first == (region == 'E' ? 313 : 262) * acemd::Vdp::ticksPerLine, "Incorrect regional frame interval");
        machine.runUntil(second);
        require(machine.frame().number == 2, "Next regional frame was not completed");
    }
}

void testStoppedMainAndClock()
{
    using acemd::Cartridge;
    using acemd::Machine;
    auto program = Program('E');
    program.storeByte(0xa11200, 1); // Let Z80 execute NOPs from cleared RAM.
    program.stop();
    Machine machine(Cartridge::fromBytes(std::move(program.rom)));
    require(machine.clockHz() == 53'203'424, "PAL clock selection");
    machine.runUntil(1000);
    const auto start = machine.diagnostics();
    machine.runUntil(1600);
    const auto finish = machine.diagnostics();
    require(start.mainStatus == acemd::CpuStatus::stopped && finish.mainPc == start.mainPc
        && finish.soundPc == start.soundPc + 10 && finish.ticks == 1600,
        "Z80 timing while the 68000 is stopped");
}

void testSoundBusHandoff()
{
    Program program;
    program.storeByte(0xa11200, 1);
    program.storeByte(0xa11100, 1);
    program.copyByte(0xa11100, 0xff000c);
    program.storeByte(0xa11200, 0);
    program.storeByte(0xa00000, 0x76);
    program.storeByte(0xa11200, 1);
    program.storeByte(0xa11100, 0);
    program.stop();
    acemd::Machine machine(acemd::Cartridge::fromBytes(std::move(program.rom)));
    machine.runUntil(1);
    require(machine.diagnostics().soundPc == 1, "same-tick Z80 release must follow the 68000");
    machine.runUntil(300);
    require(machine.diagnostics().soundPc == 3 && (machine.workRam()[12] & 1) == 0, "BUSREQ handoff");
    machine.runUntil(10'000);
    require(machine.diagnostics().mainStatus == acemd::CpuStatus::stopped
        && machine.diagnostics().soundPc == 1, "Z80 RESET or resumed instruction fetch");
}

void testBusBoundariesAndException()
{
    Program program;
    program.rom[14] = 0x03; // Address error vector at byte 12 points to 0x300.
    program.storeByte(0x000100, 0xff); // Writes to ROM are ignored.
    program.copyByte(0x000100, 0xff0010);
    program.copyByte(0x000400, 0xff0011); // Exactly past the end of this ROM.
    program.copyByte(0x01ff0010, 0xff0012); // Only 24 address bits reach the bus.
    program.emit({0x3039, 0x00ff, 0x0001}); // MOVE.W from an odd address.
    program.stop();
    program.cursor = 0x300;
    program.storeByte(0xff0013, 0x42);
    program.stop();
    acemd::Machine machine(acemd::Cartridge::fromBytes(std::move(program.rom)));
    machine.runUntil(10'000);
    const auto ram = machine.workRam();
    require(ram[0x10] == 'S' && ram[0x11] == 0xff && ram[0x12] == 'S' && ram[0x13] == 0x42,
        "ROM boundaries, 24-bit address mask or 68000 address error");
}

void testRepeatedSoundBanks()
{
    Program program;
    program.rom.resize(0x20000);
    program.rom[0x18032] = 0x36;
    program.rom[0x08032] = 0x12;
    program.rom[0x08033] = 0xe7;
    program.storeByte(0xa11100, 1);

    const std::array<std::uint8_t, 35> soundCode{
        0x06, 9, 0x3e, 3, 0x32, 0x00, 0x60, 0xcb, 0x3f, 0x10, 0xf9, // Program bank 3, LSB first.
        0x3a, 0x32, 0x80, 0x32, 0x00, 0x01, // Read $18032 and save to $0100.
        0x06, 9, 0x3e, 1, 0x32, 0x00, 0x60, 0xcb, 0x3f, 0x10, 0xf9, // Replace it with bank 1.
        0x3a, 0x32, 0x80, 0x32, 0x01, 0x01, // Read $08032 and save to $0101.
        0x76,
    };
    for (unsigned i = 0; i < soundCode.size(); ++i)
        program.storeByte(0xa00000 + i, soundCode[i]);
    program.storeByte(0xa11200, 1);
    program.storeByte(0xa11100, 0);
    for (int i = 0; i < 400; ++i)
        program.emit({0x4e71});
    program.storeByte(0xa11100, 1);
    program.copyByte(0xa00100, 0xff0010);
    program.copyByte(0xa00101, 0xff0011);
    program.stop();

    acemd::Machine machine(acemd::Cartridge::fromBytes(std::move(program.rom)));
    machine.runUntil(30000);
    require(machine.workRam()[0x10] == 0x36, "Z80 did not read from the first cartridge bank");
    require(machine.workRam()[0x11] == 0x12, "Previous Z80 bank spoiled the new window offset");
}

void testPowerCycleClearsRegisters()
{
    Program program;
    program.storeByte(0xa11100, 1);
    // Save the starting A register, then change it before halting.
    constexpr std::array<std::uint8_t, 6> instructions{0x32, 0x00, 0x01, 0x3e, 0x55, 0x76};
    for (std::size_t i = 0; i < instructions.size(); ++i)
        program.storeByte(0xa00000 + static_cast<std::uint32_t>(i), instructions[i]);
    program.storeByte(0xa11200, 1);
    program.storeByte(0xa11100, 0);
    for (int i = 0; i < 32; ++i)
        program.emit({0x4e71}); // Let the sound program finish.
    program.storeByte(0xa11100, 1);
    program.copyByte(0xa00100, 0xff0000);
    program.stop();

    acemd::Machine machine(acemd::Cartridge::fromBytes(std::move(program.rom)));
    machine.runUntil(10'000);
    require(machine.workRam()[0] == 0, "Z80 power-on register state");
    machine.reset();
    machine.runUntil(10'000);
    require(machine.workRam()[0] == 0, "power cycle retained a Z80 register");
}

} // namespace

#ifdef _WIN32
int wmain(int argc, wchar_t** argv)
#else
int main(int argc, char** argv)
#endif
{
    try {
        if (argc == 3 && std::filesystem::path(argv[1]) == "--write-rom") {
            const auto program = bootRom();
            std::ofstream output(std::filesystem::path(argv[2]), std::ios::binary);
            output.write(reinterpret_cast<const char*>(program.rom.data()), program.rom.size());
            output.close();
            require(static_cast<bool>(output), "could not write synthetic ROM");
            return 0;
        }
        testCartridge();
        testBootAndTime();
        testStoppedMainAndClock();
        testFrameDeadline();
        testSoundBusHandoff();
        testBusBoundariesAndException();
        testRepeatedSoundBanks();
        testPowerCycleClearsRegisters();
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
