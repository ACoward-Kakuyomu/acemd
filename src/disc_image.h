#pragma once

#include <array>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <memory>
#include <optional>
#include <vector>

namespace acemd {

enum class Region;

inline constexpr int sectorsPerSecond = 75;
inline constexpr int leadIn = 2 * sectorsPerSecond;
using CdSector = std::array<std::uint8_t, 2352>;

class DiscImage {
public:
    struct Track {
        int first, start, end;
        bool data;
    };

    static DiscImage load(const std::filesystem::path& cue);
    ~DiscImage();
    DiscImage(DiscImage&&) noexcept;
    DiscImage& operator=(DiscImage&&) noexcept;
    const std::vector<Track>& tracks() const noexcept { return tracks_; }
    int leadOut() const noexcept { return tracks_.back().end; }
    unsigned trackAt(int lba) const noexcept;
    bool readData(int lba, CdSector& sector);
    std::optional<Region> bootRegion();
    bool readAudio(int lba, CdSector& sector);
    bool usesFile(const std::filesystem::path& path) const;
    std::vector<std::filesystem::path> files() const;

private:
    DiscImage();
    struct Chd;
    static DiscImage loadChd(const std::filesystem::path& path);

    struct Source {
        std::filesystem::path path;
        std::ifstream stream;
        std::uint64_t size;
    };
    struct Extent {
        unsigned source, sectorSize;
        int fileLba, sector;
    };

    bool readSector(unsigned index, int lba, std::uint8_t* destination);
    bool readChd(unsigned sector, unsigned size, bool audio, std::uint8_t* destination);

    std::vector<Source> sources_;
    std::filesystem::path cue_;
    std::vector<Track> tracks_;
    std::vector<Extent> extents_;
    std::unique_ptr<Chd> chd_;
};

} // namespace acemd
