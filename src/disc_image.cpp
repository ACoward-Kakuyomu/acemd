#include "disc_image.h"
#include "cartridge.h"

#include <algorithm>
#include <charconv>
#include <iomanip>
#include <sstream>
#include <stdexcept>

namespace acemd {
namespace {

unsigned number(std::string_view token)
{
    unsigned result{};
    const auto [end, error] = std::from_chars(token.data(), token.data() + token.size(), result);
    if (error != std::errc{} || end != token.data() + token.size())
        throw std::runtime_error("invalid number");
    return result;
}

int frames(std::string_view token)
{
    if (token.size() != 8 || token[2] != ':' || token[5] != ':')
        throw std::runtime_error("expected MM:SS:FF");
    const auto minutes = number(token.substr(0, 2));
    const auto seconds = number(token.substr(3, 2));
    const auto sectors = number(token.substr(6, 2));
    if (seconds >= 60 || sectors >= sectorsPerSecond)
        throw std::runtime_error("MSF out of range");
    return static_cast<int>((minutes * 60 + seconds) * sectorsPerSecond + sectors);
}

std::string upper(std::string value)
{
    for (auto& c : value)
        if (c >= 'a' && c <= 'z')
            c = static_cast<char>(c - 'a' + 'A');
    return value;
}

std::uint8_t bcd(int value) noexcept
{
    return static_cast<std::uint8_t>((value / 10) * 16 + value % 10);
}

} // namespace

DiscImage DiscImage::load(const std::filesystem::path& path)
{
    const auto extension = upper(path.extension().string());
    if (extension == ".ZIP")
        throw std::runtime_error("ZIP archives are supported only for Mega Drive cartridges");
    if (extension == ".CHD")
        return loadChd(path);
    std::ifstream cue(path, std::ios::binary);
    if (!cue || std::filesystem::file_size(path) > 1024 * 1024)
        throw std::runtime_error("Could not open CUE or file is too large");
    struct Entry {
        unsigned source, size;
        bool data;
        int index0{-1}, index1{-1}, pregap{-1};
    };
    std::vector<Entry> entries;
    DiscImage disc;
    disc.cue_ = path;
    unsigned lineNumber = 0;
    try {
        bool needsTrack = false;
        for (std::string line; std::getline(cue, line);) {
            ++lineNumber;
            if (lineNumber == 1 && line.starts_with("\xef\xbb\xbf"))
                line.erase(0, 3);
            if (line.find('\0') != std::string::npos)
                throw std::runtime_error("invalid CUE encoding");
            std::istringstream input(line);
            std::string command, a, b, extra;
            input >> command;
            command = upper(command);
            if (command.empty() || command == "REM" || command == "TITLE" || command == "PERFORMER"
                || command == "SONGWRITER" || command == "CATALOG" || command == "ISRC" || command == "FLAGS")
                continue;
            if (command == "FILE") {
                if (!(input >> std::quoted(a, '"', '\0') >> b) || upper(b) != "BINARY" || a.empty()
                    || needsTrack || disc.sources_.size() == 99)
                    throw std::runtime_error("expected FILE name BINARY");
                const auto bin = path.parent_path() / std::filesystem::u8path(a);
                std::ifstream stream(bin, std::ios::binary);
                if (!stream)
                    throw std::runtime_error("could not open referenced BIN");
                disc.sources_.push_back({bin, std::move(stream), std::filesystem::file_size(bin)});
                needsTrack = true;
            } else if (command == "TRACK") {
                if (!(input >> a >> b) || disc.sources_.empty() || entries.size() == 99
                    || number(a) != entries.size() + 1)
                    throw std::runtime_error("TRACK numbers must be in order");
                b = upper(b);
                if (b != "AUDIO" && b != "MODE1/2352" && b != "MODE1/2048")
                    throw std::runtime_error("unsupported TRACK mode");
                const unsigned size = b == "MODE1/2048" ? 2048 : 2352;
                if (!needsTrack && entries.back().size != size)
                    throw std::runtime_error("sector width changes within one BIN");
                entries.push_back({static_cast<unsigned>(disc.sources_.size() - 1), size, b != "AUDIO"});
                needsTrack = false;
            } else {
                if (entries.empty() || needsTrack)
                    throw std::runtime_error("missing TRACK");
                auto& entry = entries.back();
                if (command == "INDEX" && (input >> a >> b)) {
                    if (a == "00" && entry.index0 < 0 && entry.index1 < 0)
                        entry.index0 = frames(b);
                    else if (a == "01" && entry.index1 < 0)
                        entry.index1 = frames(b);
                    else
                        throw std::runtime_error("expected ordered INDEX 00/01");
                } else if (command == "PREGAP" && (input >> a) && entry.pregap < 0 && entry.index0 < 0 && entry.index1 < 0) {
                    entry.pregap = frames(a);
                } else {
                    throw std::runtime_error("unsupported CUE command or invalid arguments");
                }
            }
            if (input >> extra)
                throw std::runtime_error("unexpected trailing CUE content");
        }
        if (cue.bad() || entries.empty() || needsTrack)
            throw std::runtime_error("incomplete CUE");
        int nextLba = 0;
        for (unsigned i = 0; i < entries.size(); ++i) {
            const auto& entry = entries[i];
            const auto& source = disc.sources_[entry.source];
            const auto sectors = source.size / entry.size;
            if (source.size % entry.size || sectors >= 100 * 60 * sectorsPerSecond)
                throw std::runtime_error("invalid BIN length");
            const int first = entry.index0 >= 0 ? entry.index0 : entry.index1;
            const int gap = std::max(0, entry.pregap);
            int end = static_cast<int>(sectors);
            if (i + 1 < entries.size() && entries[i + 1].source == entry.source) {
                const auto& next = entries[i + 1];
                end = next.index0 >= 0 ? next.index0 : next.index1;
            }
            const bool firstInFile = i == 0 || entries[i - 1].source != entry.source;
            if (first < 0 || entry.index1 < first || end <= entry.index1 || end > static_cast<int>(sectors)
                || (firstInFile && first != 0))
                throw std::runtime_error("invalid INDEX range for track " + std::to_string(i + 1));
            if (i == 0)
                nextLba = first - entry.index1 - gap;
            const int fileLba = nextLba + gap;
            disc.tracks_.push_back({nextLba, fileLba + entry.index1 - first, fileLba + end - first, entry.data});
            disc.extents_.push_back({entry.source, entry.size, fileLba, first});
            nextLba = disc.tracks_.back().end;
            if (nextLba + leadIn >= 100 * 60 * sectorsPerSecond)
                throw std::runtime_error("disc exceeds CDD address range");
        }
    } catch (const std::runtime_error& error) {
        throw std::runtime_error("CUE line " + std::to_string(lineNumber) + ": " + error.what());
    }
    return disc;
}

std::vector<std::filesystem::path> DiscImage::files() const
{
    std::vector<std::filesystem::path> paths{cue_};
    for (const auto& source : sources_)
        paths.push_back(source.path);
    return paths;
}

unsigned DiscImage::trackAt(int lba) const noexcept
{
    const auto track = std::ranges::upper_bound(tracks_, lba, {}, &Track::end);
    return static_cast<unsigned>(track - tracks_.begin());
}

bool DiscImage::usesFile(const std::filesystem::path& path) const
{
    std::error_code error;
    if (std::filesystem::equivalent(cue_, path, error))
        return true;
    return std::ranges::any_of(sources_, [&](const Source& source) {
        return std::filesystem::equivalent(source.path, path, error);
    });
}

bool DiscImage::readData(int lba, CdSector& result)
{
    const auto index = trackAt(lba);
    if (index == tracks_.size() || lba < std::min(-leadIn, tracks_.front().first) || !tracks_[index].data)
        return false;
    const auto& extent = extents_[index];
    CdSector sector{};
    const int absolute = std::max(0, lba + leadIn);
    std::fill(sector.begin() + 1, sector.begin() + 11, 0xff);
    sector[12] = bcd(absolute / (60 * sectorsPerSecond));
    sector[13] = bcd((absolute / sectorsPerSecond) % 60);
    sector[14] = bcd(absolute % sectorsPerSecond);
    sector[15] = 1;
    if (lba >= extent.fileLba) {
        const auto start = extent.sectorSize == sector.size() ? 0 : 16;
        if (!readSector(index, lba, sector.data() + start) || sector[15] != 1)
            return false;
    }
    result = sector;
    return true;
}

bool DiscImage::readAudio(int lba, CdSector& result)
{
    const auto index = trackAt(lba);
    if (index == tracks_.size() || lba < tracks_[index].first || tracks_[index].data)
        return false;
    const auto& extent = extents_[index];
    CdSector sector{};
    if (lba >= extent.fileLba && !readSector(index, lba, sector.data()))
        return false;
    result = sector;
    return true;
}

std::optional<Region> DiscImage::bootRegion()
{
    if (!tracks_.front().data)
        return std::nullopt;
    CdSector sector;
    if (!readData(tracks_.front().start, sector))
        return std::nullopt;
    const auto data = std::span(sector).subspan<16>(); // Mode 1 user data.
    if (!std::string_view(reinterpret_cast<const char*>(data.data()), data.size()).starts_with("SEGADISCSYSTEM"))
        return std::nullopt;

    // The security program identifies the boot BIOS even if Disc ID metadata disagrees.
    switch (data[0x20b]) {
    case 0xa1: return Region::japan;
    case 0x64: return Region::europe;
    }
    if (std::ranges::any_of(data.subspan<0x200, 12>(), [](auto byte) { return byte != 0; }))
        return Region::northAmerica;
    switch (regionMask(data.subspan<regionFieldOffset, regionFieldSize>())) {
    case 1: return Region::japan;
    case 4: return Region::northAmerica;
    case 8: return Region::europe;
    default: return std::nullopt;
    }
}

bool DiscImage::readSector(unsigned index, int lba, std::uint8_t* destination)
{
    const auto& extent = extents_[index];
    if (chd_)
        return readChd(extent.sector + lba - extent.fileLba, extent.sectorSize, !tracks_[index].data, destination);
    auto& bin = sources_[extent.source].stream;
    const auto offset = static_cast<std::streamoff>(extent.sector + lba - extent.fileLba) * extent.sectorSize;
    bin.clear();
    bin.seekg(offset);
    return static_cast<bool>(bin.read(reinterpret_cast<char*>(destination), extent.sectorSize));
}

} // namespace acemd
