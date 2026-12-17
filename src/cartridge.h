#pragma once

#include <cstdint>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace acemd {

enum class Region { japan, northAmerica, europe, japanPal };
inline constexpr std::size_t regionFieldOffset = 0x1f0;
inline constexpr std::size_t regionFieldSize = 16;
unsigned regionMask(std::span<const std::uint8_t, regionFieldSize> field) noexcept;

class Cartridge {
public:
    static constexpr std::uint32_t addressSpace = 0x400000;
    static constexpr std::uint32_t sramControl = 0xa130f1;
    static Cartridge load(const std::filesystem::path& path, bool persistSram = false);
    static Cartridge loadRaw(const std::filesystem::path& path);
    static Cartridge fromBytes(std::vector<std::uint8_t> bytes);

    Region region() const noexcept { return region_; }
    std::size_t sizeBytes() const noexcept { return bytes_.size(); }
    std::span<const std::uint8_t> romBytes() const noexcept { return bytes_; }
    std::string_view zipEntryName() const noexcept { return zipEntryName_; }
    std::uint8_t read(std::uint32_t address) const noexcept;
    void write(std::uint32_t address, std::uint8_t value) noexcept;
    void reset() noexcept;
    void saveSram();
    const std::filesystem::path& sramPath() const noexcept { return sramPath_; }
    std::span<std::uint8_t> batteryRam() noexcept { return sram_; }

private:
    friend class StateCodec;

    explicit Cartridge(std::vector<std::uint8_t> bytes);
    static Cartridge loadZip(const std::filesystem::path& path);
    std::optional<std::size_t> sramIndex(std::uint32_t address) const noexcept;

    std::vector<std::uint8_t> bytes_;
    std::string zipEntryName_;
    Region region_;
    std::vector<std::uint8_t> sram_;
    std::filesystem::path sramPath_;
    std::uint32_t sramStart_{};
    std::uint32_t sramEnd_{};
    unsigned sramStride_{1};
    bool sramMapped_{};
    bool sramProtected_{};
    bool sramDirty_{};
};

} // namespace acemd
