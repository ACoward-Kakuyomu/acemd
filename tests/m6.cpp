#include "machine.h"

#include <algorithm>
#include <fstream>
#include <iostream>
#include <stdexcept>

namespace {

using Bytes = std::vector<std::uint8_t>;
constexpr auto mainGate = 0xa12000u;
constexpr auto subGate = 0xff8000u;

void require(bool pass, const char* message)
{
    if (!pass)
        throw std::runtime_error(message);
}

void putWord(Bytes& bytes, unsigned offset, unsigned value)
{
    bytes.at(offset) = static_cast<std::uint8_t>(value >> 8);
    bytes.at(offset + 1) = static_cast<std::uint8_t>(value);
}

struct Code {
    Bytes& bytes;
    unsigned cursor;

    void word(unsigned value) { putWord(bytes, cursor, value); cursor += 2; }
    void address(unsigned value) { word(value >> 16); word(value); }
    void write(unsigned dest, unsigned value, bool byte = false)
    {
        word(byte ? 0x13fc : 0x33fc);
        word(value);
        address(dest);
    }
    void copy(unsigned src, unsigned dest, bool byte = false)
    {
        word(byte ? 0x13f9 : 0x33f9);
        address(src);
        address(dest);
    }
    void waitByte(unsigned src, unsigned value)
    {
        word(0x1239); address(src); // MOVE.B (src),D1.
        word(0x0c01); word(value);
        word(0x66f4); // BNE to MOVE.B.
    }
    void stop(unsigned sr = 0x2700) { word(0x4e72); word(sr); }
};

Bytes syntheticBios()
{
    Bytes bios(acemd::CdBios::size);
    putWord(bios, 0, 0xff);
    putWord(bios, 2, 0xfffc);
    putWord(bios, 6, 0x0200);
    bios[0x1f0] = 'U';

    Bytes sub(0x360);
    putWord(sub, 0, 7);
    putWord(sub, 2, 0xfffc);
    putWord(sub, 6, 0x0100);
    putWord(sub, 0x6a, 0x0300);
    putWord(sub, 0x6e, 0x0320);
    putWord(sub, 0x72, 0x0340);

    Code worker{sub, 0x100};
    worker.write(subGate + 0x4c, 0xffa3);
    worker.write(subGate + 0x4d, 0xc7, true);
    worker.write(subGate + 0x4c, 0xb2, true);
    worker.write(subGate + 0x4e, 0x1234);
    worker.write(subGate + 0x4e, 0x8f, true);
    worker.write(subGate + 0x4f, 0x60, true);
    worker.write(subGate + 0x50, 0xffff); // Font output is read-only.
    for (unsigned i = 0; i < 6; ++i)
        worker.copy(subGate + 0x4c + 2 * i, 0x400 + 2 * i);
    worker.copy(subGate + 0x51, 0x40c, true);
    worker.word(0x7066); // MOVEQ #$66,D0, independent of the main CPU.
    worker.word(0x33c0); worker.address(subGate + 0x28);
    worker.copy(subGate + 0x10, subGate + 0x20);
    worker.write(subGate + 0x10, 0xffff); // Read-only on sub side.
    worker.copy(0x080000, subGate + 0x22);
    worker.write(0x080004, 0x2468);
    worker.write(0x000020, 0xbeef); // Program RAM protection.
    worker.write(subGate + 0x03, 1, true); // Return 2M Word RAM to main.
    worker.write(subGate + 0x33, 4, true);
    worker.write(subGate + 0x0f, 0x51, true);
    worker.stop(0x2000);
    worker.write(subGate + 0x03, 0x14, true); // 1M, bank 1 on sub, overwrite nonzero dots.
    worker.copy(0x080000, subGate + 0x24);
    worker.write(0x080000, 0x0a00);
    worker.write(subGate + 0x03, 0x0c, true); // Underwrite only blank dots.
    worker.write(0x080004, 0x0809);
    worker.write(subGate + 0x03, 0x1c, true); // Reserved priority preserves the RAM.
    worker.write(0x080004, 0x0102);
    worker.write(subGate + 0x33, 8, true);
    worker.write(subGate + 0x31, 5, true);
    worker.stop(0x2000);
    worker.write(subGate + 0x33, 0x10, true);
    worker.write(subGate + 0x37, 4, true);
    worker.stop(0x2000);
    worker.waitByte(subGate + 0x38, 0);
    worker.waitByte(subGate + 0x41, 15);
    worker.write(subGate + 0x42, 0);
    worker.write(subGate + 0x4a, 15);
    worker.copy(subGate + 0x38, subGate + 0x2a);
    worker.copy(subGate + 0x40, subGate + 0x2c);
    worker.write(subGate + 0x0f, 0x66, true);
    worker.waitByte(subGate + 0x0e, 0x91);
    worker.write(subGate + 0x03, 5, true); // Bank exchange.
    worker.write(subGate + 0x0f, 0x77, true);
    worker.stop();

    Code irq2{sub, 0x300};
    irq2.write(subGate + 0x26, 0x2121);
    irq2.word(0x4e73);
    Code irq3{sub, 0x320};
    irq3.write(subGate + 0x31, 0, true);
    irq3.write(subGate + 0x2e, 0x3131);
    irq3.word(0x4e73);
    Code irq4{sub, 0x340};
    irq4.write(subGate + 0x37, 0, true);
    irq4.word(0x4e73);

    Code main{bios, 0x200};
    main.word(0x7011);
    for (unsigned i = 0; i < sub.size(); i += 2) {
        const auto value = (sub[i] << 8) | sub[i + 1];
        if (value != 0)
            main.write(0x020000 + i, value);
    }
    main.write(0x020020, 0xcafe);
    main.write(mainGate + 2, 0x00c0); // Program bank 3.
    main.write(0x020020, 0xaaaa);
    main.write(mainGate + 2, 0x0100); // Bank 0, protect first 512 bytes from sub writes.
    main.write(0x200000, 0xab0c);
    main.write(0x200002, 0x1357);
    main.write(0x200006, 0x0057);
    main.write(0x200200, 0x600d);
    main.write(mainGate + 6, 0x387a);
    main.copy(0x000072, 0xff001a);
    main.write(mainGate + 0x10, 0x700d);
    main.write(mainGate + 3, 2, true);
    main.copy(0x200000, 0xff001c);
    main.write(mainGate + 1, 3, true); // Release RESET, keep bus.
    main.copy(0x020020, 0xff001e);
    main.write(mainGate + 1, 1, true);
    main.copy(0x020020, 0xff0020); // Sub owns the bus.
    main.waitByte(mainGate + 0x0f, 0x51);
    main.copy(0x200004, 0xff000a);
    main.write(mainGate + 0, 1, true);
    main.waitByte(mainGate + 0x0f, 0x66);
    main.copy(0x220004, 0xff000c);
    main.write(mainGate + 3, 0, true); // Request 1M bank exchange.
    main.copy(mainGate + 3, 0xff000e, true);
    main.write(mainGate + 0x0e, 0x7f91); // Word writes use the low byte for the sender's flag.
    main.waitByte(mainGate + 0x0f, 0x77);
    main.copy(0x200000, 0xff0008);
    main.copy(mainGate + 0x20, 0xff0000);
    main.copy(mainGate + 0x22, 0xff0002);
    main.copy(mainGate + 0x24, 0xff0004);
    main.copy(mainGate + 0x26, 0xff0006);
    main.copy(mainGate + 0x28, 0xff0010);
    main.copy(mainGate + 0x0c, 0xff0012);
    main.word(0x33c0); main.address(0xff0014);
    main.write(mainGate + 1, 3, true);
    for (unsigned i = 0; i < 7; ++i)
        main.copy(0x020400 + 2 * i, 0xff0030 + 2 * i);
    main.copy(0x020020, 0xff0016);
    main.write(mainGate + 3, 0xc0, true);
    main.copy(0x020020, 0xff0018);
    main.copy(mainGate + 0x2a, 0xff0022);
    main.copy(mainGate + 0x2c, 0xff0024);
    main.copy(mainGate + 0x2e, 0xff0026);
    main.copy(0x240002, 0xff0028);
    main.stop();
    return bios;
}

void machineTest()
{
    auto bios = syntheticBios();
    acemd::Machine one(acemd::CdBios::fromBytes(bios));
    acemd::Machine split(acemd::CdBios::fromBytes(bios));
    constexpr auto end = 900000u;
    one.runUntil(end);
    for (unsigned t = 17; t < end; t += 733)
        split.runUntil(t);
    split.runUntil(end);
    const auto state = one.diagnostics();
    const auto ram = one.workRam();
    require(state.cd && state.cd->cycles > 0 && !state.cd->fault && state.mainStatus == acemd::CpuStatus::stopped,
        "Both CPUs must run the synthetic BIOS handshake");
    require(state == split.diagnostics() && std::ranges::equal(ram, split.workRam()), "CD execution partition");
    auto word = [&](unsigned i) { return (ram[i] << 8) | ram[i + 1]; };
    require(word(0) == 0x700d && state.cd->mainFlags == 0x91 && state.cd->subFlags == 0x77, "Communication lanes");
    require(word(2) == 0xab0c && word(0xa) == 0x2468 && word(0x1c) == 0xffff, "2M ownership and return");
    require(word(4) == 0x0103 && word(8) == 0xa357 && word(0xc) == 0x600d && ram[0xe] == 6,
        "1M interleave, Dot priority, Cell mapping or bank exchange");
    require(word(6) == 0x2121 && word(0x26) == 0x3131 && word(0x12) != 0, "IRQ2, IRQ3 or stopwatch");
    require(word(0x22) == 0x0b00 && word(0x24) == 4, "Idle drive status or IRQ4");
    require(word(0x28) == 0x8957, "Dot underwrite, reserved priority or Word RAM mirror");
    require(word(0x10) == 0x66 && word(0x14) == 0x11, "CPU register independence");
    require(word(0x16) == 0xcafe && word(0x18) == 0xaaaa && word(0x1e) == 0xcafe && word(0x20) == 0xffff,
        "Program RAM bus ownership, banking or protection");
    require(word(0x1a) == 0x387a, "H interrupt BIOS vector mapping");
    require(word(0x30) == 0x00b2 && word(0x32) == 0x8f60, "Font color and pattern register lanes");
    require(word(0x34) == 0xb222 && word(0x36) == 0xbbbb && word(0x38) == 0x2bb2
        && word(0x3a) == 0x2222 && ram[0x3c] == 0x22, "Font bits expand to four packed VDP words");
    split.reset();
    require(split.diagnostics().cd->reset && split.diagnostics().cd->busRequested, "CD power-on reset state");
    split.runUntil(end);
    require(state == split.diagnostics() && std::ranges::equal(ram, split.workRam()), "CD power-cycle determinism");
}

} // namespace

#ifdef _WIN32
int wmain(int argc, wchar_t** argv)
#else
int main(int argc, char** argv)
#endif
{
    try {
        if (argc == 3 && std::filesystem::path(argv[1]) == "--write-bios") {
            const auto bios = syntheticBios();
            std::ofstream out(std::filesystem::path(argv[2]), std::ios::binary);
            out.write(reinterpret_cast<const char*>(bios.data()), bios.size());
            out.close();
            require(static_cast<bool>(out), "Could not write synthetic BIOS");
        } else {
            machineTest();
        }
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
