#include "pad.h"
#include "vdp.h"
#include "machine.h"

#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <utility>
#include <vector>

namespace {

void require(bool condition, const char* message)
{
    if (!condition)
        throw std::runtime_error(message);
}

void testPad()
{
    using acemd::PadButton;
    using acemd::padBit;
    acemd::PadPort first;
    acemd::PadPort second;
    second.setKind(acemd::PadKind::three);
    first.setButtons(padBit(PadButton::up) | padBit(PadButton::a)
        | padBit(PadButton::x) | padBit(PadButton::start));
    constexpr unsigned timeout = 80'000;
    first.writeData(0, 0, timeout); // Data latch cannot drive TH until direction changes.
    require(first.data(0, timeout) == 0x7e, "TH pull-up or directional input");
    first.writeControl(0x40, 1, timeout);
    require(first.data(1, timeout) == 0x02, "TH-low Start/A/D-pad");
    first.writeData(0x40, 2, timeout);
    first.writeData(0, 3, timeout);
    first.writeData(0x40, 4, timeout);
    first.writeData(0, 5, timeout);
    require(first.data(5, timeout) == 0, "Six-button identification");
    first.writeData(0x40, 6, timeout);
    require(first.data(6, timeout) == 0x7b, "Six-button extended input");
    first.writeData(0, 7, timeout);
    require(first.data(7, timeout) == 0x0f, "Six-button final low phase");
    require(first.data(timeout + 7, timeout) == 2, "Six-button timeout");

    second.writeControl(0x40, 0, timeout);
    for (unsigned i = 0; i < 3; ++i) {
        second.writeData(0x40, i * 2, timeout);
        second.writeData(0, i * 2 + 1, timeout);
    }
    require(second.data(6, timeout) == 0x33, "Three-button pad must not identify as six");
    first.writeControl(0x41, timeout + 7, timeout);
    first.writeData(0x41, timeout + 7, timeout);
    require((first.data(timeout + 7, timeout) & 1) == 1, "I/O output must override pad input");
}

void reg(acemd::Vdp& vdp, unsigned index, unsigned value)
{
    vdp.writeControl(static_cast<std::uint16_t>(0x8000 | (index << 8) | value));
}

void command(acemd::Vdp& vdp, unsigned address, unsigned code)
{
    vdp.writeControl(static_cast<std::uint16_t>((address & 0x3fff) | ((code & 3) << 14)));
    vdp.writeControl(static_cast<std::uint16_t>((address >> 14) | ((code & 0x3c) << 2)));
}

void drain(acemd::Vdp& vdp)
{
    unsigned steps = 0;
    while (vdp.nextTransfer() != acemd::Vdp::noTransfer) {
        require(++steps <= 65'540, "VDP transfer did not complete");
        const auto source = vdp.dmaBusAddress();
        vdp.stepTransfer(vdp.nextTransfer(), source ? static_cast<std::uint16_t>(*source) : 0);
    }
}

void testVdp()
{
    acemd::Vdp vdp;
    require((vdp.readControl() & 0x0300) == 0x0200, "FIFO reset state");
    reg(vdp, 1, 4);
    reg(vdp, 15, 2);
    command(vdp, 0, 1);
    for (std::uint16_t word = 1; word <= 4; ++word)
        vdp.writeData(word);
    require((vdp.readControl() & 0x0300) == 0x0100 && !vdp.holdsCpu(), "Four-entry FIFO");
    vdp.writeData(5);
    require(vdp.holdsCpu(), "Fifth write must stall the CPU");
    vdp.stepTransfer(vdp.nextTransfer(), 0);
    require(!vdp.holdsCpu() && (vdp.readControl() & 0x0300) == 0x0100, "FIFO slot retires oldest write");
    drain(vdp);
    command(vdp, 0, 0);
    for (std::uint16_t word = 1; word <= 5; ++word)
        require(vdp.readData() == word, "FIFO writes were reordered or lost");

    command(vdp, 0x0200, 1);
    vdp.writeData(0x1234);
    command(vdp, 0, 3);
    vdp.writeData(0x0eee); // Selecting a new target must leave older queued writes intact.
    command(vdp, 0x0200, 0);
    require(vdp.readData() == 0x1234 && vdp.holdsCpu(), "Data read did not wait for the queued access");
    drain(vdp);
    command(vdp, 0, 8);
    require(!vdp.holdsCpu() && vdp.readData() == 0x0eee, "Queued write did not retain its target");

    // DMA source wraps within its 128 KiB bank. Length zero is a full 16-bit count.
    reg(vdp, 1, 0x14);
    reg(vdp, 19, 0);
    reg(vdp, 20, 0);
    reg(vdp, 21, 0xff);
    reg(vdp, 22, 0xff);
    reg(vdp, 23, 0x01);
    command(vdp, 0x2000, 0x21);
    require(vdp.holdsCpu() && vdp.dmaBusAddress() == 0x3fffe, "DMA launch or source bank");
    vdp.stepTransfer(vdp.nextTransfer(), 0xbeef);
    require(vdp.holdsCpu() && vdp.dmaBusAddress() == 0x20000, "DMA source wrap");
    for (unsigned i = 1; i < 65'535; ++i)
        vdp.stepTransfer(vdp.nextTransfer(), 0x1234);
    require(vdp.holdsCpu(), "Zero-length DMA ended one word early");
    vdp.stepTransfer(vdp.nextTransfer(), 0x5678);
    require(!vdp.holdsCpu() && !(vdp.readControl() & 2), "Zero-length DMA completion");

    vdp.reset();
    reg(vdp, 0, 0x10);
    reg(vdp, 1, 0x64);
    reg(vdp, 10, 1);
    vdp.scanline(false);
    vdp.scanline(false);
    require(vdp.interruptLevel() == 0, "H counter fired one line early");
    vdp.scanline(false);
    require(vdp.interruptLevel() == 4, "H interrupt period");
    for (unsigned i = 3; i <= 224; ++i)
        vdp.scanline(false);
    require(vdp.interruptLevel() == 6 && (vdp.readControl() & 0x88) == 0x88, "V priority or blank status");
    vdp.acknowledge(6);
    require(vdp.interruptLevel() == 4 && !(vdp.readControl() & 0x80), "V acknowledge lost pending H interrupt");
    vdp.acknowledge(4);
    require(vdp.interruptLevel() == 0 && (vdp.readControl(3000) & 4), "H acknowledge or blank status");
    require((vdp.counters(3000) >> 8) == 224, "V counter must track the raster during blanking");
}

class Rom {
public:
    Rom() : bytes(0x1400)
    {
        bytes[1] = 0xff;
        bytes[2] = 0xff;
        bytes[3] = 0xf0;
        bytes[6] = 2;
        bytes[0x1f0] = 'U';
    }

    void word(unsigned value)
    {
        bytes.at(cursor++) = static_cast<std::uint8_t>(value >> 8);
        bytes.at(cursor++) = static_cast<std::uint8_t>(value);
    }
    void address(unsigned value) { word(value >> 16); word(value); }
    void write(unsigned destination, unsigned value, bool byte = false)
    {
        word(byte ? 0x13fc : 0x33fc); // MOVE #immediate,(abs.l)
        word(value);
        address(destination);
    }
    void copy(unsigned source, unsigned destination, bool byte = false)
    {
        word(byte ? 0x13f9 : 0x33f9); // MOVE (abs.l),(abs.l)
        address(source);
        address(destination);
    }
    void reg(unsigned index, unsigned value) { write(0xc00004, 0x8000 | (index << 8) | value); }
    void command(unsigned destination, unsigned code)
    {
        write(0xc00004, (destination & 0x3fff) | ((code & 3) << 14));
        write(0xc00004, (destination >> 14) | ((code & 0x3c) << 2));
    }
    void dma(unsigned length, unsigned source, unsigned mode)
    {
        reg(19, length & 255);
        reg(20, length >> 8);
        reg(21, source & 255);
        reg(22, (source >> 8) & 255);
        reg(23, mode);
    }
    void waitDma()
    {
        word(0x0839); // BTST #1,$C00005.l followed by BNE.S back to BTST.
        word(1);
        address(0xc00005);
        word(0x66f6);
    }

    std::vector<std::uint8_t> bytes;
    unsigned cursor = 0x200;
};

std::vector<std::uint8_t> syntheticRom()
{
    Rom rom;
    rom.reg(1, 0x54); // Mode 5, display and DMA enabled.
    rom.reg(15, 2);

    rom.dma(2, 0x1200 / 2, 0);
    rom.command(0x1000, 0x21); // ROM to VRAM.
    rom.command(0x1000, 0);
    rom.copy(0xc00000, 0xff0002);
    rom.copy(0xc00000, 0xff0004);

    rom.write(0xff0040, 0x0eee);
    rom.dma(1, 0x8020, 0x7f);
    rom.command(2, 0x23); // Work RAM to CRAM.
    rom.command(2, 8);
    rom.copy(0xc00000, 0xff0006);
    rom.dma(1, 0x8020, 0x7f);
    rom.command(2, 0x25); // Work RAM to VSRAM.
    rom.command(2, 4);
    rom.copy(0xc00000, 0xff0016);

    rom.dma(128, 0, 0x80);
    rom.command(0x2000, 0x21);
    rom.copy(0xc00005, 0xff0014, true); // Busy while waiting for the fill seed.
    rom.write(0xc00000, 0xabcd);
    rom.copy(0xc00005, 0xff0015, true); // CPU executes while the fill is running.
    rom.waitDma();
    rom.command(0x2000, 0);
    rom.copy(0xc00000, 0xff0008);
    rom.copy(0xc00000, 0xff000a);

    rom.reg(15, 1);
    rom.dma(4, 0x1000, 0xc0);
    rom.command(0x3000, 0x30);
    rom.copy(0xc00005, 0xff0018, true);
    rom.waitDma();
    rom.reg(15, 2);
    rom.command(0x3000, 0);
    rom.copy(0xc00000, 0xff000c);
    rom.copy(0xc00000, 0xff000e);

    rom.command(0x4000, 1);
    for (unsigned i = 1; i <= 6; ++i)
        rom.write(0xc00000, i);
    rom.command(0x4008, 0);
    rom.copy(0xc00000, 0xff0010);
    rom.copy(0xc00000, 0xff0012);

    rom.write(0xa10008, 0x0040); // Word access uses the I/O register's low lane.
    rom.copy(0xa10003, 0xff0020, true);
    for (unsigned pulse = 0; pulse < 3; ++pulse) {
        rom.write(0xa10003, 0, true);
        if (pulse == 0 || pulse == 2)
            rom.copy(0xa10003, pulse == 0 ? 0xff0021 : 0xff0022, true);
        rom.write(0xa10003, 0x40, true);
    }
    rom.copy(0xa10003, 0xff0023, true);
    rom.write(0xa1000b, 0x40, true);
    for (unsigned pulse = 0; pulse < 3; ++pulse) {
        rom.write(0xa10005, 0, true);
        rom.copy(0xa10005, 0xff0024, true);
        rom.write(0xa10005, 0x40, true);
    }
    rom.write(0xff0000, 0xa5, true);
    rom.reg(10, 0);
    rom.reg(0, 0x10);
    rom.reg(1, 0x64);
    rom.word(0x4e72); // STOP #$2000, then loop back after each interrupt.
    rom.word(0x2000);
    rom.word(0x60fa);

    rom.cursor = 0x70; // Level 4 and 6 autovectors.
    rom.address(0x1000);
    rom.cursor = 0x78;
    rom.address(0x1040);
    rom.cursor = 0x1000;
    rom.write(0xff0030, 0x44, true);
    rom.reg(0, 0);
    rom.word(0x4e73); // RTE.
    rom.cursor = 0x1040;
    rom.write(0xff0031, 0x66, true);
    rom.reg(1, 0x44);
    rom.word(0x4e73);
    rom.cursor = 0x1200;
    rom.word(0x1122);
    rom.word(0x3344);
    return std::move(rom.bytes);
}

void testMachine()
{
    using acemd::PadButton;
    using acemd::padBit;
    acemd::Machine machine(acemd::Cartridge::fromBytes(syntheticRom()));
    machine.setPadButtons(0, padBit(PadButton::a) | padBit(PadButton::x));
    machine.runUntil(3000);
    machine.runUntil(900'000);
    const auto ram = machine.workRam();
    const auto word = [&](unsigned address) { return (ram[address] << 8) | ram[address + 1]; };
    require(machine.diagnostics().mainStatus == acemd::CpuStatus::stopped && ram[0] == 0xa5,
        "Synthetic M3 ROM did not finish");
    require(word(2) == 0x1122 && word(4) == 0x3344 && word(6) == 0x0eee
        && word(0x16) == 0x06ee, "ROM/RAM DMA destinations");
    require(word(8) == 0xabcd && word(0x0a) == 0x00ab && (ram[0x14] & 2) && (ram[0x15] & 2),
        "Fill byte lanes, busy flag or concurrent CPU");
    require(word(0x0c) == 0x1122 && word(0x0e) == 0x3344 && (ram[0x18] & 2),
        "VRAM copy byte lanes or concurrent CPU");
    require(word(0x10) == 5 && word(0x12) == 6, "FIFO lost data through the 68000 bus");
    require(ram[0x20] == 0x7f && ram[0x21] == 0x23 && ram[0x22] == 0x20
        && ram[0x23] == 0x7b && ram[0x24] == 0x33, "Guest I/O handshake or port independence");
    require(ram[0x30] == 0x44 && ram[0x31] == 0x66, "68000 H/V autovectors did not wake STOP");
}

} // namespace

#ifdef _WIN32
int wmain(int argc, wchar_t** argv)
#else
int main(int argc, char** argv)
#endif
{
    try {
        const auto mode = argc > 1 ? std::filesystem::path(argv[1]) : std::filesystem::path{};
        if (mode == "pad")
            testPad();
        else if (mode == "vdp")
            testVdp();
        else if (mode == "machine")
            testMachine();
        else if (mode == "--write-rom" && argc == 3) {
            const auto rom = syntheticRom();
            std::ofstream output(std::filesystem::path(argv[2]), std::ios::binary);
            output.write(reinterpret_cast<const char*>(rom.data()), rom.size());
            output.close();
            require(static_cast<bool>(output), "Could not write M3 synthetic ROM");
        }
        else
            return 2;
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
