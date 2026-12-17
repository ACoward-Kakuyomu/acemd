#include "machine.h"

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>

namespace {

constexpr unsigned start = 0x200000;
constexpr unsigned end = start + 7;
constexpr unsigned control = 0xa130f1;

void require(bool condition, const char* message)
{
    if (!condition)
        throw std::runtime_error(message);
}

std::vector<std::uint8_t> syntheticRom(unsigned type = 0xf8)
{
    std::vector<std::uint8_t> rom(end + 1, 0);
    rom[1] = 0xff; rom[2] = 0xff; rom[3] = 0xfc;
    rom[6] = 2;
    std::copy_n("SEGA MEGA DRIVE ", 16, rom.begin() + 0x100);
    rom[0x1f0] = 'U';
    rom[0x1b0] = 'R'; rom[0x1b1] = 'A';
    rom[0x1b2] = static_cast<std::uint8_t>(type);
    rom[0x1b3] = 0x20;
    rom[0x1b5] = 0x20; rom[0x1b7] = type == 0xf8 ? 1 : 0;
    rom[0x1b9] = 0x20; rom[0x1bb] = type == 0xf0 ? 6 : 7;
    rom[start] = 0x12; rom[start + 1] = 0x34;
    rom[end - 1] = 0x56; rom[end] = 0x78;
    unsigned pc = 0x200;
    auto word = [&](unsigned value) {
        rom[pc++] = static_cast<std::uint8_t>(value >> 8);
        rom[pc++] = static_cast<std::uint8_t>(value);
    };
    auto address = [&](unsigned value) { word(value >> 16); word(value); };
    auto write = [&](unsigned dest, unsigned value, bool byte = true) {
        word(byte ? 0x13fc : 0x33fc);
        word(value);
        address(dest);
    };
    auto readWord = [&](unsigned source, unsigned dest) {
        word(0x33f9);
        address(source);
        address(0xff0000 + dest);
    };
    readWord(0xa10008, 14);
    readWord(0xa1000a, 16);
    readWord(0xa1000c, 18);
    write(start + 1, 0xa5); // Unmapped SRAM writes must have no effect.
    readWord(start, 2);
    write(control - 1, 0x0003, false); // Read-only mapping on the low lane.
    readWord(start, 12);
    word(0x13f9); // Report the initial low-lane byte through the headless diagnostic.
    address(0xff000d);
    address(0xff0000);
    write(start, 0xdead, false);
    readWord(start, 4);
    write(control, 1);
    write(start, 0x635a, false);
    write(end - 1, 0xcea7, false);
    readWord(start, 6);
    readWord(end - 1, 8);
    write(control, 0);
    readWord(start, 10);
    word(0x4e72); word(0x2700);
    return rom;
}

void busTest()
{
    for (auto type : {0xf8, 0xf0, 0xe0}) {
        const bool even = type != 0xf8;
        const bool odd = type != 0xf0;
        acemd::Machine machine(acemd::Cartridge::fromBytes(syntheticRom(type)));
        machine.runUntil(10000);
        auto ram = machine.workRam();
        require(machine.diagnostics().mainStatus == acemd::CpuStatus::stopped, "SRAM ROM did not reach STOP");
        require(std::ranges::all_of(ram.subspan(14, 6), [](auto byte) { return byte == 0; }),
            "Cold boot must read zero on all control port word lanes");
        require(ram[2] == 0x12 && ram[3] == 0x34, "Overlapping ROM must be mapped at power-on");
        require(ram[12] == (even ? 0xff : 0x12) && ram[13] == (odd ? 0xff : 0x34), "SRAM read-only mapping or lane");
        require(ram[12] == ram[4] && ram[13] == ram[5], "Write protection retained");
        require(ram[6] == (even ? 0x63 : 0x12) && ram[7] == (odd ? 0x5a : 0x34), "SRAM word write or lane");
        require(ram[8] == (even ? 0xce : 0x56) && ram[9] == (odd ? 0xa7 : 0x78), "SRAM inclusive end");
        require(ram[10] == 0x12 && ram[11] == 0x34, "SRAM deselect restores ROM");
        machine.reset();
        machine.runUntil(10000);
        require(ram[12] == ram[6] && ram[13] == ram[7], "SRAM contents did not survive reset");
    }

    auto bytes = syntheticRom();
    bytes.resize(0x400);
    auto separate = acemd::Cartridge::fromBytes(bytes);
    separate.write(start + 1, 0x77);
    require(separate.read(start + 1) == 0x77 && separate.read(start + 2) == 0xff,
        "SRAM beyond the ROM should be mapped at power-on");
    bytes[0x1bb] = 0; // End precedes start.
    auto malformed = acemd::Cartridge::fromBytes(bytes);
    malformed.write(control, 1);
    malformed.write(start + 1, 0x77);
    require(malformed.read(start + 1) == 0xff, "Reversed SRAM range should not affect ROM");
    bytes[0x1bb] = 7;
    bytes[0x1b3] = 0x40; // Serial memory descriptor.
    auto serial = acemd::Cartridge::fromBytes(std::move(bytes));
    serial.write(control, 1);
    serial.write(start + 1, 0x77);
    require(serial.read(start + 1) == 0xff, "Serial memory should not be decoded as parallel SRAM");
}

} // namespace

#ifdef _WIN32
int wmain(int argc, wchar_t** argv)
#else
int main(int argc, char** argv)
#endif
{
    try {
        if (argc == 1) {
            busTest();
        } else if (argc == 3 && std::filesystem::path(argv[1]) == "--write-rom") {
            const auto rom = syntheticRom();
            std::ofstream output(std::filesystem::path(argv[2]), std::ios::binary);
            output.write(reinterpret_cast<const char*>(rom.data()), static_cast<std::streamsize>(rom.size()));
            output.close();
            require(static_cast<bool>(output), "Could not write M5 synthetic ROM");
        } else {
            return 2;
        }
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
