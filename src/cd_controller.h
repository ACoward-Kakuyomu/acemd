#pragma once

#include "disc_image.h"

#include <optional>
#include <utility>

namespace acemd {

enum class CdBlock { none, data, audio };

class CdDrive {
public:
    explicit CdDrive(std::optional<DiscImage> image) : image_(std::move(image)) {}
    void reset() noexcept;
    void write(unsigned index, std::uint8_t value) noexcept;
    std::uint16_t read(unsigned index) const noexcept;
    CdBlock advance(CdSector& sector);
    int lba() const noexcept { return lba_; }
    unsigned status() const noexcept { return response_[0]; }
    bool dataTrack() const noexcept;
    bool playing() const noexcept { return state_ == play; }
    bool muted() const noexcept { return !playing() || !audioSector_; }
    bool mounted() const noexcept { return image_.has_value(); }

private:
    friend class StateCodec;

    enum State : std::uint8_t { stop = 0, play = 1, seek = 2, pause = 4, toc = 9, empty = 0xb, end = 0xc };
    void process() noexcept;
    void report(unsigned query) noexcept;
    void setTime(int frames) noexcept;
    void checksum() noexcept;

    std::optional<DiscImage> image_;
    std::array<std::uint8_t, 10> command_{}, response_{};
    State state_{empty}, afterSeek_{pause};
    int lba_{};
    unsigned seekFrames_{}, settlingFrames_{};
    bool audioSector_{};
};

class CdController {
public:
    void reset() noexcept;
    std::uint16_t mode(bool main) const noexcept;
    void setMode(std::uint8_t value) noexcept;
    void select(std::uint8_t value) noexcept { index_ = value & 15; }
    std::uint8_t readRegister() noexcept;
    void writeRegister(std::uint8_t value) noexcept;
    std::uint16_t readHost(bool main) noexcept;
    bool decode(const CdSector& sector) noexcept;
    bool irq() const noexcept { return (~flags_ & interface_ & 0x60) != 0; }
    unsigned destination() const noexcept { return destination_; }
    bool dmaActive() const noexcept;
    void setDmaAddress(std::uint16_t value) noexcept { dmaByte_ = value * (destination_ == 4 ? 4u : 8u); }
    bool dmaHasLowByte() const noexcept { return count_ != 0; }
    unsigned dmaAddress() const noexcept { return dmaByte_; }
    std::uint16_t transferWord() noexcept;
    unsigned dmaBytes() const noexcept { return dmaBytes_; }
    unsigned hostBytes() const noexcept { return hostBytes_; }
    unsigned decodedSectors() const noexcept { return decodedSectors_; }

private:
    friend class StateCodec;

    void fillHost() noexcept;

    std::array<std::uint8_t, 0x4000> ring_{};
    std::array<std::uint8_t, 4> header_{0, 0, 0, 1};
    unsigned dmaByte_{}, dmaBytes_{}, hostBytes_{}, decodedSectors_{};
    std::uint16_t count_{}, source_{}, write_{}, block_{}, host_{0xffff};
    std::uint8_t flags_{0xff}, interface_{}, control_{}, configuration_{}, index_{}, destination_{}, valid_{0x80};
    std::uint8_t hostWordBytes_{};
    bool active_{}, ready_{}, ended_{};
};

} // namespace acemd
