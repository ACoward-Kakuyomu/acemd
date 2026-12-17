#include "disc_image.h"
#include "cd_controller.h"
#include "mega_cd.h"

#include <algorithm>
#include <iostream>
#include <stdexcept>
#include <string_view>

using namespace acemd;

void require(bool condition, const char* message)
{
    if (!condition)
        throw std::runtime_error(message);
}

void testWordRamDma(const std::filesystem::path& cue)
{
    using ace68k::AccessWidth;
    constexpr unsigned program = 0x20000, gate = 0xa12000, subGate = 0xff8000;
    MegaCd cd(CdBios::fromBytes(std::vector<std::uint8_t>(CdBios::size)), DiscImage::load(cue));
    cd.reset(53'693'175);
    const auto mainWord = [&](unsigned address, std::uint16_t value) {
        cd.writeMain(address, AccessWidth::word, value, 0);
    };
    unsigned pc = program;
    const auto emit = [&](std::uint16_t value) { mainWord(pc, value); pc += 2; };
    emit(0); emit(0x1000); emit(0); emit(0x0100);
    pc = program + 0x100;
    const auto subWord = [&](unsigned offset, std::uint16_t value) {
        emit(0x33fc); emit(value); emit(subGate >> 16); emit(static_cast<std::uint16_t>(subGate + offset));
    };
    const auto cdc = [&](unsigned reg, std::uint16_t value) {
        subWord(4, static_cast<std::uint16_t>(0x0700 | reg));
        subWord(6, value);
    };
    subWord(0x36, 4);
    cdc(10, 0x84);
    subWord(0x42, 0x0300);
    subWord(0x46, 2);
    subWord(0x4a, 10);
    // Wait for the sector header at 00:02:00, then transfer six bytes from the first block.
    subWord(4, 0x0705);
    emit(0x0c39); emit(2); emit(0xff); emit(0x8007);
    emit(0x66ee);
    cdc(1, 0x42);
    cdc(2, 5);
    cdc(3, 0);
    cdc(4, 0x30);
    cdc(5, 9);
    subWord(4, 0x0706);
    subWord(0x0a, 0x40);
    subWord(6, 0);
    emit(0x0839); emit(7); emit(0xff); emit(0x8004); emit(0x67f6);
    subWord(2, 1);
    emit(0x4e72); emit(0x2700);

    mainWord(gate + 2, 2);
    mainWord(gate, 1);
    constexpr auto deadline = 53'693'175 / 4; // Includes the drive's Play start latency.
    while (cd.nextEvent() < deadline && !cd.diagnostics().stopped && !cd.diagnostics().fault)
        cd.step(cd.nextEvent());
    require(cd.diagnostics().stopped && cd.diagnostics().dmaBytes == 6, "Sub CPU runs sector-to-Word RAM DMA");
    const auto readWord = [&](unsigned address) { return cd.readMain(address, AccessWidth::word, deadline); };
    const auto headerTime = readWord(0x200200);
    const auto headerMode = readWord(0x200202);
    const auto payload = readWord(0x200204);
    if (headerTime != 2 || headerMode != 1 || payload != 0x3100) {
        std::cerr << std::hex << "DMA header=" << headerTime << '/' << headerMode << " payload=" << payload << '\n';
        throw std::runtime_error("Main CPU can read the DMA payload after Word RAM ownership returns");
    }
}

void testDiscRegion(const std::filesystem::path& directory)
{
    const auto cue = directory / "region.cue";
    std::ofstream(cue) << "FILE region.bin BINARY\nTRACK 01 MODE1/2048\nINDEX 01 00:00:00\n";
    std::array<char, 2048> sector{};
    const auto check = [&](std::optional<Region> expected) {
        std::ofstream(directory / "region.bin", std::ios::binary).write(sector.data(), sector.size());
        require(DiscImage::load(cue).bootRegion() == expected, "Mega CD disc boot region");
    };
    check(std::nullopt);
    std::ranges::copy(std::string_view("SEGADISCSYSTEM"), sector.begin());
    check(std::nullopt);
    sector[0x1f0] = 'E';
    sector[0x20b] = static_cast<char>(0xa1);
    check(Region::japan);
    sector[0x1f0] = 'J';
    sector[0x20b] = 0x64;
    check(Region::europe);
    sector[0x1f0] = 'U';
    sector[0x20b] = 0;
    check(Region::northAmerica);
}

int main()
{
    try {
        const auto dir = std::filesystem::current_path() / "m7-fixture";
        std::filesystem::create_directories(dir);
        testDiscRegion(dir);
        {
            std::ofstream bin(dir / "first.bin", std::ios::binary);
            CdSector raw{};
            raw[13] = 2;
            raw[15] = 1;
            raw[16] = 0x31;
            bin.write(reinterpret_cast<const char*>(raw.data()), raw.size());
            raw[16] = 0x42;
            bin.write(reinterpret_cast<const char*>(raw.data()), raw.size());
            bin.write(reinterpret_cast<const char*>(raw.data()), raw.size());
            std::ofstream second(dir / "other file.bin", std::ios::binary);
            second.write(reinterpret_cast<const char*>(raw.data()), 2048);
            std::ofstream cue(dir / "test.cue");
            cue << "FILE first.bin BINARY\nTRACK 01 MODE1/2352\nINDEX 01 00:00:00\n"
                "TRACK 02 AUDIO\nINDEX 00 00:00:01\nINDEX 01 00:00:02\n"
                "FILE \"other file.bin\" BINARY\nTRACK 03 MODE1/2048\nPREGAP 00:00:02\nINDEX 01 00:00:00\n";
        }
        auto disc = DiscImage::load(dir / "test.cue");
        require(disc.tracks().size() == 3 && disc.leadOut() == 6, "TOC and lead-out");
        require(disc.tracks()[1].start == 2 && disc.tracks()[2].start == 5, "Recorded and generated pregaps");
        CdSector sector{};
        require(disc.readData(0, sector) && sector[16] == 0x31, "Raw Mode 1 sector");
        require(!disc.readData(1, sector) && !disc.readData(2, sector), "Audio including INDEX 00");
        require(disc.readData(4, sector) && sector[15] == 1 && sector[16] == 0, "Generated data pregap");
        require(disc.readData(5, sector) && sector[13] == 2 && sector[14] == 5 && sector[32] == 0x42, "Cooked Mode 1 sector");
        require(!disc.readData(6, sector), "Lead-out excluded");
        require(disc.readData(-1, sector) && sector[13] == 1 && sector[14] == 0x74, "Virtual lead-in header before LBA 0");
        testWordRamDma(dir / "test.cue");

        CdDrive drive(std::move(disc));
        drive.reset();
        const auto send = [&](std::array<std::uint8_t, 10> packet) {
            for (unsigned i = 0; i < packet.size(); ++i)
                drive.write(i, packet[i]);
        };
        require(drive.read(0) == 0 && drive.read(8) == 15, "CDD reset packet");
        send({2, 0, 0, 4});
        require(drive.read(0) == 0x0904 && drive.read(2) == 1 && drive.read(4) == 3
            && drive.read(8) == 14, "CDD first/last track and checksum");
        send({2, 0, 0, 5, 0, 3});
        require(drive.read(4) == 2 && drive.read(6) == 0x0805, "CDD track start and data flag");
        send({3, 0, 0, 0, 0, 2});
        for (unsigned i = 0; i < 9; ++i) {
            send({0}); // BIOS polls the drive on the intervening CDD interrupts.
            require(drive.status() == 2 && drive.advance(sector) == CdBlock::none && drive.lba() == 0,
                "CDD reports seeking without advancing the first sector");
        }
        send({0});
        require(drive.status() == 1 && drive.advance(sector) == CdBlock::none && drive.advance(sector) == CdBlock::none
            && drive.lba() == 0, "CDD reports playing before the first sector moves");
        require(drive.status() == 1 && drive.advance(sector) == CdBlock::data && drive.lba() == 1 && sector[16] == 0x31,
            "CDD play supplies Mode 1 data");
        require(drive.advance(sector) == CdBlock::audio && drive.lba() == 2, "CDD routes audio away from CDC");
        send({6});
        require(drive.status() == 4 && drive.advance(sector) == CdBlock::none && drive.lba() == 2, "CDD pause holds position");
        send({7});
        require(drive.status() == 1 && drive.advance(sector) == CdBlock::audio && drive.lba() == 3,
            "CDD resumes audio at the next sector without seeking");

        CdController cdc;
        const auto write = [&](unsigned reg, std::uint8_t value) { cdc.select(reg); cdc.writeRegister(value); };
        const auto read = [&](unsigned reg) { cdc.select(reg); return cdc.readRegister(); };
        require(!cdc.decode(sector), "CDC decoder disabled after reset");
        write(1, 0x62); // DECIEN, DTEIEN, DOUTEN
        write(10, 0x84);
        write(12, 0xcc);
        write(13, 0x36); // next block is $3FFC, body wraps to $0000
        sector[12] = 0;
        sector[13] = 2;
        sector[14] = 0x10;
        sector[15] = 1;
        sector[16] = 0x31;
        require(cdc.decode(sector) && cdc.irq() && !(read(1) & 0x20), "CDC decoder requests interrupt");
        require(read(8) == 0xfc && cdc.readRegister() == 0x3f, "CDC block pointer and auto-increment");
        require(read(15) == 0 && !cdc.irq() && (read(1) & 0x20), "CDC STAT3 acknowledges decoding");
        cdc.setMode(2);
        write(2, 5);
        write(4, 0xfc);
        write(5, 0x3f);
        write(6, 0);
        require((cdc.mode(true) >> 8) == 0x42 && cdc.readHost(false) == 2
            && cdc.readHost(true) == 2 && cdc.readHost(true) == 0x1001,
            "CDC host destination and wrapped header");
        require(cdc.irq() && cdc.readHost(true) == 0x3100 && (cdc.mode(true) >> 8) == 0x82 && cdc.hostBytes() == 6,
            "CDC host payload and transfer completion");
        write(7, 0);
        require(!cdc.irq(), "CDC DTACK clears transfer interrupt");
        cdc.setMode(7);
        cdc.setDmaAddress(0x2345);
        write(2, 1);
        write(3, 0);
        write(4, 0);
        write(5, 0);
        write(6, 0);
        require(cdc.dmaActive() && cdc.dmaAddress() == 0x11a28, "CDC DMA address is in units of eight bytes");
        require(cdc.transferWord() == 0x3100 && !cdc.dmaActive() && cdc.dmaBytes() == 2 && cdc.irq(),
            "CDC DMA ends after the requested bytes");

        std::ofstream(dir / "bad.cue") << "FILE missing.bin BINARY\nTRACK 01 MODE1/2352\nINDEX 01 00:00:00\n";
        try {
            auto bad = DiscImage::load(dir / "bad.cue");
            throw std::logic_error("Missing BIN accepted");
        } catch (const std::runtime_error&) {}
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
