#include "cd_controller.h"

#include <algorithm>
#include <numeric>

namespace acemd {
namespace {

constexpr unsigned seekUpdates = 2;
constexpr unsigned playReadDelay = 11; // CDD updates at 75 Hz before the first sector can arrive.
constexpr unsigned decoderSetupUpdates = 2; // The drive reports Play shortly before data arrives.

void setDigits(std::uint8_t* digits, unsigned value) noexcept
{
    digits[0] = static_cast<std::uint8_t>(value / 10);
    digits[1] = static_cast<std::uint8_t>(value % 10);
}

unsigned digits(const std::uint8_t* pair) noexcept
{
    return pair[0] * 10 + pair[1];
}

void setByte(std::uint16_t& word, unsigned shift, std::uint8_t byte) noexcept
{
    word = static_cast<std::uint16_t>((word & ~(0xffu << shift)) | (byte << shift));
}

} // namespace

void CdDrive::reset() noexcept
{
    command_.fill(0);
    response_.fill(0);
    checksum();
    state_ = image_ ? toc : empty;
    lba_ = 0;
    seekFrames_ = settlingFrames_ = 0;
    audioSector_ = false;
}

void CdDrive::checksum() noexcept
{
    response_.back() = static_cast<std::uint8_t>(15 - (std::accumulate(response_.begin(), response_.end() - 1, 0) & 15));
}

void CdDrive::setTime(int frames) noexcept
{
    frames = std::clamp(frames, 0, 100 * 60 * sectorsPerSecond - 1);
    setDigits(response_.data() + 2, frames / (60 * sectorsPerSecond));
    setDigits(response_.data() + 4, frames / sectorsPerSecond % 60);
    setDigits(response_.data() + 6, frames % sectorsPerSecond);
}

bool CdDrive::dataTrack() const noexcept
{
    if (!image_)
        return false;
    const auto index = image_->trackAt(lba_);
    return index < image_->tracks().size() && image_->tracks()[index].data;
}

void CdDrive::report(unsigned query) noexcept
{
    response_.fill(0);
    response_[0] = state_;
    response_[1] = static_cast<std::uint8_t>(query);
    const auto index = image_ ? image_->trackAt(lba_) : 0;
    const auto count = image_ ? image_->tracks().size() : 0;
    switch (query) {
    case 0: setTime(image_ ? lba_ + leadIn : 0); response_[8] = dataTrack() ? 4 : 0; break;
    case 1:
        if (index < count)
            setTime(std::abs(lba_ - image_->tracks()[index].start));
        response_[8] = dataTrack() ? 4 : 0;
        break;
    case 2:
        if (index < count)
            setDigits(response_.data() + 2, index + 1);
        else
            response_[2] = response_[3] = 0xa;
        break;
    case 3: setTime(image_ ? image_->leadOut() + leadIn : 0); break;
    case 4: response_[3] = 1; setDigits(response_.data() + 4, static_cast<unsigned>(count)); break;
    case 5: {
        const auto track = digits(command_.data() + 4);
        if (track == 0 || track > count) {
            response_[1] = 15;
            break;
        }
        const auto& entry = image_->tracks()[track - 1];
        setTime(entry.start + leadIn);
        if (entry.data)
            response_[6] |= 8;
        response_[8] = static_cast<std::uint8_t>(track % 10);
        break;
    }
    case 6: case 15: break;
    default: response_[1] = 15; break;
    }
    checksum();
}

void CdDrive::process() noexcept
{
    switch (command_[0]) {
    case 0: {
        auto query = response_[1];
        if (image_ && (state_ == play || state_ == pause) && query == 15)
            query = 0;
        if (query == 5 || query == 6) {
            response_[0] = state_;
            checksum();
        } else {
            report(query);
        }
        break;
    }
    case 1: case 0xc:
        state_ = image_ ? toc : empty;
        audioSector_ = false;
        lba_ = 0;
        report(15);
        response_[0] = stop;
        checksum();
        break;
    case 2: report(command_[3]); break;
    case 3: case 4: {
        if (!image_) {
            report(15);
            break;
        }
        const int target = static_cast<int>((digits(command_.data() + 2) * 60
            + digits(command_.data() + 4)) * sectorsPerSecond + digits(command_.data() + 6)) - leadIn;
        lba_ = std::clamp(target, std::min(-leadIn, image_->tracks().front().first), image_->leadOut());
        afterSeek_ = command_[0] == 3 ? play : pause;
        settlingFrames_ = afterSeek_ == play ? decoderSetupUpdates : 0;
        seekFrames_ = afterSeek_ == play ? playReadDelay - settlingFrames_ : seekUpdates;
        state_ = seek;
        audioSector_ = false;
        report(15);
        break;
    }
    case 6: case 0xa:
        state_ = image_ ? pause : empty;
        audioSector_ = false;
        report(0);
        break;
    case 7:
        state_ = image_ ? play : empty;
        settlingFrames_ = 0;
        report(0);
        break;
    default: report(15); break;
    }
}

void CdDrive::write(unsigned index, std::uint8_t value) noexcept
{
    command_[index] = value & 15;
    if (index == command_.size() - 1)
        process();
}

std::uint16_t CdDrive::read(unsigned index) const noexcept
{
    return static_cast<std::uint16_t>((response_[index] << 8) | response_[index + 1]);
}

CdBlock CdDrive::advance(CdSector& sector)
{
    audioSector_ = false;
    if (state_ == seek) {
        if (--seekFrames_ == 0)
            state_ = afterSeek_;
        return CdBlock::none;
    }
    if (state_ != play)
        return CdBlock::none;
    if (settlingFrames_) {
        --settlingFrames_;
        return CdBlock::none;
    }
    if (lba_ >= image_->leadOut()) {
        state_ = end;
        return CdBlock::none;
    }
    const bool data = dataTrack();
    const auto lba = lba_++;
    if (data)
        return image_->readData(lba, sector) ? CdBlock::data : CdBlock::none;
    audioSector_ = image_->readAudio(lba, sector);
    return audioSector_ ? CdBlock::audio : CdBlock::none;
}

void CdController::reset() noexcept
{
    *this = CdController{};
}

std::uint16_t CdController::mode(bool main) const noexcept
{
    return static_cast<std::uint16_t>(((ended_ ? 0x80 : 0) | (ready_ ? 0x40 : 0) | destination_) << 8
        | (main ? 0 : index_));
}

void CdController::setMode(std::uint8_t value) noexcept
{
    destination_ = value & 7;
    dmaByte_ = 0;
    ready_ = ended_ = false;
    if (active_ && (destination_ == 2 || destination_ == 3))
        fillHost();
}

std::uint8_t CdController::readRegister() noexcept
{
    const auto current = index_;
    if (index_)
        index_ = (index_ + 1) & 15;
    switch (current) {
    case 1: return flags_;
    case 2: return static_cast<std::uint8_t>(count_);
    case 3: return static_cast<std::uint8_t>(count_ >> 8);
    case 4: case 5: case 6: case 7: return configuration_ & 1 ? 0 : header_[current - 4];
    case 8: return static_cast<std::uint8_t>(block_);
    case 9: return static_cast<std::uint8_t>(block_ >> 8);
    case 10: return static_cast<std::uint8_t>(write_);
    case 11: return static_cast<std::uint8_t>(write_ >> 8);
    case 12: return control_ & 0x80;
    case 13: return 0;
    case 14: return configuration_ & 12;
    case 15: {
        const auto value = valid_;
        valid_ = 0x80;
        flags_ |= 0x20;
        return value;
    }
    default: return 0xff;
    }
}

void CdController::writeRegister(std::uint8_t value) noexcept
{
    const auto current = index_;
    if (index_)
        index_ = (index_ + 1) & 15;
    switch (current) {
    case 1:
        interface_ = value;
        if (!(interface_ & 2)) {
            active_ = ready_ = false;
            flags_ |= 0x0a;
        }
        break;
    case 2: setByte(count_, 0, value); break;
    case 3: setByte(count_, 8, value & 15); break;
    case 4: setByte(source_, 0, value); break;
    case 5: setByte(source_, 8, value); break;
    case 6:
        if (interface_ & 2) {
            active_ = true;
            ready_ = ended_ = false;
            flags_ &= ~0x0a;
            if (destination_ == 2 || destination_ == 3)
                fillHost();
        }
        break;
    case 7: flags_ |= 0x40; break;
    case 8: setByte(write_, 0, value); break;
    case 9: setByte(write_, 8, value); break;
    case 10:
        control_ = value;
        if (!(control_ & 0x80)) {
            valid_ = 0x80;
            flags_ |= 0x20;
        }
        break;
    case 11: configuration_ = value; break;
    case 12: setByte(block_, 0, value); break;
    case 13: setByte(block_, 8, value); break;
    case 15: {
        const auto destination = destination_;
        const auto dmaBytes = dmaBytes_;
        const auto hostBytes = hostBytes_;
        const auto decodedSectors = decodedSectors_;
        reset();
        destination_ = destination;
        dmaBytes_ = dmaBytes;
        hostBytes_ = hostBytes;
        decodedSectors_ = decodedSectors;
        break;
    }
    }
}

bool CdController::decode(const CdSector& sector) noexcept
{
    if (!(control_ & 0x80))
        return false;
    std::copy_n(sector.begin() + 12, header_.size(), header_.begin());
    valid_ = 0;
    const bool wasIrq = (flags_ & 0x40) == 0 && (interface_ & 0x40);
    flags_ &= ~0x20;
    if ((control_ & 4) && sector[15] == 1) {
        block_ = static_cast<std::uint16_t>(block_ + sector.size());
        write_ = static_cast<std::uint16_t>(write_ + sector.size());
        for (unsigned i = 0; i < 2052; ++i)
            ring_[(block_ + i) & 0x3fff] = sector[12 + i];
        ++decodedSectors_;
    }
    return !wasIrq && (interface_ & 0x20);
}

bool CdController::dmaActive() const noexcept
{
    return active_ && (destination_ == 4 || destination_ == 5 || destination_ == 7);
}

std::uint16_t CdController::transferWord() noexcept
{
    const auto offset = source_ & 0x3ffe;
    const auto value = static_cast<std::uint16_t>((ring_[offset] << 8) | ring_[offset + 1]);
    source_ += 2;
    if (dmaActive()) {
        dmaByte_ += 2;
        dmaBytes_ += count_ == 0 ? 1 : 2;
    }
    if (count_ < 2) {
        count_ = 0xffff;
        flags_ = static_cast<std::uint8_t>((flags_ | 0x0a) & ~0x40);
        active_ = false;
        ended_ = true;
    } else {
        count_ -= 2;
    }
    return value;
}

void CdController::fillHost() noexcept
{
    hostWordBytes_ = count_ == 0 ? 1 : 2;
    host_ = transferWord();
    ready_ = true;
}

std::uint16_t CdController::readHost(bool main) noexcept
{
    const auto value = host_;
    if (ready_ && destination_ == (main ? 2 : 3)) {
        hostBytes_ += hostWordBytes_;
        if (active_)
            fillHost();
        else
            ready_ = false;
    }
    return value;
}

} // namespace acemd
