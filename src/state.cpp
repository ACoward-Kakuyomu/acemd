#include "machine.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <stdexcept>
#include <type_traits>

namespace acemd {
namespace {

using Bytes = std::vector<std::uint8_t>;
constexpr std::array<std::uint8_t, 3> signature{'A', 'M', 'D'};
constexpr std::uint8_t firstSnapshotVersion = 2;
constexpr std::uint8_t fontExpansionVersion = 3;
constexpr std::uint8_t interlaceVersion = 4;
constexpr std::uint8_t spriteMaskVersion = 5;
constexpr std::uint8_t spriteCacheVersion = 6;
constexpr std::uint8_t vramReadVersion = 7;
constexpr std::uint8_t analogAudioVersion = 8;
constexpr std::uint8_t analogRoutingVersion = 9;
constexpr std::uint8_t analogBoardVersion = 10;
constexpr std::uint8_t analogOutputVersion = 11;
constexpr std::uint8_t unfilteredProfileVersion = 12;
constexpr std::uint8_t cdSendCompensationVersion = 13;
constexpr auto stateVersion = cdSendCompensationVersion;
constexpr auto headerSize = signature.size() + 1;
constexpr auto maxTick = static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max());

void require(bool valid, const char* message)
{
    if (!valid)
        throw std::runtime_error(message);
}

std::uint64_t checksum(std::span<const std::uint8_t> bytes, std::string_view media)
{
    std::uint64_t result = 14695981039346656037ull;
    for (const auto c : media)
        result = (result ^ static_cast<std::uint8_t>(c)) * 1099511628211ull;
    for (const auto b : bytes)
        result = (result ^ b) * 1099511628211ull;
    return result;
}

// A single field order is used for both writing and reading. The state contains no
// host pointers, object padding, file handles, or sizes used to allocate guest RAM.
class Archive {
public:
    explicit Archive(Bytes& out) : output_(&out) {}
    explicit Archive(std::span<const std::uint8_t> in) : input_(in) {}
    bool reading() const noexcept { return output_ == nullptr; }
    bool done() const noexcept { return input_.empty(); }

    template<class T>
    void field(T& value)
    {
        if constexpr (std::is_same_v<T, bool>) {
            std::uint8_t byte = value;
            field(byte);
            require(byte <= 1, "Invalid state boolean");
            value = byte != 0;
        } else if constexpr (std::is_same_v<T, double>) {
            auto bits = std::bit_cast<std::uint64_t>(value);
            field(bits);
            value = std::bit_cast<double>(bits);
        } else {
            static_assert(std::is_integral_v<T>);
            using U = std::make_unsigned_t<T>;
            auto bits = std::bit_cast<U>(value);
            if (reading()) {
                require(input_.size() >= sizeof(T), "Truncated machine state");
                std::uint64_t decoded{};
                for (unsigned i = 0; i < sizeof(T); ++i)
                    decoded |= std::uint64_t(input_[i]) << (8 * i);
                value = std::bit_cast<T>(static_cast<U>(decoded));
                input_ = input_.subspan(sizeof(T));
            } else {
                for (unsigned i = 0; i < sizeof(T); ++i)
                    output_->push_back(static_cast<std::uint8_t>(bits >> (8 * i)));
            }
        }
    }

    template<class T, std::size_t N>
    void field(std::array<T, N>& values)
    {
        if constexpr (std::is_same_v<T, std::uint8_t>)
            block(values);
        else
            for (auto& value : values)
                field(value);
    }

    template<class... Fields>
    void operator()(Fields&... values) { (field(values), ...); }

    template<class E>
    void enumeration(E& value, E maximum)
    {
        std::uint8_t number = static_cast<std::uint8_t>(value);
        field(number);
        require(number <= static_cast<std::uint8_t>(maximum), "Invalid state mode");
        value = static_cast<E>(number);
    }

    void block(std::span<std::uint8_t> data)
    {
        if (reading()) {
            require(input_.size() >= data.size(), "Truncated machine state");
            std::ranges::copy(input_.first(data.size()), data.begin());
            input_ = input_.subspan(data.size());
        } else {
            output_->insert(output_->end(), data.begin(), data.end());
        }
    }

private:
    Bytes* output_{};
    std::span<const std::uint8_t> input_;
};

void cpuState(Archive& ar, ace68k::M68000& cpu)
{
    auto& s = cpu.state();
    auto irq = cpu.interruptState();
    ar(s.d, s.a, s.usp, s.ssp, s.pc, s.sr, s.halted, s.stopped, s.tracePending, s.prefetch,
        s.prefetchAddress, s.prefetched, irq.level, irq.pendingLevelSeven);
    require(s.prefetched <= s.prefetch.size() && irq.level <= 7, "Invalid MC68000 state");
    if (ar.reading())
        cpu.restoreInterruptState(irq);
}

void cpuState(Archive& ar, smsgg::Z80& cpu)
{
    auto s = cpu.captureState();
    auto& r = s.registers;
    ar(r.af, r.bc, r.de, r.hl, r.afAlternate, r.bcAlternate, r.deAlternate, r.hlAlternate,
        r.ix, r.iy, r.sp, r.pc, r.i, r.r, s.iff1, s.iff2, s.halted, s.flagsModified, s.ldAir,
        s.eiDelay, s.interruptMode, s.memptr);
    require(s.eiDelay <= 1 && s.interruptMode <= 2, "Invalid Z80 state");
    if (ar.reading())
        cpu.restoreState(s);
}

void frameState(Archive& ar, VideoFrame& frame, bool supportsInterlace)
{
    ar(frame.width, frame.height, frame.number);
    require((frame.width == 256 || frame.width == VideoFrame::maxWidth)
        && (frame.height == 224 || frame.height == VideoFrame::maxFieldHeight
            || (supportsInterlace && (frame.height == 448 || frame.height == VideoFrame::maxHeight))),
        "Invalid VDP frame dimensions");
    const auto pixels = std::span(frame.pixels);
    const auto count = supportsInterlace ? pixels.size() : VideoFrame::maxWidth * VideoFrame::maxFieldHeight;
    for (auto& pixel : pixels.first(count))
        ar(pixel);
    if (ar.reading() && !supportsInterlace)
        std::ranges::fill(pixels.subspan(count), 0xff000000u);
}

void psgState(Archive& ar, smsgg::Psg& psg)
{
    auto s = psg.captureState();
    ar(s.tones, s.volumes, s.counters, s.outputs, s.selected, s.noise, s.stereo, s.divider,
        s.noiseCounter, s.lfsr, s.noisePhase, s.noiseOutput);
    require(s.selected <= 7 && s.noise <= 7 && s.divider < 16 && s.noiseCounter && s.noiseCounter <= 128
        && std::ranges::all_of(s.volumes, [](auto v) { return v <= 15; })
        && std::ranges::all_of(s.tones, [](auto v) { return v <= 1023; })
        && std::ranges::all_of(s.counters, [](auto v) { return v && v <= 1023; }),
        "Invalid PSG state");
    if (ar.reading())
        psg.restoreState(s);
}

void fmState(Archive& ar, ymfm::ym2612& fm)
{
    // The native codec defines the chip and engine layout. These offsets are
    // the address, prescale and envelope state fields in the pinned YM2612 codec.
    constexpr unsigned addressHigh = 1;
    constexpr unsigned clockPrescale = 10;
    constexpr unsigned operatorBytes = 10;
    constexpr unsigned envelopeState = 6;
    Bytes bytes;
    ymfm::ymfm_saved_state capture(bytes, true);
    fm.save_restore(capture);
    ar.block(bytes);
    if (ar.reading()) {
        require(bytes[addressHigh] <= 1 && bytes[clockPrescale] == ymfm::opna_registers::DEFAULT_PRESCALE,
            "Invalid YM2612 address or prescale");
        const auto operators = bytes.size() - ymfm::opna_registers::OPERATORS * operatorBytes;
        for (unsigned i = 0; i < ymfm::opna_registers::OPERATORS; ++i) {
            const auto envelope = bytes[operators + i * operatorBytes + envelopeState];
            require(envelope >= ymfm::EG_ATTACK && envelope <= ymfm::EG_RELEASE,
                "Invalid YM2612 envelope state");
        }
        ymfm::ymfm_saved_state restore(bytes, false);
        fm.save_restore(restore);
    }
}

} // namespace

class StateCodec {
public:
    static void machine(Archive& ar, Machine& m, std::uint8_t version)
    {
        std::uint32_t clock = m.clockHz();
        bool cd = m.cd_ != nullptr;
        bool disc = cd && m.cd_->drive_.mounted();
        const auto profileClock = clock;
        const auto profileCd = cd;
        const auto profileDisc = disc;
        ar(clock, cd, disc);
        require(clock == profileClock && cd == profileCd && disc == profileDisc, "Snapshot media profile differs");
        ar(m.ticks_, m.nextMain_, m.nextSound_, m.nextLine_, m.soundBank_, m.soundFault_, m.soundReset_, m.busRequested_,
            m.expansionData_, m.expansionControl_, m.workRam_, m.soundRam_);
        ar.enumeration(m.mainStatus_, CpuStatus::fault);
        require(m.ticks_ <= maxTick && m.nextLine_ >= m.ticks_ && m.nextLine_ - m.ticks_ <= Vdp::ticksPerLine
            && (m.soundBank_ & ~0xff8000u) == 0, "Invalid machine clock or bank");
        cpuState(ar, m.mainCpu_);
        cpuState(ar, m.soundCpu_);
        vdp(ar, m.vdp_, version);
        for (auto& pad : m.pads_) {
            ar.enumeration(pad.kind_, PadKind::six);
            ar(pad.buttons_, pad.control_, pad.latch_, pad.phase_, pad.lastEdge_);
            require(pad.buttons_ < 0x1000 && pad.phase_ <= 3 && pad.lastEdge_ <= m.ticks_, "Invalid pad state");
        }

        if (cd) {
            megaCd(ar, *m.cd_, m.ticks_);
        } else {
            auto& cart = *m.cartridge_;
            auto size = static_cast<std::uint32_t>(cart.sram_.size());
            ar(size, cart.sramMapped_, cart.sramProtected_);
            require(size == cart.sram_.size() && (size || (!cart.sramMapped_ && !cart.sramProtected_)),
                "Invalid cartridge RAM state");
            ar.block(cart.sram_);
        }
        audio(ar, m.audio_, m.ticks_, version, m.cd_ ? m.cd_->pcmLevel_ : PcmFrame{});
        if (cd) {
            if (version >= fontExpansionVersion) {
                ar(m.cd_->fontBits_, m.cd_->fontColors_);
            } else {
                m.cd_->fontBits_ = 0;
                m.cd_->fontColors_ = 0;
            }
        }
        analogAudio(ar, m.audio_.analog_, version);
    }

    static void loaded(Machine& m)
    {
        m.audio_.clearFrames();
        m.vdp_.invalidatePresentation();
        if (m.cd_) {
            if (!m.cd_->bios_.bramPath().empty())
                m.cd_->bramDirty_ = true;
        } else if (!m.cartridge_->sramPath_.empty()) {
            m.cartridge_->sramDirty_ = true;
        }
    }

private:
    static void vdp(Archive& ar, Vdp& v, std::uint8_t version)
    {
        ar(v.vram_, v.cram_, v.vsram_, v.registers_, v.address_, v.code_, v.pending_, v.line_, v.nextTransfer_);
        auto count = static_cast<std::uint8_t>(v.fifo_.size());
        ar(count);
        // The scheduler checks FIFO backpressure between CPU instructions.
        // MOVEM.L can enqueue 32 words and a fault frame up to 7 more.
        constexpr unsigned maxFifoWords = Vdp::fifoCapacity - 1 + 32 + 7;
        require(count <= maxFifoWords, "Invalid VDP FIFO length");
        if (ar.reading())
            v.fifo_.clear();
        for (unsigned i = 0; i < count; ++i) {
            Vdp::TransferWord word{};
            if (!ar.reading())
                word = v.fifo_[i];
            ar(word.address, word.value, word.target);
            require(word.target <= 15, "Invalid VDP FIFO target");
            if (ar.reading())
                v.fifo_.push_back(word);
        }
        auto& dma = v.dma_;
        ar.enumeration(dma.mode, Vdp::DmaMode::copy);
        ar(dma.remaining, dma.source, dma.destination, dma.bank, dma.increment, dma.target, dma.fill,
            v.readWaiting_, v.pal_, v.vBlank_, v.hPending_, v.vPending_, v.spriteOverflow_, v.spriteCollision_,
            v.rasterLine_, v.hCounter_);
        require(v.code_ <= 63 && v.line_ < 313 && v.rasterLine_ < 313 && v.hCounter_ <= 255
            && dma.remaining <= 65536 && dma.target <= 15, "Invalid VDP counters");
        const bool supportsInterlace = version >= interlaceVersion;
        if (supportsInterlace) {
            ar.enumeration(v.interlace_, Vdp::Interlace::doubleResolution);
            ar(v.oddField_);
            ar.enumeration(v.front_.field, VideoFrame::Field::odd);
        } else {
            v.interlace_ = Vdp::Interlace::off;
            v.oddField_ = false;
            v.front_.field = VideoFrame::Field::progressive;
        }
        frameState(ar, v.back_, supportsInterlace);
        frameState(ar, v.front_, supportsInterlace);
        if (version >= spriteMaskVersion)
            ar(v.spriteMaskCarry_);
        else
            v.spriteMaskCarry_ = false;
        if (version >= spriteCacheVersion) {
            ar(v.spriteCache_);
        } else {
            const bool wide = (v.registers_[12] & 1) != 0;
            const auto base = v.spriteTableBase(wide);
            v.spriteCache_.fill({});
            for (unsigned i = 0; i < Vdp::spriteCount(wide); ++i)
                std::ranges::copy_n(v.vram_.begin() + base + i * 8, 4, v.spriteCache_[i].begin());
        }
        if (version >= vramReadVersion) {
            ar.enumeration(v.prefetch_, Vdp::Prefetch::ready);
            ar(v.readBuffer_, v.earlyReads_);
            require(v.earlyReads_ <= 64
                && (!(v.earlyReads_ || v.prefetch_ == Vdp::Prefetch::pending) || v.nextTransfer_ != Vdp::noTransfer),
                "Invalid VRAM read pipeline state");
        } else {
            v.prefetch_ = Vdp::Prefetch::idle;
            v.readBuffer_ = 0;
            v.earlyReads_ = 0;
        }
        require((v.interlace_ == Vdp::Interlace::off) == (v.back_.height <= VideoFrame::maxFieldHeight)
            && (!v.oddField_ || v.interlace_ != Vdp::Interlace::off), "Invalid VDP interlace field");
        require((v.front_.field == VideoFrame::Field::progressive) == (v.front_.height <= VideoFrame::maxFieldHeight),
            "Invalid VDP completed field");
    }

    static void audio(Archive& ar, Audio& a, std::uint64_t tick, std::uint8_t version, PcmFrame oldPcm)
    {
        ar(a.timers_, a.fmLevel_, a.fmArea_, a.psgArea_);
        if (version >= analogRoutingVersion) {
            ar(a.pcmLevel_, a.cddaLevel_, a.pcmArea_, a.cddaArea_);
        } else {
            ar(a.cddaLevel_, a.cddaArea_);
            require(std::ranges::all_of(a.cddaLevel_, [](auto value) { return value >= -65536 && value <= 65534; }),
                "Invalid legacy CD mixer level");
            a.pcmLevel_ = {oldPcm.left, oldPcm.right};
            // Older formats cannot split the partially accumulated interval. Keep its
            // total intact and resume independent integration from the snapshot tick.
            a.pcmArea_ = {};
            for (unsigned side = 0; side < 2; ++side)
                a.cddaLevel_[side] -= a.pcmLevel_[side];
        }
        ar(a.now_, a.busyUntil_,
            a.nextFm_, a.nextPcm_, a.fmIntegratedTo_, a.cdIntegratedTo_, a.psgCycles_, a.lastPcm_,
            a.lastPsgSample_, a.pcmRemainder_);
        const auto sampleTicks = (a.masterHz_ + Audio::sampleRate - 1) / Audio::sampleRate;
        require(a.now_ == tick && a.nextFm_ > tick && a.nextFm_ - tick <= Audio::fmPeriod
            && a.lastPcm_ <= tick && a.nextPcm_ > tick && a.nextPcm_ - a.lastPcm_ <= sampleTicks
            && a.fmIntegratedTo_ >= a.lastPcm_ && a.fmIntegratedTo_ <= tick
            && a.cdIntegratedTo_ >= a.lastPcm_ && a.cdIntegratedTo_ <= tick
            && a.lastPsgSample_ == a.lastPcm_ / Audio::psgDivider
            && a.psgCycles_ >= a.lastPsgSample_ && a.psgCycles_ <= tick / Audio::psgDivider
            && a.pcmRemainder_ < Audio::sampleRate
            && std::ranges::all_of(a.timers_, [&](auto timer) { return timer > tick; }),
            "Invalid audio timing state");
        const auto bounded = [](auto value, auto limit) { return value >= -limit && value <= limit; };
        for (unsigned i = 0; i < 2; ++i) {
            require(bounded(a.fmLevel_[i], 65536) && bounded(a.pcmLevel_[i], 32768) && bounded(a.cddaLevel_[i], 32768)
                && bounded(a.fmArea_[i], 1ll << 28) && bounded(a.pcmArea_[i], 1ll << 28)
                && bounded(a.cddaArea_[i], 1ll << 28)
                && bounded(a.psgArea_[i], static_cast<double>(sampleTicks)), "Invalid audio mixer state");
        }
        psgState(ar, a.psg_);
        fmState(ar, *a.fm_);
    }

    static void analogAudio(Archive& ar, AnalogAudio& audio, std::uint8_t version)
    {
        if (version < analogAudioVersion) {
            audio.reset();
            return;
        }
        auto history = ar.reading() ? decltype(audio.history_){} : audio.history_;
        auto secondOrder = ar.reading() ? decltype(audio.secondOrderHistory_){} : audio.secondOrderHistory_;
        auto weights = ar.reading() ? decltype(audio.weights_){} : audio.weights_;
        auto remaining = audio.remaining_;
        if (version < analogOutputVersion) {
            // Consume the previous layout. Its histories used an unfiltered CD return.
            auto profile = AnalogProfile::legacy;
            const auto lastProfile = version >= analogBoardVersion ? AnalogProfile::mcd2Sources
                : version >= analogRoutingVersion ? AnalogProfile::mcd1Pcm : AnalogProfile::md1Late;
            ar.enumeration(profile, lastProfile);
            if (version >= analogBoardVersion)
                ar(history, secondOrder, weights, remaining);
            else if (version >= analogRoutingVersion)
                ar(history[0], history[1], history[2], history[3], history[4],
                    secondOrder[0], secondOrder[1], secondOrder[2], weights[0], weights[1], weights[2], weights[3],
                    weights[4], remaining);
            else
                ar(history[0], history[1], weights[0], weights[1], remaining);
            audio.reset();
            return;
        }
        auto settings = audio.selected_;
        auto mdProfile = static_cast<std::uint8_t>(settings.md);
        auto cdProfile = static_cast<std::uint8_t>(settings.cd);
        ar(mdProfile, cdProfile);
        // v12 briefly encoded "Filter Off (all ports)" as separate IDs.
        if (version >= unfilteredProfileVersion && mdProfile == 8)
            mdProfile = static_cast<std::uint8_t>(AnalogProfile::legacy);
        if (version >= unfilteredProfileVersion && cdProfile == 9)
            cdProfile = static_cast<std::uint8_t>(AnalogProfile::legacy);
        require(mdProfile <= static_cast<std::uint8_t>(AnalogProfile::md2Va3)
            && cdProfile <= static_cast<std::uint8_t>(AnalogProfile::mcd2Sources), "Invalid state mode");
        settings.md = static_cast<AnalogProfile>(mdProfile);
        settings.cd = static_cast<AnalogProfile>(cdProfile);
        ar.enumeration(settings.output, AnalogOutput::cdRcaCable);
        require(!isCdProfile(settings.md) && (settings.cd == AnalogProfile::legacy || isCdProfile(settings.cd)),
            "Invalid analog audio profiles");
        ar(history, secondOrder, weights, remaining);
        auto cdSend = ar.reading() ? decltype(audio.cdSendHistory_){} : audio.cdSendHistory_;
        if (version >= cdSendCompensationVersion)
            ar(cdSend);
        require(remaining <= audio.fadeSamples_ && std::ranges::all_of(weights, [](auto value) { return value >= 0; })
            && weights[0] + weights[1] + weights[2] + weights[3] + weights[5] <= 1.000000000001
            && weights[4] + weights[6] <= 1.000000000001, "Invalid analog audio transition");
        const auto validHistory = [](const auto& values) {
            return std::ranges::all_of(values, [](const auto& filter) {
                return std::ranges::all_of(filter, [](auto sample) { return std::abs(sample) <= 1'000'000; });
            });
        };
        require(validHistory(history) && validHistory(secondOrder) && validHistory(cdSend),
            "Invalid analog audio filter history");
        if (settings == audio.selected_) {
            audio.history_ = history;
            audio.secondOrderHistory_ = secondOrder;
            audio.cdSendHistory_ = cdSend;
            audio.weights_ = weights;
            audio.remaining_ = remaining;
            require(remaining || weights == audio.targetWeights(), "Invalid steady analog audio weights");
        } else {
            audio.reset();
        }
    }

    static void megaCd(Archive& ar, MegaCd& cd, std::uint64_t tick)
    {
        ar.block(cd.programRam_);
        ar.block(cd.wordRam_);
        ar(cd.bram_, cd.mail_);
        cpuState(ar, cd.cpu_);
        ar(cd.tick_, cd.nextCpuCycle_, cd.cyclesExecuted_, cd.timerCycle_, cd.stopwatchStart_, cd.driveCycle_,
            cd.dmaCycle_, cd.driveOrigin_, cd.driveSlot_, cd.pcmCycle_, cd.cddaFrame_, cd.graphicsJobs_,
            cd.hintVector_, cd.vdpDmaWord_, cd.writeProtect_, cd.programBank_, cd.leds_, cd.mainFlags_, cd.subFlags_,
            cd.timer_, cd.irqMask_, cd.irqPending_, cd.priority_, cd.reset_, cd.busRequested_, cd.fault_,
            cd.split_, cd.ret_, cd.dmna_, cd.subOwns2M_, cd.driveIrq_, cd.driveStarted_, cd.pcmLevel_.left,
            cd.pcmLevel_.right, cd.cddaLevel_.left, cd.cddaLevel_.right);
        require(cd.tick_ <= tick && cd.programBank_ <= 3 && cd.priority_ <= 3, "Invalid Mega CD gate array state");
        auto& drive = cd.drive_;
        ar.enumeration(drive.state_, CdDrive::end);
        ar.enumeration(drive.afterSeek_, CdDrive::end);
        ar(drive.command_, drive.response_, drive.lba_, drive.seekFrames_, drive.settlingFrames_, drive.audioSector_);
        constexpr int maxLba = 100 * 60 * sectorsPerSecond;
        require(drive.lba_ >= -maxLba && drive.lba_ <= maxLba, "Invalid CDD sector address");

        auto& cdc = cd.cdc_;
        ar(cdc.ring_, cdc.header_, cdc.dmaByte_, cdc.dmaBytes_, cdc.hostBytes_, cdc.decodedSectors_, cdc.count_,
            cdc.source_, cdc.write_, cdc.block_, cdc.host_, cdc.flags_, cdc.interface_, cdc.control_, cdc.configuration_,
            cdc.index_, cdc.destination_, cdc.valid_, cdc.hostWordBytes_, cdc.active_, cdc.ready_, cdc.ended_);
        require(cdc.index_ <= 15 && cdc.destination_ <= 7 && cdc.hostWordBytes_ <= 2, "Invalid CDC port state");

        auto& g = cd.graphics_;
        ar(g.registers_, g.activeRegisters_, g.deadline_, g.lineCycles_, g.delay_, g.trace_, g.imageDot_,
            g.remainingLines_, g.busy_, g.ramAvailable_);
        require(g.activeRegisters_[5] <= 511 && g.remainingLines_ <= 255, "Invalid graphics ASIC dimensions");

        auto& pcm = cd.pcm_;
        ar(pcm.wave_, pcm.bank_, pcm.channel_, pcm.active_, pcm.enabled_);
        require(pcm.bank_ < pcm.wave_.size() && pcm.bank_ % 0x1000 == 0 && pcm.channel_ < pcm.channels_.size(),
            "Invalid PCM channel or bank");
        for (auto& ch : pcm.channels_)
            ar(ch.position, ch.increment, ch.loop, ch.start, ch.envelope, ch.pan);

        auto& cdda = cd.cdda_;
        ar(cdda.sector_, cdda.index_, cdda.gain_, cdda.target_);
        require(cdda.index_ <= CdAudio::framesPerSector && cdda.gain_ <= CdAudio::unity && cdda.target_ <= CdAudio::unity,
            "Invalid CD-DA phase or gain");
    }
};

std::vector<std::uint8_t> Machine::saveState(std::string_view mediaIdentity)
{
    Bytes bytes(signature.begin(), signature.end());
    bytes.push_back(stateVersion);
    Archive ar(bytes);
    StateCodec::machine(ar, *this, stateVersion);
    auto hash = checksum(bytes, mediaIdentity);
    ar(hash);
    return bytes;
}

bool Machine::loadState(std::span<const std::uint8_t> bytes, std::string_view mediaIdentity)
{
    require(bytes.size() >= headerSize + sizeof(std::uint64_t)
        && std::ranges::equal(bytes.first(signature.size()), signature)
        && bytes[signature.size()] >= firstSnapshotVersion && bytes[signature.size()] <= stateVersion,
        "Unsupported quick-save version");
    const auto payload = bytes.first(bytes.size() - sizeof(std::uint64_t));
    Archive tail(bytes.last(sizeof(std::uint64_t)));
    std::uint64_t expected{};
    tail(expected);
    require(expected == checksum(payload, mediaIdentity), "State checksum or media identity does not match");

    // The host keeps its open media and queued audio intact on validation errors.
    const auto previous = saveState(mediaIdentity);
    try {
        Archive ar(payload.subspan(headerSize));
        StateCodec::machine(ar, *this, bytes[signature.size()]);
        require(ar.done(), "Unexpected machine state data");
    } catch (const std::runtime_error&) {
        Archive rollback{std::span(previous).subspan(headerSize)};
        StateCodec::machine(rollback, *this, stateVersion);
        throw;
    }
    StateCodec::loaded(*this);
    return bytes[signature.size()] != stateVersion;
}

} // namespace acemd
