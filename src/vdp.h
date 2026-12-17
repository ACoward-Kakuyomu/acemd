#pragma once

#include <array>
#include <cstdint>
#include <deque>
#include <limits>
#include <optional>
#include <span>
#include <vector>

namespace acemd {

struct VideoFrame {
    static constexpr unsigned maxWidth = 320;
    static constexpr unsigned maxFieldHeight = 240;
    static constexpr unsigned maxHeight = 2 * maxFieldHeight;
    enum class Field { progressive, even, odd };

    unsigned width = 256;
    unsigned height = 224;
    std::uint64_t number{};
    Field field{};
    std::vector<std::uint32_t> pixels = std::vector<std::uint32_t>(maxWidth * maxHeight, 0xff000000);

    std::span<const std::uint32_t> visiblePixels() const noexcept
    {
        return {pixels.data(), width * height};
    }

    std::uint64_t hash() const noexcept;
};

class Vdp {
public:
    static constexpr std::uint64_t ticksPerLine = 3420;
    static constexpr auto noTransfer = std::numeric_limits<std::uint64_t>::max();

    void reset();
    void writeControl(std::uint16_t value, std::uint64_t tick = 0) noexcept;
    void writeData(std::uint16_t value, std::uint64_t tick = 0);
    std::uint16_t readControl(std::uint64_t tick = 0) noexcept;
    std::uint16_t readData(std::uint64_t tick = 0) noexcept;
    void scanline(bool pal) noexcept;
    unsigned linesUntilFrame(bool pal) const noexcept;
    std::uint64_t nextTransfer() const noexcept { return nextTransfer_; }
    std::optional<std::uint32_t> dmaBusAddress() const noexcept;
    void stepTransfer(std::uint64_t tick, std::uint16_t busWord) noexcept;
    bool holdsCpu() const noexcept;
    unsigned interruptLevel() const noexcept;
    bool soundInterrupt() const noexcept { return rasterLine_ == fieldHeight(); }
    void acknowledge(unsigned level) noexcept;
    std::uint16_t counters(std::uint64_t tick) const noexcept;
    const VideoFrame& frame() const noexcept { return front_; }
    void enableInterlacedPresentation() { presentation_.emplace(); }
    const VideoFrame& presentationFrame() const noexcept
    {
        return presentation_ && presentation_->ready.number != 0 && presentation_->ready.number == front_.number
            ? presentation_->ready : front_;
    }

private:
    friend class StateCodec;

    static constexpr unsigned fifoCapacity = 4;
    struct TransferWord {
        std::uint16_t address;
        std::uint16_t value;
        std::uint8_t target;
    };
    enum class DmaMode { idle, bus, fillWaiting, fill, copy };
    enum class Prefetch { idle, pending, ready };
    struct Dma {
        DmaMode mode{};
        unsigned remaining{};
        std::uint16_t source{};
        std::uint16_t destination{};
        std::uint8_t bank{};
        std::uint8_t increment{};
        std::uint8_t target{};
        std::uint8_t fill{};
    };

    struct Pixel {
        std::uint8_t color{};
        bool high{};
    };
    struct Presentation {
        VideoFrame building;
        VideoFrame ready;
        bool capturing{};
    };

    enum class Interlace { off, standard, doubleResolution };
    static constexpr unsigned frameLines(bool pal) noexcept { return pal ? 313 : 262; }
    unsigned fieldHeight() const noexcept { return interlace_ == Interlace::off ? back_.height : back_.height / 2; }
    static constexpr unsigned maxSpriteCount = 80;
    static constexpr unsigned spriteCount(bool wide) noexcept { return wide ? maxSpriteCount : 64; }
    unsigned spriteTableBase(bool wide) const noexcept { return (registers_[5] & (wide ? 0x7e : 0x7f)) << 9; }
    std::uint16_t vramWord(unsigned address) const noexcept;
    void writeVramByte(std::uint16_t address, std::uint8_t value) noexcept;
    Pixel tilePixel(std::uint16_t tile, unsigned x, unsigned y, unsigned tileHeight) const noexcept;
    void invalidatePresentation() noexcept;
    void renderLine(unsigned y, unsigned sourceRow, std::span<std::uint32_t> output,
        bool updateSpriteStatus, bool& spriteMaskCarry) noexcept;
    void renderSprites(unsigned y, unsigned tileHeight, std::span<Pixel> pixels,
        bool updateStatus, bool& maskCarry) noexcept;
    void storeWord(const TransferWord& word) noexcept;
    std::uint16_t readPortValue() const noexcept;
    void startDma(std::uint64_t tick) noexcept;
    void scheduleTransfer(std::uint64_t tick) noexcept;
    bool transferring() const noexcept;

    std::array<std::uint8_t, 65536> vram_{};
    std::array<std::array<std::uint8_t, 4>, maxSpriteCount> spriteCache_{};
    std::array<std::uint16_t, 64> cram_{};
    std::array<std::uint16_t, 40> vsram_{};
    std::array<std::uint8_t, 24> registers_{};
    std::uint16_t address_{};
    std::uint8_t code_{};
    bool pending_{};
    unsigned line_{};
    std::uint64_t nextTransfer_{noTransfer};
    std::deque<TransferWord> fifo_;
    Dma dma_;
    bool readWaiting_{};
    Prefetch prefetch_{};
    std::uint16_t readBuffer_{};
    unsigned earlyReads_{};
    bool pal_{};
    bool vBlank_{};
    bool hPending_{};
    bool vPending_{};
    bool spriteOverflow_{};
    bool spriteCollision_{};
    bool spriteMaskCarry_{};
    unsigned rasterLine_{};
    unsigned hCounter_{};
    Interlace interlace_{};
    bool oddField_{};
    VideoFrame back_;
    VideoFrame front_;
    std::optional<Presentation> presentation_;
};

} // namespace acemd
