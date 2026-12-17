#include "graphics_asic.h"
#include "mega_cd.h"

#include <iostream>
#include <stdexcept>
#include <vector>

using namespace acemd;

void require(bool condition, const char* message)
{
    if (!condition)
        throw std::runtime_error(message);
}

void put(std::span<std::uint8_t> ram, unsigned address, std::uint16_t value)
{
    ram[address] = static_cast<std::uint8_t>(value >> 8);
    ram[address + 1] = static_cast<std::uint8_t>(value);
}

void testGateIrq()
{
    using ace68k::AccessWidth;
    constexpr unsigned program = 0x20000, mainGate = 0xa12000, mainWordRam = 0x200000;
    MegaCd cd(CdBios::fromBytes(std::vector<std::uint8_t>(CdBios::size)));
    cd.reset(53'693'175);
    const auto write = [&](unsigned address, std::uint16_t value, std::uint64_t tick = 0) {
        cd.writeMain(address, AccessWidth::word, value, tick);
    };
    const auto read = [&](unsigned address, std::uint64_t tick) {
        return cd.readMain(address, AccessWidth::word, tick);
    };
    unsigned pc = program;
    const auto emit = [&](std::uint16_t value) { write(pc, value); pc += 2; };
    const auto setReg = [&](std::uint16_t offset, std::uint16_t value) {
        emit(0x33fc); emit(value); emit(0xff); emit(0x8000 + offset);
    };
    const auto copyReg = [&](std::uint16_t source, std::uint16_t destination) {
        emit(0x33f9); emit(0xff); emit(0x8000 + source); emit(0xff); emit(0x8000 + destination);
    };
    emit(0); emit(0x2000); emit(0); emit(0x0100);
    write(program + 0x64, 0); write(program + 0x66, 0x0400); // Level 1 autovector.
    pc = program + 0x100;
    setReg(0x32, 2);
    setReg(0x5a, 0x0800);
    setReg(0x5e, 0x2000);
    setReg(0x62, 8);
    setReg(0x64, 2);
    setReg(0x66, 0x1800);
    copyReg(0x58, 0x20);
    emit(0x4e72); emit(0x2000);
    emit(0x4e72); emit(0x2700);
    pc = program + 0x400;
    copyReg(0x58, 0x22);
    copyReg(0x64, 0x24);
    setReg(2, 1); // Return 2M Word RAM to the main CPU.
    setReg(0x26, 0x1989);
    emit(0x4e73);

    write(mainWordRam + 0x2000, 2);
    write(mainWordRam + 0x100, 0x1234);
    write(mainWordRam + 0x102, 0x5678);
    write(mainWordRam + 0x104, 0x9182);
    write(mainWordRam + 0x106, 0x7364);
    write(mainWordRam + 0x6004, 0x0800);
    write(mainWordRam + 0x600a, 8);
    write(mainWordRam + 0x600c, 0x0800);
    write(mainGate, 1);
    const auto run = [&](std::uint64_t end) {
        while (cd.nextEvent() < end)
            cd.step(cd.nextEvent());
    };
    run(10'000);
    require(read(mainGate + 0x20, 10'000) == 0x8000 && cd.diagnostics().stopped
        && cd.diagnostics().graphicsJobs == 0, "CPU observes GRON and sleeps with Word RAM still owned by main");
    write(mainGate + 2, 2, 10'000);
    run(10'400);
    require(read(mainGate + 0x26, 10'400) == 0 && cd.diagnostics().stopped, "No IRQ1 before the second line completes");
    run(12'000);
    require(read(mainGate + 0x26, 12'000) == 0x1989 && cd.diagnostics().graphicsJobs == 1
        && !cd.diagnostics().fault, "Graphics IRQ1 wakes the sub CPU once");
    require(read(mainGate + 0x22, 12'000) == 0 && read(mainGate + 0x24, 12'000) == 0,
        "IRQ1 handler sees GRON cleared and no remaining lines");
    require(read(mainWordRam + 0x8000, 12'000) == 0x1234 && read(mainWordRam + 0x8002, 12'000) == 0x5678
        && read(mainWordRam + 0x8004, 12'000) == 0x9182 && read(mainWordRam + 0x8006, 12'000) == 0x7364,
        "Main reads completed image bytes after IRQ1 returns Word RAM");
}

int main()
{
    try {
        std::vector<std::uint8_t> storage(wordRamSize);
        const std::span<std::uint8_t, wordRamSize> ram(storage);
        constexpr unsigned map = 0x2000, trace = 0x6000, image = 0x8000;
        auto writeTrace = [&](unsigned at, std::uint16_t x, std::uint16_t y, std::uint16_t dx, std::uint16_t dy) {
            put(ram, at, x); put(ram, at + 2, y); put(ram, at + 4, dx); put(ram, at + 6, dy);
        };
        auto setup = [&](GraphicsAsic& chip, unsigned width, unsigned height, unsigned offset, unsigned mode = 0) {
            chip.write(0x58, mode, 0);
            chip.write(0x5a, map / 4 + 3, 0);
            chip.write(0x5c, 1, 0);
            chip.write(0x5e, image / 4 + 7, 0);
            chip.write(0x60, offset, 0);
            chip.write(0x62, width, 0);
            chip.write(0x64, height, 0);
        };
        put(ram, map, 2);
        ram[0x100] = 0x15;
        ram[0x101] = 0x60;
        ram[0x104] = 0x78;
        ram[0x143] = 0x02;
        ram[0x17f] = 0x03;
        ram[0x13c] = 0x40;
        writeTrace(trace, 0xfff8, 0, 0x0800, 0);
        writeTrace(trace + 8, 0, 8, 0x0400, 0);
        ram[image + 3] = 0xaa;
        ram[image + 7] = 0xaa;
        GraphicsAsic chip;
        setup(chip, 4, 2, 7);
        chip.write(0x66, trace / 4 + 1, 100);
        require(chip.read(0x58) == 0x8000 && chip.read(0x64) == 2
            && chip.nextEvent() == GraphicsAsic::inactive, "Start is busy and waits for Word RAM ownership");
        chip.setWordRamAvailable(true, 120);
        require(chip.nextEvent() == 162, "Line cost accounts for an unaligned group of dots");
        require(!chip.step(ram, 0) && chip.read(0x64) == 1 && chip.nextEvent() == 204,
            "First line consumes one trace vector and keeps busy");
        require(ram[image + 3] == 0xa0 && ram[image + 64] == 0x15 && ram[image + 65] == 0x60
            && ram[image + 7] == 0xaa, "Cell column stride, packed dots and clipping");
        chip.setWordRamAvailable(false, 170);
        require(chip.nextEvent() == GraphicsAsic::inactive, "Ownership loss pauses the operation");
        chip.setWordRamAvailable(true, 300);
        require(chip.nextEvent() == 334 && chip.step(ram, 0) && chip.read(0x64) == 0 && chip.read(0x58) == 0,
            "Final line completes after the remaining cycles");
        require(ram[image + 7] == 0xa7 && ram[image + 68] == 0x78 && ram[image + 69] == 0x80,
            "Second vector uses its own start and fractional increment");

        const unsigned corners[] = {1, 2, 3, 4, 2, 3, 4, 1};
        for (unsigned transform = 0; transform < 8; ++transform) {
            setup(chip, 1, 1, 0);
            put(ram, map, static_cast<std::uint16_t>(transform << 13 | 2));
            writeTrace(trace, 0, 0, 0, 0);
            chip.write(0x66, trace / 4, 400);
            require(chip.step(ram, 0) && ram[image] >> 4 == corners[transform], "All flip and rotation combinations");
        }

        const unsigned priorityResult[] = {0x01, 0xa1, 0xa1, 0xa0};
        put(ram, map, 2);
        writeTrace(trace, 0xfff8, 0, 0x0800, 0);
        for (unsigned priority = 0; priority < 4; ++priority) {
            setup(chip, 2, 1, 0);
            ram[image] = 0xa0;
            chip.write(0x66, trace / 4, 500);
            require(chip.step(ram, priority) && ram[image] == priorityResult[priority], "Priority and transparent source dots");
        }
        setup(chip, 2, 1, 0, 1);
        put(ram, map + 30, 2);
        chip.write(0x66, trace / 4, 600);
        require(chip.step(ram, 0) && ram[image] == 0x21, "Repeated map wraps negative X");
        writeTrace(trace, 16, 0, 0xf800, 0);
        chip.write(0x64, 2, 650);
        chip.write(0x66, trace / 4, 650);
        require(!chip.step(ram, 0) && ram[image] == 0x65, "Signed X delta steps backward");
        ram[0x3ff] = 0x09;
        setup(chip, 1, 1, 0, 2);
        put(ram, map, 7);
        writeTrace(trace, 31 * 8, 31 * 8, 0, 0);
        chip.write(0x66, trace / 4, 700);
        require(chip.step(ram, 0) && ram[image] >> 4 == 9, "32-dot stamp masks the low two index bits");
        for (const unsigned mode : {4u, 6u}) {
            setup(chip, 1, 1, 0, mode);
            chip.write(0x5a, 0xffff, 0);
            put(ram, 0x3fffe, mode == 4 ? 2 : 7);
            writeTrace(trace, 4095 * 8, 4095 * 8, 0, 0);
            chip.write(0x66, trace / 4, 800);
            require(chip.step(ram, 0) && ram[image] >> 4 == (mode == 4 ? 3 : 9), "Large maps use the aligned final entry");
        }
        testGateIrq();
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
