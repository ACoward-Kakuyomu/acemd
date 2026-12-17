#include "machine.h"

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>

using namespace acemd;

namespace {

void require(bool condition, const char* message)
{
    if (!condition)
        throw std::runtime_error(message);
}

struct Code {
    std::vector<std::uint8_t>& image;
    unsigned pc;
    void word(std::uint16_t v)
    {
        image[pc++] = static_cast<std::uint8_t>(v >> 8);
        image[pc++] = static_cast<std::uint8_t>(v);
    }
    void address(unsigned v) { word(v >> 16); word(static_cast<std::uint16_t>(v)); }
    void write(unsigned dest, std::uint16_t v, bool byte = false)
    {
        word(byte ? 0x13fc : 0x33fc); word(v); address(dest);
    }
    void copy(unsigned src, unsigned dest)
    {
        word(0x33f9); address(src); address(dest);
    }
    void stop() { word(0x4e72); word(0x2700); }
};

std::vector<std::uint8_t> makeBios()
{
    std::vector<std::uint8_t> bios(CdBios::size);
    std::vector<std::uint8_t> sub(0x200);
    Code s{sub, 0};
    s.address(0x7ff00);
    s.address(0x100);
    s.pc = 0x100;
    s.copy(0xfe0000, 0xff8020);
    s.copy(0xfe3ffe, 0xff8022);
    s.write(0xfe0000, 0x12a5);
    s.write(0xfe0000, 0x99, true);
    s.write(0xfe3fff, 0x5a, true);
    s.copy(0xfe0000, 0xff8024);
    s.copy(0xfe3ffe, 0xff8026);
    s.write(0xff800f, 0x27, true);
    s.stop();

    Code m{bios, 0};
    m.address(0xfffb00);
    m.address(0x400);
    m.pc = 0x400;
    m.write(0x200000, 0x1122);
    m.write(0x200002, 0x3344);
    m.write(0x200004, 0x5566);
    m.copy(0x200002, 0xff0008);
    for (const auto command : {0x8114, 0x8f02, 0x9303, 0x9400, 0x9500, 0x9600, 0x9710, 0x5000, 0x0080})
        m.write(0xc00004, static_cast<std::uint16_t>(command));
    m.write(0xc00004, 0x1000);
    m.write(0xc00004, 0);
    for (unsigned i = 0; i < 3; ++i)
        m.copy(0xc00000, 0xff0002 + i * 2);
    for (unsigned i = 0; i < s.pc; i += 2) {
        const auto value = static_cast<std::uint16_t>(sub[i] << 8 | sub[i + 1]);
        if (value)
            m.write(0x20000 + i, value);
    }
    m.write(0xa12000, 1);
    m.word(0x0c39); m.word(0x27); m.address(0xa1200f); m.word(0x66f6);
    for (unsigned i = 0; i < 4; ++i)
        m.copy(0xa12020 + i * 2, 0xff0010 + i * 2);
    m.word(0x13f9); m.address(0xa12021); m.address(0xff0000);
    m.stop();
    return bios;
}

void testDma(Machine& machine)
{
    machine.runUntil(600'000);
    require(machine.diagnostics().mainStatus == CpuStatus::stopped, "Synthetic Mega CD BIOS reaches STOP");
    const auto ram = machine.workRam();
    require(ram[8] == 0x33 && ram[9] == 0x44, "CPU read sees the current Word RAM word");
    require(ram[2] == 0xff && ram[3] == 0xff && ram[4] == 0x11 && ram[5] == 0x22
        && ram[6] == 0x33 && ram[7] == 0x44, "Word RAM to VDP DMA is one word behind");
}

} // namespace

int main(int argc, char** argv)
{
    try {
        const auto image = makeBios();
        if (argc == 3 && std::string_view(argv[1]) == "--write-bios") {
            std::ofstream out(argv[2], std::ios::binary);
            out.write(reinterpret_cast<const char*>(image.data()), image.size());
            return out ? 0 : 1;
        }
        Machine machine(CdBios::fromBytes(image));
        const auto bram = machine.batteryRam();
        require(bram.size() == 8192 && bram.front() == 0 && bram[0x1fcf] == 64
            && bram[0x1fd0] == 0 && bram[0x1fd1] == 125 && bram[0x1fd7] == 125
            && std::ranges::equal(bram.subspan(0x1fe0, 11), std::string_view("SEGA_CD_ROM"))
            && std::ranges::equal(bram.last(16), std::string_view("RAM_CARTRIDGE___")),
            "A new BRAM must have the BIOS format and 125 free blocks");
        testDma(machine);
        const auto ram = machine.workRam();
        require(ram[0x10] == 0xff && ram[0x11] == 0 && ram[0x12] == 0xff && ram[0x13] == 0x5f,
            "New BRAM is formatted and only drives the lower lane");
        require(ram[0x14] == 0xff && ram[0x15] == 0xa5 && ram[0x16] == 0xff && ram[0x17] == 0x5a,
            "BRAM accepts word low byte and odd writes at both ends");
        machine.reset();
        testDma(machine);
        require(ram[0x11] == 0xa5 && ram[0x13] == 0x5a, "BRAM survives reset");
        require(!machine.initializeBlankBram() && bram.front() == 0xa5 && bram.back() == 0x5a,
            "Formatted BRAM with guest writes must be preserved");
        std::ranges::fill(bram, 0);
        bram[0x100] = 0xa7; // A nonzero image with no recognizable footer may still contain saves.
        require(!machine.initializeBlankBram() && bram[0x100] == 0xa7 && bram.back() == 0,
            "BRAM with an unknown format must be preserved");
        bram[0x100] = 0;
        require(machine.initializeBlankBram() && bram[0x1fd1] == 125,
            "An all-zero imported BRAM can be formatted");
        return 0;
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
