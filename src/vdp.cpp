#include "vdp.h"

#include <algorithm>
#include <utility>

namespace acemd {
namespace {

constexpr std::uint32_t black = 0xff000000;
constexpr unsigned activeTicks = 2560;

unsigned planeCells(unsigned size) noexcept
{
    constexpr std::array<unsigned, 4> cells{32, 64, 32, 128};
    return cells[size & 3];
}

enum class Intensity { shadow, normal, highlight };

std::uint32_t rgba(std::uint16_t color, Intensity intensity = Intensity::normal) noexcept
{
    const auto expand = [intensity](std::uint32_t level) {
        if (intensity == Intensity::normal)
            level *= 2;
        else if (intensity == Intensity::highlight)
            level += 7;
        return (level * 255 + 7) / 14;
    };
    return black | expand((color >> 1) & 7)
        | (expand((color >> 5) & 7) << 8) | (expand((color >> 9) & 7) << 16);
}

} // namespace

std::uint64_t VideoFrame::hash() const noexcept
{
    std::uint64_t value = 14695981039346656037ull;
    for (const auto pixel : visiblePixels()) {
        for (unsigned shift = 0; shift < 32; shift += 8) {
            value ^= (pixel >> shift) & 0xff;
            value *= 1099511628211ull;
        }
    }
    return value;
}

void Vdp::reset()
{
    vram_.fill(0);
    spriteCache_.fill({});
    cram_.fill(0);
    vsram_.fill(0);
    registers_.fill(0);
    address_ = 0;
    code_ = 0;
    pending_ = false;
    line_ = 0;
    rasterLine_ = 0;
    hCounter_ = 0;
    nextTransfer_ = noTransfer;
    fifo_.clear();
    dma_ = {};
    readWaiting_ = false;
    prefetch_ = Prefetch::idle;
    readBuffer_ = 0;
    earlyReads_ = 0;
    pal_ = false;
    vBlank_ = false;
    hPending_ = false;
    vPending_ = false;
    spriteOverflow_ = false;
    spriteCollision_ = false;
    spriteMaskCarry_ = false;
    interlace_ = Interlace::off;
    oddField_ = false;
    back_.width = 256;
    back_.height = 224;
    front_.width = 256;
    front_.height = 224;
    front_.number = 0;
    front_.field = VideoFrame::Field::progressive;
    std::ranges::fill(front_.pixels, black);
    invalidatePresentation();
}

void Vdp::invalidatePresentation() noexcept
{
    if (presentation_) {
        presentation_->capturing = false;
        presentation_->ready.number = 0;
    }
}

void Vdp::writeControl(std::uint16_t value, std::uint64_t tick) noexcept
{
    if (prefetch_ == Prefetch::pending && earlyReads_ == 0 && fifo_.empty() && !transferring())
        nextTransfer_ = noTransfer;
    prefetch_ = Prefetch::idle;
    if (pending_) {
        address_ = static_cast<std::uint16_t>((address_ & 0x3fff) | ((value & 3) << 14));
        code_ = static_cast<std::uint8_t>((code_ & 3) | ((value >> 2) & 0x3c));
        pending_ = false;
        if (dma_.mode == DmaMode::fillWaiting)
            dma_ = {};
        if ((code_ & 0x20) && (registers_[1] & 0x10) && dma_.mode == DmaMode::idle)
            startDma(tick);
        if (code_ == 0) {
            prefetch_ = Prefetch::pending;
            if (nextTransfer_ == noTransfer)
                scheduleTransfer(tick);
        }
    } else if ((value & 0xc000) == 0x8000) {
        const auto index = (value >> 8) & 0x1f;
        if (index < registers_.size())
            registers_[index] = static_cast<std::uint8_t>(value);
        code_ = 0;
    } else {
        address_ = static_cast<std::uint16_t>((address_ & 0xc000) | (value & 0x3fff));
        code_ = static_cast<std::uint8_t>((code_ & 0x3c) | (value >> 14));
        pending_ = true;
    }
}

void Vdp::writeData(std::uint16_t value, std::uint64_t tick)
{
    pending_ = false;
    prefetch_ = Prefetch::idle;
    const auto target = static_cast<std::uint8_t>(code_ & 0x0f);
    fifo_.push_back({address_, value, target});
    address_ = static_cast<std::uint16_t>(address_ + registers_[15]);
    if (dma_.mode == DmaMode::fillWaiting) {
        dma_.mode = DmaMode::fill;
        dma_.fill = static_cast<std::uint8_t>(value >> 8);
        dma_.destination = address_;
    }
    if (nextTransfer_ == noTransfer)
        scheduleTransfer(tick);
}

void Vdp::writeVramByte(std::uint16_t address, std::uint8_t value) noexcept
{
    vram_[address] = value;
    const bool wide = (registers_[12] & 1) != 0;
    const unsigned offset = address - spriteTableBase(wide);
    const unsigned entry = offset / 8;
    const unsigned byte = offset % 8;
    if (entry < spriteCount(wide) && byte < spriteCache_[entry].size())
        spriteCache_[entry][byte] = value;
}

void Vdp::storeWord(const TransferWord& word) noexcept
{
    const unsigned index = (word.address >> 1) & 0x3f;
    switch (word.target) {
    case 1:
        writeVramByte(word.address, static_cast<std::uint8_t>(word.value >> 8));
        writeVramByte(word.address ^ 1u, static_cast<std::uint8_t>(word.value));
        break;
    case 3: cram_[index] = word.value & 0x0eee; break;
    case 5:
        if (index < vsram_.size())
            vsram_[index] = word.value & 0x07ff;
        break;
    }
}

bool Vdp::transferring() const noexcept
{
    return dma_.mode == DmaMode::bus || dma_.mode == DmaMode::fill || dma_.mode == DmaMode::copy;
}

void Vdp::startDma(std::uint64_t tick) noexcept
{
    const unsigned mode = registers_[23] >> 6;
    const auto target = static_cast<std::uint8_t>(code_ & 0x0f);
    const bool writeTarget = target == 1 || target == 3 || target == 5;
    if (mode < 2 && writeTarget)
        dma_.mode = DmaMode::bus;
    else if (mode == 2 && target == 1)
        dma_.mode = DmaMode::fillWaiting;
    else if (mode == 3 && (code_ & 0x10))
        dma_.mode = DmaMode::copy;
    else
        return;

    const unsigned length = (registers_[20] << 8) | registers_[19];
    dma_.remaining = length != 0 ? length : 0x10000;
    dma_.source = static_cast<std::uint16_t>((registers_[22] << 8) | registers_[21]);
    dma_.bank = registers_[23] & 0x7f;
    dma_.increment = registers_[15];
    dma_.destination = address_;
    dma_.target = target;
    if (nextTransfer_ == noTransfer)
        scheduleTransfer(tick);
}

void Vdp::scheduleTransfer(std::uint64_t tick) noexcept
{
    nextTransfer_ = noTransfer;
    if (fifo_.empty() && !transferring() && earlyReads_ == 0 && prefetch_ != Prefetch::pending)
        return;

    const bool h40 = (registers_[12] & 1) != 0;
    const bool active = (registers_[1] & 0x40) && !vBlank_;
    const unsigned slots = active ? (h40 ? 18 : 16) : (h40 ? 204 : 166);
    const bool twoSlots = !fifo_.empty() ? (fifo_.front().target & 6) == 0
        : !transferring() || dma_.mode == DmaMode::copy || (dma_.mode == DmaMode::bus && dma_.target == 1);
    const auto interval = (ticksPerLine * (twoSlots ? 2 : 1) + slots - 1) / slots;
    nextTransfer_ = tick + std::min(interval, noTransfer - tick);
}

std::optional<std::uint32_t> Vdp::dmaBusAddress() const noexcept
{
    if (fifo_.empty() && dma_.mode == DmaMode::bus)
        return (static_cast<std::uint32_t>(dma_.bank) << 17) | (static_cast<std::uint32_t>(dma_.source) << 1);
    return std::nullopt;
}

void Vdp::stepTransfer(std::uint64_t tick, std::uint16_t busWord) noexcept
{
    if (!fifo_.empty()) {
        storeWord(fifo_.front());
        fifo_.pop_front();
        if (fifo_.empty())
            readWaiting_ = false;
    } else if (transferring()) {
        if (dma_.mode == DmaMode::bus)
            storeWord({dma_.destination, busWord, dma_.target});
        else if (dma_.mode == DmaMode::copy)
            writeVramByte(dma_.destination ^ 1u, vram_[dma_.source ^ 1u]);
        else
            writeVramByte(dma_.destination ^ 1u, dma_.fill);

        if (dma_.mode != DmaMode::fill) {
            ++dma_.source;
            registers_[21] = static_cast<std::uint8_t>(dma_.source);
            registers_[22] = static_cast<std::uint8_t>(dma_.source >> 8);
        }
        dma_.destination = static_cast<std::uint16_t>(dma_.destination + dma_.increment);
        address_ = dma_.destination;
        --dma_.remaining;
        registers_[19] = static_cast<std::uint8_t>(dma_.remaining);
        registers_[20] = static_cast<std::uint8_t>(dma_.remaining >> 8);
        if (dma_.remaining == 0) {
            dma_.mode = DmaMode::idle;
            code_ &= ~0x20;
        }
    } else if (earlyReads_ != 0) {
        --earlyReads_;
    } else if (prefetch_ == Prefetch::pending) {
        readBuffer_ = vramWord(address_ & 0xfffe);
        address_ = static_cast<std::uint16_t>(address_ + registers_[15]);
        prefetch_ = Prefetch::ready;
    }
    scheduleTransfer(tick);
}

bool Vdp::holdsCpu() const noexcept
{
    // Entries beyond capacity are bus writes issued within the current 68000 instruction.
    return fifo_.size() > fifoCapacity || readWaiting_ || earlyReads_ != 0 || dma_.mode == DmaMode::bus;
}

std::uint16_t Vdp::readControl(std::uint64_t tick) noexcept
{
    pending_ = false;
    const auto status = static_cast<std::uint16_t>(
        (fifo_.empty() ? 0x200 : 0) | (fifo_.size() >= fifoCapacity ? 0x100 : 0)
        | (vPending_ ? 0x80 : 0) | (spriteOverflow_ ? 0x40 : 0) | (spriteCollision_ ? 0x20 : 0)
        | (oddField_ ? 0x10 : 0)
        | ((vBlank_ || !(registers_[1] & 0x40)) ? 8 : 0)
        | (tick % ticksPerLine >= activeTicks ? 4 : 0)
        | (dma_.mode != DmaMode::idle ? 2 : 0) | (pal_ ? 1 : 0));
    spriteCollision_ = false;
    spriteOverflow_ = false;
    return status;
}

unsigned Vdp::interruptLevel() const noexcept
{
    if (vPending_ && (registers_[1] & 0x20))
        return 6;
    return hPending_ && (registers_[0] & 0x10) ? 4 : 0;
}

void Vdp::acknowledge(unsigned level) noexcept
{
    if (level == 6)
        vPending_ = false;
    else if (level == 4)
        hPending_ = false;
}

std::uint16_t Vdp::counters(std::uint64_t tick) const noexcept
{
    const bool wide = (registers_[12] & 1) != 0;
    auto h = static_cast<unsigned>((tick % ticksPerLine) * (wide ? 211 : 171) / ticksPerLine);
    if (h > (wide ? 0xb6u : 0x93u))
        h += wide ? 45 : 85;
    auto v = rasterLine_;
    if (v > (pal_ ? (fieldHeight() == 240 ? 266u : 258u) : 234u))
        v += 512 - frameLines(pal_);
    if (interlace_ != Interlace::off) {
        if (interlace_ == Interlace::doubleResolution)
            v *= 2;
        v = (v & ~1u) | ((v >> 8) & 1);
    }
    return static_cast<std::uint16_t>(((v & 0xff) << 8) | h);
}

std::uint16_t Vdp::readData(std::uint64_t tick) noexcept
{
    pending_ = false;
    readWaiting_ = !fifo_.empty();
    const bool buffered = code_ == 0 && prefetch_ == Prefetch::ready;
    const auto value = buffered ? readBuffer_ : readPortValue();
    if (!buffered)
        address_ = static_cast<std::uint16_t>(address_ + registers_[15]);
    if (code_ == 0) {
        // The CPU core needs the value within the instruction. Charge unfinished reads
        // before letting the next instruction start, even for consecutive reads in one instruction.
        if (!buffered)
            ++earlyReads_;
        prefetch_ = Prefetch::pending;
        if (nextTransfer_ == noTransfer)
            scheduleTransfer(tick);
    }
    return value;
}

std::uint16_t Vdp::readPortValue() const noexcept
{
    const unsigned index = (address_ >> 1) & 0x3f;
    std::uint16_t value{};
    unsigned writeTarget{};
    switch (code_) {
    case 0: value = vramWord(address_ & 0xfffe); writeTarget = 1; break;
    case 4:
        if (index < vsram_.size()) {
            value = vsram_[index];
            writeTarget = 5;
        }
        break;
    case 8: value = cram_[index]; writeTarget = 3; break;
    }
    // The synchronous CPU bus takes the value visible once older FIFO writes drain.
    const unsigned mask = writeTarget == 1 ? 0xfffe : 0x007e;
    for (auto word = fifo_.rbegin(); writeTarget != 0 && word != fifo_.rend(); ++word) {
        if (word->target == writeTarget && (word->address & mask) == (address_ & mask)) {
            if (writeTarget == 1)
                value = (word->address & 1) ? static_cast<std::uint16_t>((word->value << 8) | (word->value >> 8)) : word->value;
            else
                value = word->value & (writeTarget == 3 ? 0x0eee : 0x07ff);
            break;
        }
    }
    return value;
}

unsigned Vdp::linesUntilFrame(bool pal) const noexcept
{
    const auto height = fieldHeight();
    return line_ <= height ? height - line_ : frameLines(pal) - line_ + height;
}

void Vdp::scanline(bool pal) noexcept
{
    pal_ = pal;
    rasterLine_ = line_;
    if (line_ == 0) {
        spriteMaskCarry_ = false;
        const auto mode = !(registers_[12] & 2) ? Interlace::off
            : (registers_[12] & 4) ? Interlace::doubleResolution : Interlace::standard;
        const unsigned width = (registers_[12] & 1) ? 320 : 256;
        const unsigned lines = pal && (registers_[1] & 8) ? VideoFrame::maxFieldHeight : 224;
        const unsigned height = mode == Interlace::off ? lines : lines * 2;
        if (mode != Interlace::off && (mode != interlace_ || width != back_.width || height != back_.height))
            std::ranges::fill(back_.pixels, black);
        if (mode != interlace_)
            oddField_ = false;
        interlace_ = mode;
        back_.width = width;
        back_.height = height;
        if (presentation_)
            presentation_->capturing = mode != Interlace::off;
        hCounter_ = registers_[10];
    } else if (line_ <= fieldHeight()) {
        if (hCounter_ == 0) {
            hCounter_ = registers_[10];
            hPending_ = true;
        } else {
            --hCounter_;
        }
    }
    vBlank_ = line_ >= fieldHeight();
    if (!vBlank_) {
        const bool interlaced = interlace_ != Interlace::off;
        const unsigned outputRow = interlaced ? line_ * 2 + oddField_ : line_;
        const bool doubleResolution = interlace_ == Interlace::doubleResolution;
        const auto width = back_.width;
        const auto output = std::span(back_.pixels).subspan(outputRow * width, width);
        auto hostMaskCarry = spriteMaskCarry_;
        renderLine(line_, doubleResolution ? outputRow : line_, output, true, spriteMaskCarry_);
        if (presentation_ && presentation_->capturing) {
            auto host = std::span(presentation_->building.pixels);
            const auto otherRow = outputRow ^ 1u;
            std::ranges::copy(output, host.begin() + outputRow * width);
            const auto other = host.subspan(otherRow * width, width);
            if (doubleResolution)
                renderLine(line_, otherRow, other, false, hostMaskCarry);
            else
                std::ranges::copy(output, other.begin());
        }
    } else if (line_ == fieldHeight()) {
        vPending_ = true;
        front_.width = back_.width;
        front_.height = back_.height;
        ++front_.number;
        if (interlace_ == Interlace::off) {
            front_.field = VideoFrame::Field::progressive;
            front_.pixels.swap(back_.pixels);
        } else {
            // The other field stays in back_ to be woven with the next one.
            front_.field = oddField_ ? VideoFrame::Field::odd : VideoFrame::Field::even;
            std::ranges::copy(back_.visiblePixels(), front_.pixels.begin());
            if (presentation_ && presentation_->capturing) {
                auto& ready = presentation_->ready;
                ready.width = front_.width;
                ready.height = front_.height;
                ready.number = front_.number;
                ready.pixels.swap(presentation_->building.pixels);
            }
            oddField_ = !oddField_;
        }
    }
    if (++line_ == frameLines(pal))
        line_ = 0;
}

std::uint16_t Vdp::vramWord(unsigned address) const noexcept
{
    return static_cast<std::uint16_t>((vram_[address & 0xffff] << 8) | vram_[(address + 1) & 0xffff]);
}

Vdp::Pixel Vdp::tilePixel(std::uint16_t tile, unsigned x, unsigned y, unsigned tileHeight) const noexcept
{
    if (tile & 0x0800) x ^= 7;
    if (tile & 0x1000) y ^= tileHeight - 1;
    const unsigned bytesPerTile = tileHeight * 4;
    const auto pattern = tile & (vram_.size() / bytesPerTile - 1);
    const auto packed = vram_[pattern * bytesPerTile + y * 4 + x / 2];
    const auto index = (packed >> ((x & 1) ? 0 : 4)) & 15;
    return {static_cast<std::uint8_t>(index == 0 ? 0 : index | ((tile >> 9) & 0x30)),
        (tile & 0x8000) != 0};
}

void Vdp::renderSprites(unsigned y, unsigned tileHeight, std::span<Pixel> pixels,
    bool updateStatus, bool& maskCarry) noexcept
{
    const bool wide = back_.width == 320;
    const unsigned tableSize = spriteCount(wide);
    const unsigned base = spriteTableBase(wide);
    const int originY = tileHeight == 16 ? 256 : 128;
    unsigned index = 0;
    unsigned remainingSprites = wide ? 20 : 16;
    unsigned remainingPixels = back_.width;
    bool lastXNonzero = maskCarry;
    bool masked = false;
    for (unsigned visited = 0; visited < tableSize && index < tableSize; ++visited) {
        const unsigned entry = base + index * 8;
        const auto& cached = spriteCache_[index];
        const int top = (((cached[0] << 8) | cached[1]) & (originY * 4 - 1)) - originY;
        const unsigned sizeLink = (cached[2] << 8) | cached[3];
        const unsigned width = (((sizeLink >> 10) & 3) + 1) * 8;
        const unsigned rows = ((sizeLink >> 8) & 3) + 1;
        const unsigned height = rows * tileHeight;
        const int row = static_cast<int>(y) - top;
        if (row >= 0 && static_cast<unsigned>(row) < height) {
            if (remainingSprites == 0) {
                if (updateStatus)
                    spriteOverflow_ = true;
                break;
            }
            --remainingSprites;
            const auto available = std::min(width, remainingPixels);
            const auto x = vramWord(entry + 6) & 0x1ff;
            if (available != 0) {
                masked |= x == 0 && lastXNonzero;
                lastXNonzero = x != 0;
            }
            remainingPixels -= available;
            const auto attributes = vramWord(entry + 4);
            const int left = x - 128;
            const unsigned sy = (attributes & 0x1000) ? height - 1 - row : row;
            for (unsigned column = 0; !masked && column < available; ++column) {
                const int screenX = left + static_cast<int>(column);
                if (screenX < 0 || static_cast<unsigned>(screenX) >= pixels.size())
                    continue;
                const unsigned sx = (attributes & 0x0800) ? width - 1 - column : column;
                // A multi-tile sprite advances down one tile column before moving across.
                const unsigned tile = (attributes + (sx / 8) * rows + sy / tileHeight) & 0x07ff;
                const auto pixel = tilePixel(static_cast<std::uint16_t>((attributes & 0xe000) | tile),
                    sx & 7, sy & (tileHeight - 1), tileHeight);
                if (pixels[screenX].color == 0)
                    pixels[screenX] = pixel;
                else if (updateStatus && pixel.color != 0)
                    spriteCollision_ = true;
            }
        }
        index = sizeLink & 0x7f;
        if (index == 0)
            break;
    }
    // An unused fetch behaves as X=0 and clears the carry to the next line.
    maskCarry = remainingPixels == 0 && lastXNonzero;
}

void Vdp::renderLine(unsigned y, unsigned sourceRow, std::span<std::uint32_t> output,
    bool updateSpriteStatus, bool& spriteMaskCarry) noexcept
{
    const auto colorMask = (registers_[0] & 4) ? 0x0eee : 0x0222;
    const auto backdrop = registers_[7] & 0x3f;
    const unsigned tileHeight = interlace_ == Interlace::doubleResolution ? 16 : 8;
    if ((registers_[1] & 0x44) != 0x44) {
        spriteMaskCarry = false;
        std::ranges::fill(output, rgba(cram_[backdrop] & colorMask));
        return;
    }

    std::array<Pixel, VideoFrame::maxWidth> sprites{};
    renderSprites(sourceRow, tileHeight, std::span(sprites).first(back_.width), updateSpriteStatus, spriteMaskCarry);

    const bool wide = back_.width == 320;
    const bool shadowHighlight = (registers_[12] & 8) != 0;
    const unsigned mapWidth = planeCells(registers_[16]);
    const unsigned mapHeight = planeCells(registers_[16] >> 4);
    const std::array<unsigned, 2> planeBase{
        static_cast<unsigned>((registers_[2] & 0x38) << 10),
        static_cast<unsigned>((registers_[4] & 7) << 13)
    };
    const unsigned windowBase = (registers_[3] & (wide ? 0x3c : 0x3e)) << 10;
    const unsigned windowWidth = wide ? 64 : 32;
    const auto windowSelected = [](unsigned coordinate, std::uint8_t setting, unsigned unit) {
        const bool aboveBoundary = coordinate >= (setting & 0x1f) * unit;
        return aboveBoundary == ((setting & 0x80) != 0);
    };
    const bool windowLine = windowSelected(sourceRow, registers_[18], tileHeight);
    const unsigned hMode = registers_[11] & 3;
    const unsigned hLine = hMode == 3 ? y : hMode == 2 ? y & ~7u : 0;
    const unsigned hAddress = ((registers_[13] & 0x3f) << 10) + hLine * 4;
    const std::array<unsigned, 2> hScroll{vramWord(hAddress) & 0x3ffu, vramWord(hAddress + 2) & 0x3ffu};
    const bool columnScroll = (registers_[11] & 4) != 0;
    const unsigned leftColumnScroll = wide ? vsram_[0x4c / 2] & vsram_[0x4e / 2] : 0;
    const unsigned windowBoundary = (registers_[17] & 0x1f) * 16;
    // Plane A repeats the next tile pair in the partial column after a left Window.
    const unsigned repeatedPlaneAEnd = !(registers_[17] & 0x80) && windowBoundary != 0
        ? windowBoundary + hScroll[0] % 16 : 0;

    for (unsigned x = 0; x < back_.width; ++x) {
        const auto plane = [&](unsigned index, unsigned nameTableOffset) {
            unsigned vScroll = vsram_[index];
            if (columnScroll) {
                const unsigned fine = hScroll[index] % 16;
                vScroll = x < fine ? leftColumnScroll : vsram_[((x - fine) / 16) * 2 + index];
            }
            const unsigned sx = (x + nameTableOffset - hScroll[index]) & (mapWidth * 8 - 1);
            const unsigned sy = (sourceRow + vScroll) & (mapHeight * tileHeight - 1);
            const auto tile = vramWord(planeBase[index] + 2 * ((sy / tileHeight) * mapWidth + sx / 8));
            return tilePixel(tile, sx & 7, sy & (tileHeight - 1), tileHeight);
        };
        const bool window = windowLine || windowSelected(x, registers_[17], 16);
        const auto foreground = window
            ? tilePixel(vramWord(windowBase + 2 * ((sourceRow / tileHeight) * windowWidth + x / 8)),
                  x & 7, sourceRow & (tileHeight - 1), tileHeight)
            : plane(0, x < repeatedPlaneAEnd ? 16 : 0);

        const auto background = plane(1, 0);
        Pixel chosen{static_cast<std::uint8_t>(backdrop), false};
        for (const auto candidate : {background, foreground}) {
            if (candidate.color != 0 && (candidate.high || !chosen.high))
                chosen = candidate;
        }

        // The plane priority bits affect intensity even at transparent pixels.
        auto intensity = shadowHighlight && !foreground.high && !background.high ? Intensity::shadow : Intensity::normal;
        const auto sprite = sprites[x];
        if (sprite.color != 0 && (sprite.high || !chosen.high)) {
            if (shadowHighlight && sprite.color == 0x3e) {
                intensity = intensity == Intensity::shadow ? Intensity::normal : Intensity::highlight;
            } else if (shadowHighlight && sprite.color == 0x3f) {
                intensity = Intensity::shadow;
            } else {
                chosen = sprite;
                if (sprite.high || (sprite.color & 0x0f) == 14)
                    intensity = Intensity::normal;
            }
        }
        output[x] = rgba(cram_[chosen.color] & colorMask, intensity);
    }
}

} // namespace acemd
