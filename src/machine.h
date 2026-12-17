#pragma once

#include "audio.h"
#include "cartridge.h"
#include "cheats.h"
#include "mega_cd.h"
#include "pad.h"
#include "vdp.h"
#include "core/cpu/Z80.h"
#include "cpu/m68000.h"

#include <array>
#include <cstdint>
#include <memory>
#include <span>
#include <string_view>

namespace acemd {

enum class CpuStatus { running, stopped, fault };

struct Diagnostics {
    std::uint64_t ticks;
    std::uint32_t mainPc;
    std::uint16_t soundPc;
    CpuStatus mainStatus;
    bool soundFault;
    std::optional<CdDiagnostics> cd;
    bool operator==(const Diagnostics&) const = default;
};

class Machine final : private ace68k::CpuBus, private smsgg::Z80Memory, private smsgg::Z80Io {
public:
    explicit Machine(Cartridge cartridge);
    explicit Machine(CdBios bios, std::optional<DiscImage> disc = {});
    Machine(const Machine&) = delete;
    Machine& operator=(const Machine&) = delete;

    void reset();
    std::vector<std::uint8_t> saveState(std::string_view mediaIdentity);
    // Returns true when the loaded snapshot uses an older format.
    bool loadState(std::span<const std::uint8_t> bytes, std::string_view mediaIdentity);
    void savePersistentRam();
    bool initializeBlankBram() noexcept { return cd_ && cd_->initializeBlankBram(); }
    std::span<std::uint8_t> batteryRam() noexcept { return cd_ ? cd_->batteryRam() : cartridge_->batteryRam(); }
    void runUntil(std::uint64_t target, std::span<const RamPatch> framePatches = {});
    bool applyWorkRamPatch(RamPatch patch) noexcept { return writeRamPatch(workRam_, patch); }
    Diagnostics diagnostics() const noexcept;
    std::uint32_t clockHz() const noexcept;
    std::uint64_t nextVideoFrameTick() const noexcept;
    const VideoFrame& frame() const noexcept { return vdp_.frame(); }
    void enableInterlacedPresentation() { vdp_.enableInterlacedPresentation(); }
    const VideoFrame& presentationFrame() const noexcept { return vdp_.presentationFrame(); }
    std::span<const PcmFrame> audioFrames() const noexcept { return audio_.frames(); }
    void clearAudioFrames() noexcept { audio_.clearFrames(); }
    void setAnalogSettings(AnalogSettings settings) noexcept
    {
        if (!cd_) {
            settings.cd = AnalogProfile::legacy;
            settings.output = AnalogOutput::md;
        }
        audio_.setAnalogSettings(settings);
    }
    std::span<const std::uint8_t, workRamSize> workRam() const noexcept { return workRam_; }
    void setPadButtons(unsigned port, std::uint16_t buttons) { pads_.at(port).setButtons(buttons); }
    void setPadKind(unsigned port, PadKind kind) { pads_.at(port).setKind(kind); }
    PadKind padKind(unsigned port) const { return pads_.at(port).kind(); }

private:
    friend class StateCodec;

    std::optional<std::uint16_t> read(std::uint32_t address, ace68k::AccessWidth width,
        ace68k::FunctionCode function) override;
    bool write(std::uint32_t address, ace68k::AccessWidth width,
        ace68k::FunctionCode function, std::uint16_t value) override;
    void resetDevices() override;
    std::optional<std::uint8_t> acknowledgeInterrupt(unsigned level) override;

    std::uint8_t read8(std::uint16_t address) override;
    void write8(std::uint16_t address, std::uint8_t value) override;
    std::uint8_t readPort(std::uint16_t, std::uint64_t) override { return 0xff; }
    void writePort(std::uint16_t, std::uint8_t, std::uint64_t) override {}

    std::uint8_t readMain(std::uint32_t address) const noexcept;
    void writeMain(std::uint32_t address, std::uint8_t value);
    bool pal() const noexcept;
    Region region() const noexcept;
    std::uint64_t padTimeout() const noexcept;
    bool mainOwnsSoundBus() const noexcept;

    std::optional<Cartridge> cartridge_;
    Audio audio_;
    std::unique_ptr<MegaCd> cd_;
    Vdp vdp_;
    std::array<PadPort, 2> pads_;
    std::uint8_t expansionData_{};
    std::uint8_t expansionControl_{};
    std::array<std::uint8_t, workRamSize> workRam_{};
    std::array<std::uint8_t, 8192> soundRam_{};
    ace68k::M68000 mainCpu_{*this};
    smsgg::Z80 soundCpu_{{}};
    std::uint64_t ticks_{};
    std::uint64_t nextMain_{};
    std::uint64_t nextSound_{};
    std::uint64_t nextLine_{};
    std::uint32_t soundBank_{};
    CpuStatus mainStatus_{CpuStatus::running};
    bool soundFault_{};
    bool soundReset_{true};
    bool busRequested_{};
};

} // namespace acemd
