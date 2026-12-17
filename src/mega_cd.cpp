#include "mega_cd.h"
#include "save_ram.h"

#include <algorithm>
#include <bit>
#include <stdexcept>
#include <utility>

namespace acemd {
namespace {

using ace68k::AccessWidth;
constexpr std::uint32_t subClock = 12'500'000;
constexpr unsigned timerDivider = 384;
constexpr unsigned dmaWordCycles = 8;
constexpr unsigned mainGate = 0xa12000;
constexpr unsigned subGate = 0xf8000;
constexpr unsigned pcmBase = 0xf0000;
constexpr unsigned bramBase = 0xe0000;
constexpr unsigned bramEnd = 0xe4000;
constexpr unsigned bankSize = 0x20000;
constexpr unsigned wordMask = wordRamMask;

// Empty internal BRAM as formatted by the Japanese Mega CD BIOS 1.00.
constexpr std::array<std::uint8_t, 64> bramFooter{
    '_','_','_','_','_','_','_','_','_','_','_',0,0,0,0,64,
    0,125,0,125,0,125,0,125,0,0,0,0,0,0,0,0,
    'S','E','G','A','_','C','D','_','R','O','M',0,1,0,0,0,
    'R','A','M','_','C','A','R','T','R','I','D','G','E','_','_','_'
};

std::uint16_t selectLane(std::uint16_t value, unsigned address, AccessWidth width) noexcept
{
    if (width == AccessWidth::word)
        return value;
    return (value >> ((address & 1) ? 0 : 8)) & 0xff;
}

unsigned bankWordByte(unsigned bank, unsigned offset) noexcept
{
    // The two chips supply alternating 16-bit words in 2M mode.
    return (offset & ~1u) * 2 + bank * 2 + (offset & 1u);
}

unsigned cellByte(unsigned offset) noexcept
{
    constexpr unsigned starts[] = {0, 0x10000, 0x18000, 0x1c000, 0x1e000};
    constexpr unsigned cellsPerColumn[] = {32, 16, 8, 4, 4};
    const auto band = std::upper_bound(std::begin(starts), std::end(starts), offset) - std::begin(starts) - 1;
    const auto inBand = offset - starts[band];
    const auto bytesPerColumn = cellsPerColumn[band] * 32;
    const auto column = inBand / bytesPerColumn;
    const auto line = (inBand % bytesPerColumn) / 4;
    return starts[band] + line * 256 + column * 4 + inBand % 4;
}

} // namespace

CdBios::CdBios(Cartridge image) : image_(std::move(image))
{
    if (image_.sizeBytes() != size)
        throw std::runtime_error("Mega CD BIOS must be a raw 128 KiB image");
}

CdBios CdBios::load(const std::filesystem::path& path, bool persistBram)
{
    CdBios bios(Cartridge::loadRaw(path));
    if (persistBram) {
        bios.bramPath_ = path;
        bios.bramPath_ += ".brm";
    }
    return bios;
}

CdBios CdBios::fromBytes(std::vector<std::uint8_t> bytes)
{
    return CdBios(Cartridge::fromBytes(std::move(bytes)));
}

MegaCd::MegaCd(CdBios bios, std::optional<DiscImage> disc, Audio* mixer)
    : bios_(std::move(bios)), drive_(std::move(disc)), mixer_(mixer)
{
    loadSaveRam(bios_.bramPath(), bram_, "BRAM");
    initializeBlankBram();
}

bool MegaCd::initializeBlankBram() noexcept
{
    if (!std::ranges::all_of(bram_, [](auto byte) { return byte == 0; }))
        return false;
    std::ranges::copy(bramFooter, bram_.end() - bramFooter.size());
    bramDirty_ = true;
    return true;
}

void MegaCd::saveBram()
{
    if (!bramDirty_ || bios_.bramPath().empty())
        return;
    replaceSaveRam(bios_.bramPath(), bram_, "BRAM");
    bramDirty_ = false;
}

void MegaCd::reset(std::uint32_t mdClock)
{
    mdClock_ = mdClock;
    tick_ = nextCpuCycle_ = cyclesExecuted_ = 0;
    cpu_.state() = {};
    cpu_.setInterruptLevel(0);
    std::ranges::fill(programRam_, 0);
    std::ranges::fill(wordRam_, 0);
    mail_.fill(0);
    hintVector_ = 0xffff;
    vdpDmaWord_ = 0xffff;
    writeProtect_ = programBank_ = mainFlags_ = subFlags_ = leds_ = priority_ = 0;
    reset_ = busRequested_ = ret_ = true;
    fault_ = split_ = dmna_ = subOwns2M_ = false;
    resetDevices();
}

bool MegaCd::mapsMain(std::uint32_t address) noexcept
{
    return address < 0x400000 || (address & 0xffff00) == mainGate;
}

std::uint16_t MegaCd::readVdpDma(std::uint32_t address) noexcept
{
    // A Word RAM read reaches the VDP one DMA request late.
    const auto current = static_cast<std::uint16_t>((readMainByte(address) << 8) | readMainByte(address + 1));
    return std::exchange(vdpDmaWord_, current);
}

std::uint64_t MegaCd::cycleAt(std::uint64_t tick) const noexcept
{
    return (tick / mdClock_) * subClock + (tick % mdClock_) * subClock / mdClock_;
}

std::uint64_t MegaCd::tickFor(std::uint64_t cycle) const noexcept
{
    const auto fraction = ((cycle % subClock) * mdClock_ + subClock - 1) / subClock;
    const auto whole = cycle / subClock;
    return whole > (inactive - fraction) / mdClock_ ? inactive : whole * mdClock_ + fraction;
}

unsigned MegaCd::interruptLevel() const noexcept
{
    const unsigned enabled = irqPending_ & irqMask_;
    return enabled ? std::bit_width(enabled) - 1 : 0;
}

bool MegaCd::subCanRun() const noexcept
{
    return !reset_ && !busRequested_ && !fault_
        && (!cpu_.state().stopped || interruptLevel() > ((cpu_.state().sr >> 8) & 7u));
}

bool MegaCd::dmaCanRun() const noexcept
{
    return cdc_.dmaActive() && (cdc_.destination() == 4
        || (cdc_.destination() == 5 ? !busRequested_ : split_ || subOwns2M_));
}

std::uint64_t MegaCd::cddaCycle() const noexcept
{
    return driveOrigin_ + (cddaFrame_ * subClock + CdAudio::rate - 1) / CdAudio::rate;
}

void MegaCd::mixCdAudio()
{
    if (mixer_)
        mixer_->setCdLevel(pcmLevel_, cddaLevel_, tick_);
}

std::uint64_t MegaCd::nextEvent() const noexcept
{
    const auto cpuTick = subCanRun() ? tickFor(nextCpuCycle_) : inactive;
    const auto timerTick = timer_ ? tickFor(timerCycle_) : inactive;
    const auto driveTick = driveStarted_ ? tickFor(driveCycle_) : inactive;
    const auto dmaTick = dmaCanRun() ? tickFor(std::max(dmaCycle_, cycleAt(tick_) + 1)) : inactive;
    const auto pcmTick = pcm_.playing() ? tickFor(pcmCycle_) : inactive;
    const auto cddaTick = cdda_.pending() ? tickFor(cddaCycle()) : inactive;
    const auto graphicsTick = graphics_.nextEvent() == GraphicsAsic::inactive ? inactive : tickFor(graphics_.nextEvent());
    return std::min({cpuTick, timerTick, driveTick, dmaTick, pcmTick, cddaTick, graphicsTick});
}

void MegaCd::step(std::uint64_t tick)
{
    tick_ = tick;
    const auto cycle = cycleAt(tick);
    bool audioChanged = false;
    if (timer_ && timerCycle_ <= cycle) {
        timerCycle_ += (timer_ + 1u) * timerDivider;
        irqPending_ |= irqMask_ & 8;
    }
    if (driveStarted_ && driveCycle_ <= cycle) {
        cddaFrame_ = driveSlot_ * CdAudio::framesPerSector;
        driveCycle_ = driveOrigin_ + (++driveSlot_ * subClock + sectorsPerSecond - 1) / sectorsPerSecond;
        CdSector sector{};
        const auto block = drive_.advance(sector);
        if (block == CdBlock::audio) {
            cdda_.load(sector);
        } else if (cddaLevel_ != PcmFrame{}) {
            cddaLevel_ = {};
            audioChanged = true;
        }
        if (block != CdBlock::data)
            sector.fill(0);
        if (cdc_.decode(sector))
            irqPending_ |= irqMask_ & 0x20;
        if (driveIrq_)
            irqPending_ |= 0x10;
    }
    if (cdda_.pending() && cddaCycle() <= cycle) {
        cddaLevel_ = cdda_.sample();
        ++cddaFrame_;
        audioChanged = true;
    }
    if (pcm_.playing() && pcmCycle_ <= cycle) {
        pcmLevel_ = pcm_.sample();
        pcmCycle_ += Rf5c164::sampleCycles;
        audioChanged = true;
    }
    if (audioChanged)
        mixCdAudio();
    if (dmaCanRun() && dmaCycle_ <= cycle) {
        const auto offset = cdc_.dmaAddress();
        const bool irq = cdc_.irq();
        const bool lowByte = cdc_.dmaHasLowByte();
        const auto value = cdc_.transferWord();
        if (cdc_.destination() == 4) {
            pcm_.writeWave(offset, static_cast<std::uint8_t>(value >> 8));
            if (lowByte)
                pcm_.writeWave(offset + 1, static_cast<std::uint8_t>(value));
        } else if (cdc_.destination() == 5) {
            programRam_[offset & 0x7ffff] = static_cast<std::uint8_t>(value >> 8);
            programRam_[(offset + 1) & 0x7ffff] = static_cast<std::uint8_t>(value);
        } else {
            const auto index = split_ ? bankWordByte(!ret_, offset & (bankSize - 1)) : offset & wordMask;
            wordRam_[index] = static_cast<std::uint8_t>(value >> 8);
            wordRam_[index + 1] = static_cast<std::uint8_t>(value);
        }
        dmaCycle_ = cycle + dmaWordCycles;
        if (!irq && cdc_.irq())
            irqPending_ |= irqMask_ & 0x20;
    }
    if (graphics_.nextEvent() <= cycle && graphics_.step(std::span<std::uint8_t, wordRamSize>(wordRam_), priority_)) {
        ++graphicsJobs_;
        irqPending_ |= irqMask_ & 2;
    }
    if (!subCanRun() || nextCpuCycle_ > cycle)
        return;

    cpu_.setInterruptLevel(interruptLevel());
    const auto result = cpu_.step();
    fault_ = result.status == ace68k::StepStatus::halted || result.status == ace68k::StepStatus::unimplemented;
    nextCpuCycle_ = cycle + result.cycles;
    cyclesExecuted_ += result.cycles;
}

CdDiagnostics MegaCd::diagnostics() const noexcept
{
    return {cpu_.state().pc, cyclesExecuted_, reset_, busRequested_, cpu_.state().stopped, fault_, mainFlags_, subFlags_,
        drive_.mounted(), drive_.status(), cdc_.decodedSectors(), cdc_.dmaBytes(), cdc_.hostBytes(), drive_.lba(), graphicsJobs_};
}

std::optional<std::uint8_t> MegaCd::acknowledgeInterrupt(unsigned level)
{
    irqPending_ &= static_cast<std::uint8_t>(~(1u << level));
    return ace68k::CpuBus::acknowledgeInterrupt(level);
}

void MegaCd::resetDevices()
{
    timer_ = irqMask_ = irqPending_ = 0;
    timerCycle_ = 0;
    driveIrq_ = driveStarted_ = false;
    drive_.reset();
    cdc_.reset();
    graphics_ = {};
    graphics_.setWordRamAvailable(!split_ && subOwns2M_, cycleAt(tick_));
    graphicsJobs_ = 0;
    fontBits_ = 0;
    fontColors_ = 0;
    dmaCycle_ = 0;
    pcm_ = {};
    cdda_ = {};
    pcmLevel_ = cddaLevel_ = {};
    mixCdAudio();
    stopwatchStart_ = cycleAt(tick_);
}

std::uint16_t MegaCd::readGate(unsigned offset, bool main, std::uint64_t tick) const noexcept
{
    if (offset >= 0x10 && offset < 0x30)
        return static_cast<std::uint16_t>((mail_[offset - 0x10] << 8) | mail_[offset - 0x0f]);
    switch (offset) {
    case 0x00:
        if (main) {
            const auto irq = ((irqMask_ & 4) ? 0x8000 : 0) | ((irqPending_ & 4) ? 0x0100 : 0);
            return static_cast<std::uint16_t>(irq | (busRequested_ ? 2 : 0) | (reset_ ? 0 : 1));
        }
        return static_cast<std::uint16_t>((leds_ << 8) | 1);
    case 0x02: return static_cast<std::uint16_t>((writeProtect_ << 8) | (main ? programBank_ << 6 : priority_ << 3)
        | (split_ ? 4 : 0) | (dmna_ ? 2 : 0) | (ret_ ? 1 : 0));
    case 0x04: return cdc_.mode(main);
    case 0x06: return main ? hintVector_ : 0;
    case 0x0a: return main ? 0xffff : 0;
    case 0x0c: return static_cast<std::uint16_t>(((cycleAt(tick) - stopwatchStart_) / timerDivider) & 0xfff);
    case 0x0e: return static_cast<std::uint16_t>((mainFlags_ << 8) | subFlags_);
    case 0x30: return main ? 0xffff : timer_;
    case 0x32: return main ? 0xffff : irqMask_;
    case 0x36:
        return main ? 0xffff : static_cast<std::uint16_t>((drive_.muted() ? 0x100 : 0) | (driveIrq_ ? 4 : 0));
    case 0x38: case 0x3a: case 0x3c: case 0x3e: case 0x40:
        return main ? 0xffff : drive_.read(offset - 0x38);
    case 0x4c: return main ? 0xffff : fontColors_;
    case 0x4e: return main ? 0xffff : fontBits_;
    case 0x50: case 0x52: case 0x54: case 0x56: {
        if (main)
            return 0xffff;
        const unsigned firstBit = 15 - (offset - 0x50) * 2;
        std::uint16_t pixels{};
        for (unsigned i = 0; i < 4; ++i) {
            const auto bit = (fontBits_ >> (firstBit - i)) & 1u;
            const auto color = (fontColors_ >> (bit * 4)) & 15u;
            pixels = static_cast<std::uint16_t>((pixels << 4) | color);
        }
        return pixels;
    }
    case 0x58: case 0x5a: case 0x5c: case 0x5e: case 0x60: case 0x62: case 0x64: case 0x66:
        return main ? 0xffff : graphics_.read(offset);
    default: return main && offset >= 0x30 ? 0xffff : 0;
    }
}

void MegaCd::writeMemoryMode(std::uint8_t value, bool main) noexcept
{
    if (main) {
        programBank_ = value >> 6;
        if (split_) {
            if (value & 2)
                subOwns2M_ = true;
            else
                dmna_ = true;
        } else if (value & 2) {
            ret_ = false;
            dmna_ = subOwns2M_ = true;
        }
        return;
    }

    const bool newSplit = (value & 4) != 0;
    const bool newRet = (value & 1) != 0;
    priority_ = (value >> 3) & 3;
    if (newSplit) {
        if (!split_ || ret_ != newRet)
            dmna_ = false;
        if (newRet)
            subOwns2M_ = false;
        ret_ = newRet;
    } else {
        if (newRet)
            subOwns2M_ = false;
        ret_ = !subOwns2M_;
        dmna_ = subOwns2M_;
    }
    split_ = newSplit;
}

void MegaCd::writeGate(unsigned offset, bool main, AccessWidth width, std::uint16_t value)
{
    const bool word = width == AccessWidth::word;
    const auto low = static_cast<std::uint8_t>(value);
    const auto high = static_cast<std::uint8_t>(word ? value >> 8 : value);
    const bool even = (offset & 1) == 0;
    if (offset >= 0x10 && offset < 0x30) {
        if ((offset < 0x20) != main)
            return;
        mail_[offset - 0x10] = high;
        if (word)
            mail_[offset - 0x0f] = low;
        return;
    }

    switch (offset & ~1u) {
    case 0x00:
        if (main) {
            if (even && (high & 1))
                irqPending_ |= irqMask_ & 4;
            if (word || !even) {
                const bool releaseReset = reset_ && (low & 1);
                reset_ = (low & 1) == 0;
                busRequested_ = reset_ || (low & 2) != 0;
                if (releaseReset) {
                    cpu_.reset();
                    fault_ = cpu_.state().halted;
                    nextCpuCycle_ = cycleAt(tick_);
                }
            }
        } else {
            if (even)
                leds_ = high & 3;
            if ((word || !even) && !(low & 1))
                resetDevices();
        }
        break;
    case 0x02:
        if (main && even)
            writeProtect_ = high;
        if (!main || word || !even) {
            writeMemoryMode(low, main);
            graphics_.setWordRamAvailable(!split_ && subOwns2M_, cycleAt(tick_));
        }
        break;
    case 0x04:
        if (!main && even) {
            const bool irq = cdc_.irq();
            cdc_.setMode(high);
            if (!irq && cdc_.irq())
                irqPending_ |= irqMask_ & 0x20;
        }
        if (!main && (word || !even))
            cdc_.select(low);
        break;
    case 0x06:
        if (main && word)
            hintVector_ = value;
        if (!main && (word || !even)) {
            const bool active = cdc_.dmaActive();
            const bool irq = cdc_.irq();
            cdc_.writeRegister(low);
            if (!active && cdc_.dmaActive())
                dmaCycle_ = cycleAt(tick_) + dmaWordCycles;
            if (!irq && cdc_.irq())
                irqPending_ |= irqMask_ & 0x20;
        }
        break;
    case 0x0a:
        if (!main && word)
            cdc_.setDmaAddress(value);
        break;
    case 0x0c:
        if (!main && word)
            stopwatchStart_ = cycleAt(tick_);
        break;
    case 0x0e:
        (main ? mainFlags_ : subFlags_) = low;
        break;
    case 0x30:
        if (!main) {
            timer_ = low;
            timerCycle_ = cycleAt(tick_) + (timer_ + 1u) * timerDivider;
        }
        break;
    case 0x32:
        if (!main && (word || !even)) {
            irqMask_ = low & 0x7e;
            if (!(irqMask_ & 2))
                irqPending_ &= ~2u;
        }
        break;
    case 0x34:
        if (!main)
            cdda_.setGain((word ? value : (low << 8) | low) >> 4);
        break;
    case 0x36:
        if (!main && (word || !even)) {
            const bool enabled = (low & 4) != 0;
            if (enabled && !driveStarted_) {
                driveStarted_ = true;
                driveOrigin_ = cycleAt(tick_);
                driveSlot_ = 1;
                driveCycle_ = driveOrigin_ + (subClock + sectorsPerSecond - 1) / sectorsPerSecond;
            }
            driveIrq_ = enabled;
        }
        break;
    case 0x42: case 0x44: case 0x46: case 0x48: case 0x4a:
        if (!main && (offset < 0x4a || word)) {
            if (even)
                drive_.write(offset - 0x42, high);
            if (word || !even)
                drive_.write((offset & ~1u) - 0x41, low);
            if (offset == 0x4a && !drive_.playing()) {
                cdda_.mute();
                if (cddaLevel_ != PcmFrame{}) {
                    cddaLevel_ = {};
                    mixCdAudio();
                }
            }
        }
        break;
    case 0x4c:
        if (!main)
            fontColors_ = low;
        break;
    case 0x4e:
        if (!main) {
            if (word)
                fontBits_ = value;
            else if (even)
                fontBits_ = static_cast<std::uint16_t>((fontBits_ & 0xff) | (high << 8));
            else
                fontBits_ = static_cast<std::uint16_t>((fontBits_ & 0xff00) | low);
        }
        break;
    case 0x58:
        if (!main && (word || !even))
            graphics_.write(0x58, low, cycleAt(tick_));
        break;
    case 0x5a: case 0x5c: case 0x5e: case 0x60: case 0x62: case 0x64: case 0x66:
        if (!main) {
            const auto data = word ? value : static_cast<std::uint16_t>((low << 8) | low);
            graphics_.write(offset & ~1u, data, cycleAt(tick_));
        }
        break;
    }
}

std::uint8_t MegaCd::readMainByte(std::uint32_t address) const noexcept
{
    const auto offset = address & wordMask;
    if (address < 0x200000) {
        if (offset < CdBios::size) {
            if ((offset & ~1u) == 0x72)
                return static_cast<std::uint8_t>(selectLane(hintVector_, offset, AccessWidth::byte));
            return bios_.read(offset);
        }
        return busRequested_ ? programRam_[programBank_ * bankSize + (offset & (bankSize - 1))] : 0xff;
    }

    if (!split_)
        return subOwns2M_ ? 0xff : wordRam_[offset];
    const auto index = offset < bankSize ? offset : cellByte(offset - bankSize);
    return wordRam_[bankWordByte(ret_, index)];
}

void MegaCd::writeMainByte(std::uint32_t address, std::uint8_t value) noexcept
{
    const auto offset = address & wordMask;
    if (address < 0x200000) {
        if (offset >= CdBios::size && busRequested_)
            programRam_[programBank_ * bankSize + (offset & (bankSize - 1))] = value;
    } else if (split_) {
        const auto index = offset < bankSize ? offset : cellByte(offset - bankSize);
        wordRam_[bankWordByte(ret_, index)] = value;
    } else if (!subOwns2M_) {
        wordRam_[offset] = value;
    }
}

std::uint8_t MegaCd::readSubByte(std::uint32_t address) const noexcept
{
    if (address < 0x80000)
        return programRam_[address];
    if (address >= bramBase && address < bramEnd)
        return (address & 1) ? bram_[(address - bramBase) / 2] : 0xff;
    if (!split_)
        return address < 0xc0000 && subOwns2M_ ? wordRam_[address & wordMask] : 0xff;
    if (address >= 0xe0000)
        return 0xff;
    if (address >= 0xc0000)
        return wordRam_[bankWordByte(!ret_, address - 0xc0000)];
    const auto packed = wordRam_[bankWordByte(!ret_, (address - 0x80000) / 2)];
    return (packed >> ((address & 1) ? 0 : 4)) & 15;
}

void MegaCd::writeSubByte(std::uint32_t address, std::uint8_t value) noexcept
{
    if (address < 0x80000) {
        if (address >= writeProtect_ * 512u)
            programRam_[address] = value;
    } else if (address >= bramBase && address < bramEnd) {
        auto& byte = bram_[(address - bramBase) / 2];
        if ((address & 1) && byte != value) {
            byte = value;
            bramDirty_ = true;
        }
    } else if (!split_) {
        if (address < 0xc0000 && subOwns2M_)
            wordRam_[address & wordMask] = value;
    } else if (address >= 0xc0000) {
        if (address < 0xe0000)
            wordRam_[bankWordByte(!ret_, address - 0xc0000)] = value;
    } else {
        auto& packed = wordRam_[bankWordByte(!ret_, (address - 0x80000) / 2)];
        const auto shift = (address & 1) ? 0 : 4;
        writeWordRamDot(packed, shift, value & 15, priority_);
    }
}

std::uint16_t MegaCd::readMain(std::uint32_t address, AccessWidth width, std::uint64_t tick) noexcept
{
    if (address >= mainGate) {
        if ((address & 0x3f) == 8 && width == AccessWidth::word) {
            const bool irq = cdc_.irq();
            const auto value = cdc_.readHost(true);
            if (!irq && cdc_.irq())
                irqPending_ |= irqMask_ & 0x20;
            return value;
        }
        return selectLane(readGate(address & 0x3e, true, tick), address, width);
    }
    const auto high = readMainByte(address);
    return width == AccessWidth::word ? static_cast<std::uint16_t>((high << 8) | readMainByte(address + 1)) : high;
}

void MegaCd::writeMain(std::uint32_t address, AccessWidth width, std::uint16_t value, std::uint64_t tick)
{
    const bool word = width == AccessWidth::word;
    if (address >= mainGate) {
        tick_ = tick;
        writeGate(address & 0x3f, true, width, value);
    } else {
        writeMainByte(address, static_cast<std::uint8_t>(word ? value >> 8 : value));
        if (word)
            writeMainByte(address + 1, static_cast<std::uint8_t>(value));
    }
}

std::optional<std::uint16_t> MegaCd::read(std::uint32_t address, AccessWidth width, ace68k::FunctionCode)
{
    address &= 0xfffff;
    if (address >= subGate) {
        const auto offset = address & 0x1ff;
        if (offset == 7 || (offset == 6 && width == AccessWidth::word))
            return cdc_.readRegister();
        if (offset == 8 && width == AccessWidth::word) {
            const bool irq = cdc_.irq();
            const auto value = cdc_.readHost(false);
            if (!irq && cdc_.irq())
                irqPending_ |= irqMask_ & 0x20;
            return value;
        }
        return selectLane(readGate(offset & ~1u, false, tick_), address, width);
    }
    if (address >= pcmBase)
        return width == AccessWidth::word || (address & 1) ? pcm_.read((address >> 1) & 0x1fff) : 0xff;
    const auto high = readSubByte(address);
    return width == AccessWidth::word ? static_cast<std::uint16_t>((high << 8) | readSubByte(address + 1)) : high;
}

bool MegaCd::write(std::uint32_t address, AccessWidth width, ace68k::FunctionCode, std::uint16_t value)
{
    address &= 0xfffff;
    const bool word = width == AccessWidth::word;
    if (address >= subGate) {
        writeGate(address & 0x1ff, false, width, value);
    } else if (address >= pcmBase) {
        if (word || (address & 1)) {
            const bool playing = pcm_.playing();
            pcm_.write((address >> 1) & 0x1fff, static_cast<std::uint8_t>(value));
            if (!playing && pcm_.playing()) {
                const auto cycle = cycleAt(tick_);
                pcmCycle_ = (cycle / Rf5c164::sampleCycles + 1) * Rf5c164::sampleCycles;
            } else if (playing && !pcm_.playing()) {
                pcmLevel_ = {};
                mixCdAudio();
            }
        }
    } else {
        writeSubByte(address, static_cast<std::uint8_t>(word ? value >> 8 : value));
        if (word)
            writeSubByte(address + 1, static_cast<std::uint8_t>(value));
    }
    return true;
}

} // namespace acemd
