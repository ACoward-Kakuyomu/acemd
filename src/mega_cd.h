#pragma once

#include "cartridge.h"
#include "cd_audio.h"
#include "cd_controller.h"
#include "graphics_asic.h"
#include "cpu/m68000.h"

#include <array>
#include <filesystem>
#include <limits>
#include <vector>

namespace acemd {

class CdBios {
public:
    static constexpr unsigned size = 0x20000;
    static CdBios load(const std::filesystem::path& path, bool persistBram = false);
    static CdBios fromBytes(std::vector<std::uint8_t> bytes);

    Region region() const noexcept { return image_.region(); }
    const std::filesystem::path& bramPath() const noexcept { return bramPath_; }
    std::uint8_t read(std::uint32_t address) const noexcept { return image_.read(address); }

private:
    explicit CdBios(Cartridge image);
    Cartridge image_;
    std::filesystem::path bramPath_;
};

struct CdDiagnostics {
    std::uint32_t pc{};
    std::uint64_t cycles{};
    bool reset{}, busRequested{}, stopped{}, fault{};
    std::uint8_t mainFlags{}, subFlags{};
    bool discMounted{};
    unsigned driveStatus{}, decodedSectors{}, dmaBytes{}, hostBytes{};
    int lba{};
    unsigned graphicsJobs{};
    bool operator==(const CdDiagnostics&) const = default;
};

class MegaCd final : private ace68k::CpuBus {
public:
    static constexpr auto inactive = std::numeric_limits<std::uint64_t>::max();
    explicit MegaCd(CdBios bios, std::optional<DiscImage> disc = {}, Audio* mixer = nullptr);
    MegaCd(const MegaCd&) = delete;
    MegaCd& operator=(const MegaCd&) = delete;

    Region region() const noexcept { return bios_.region(); }
    void reset(std::uint32_t mdClock);
    void saveBram();
    bool initializeBlankBram() noexcept;
    std::span<std::uint8_t> batteryRam() noexcept { return bram_; }
    static bool mapsMain(std::uint32_t address) noexcept;
    static bool mapsWordRam(std::uint32_t address) noexcept { return address >= 0x200000 && address < 0x400000; }
    std::uint16_t readVdpDma(std::uint32_t address) noexcept;
    std::uint16_t readMain(std::uint32_t address, ace68k::AccessWidth width, std::uint64_t tick) noexcept;
    void writeMain(std::uint32_t address, ace68k::AccessWidth width, std::uint16_t value, std::uint64_t tick);
    std::uint64_t nextEvent() const noexcept;
    void step(std::uint64_t tick);
    CdDiagnostics diagnostics() const noexcept;

private:
    friend class StateCodec;

    std::optional<std::uint16_t> read(std::uint32_t address, ace68k::AccessWidth width,
        ace68k::FunctionCode) override;
    bool write(std::uint32_t address, ace68k::AccessWidth width,
        ace68k::FunctionCode, std::uint16_t value) override;
    std::optional<std::uint8_t> acknowledgeInterrupt(unsigned level) override;
    void resetDevices() override;

    std::uint64_t cycleAt(std::uint64_t tick) const noexcept;
    std::uint64_t tickFor(std::uint64_t cycle) const noexcept;
    unsigned interruptLevel() const noexcept;
    bool subCanRun() const noexcept;
    bool dmaCanRun() const noexcept;
    std::uint64_t cddaCycle() const noexcept;
    void mixCdAudio();
    std::uint16_t readGate(unsigned offset, bool main, std::uint64_t tick) const noexcept;
    void writeGate(unsigned offset, bool main, ace68k::AccessWidth width, std::uint16_t value);
    std::uint8_t readMainByte(std::uint32_t address) const noexcept;
    void writeMainByte(std::uint32_t address, std::uint8_t value) noexcept;
    std::uint8_t readSubByte(std::uint32_t address) const noexcept;
    void writeSubByte(std::uint32_t address, std::uint8_t value) noexcept;
    void writeMemoryMode(std::uint8_t value, bool main) noexcept;

    CdBios bios_;
    CdDrive drive_;
    CdController cdc_;
    GraphicsAsic graphics_;
    Audio* mixer_;
    Rf5c164 pcm_;
    CdAudio cdda_;
    PcmFrame pcmLevel_{}, cddaLevel_{};
    std::vector<std::uint8_t> programRam_ = std::vector<std::uint8_t>(0x80000);
    std::vector<std::uint8_t> wordRam_ = std::vector<std::uint8_t>(wordRamSize);
    std::array<std::uint8_t, 0x2000> bram_{};
    std::array<std::uint8_t, 32> mail_{};
    ace68k::M68000 cpu_{*this};
    std::uint64_t tick_{}, nextCpuCycle_{}, cyclesExecuted_{}, timerCycle_{}, stopwatchStart_{};
    std::uint64_t driveCycle_{}, dmaCycle_{}, driveOrigin_{}, driveSlot_{};
    std::uint64_t pcmCycle_{}, cddaFrame_{};
    std::uint32_t mdClock_{};
    unsigned graphicsJobs_{};
    std::uint16_t hintVector_{0xffff};
    std::uint16_t vdpDmaWord_{0xffff};
    std::uint16_t fontBits_{};
    std::uint8_t fontColors_{};
    std::uint8_t writeProtect_{}, programBank_{}, leds_{}, mainFlags_{}, subFlags_{};
    std::uint8_t timer_{}, irqMask_{}, irqPending_{}, priority_{};
    bool reset_{true}, busRequested_{true}, fault_{};
    bool split_{}, ret_{true}, dmna_{}, subOwns2M_{};
    bool driveIrq_{}, driveStarted_{};
    bool bramDirty_{};
};

} // namespace acemd
