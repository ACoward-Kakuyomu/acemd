#include "machine.h"

#include <algorithm>
#include <limits>
#include <utility>

namespace acemd {
namespace {

constexpr std::uint32_t addressMask = 0xffffff;
constexpr std::uint32_t ramBase = 0xe00000;
constexpr std::uint32_t soundBase = 0xa00000;
constexpr std::uint32_t soundEnd = 0xa10000;
constexpr std::uint32_t soundWindowMask = 0x7fff;
constexpr std::uint32_t busRequest = 0xa11100;
constexpr std::uint32_t soundReset = 0xa11200;
constexpr std::uint32_t versionPort = 0xa10001;
constexpr std::uint32_t padData = 0xa10003;
constexpr std::uint32_t padControl = 0xa10009;
constexpr std::uint64_t mainDivider = Audio::fmDivider;
constexpr std::uint64_t soundDivider = Audio::psgDivider;
constexpr auto inactive = std::numeric_limits<std::uint64_t>::max();

bool isVdpPort(std::uint32_t address) noexcept
{
    return (address & 0xe700f0) == 0xc00000;
}

std::uint64_t advance(std::uint64_t tick, std::uint64_t delta) noexcept
{
    return tick + std::min(delta, inactive - tick);
}

} // namespace

Machine::Machine(Cartridge cartridge) : cartridge_(std::move(cartridge))
{
    pads_[1].setKind(PadKind::three);
    reset();
}

Machine::Machine(CdBios bios, std::optional<DiscImage> disc)
    : cd_(std::make_unique<MegaCd>(std::move(bios), std::move(disc), &audio_))
{
    pads_[1].setKind(PadKind::three);
    reset();
}

void Machine::reset()
{
    if (cartridge_)
        cartridge_->reset();
    audio_.reset(clockHz());
    if (cd_)
        cd_->reset(clockHz());
    workRam_.fill(0);
    soundRam_.fill(0);
    ticks_ = 0;
    nextMain_ = 0;
    nextSound_ = 0;
    nextLine_ = 0;
    vdp_.reset();
    soundReset_ = true;
    for (auto& pad : pads_)
        pad.reset();
    expansionData_ = expansionControl_ = 0;
    mainStatus_ = CpuStatus::running;
    // A machine power cycle starts with fresh registers. The guest RESET line uses the core's reset.
    soundCpu_.restoreState({});
    resetDevices();
    mainCpu_.state() = {};
    mainCpu_.setInterruptLevel(0);
    mainCpu_.reset();
    if (mainCpu_.state().halted)
        mainStatus_ = CpuStatus::fault;
}

void Machine::resetDevices()
{
    if (!soundReset_)
        audio_.resetFm(ticks_);
    soundCpu_.reset();
    soundBank_ = 0;
    soundReset_ = true;
    busRequested_ = false;
    soundFault_ = false;
}

void Machine::savePersistentRam()
{
    if (cd_)
        cd_->saveBram();
    else if (cartridge_)
        cartridge_->saveSram();
}

void Machine::runUntil(std::uint64_t target, std::span<const RamPatch> framePatches)
{
    const bool palTiming = pal();
    while (ticks_ < target) {
        const auto irq = vdp_.interruptLevel();
        const auto interruptMask = (mainCpu_.state().sr >> 8) & 7u;
        const bool mainReady = mainStatus_ == CpuStatus::running
            || (mainStatus_ == CpuStatus::stopped && irq > interruptMask);
        const auto main = mainReady && !vdp_.holdsCpu() ? std::max(ticks_, nextMain_) : inactive;
        auto sound = inactive;
        if (!soundReset_ && !busRequested_ && !soundFault_) {
            const auto phase = ticks_ % soundDivider;
            const auto boundary = phase == 0 ? ticks_ : advance(ticks_, soundDivider - phase);
            sound = std::max(nextSound_, boundary);
        }
        const auto transfer = vdp_.nextTransfer();
        auto cdEvent = cd_ ? cd_->nextEvent() : inactive;
        cdEvent = std::max(ticks_, cdEvent);
        const auto event = std::min({main, sound, nextLine_, transfer, cdEvent});
        if (event >= target) {
            ticks_ = target;
            break;
        }

        ticks_ = event;
        // Raster sampling precedes transfers, then 68000 and Z80 instructions at this tick.
        if (event == nextLine_) {
            const auto frame = vdp_.frame().number;
            vdp_.scanline(palTiming);
            if (!framePatches.empty() && frame != vdp_.frame().number) {
                for (const auto patch : framePatches)
                    applyWorkRamPatch(patch);
            }
            nextLine_ = advance(ticks_, Vdp::ticksPerLine);
        } else if (event == transfer) {
            std::uint16_t word{};
            if (const auto source = vdp_.dmaBusAddress()) {
                word = cd_ && MegaCd::mapsWordRam(*source) ? cd_->readVdpDma(*source)
                    : static_cast<std::uint16_t>((readMain(*source) << 8) | readMain(*source + 1));
            }
            vdp_.stepTransfer(ticks_, word);
        } else if (event == main) {
            mainCpu_.setInterruptLevel(irq);
            const auto result = mainCpu_.step();
            if (result.status == ace68k::StepStatus::unimplemented || result.status == ace68k::StepStatus::halted)
                mainStatus_ = CpuStatus::fault;
            else if (mainCpu_.state().stopped)
                mainStatus_ = CpuStatus::stopped;
            else
                mainStatus_ = CpuStatus::running;
            nextMain_ = advance(ticks_, result.cycles * mainDivider);
        } else if (event != sound) {
            cd_->step(ticks_);
        } else if (vdp_.soundInterrupt() && soundCpu_.canAcceptMaskableInterrupt()) {
            constexpr std::array<std::uint8_t, 1> vector{0xff};
            const auto cycles = soundCpu_.acceptInterrupt(vector, this, this, ticks_ / soundDivider);
            if (cycles)
                nextSound_ = advance(ticks_, *cycles * soundDivider);
            else
                soundFault_ = true;
        } else {
            const auto result = soundCpu_.step(*this, *this, ticks_ / soundDivider);
            if (const auto* cycles = std::get_if<std::uint32_t>(&result))
                nextSound_ = advance(ticks_, *cycles * soundDivider);
            else
                soundFault_ = true;
        }
    }
    audio_.advanceTo(ticks_);
}

std::optional<std::uint8_t> Machine::acknowledgeInterrupt(unsigned level)
{
    vdp_.acknowledge(level);
    return ace68k::CpuBus::acknowledgeInterrupt(level);
}

Diagnostics Machine::diagnostics() const noexcept
{
    return {ticks_, mainCpu_.state().pc, soundCpu_.registers().pc, mainStatus_, soundFault_,
        cd_ ? std::optional{cd_->diagnostics()} : std::nullopt};
}

std::uint32_t Machine::clockHz() const noexcept
{
    return pal() ? 53'203'424 : 53'693'175;
}

std::uint64_t Machine::nextVideoFrameTick() const noexcept
{
    // runUntil processes events strictly before its target.
    return advance(nextLine_, vdp_.linesUntilFrame(pal()) * Vdp::ticksPerLine + 1);
}

bool Machine::pal() const noexcept
{
    return region() == Region::europe || region() == Region::japanPal;
}

Region Machine::region() const noexcept
{
    return cd_ ? cd_->region() : cartridge_->region();
}

std::uint64_t Machine::padTimeout() const noexcept
{
    return static_cast<std::uint64_t>(clockHz()) * 3 / 2000;
}

bool Machine::mainOwnsSoundBus() const noexcept
{
    return busRequested_ && (soundReset_ || nextSound_ <= ticks_);
}

std::uint8_t Machine::readMain(std::uint32_t address) const noexcept
{
    if (cd_ && MegaCd::mapsMain(address))
        return static_cast<std::uint8_t>(cd_->readMain(address, ace68k::AccessWidth::byte, ticks_));
    if (cartridge_ && address < Cartridge::addressSpace)
        return cartridge_->read(address);
    if (address >= ramBase)
        return workRam_[address & 0xffff];
    if (address >= 0xa10000 && address <= padControl + 4)
        address |= 1; // The I/O chip drives both byte lanes for reads.
    if (address == padData || address == padData + 2)
        return pads_[(address - padData) / 2].data(ticks_, padTimeout());
    if (address == padControl || address == padControl + 2)
        return pads_[(address - padControl) / 2].control();
    if (address == padData + 4)
        return (expansionData_ & expansionControl_) | (0x7f & ~expansionControl_);
    if (address == padControl + 4)
        return expansionControl_;
    if (address == versionPort) {
        switch (region()) {
        case Region::japan: return 0x20;
        case Region::northAmerica: return 0xa0;
        case Region::europe: return 0xe0;
        case Region::japanPal: return 0x60;
        }
    }
    return 0xff;
}

void Machine::writeMain(std::uint32_t address, std::uint8_t value)
{
    if (cd_ && MegaCd::mapsMain(address))
        cd_->writeMain(address, ace68k::AccessWidth::byte, value, ticks_);
    else if (cartridge_ && (address < Cartridge::addressSpace || address == Cartridge::sramControl))
        cartridge_->write(address, value);
    else if (address >= ramBase)
        workRam_[address & 0xffff] = value;
    else if (address == padData || address == padData + 2)
        pads_[(address - padData) / 2].writeData(value, ticks_, padTimeout());
    else if (address == padControl || address == padControl + 2)
        pads_[(address - padControl) / 2].writeControl(value, ticks_, padTimeout());
    else if (address == padData + 4)
        expansionData_ = value;
    else if (address == padControl + 4)
        expansionControl_ = value;
    else if ((address & 0xe700f9) == 0xc00011)
        audio_.writePsg(value, ticks_);
}

std::optional<std::uint16_t> Machine::read(std::uint32_t address, ace68k::AccessWidth width,
    ace68k::FunctionCode)
{
    address &= addressMask;
    const bool word = width == ace68k::AccessWidth::word;
    if (word && (address & 1))
        return std::nullopt;

    if (cd_ && MegaCd::mapsMain(address))
        return cd_->readMain(address, width, ticks_);
    if (isVdpPort(address)) {
        const auto value = (address & 8) ? vdp_.counters(ticks_)
            : (address & 4) ? vdp_.readControl(ticks_) : vdp_.readData(ticks_);
        return word ? value : static_cast<std::uint16_t>((value >> ((address & 1) ? 0 : 8)) & 0xff);
    }
    if (address >= soundBase && address < soundEnd) {
        // The 68000 cannot reach its own address space through the Z80 bank window.
        const auto value = mainOwnsSoundBus() && address < soundBase + 0x8000
            ? read8(static_cast<std::uint16_t>(address)) : std::uint8_t{0xff};
        return word ? static_cast<std::uint16_t>(value * 0x101u) : value;
    }
    if (address == busRequest) {
        const auto value = mainOwnsSoundBus() ? 0xfe : 0xff;
        return static_cast<std::uint16_t>(word ? (value << 8) | 0xff : value);
    }

    const auto high = readMain(address);
    return word ? static_cast<std::uint16_t>((high << 8) | readMain(address + 1)) : high;
}

bool Machine::write(std::uint32_t address, ace68k::AccessWidth width, ace68k::FunctionCode,
    std::uint16_t value)
{
    address &= addressMask;
    const bool word = width == ace68k::AccessWidth::word;
    if (word && (address & 1))
        return false;

    if (cd_ && MegaCd::mapsMain(address)) {
        cd_->writeMain(address, width, value, ticks_);
        return true;
    }
    const auto high = static_cast<std::uint8_t>(word ? value >> 8 : value);
    if (isVdpPort(address)) {
        if (address & 8)
            return true; // H/V counter is read-only.
        const auto data = word ? value : static_cast<std::uint16_t>(high * 0x101u);
        if (address & 4)
            vdp_.writeControl(data, ticks_);
        else
            vdp_.writeData(data, ticks_);
    } else if (address >= soundBase && address < soundEnd) {
        if (mainOwnsSoundBus() && address < soundBase + 0x8000)
            write8(static_cast<std::uint16_t>(address), high);
    } else if (address == busRequest) {
        busRequested_ = (high & 1) != 0;
    } else if (address == soundReset) {
        const bool asserted = (high & 1) == 0;
        if (asserted && !soundReset_) {
            soundCpu_.reset();
            audio_.resetFm(ticks_);
            soundFault_ = false;
            nextSound_ = ticks_;
        }
        soundReset_ = asserted;
    } else {
        writeMain(address, high);
        if (word)
            writeMain(address + 1, static_cast<std::uint8_t>(value));
    }
    return true;
}

std::uint8_t Machine::read8(std::uint16_t address)
{
    if (address < 0x4000)
        return soundRam_[address & 0x1fff];
    if (address < 0x6000 && !soundReset_)
        return audio_.readFm(address & 3, ticks_);
    if (address >= 0x8000)
        return readMain(soundBank_ | (address & soundWindowMask));
    return 0xff;
}

void Machine::write8(std::uint16_t address, std::uint8_t value)
{
    if (address < 0x4000)
        soundRam_[address & 0x1fff] = value;
    else if (address < 0x6000 && !soundReset_)
        audio_.writeFm(address & 3, value, ticks_);
    else if (address >= 0x8000)
        writeMain(soundBank_ | (address & soundWindowMask), value);
    else if (address >= 0x6000 && address < 0x6100)
        soundBank_ = ((soundBank_ >> 1) & ~soundWindowMask) | (static_cast<std::uint32_t>(value & 1) << 23);
    else if ((address & 0xfff9) == 0x7f11)
        audio_.writePsg(value, ticks_);
}

} // namespace acemd
