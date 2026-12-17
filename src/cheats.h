#pragma once

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace acemd {

inline constexpr std::uint32_t workRamCheatBase = 0xff0000;
inline constexpr unsigned workRamSize = 0x10000;
inline constexpr unsigned maxCheats = 256;
inline constexpr unsigned maxCheatName = 64;
inline constexpr unsigned maxCheatDocumentBytes = 1024 * 1024;

struct RamPatch {
    std::uint32_t address{};
    unsigned width = 1;
    std::uint32_t value{};
    bool operator==(const RamPatch&) const = default;
};

bool validRamPatch(RamPatch patch) noexcept;
bool writeRamPatch(std::span<std::uint8_t, workRamSize> ram, RamPatch patch) noexcept;

struct Cheat {
    std::u16string name;
    RamPatch patch;
    bool enabled{}, always{};
    bool operator==(const Cheat&) const = default;
};

bool validCheat(const Cheat& cheat) noexcept;

enum class SearchCondition { equal, unchanged, changed, increased, decreased };

struct SearchResult {
    std::uint32_t address, current;
    std::optional<std::uint32_t> previous;
};

class MemorySearch {
public:
    void capture(std::span<const std::uint8_t, workRamSize> ram);
    void refresh(std::span<const std::uint8_t, workRamSize> ram);
    void reset(unsigned width);
    bool filter(SearchCondition condition, std::uint32_t value = 0);
    unsigned width() const noexcept { return width_; }
    std::size_t size() const noexcept { return offsets_.size(); }
    SearchResult result(std::size_t index) const noexcept;

private:
    unsigned width_ = 1;
    std::vector<std::uint8_t> current_, previous_, refreshed_;
    std::vector<std::uint16_t> offsets_;
};

} // namespace acemd
