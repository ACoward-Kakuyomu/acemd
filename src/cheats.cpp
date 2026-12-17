#include "cheats.h"

#include <algorithm>
#include <numeric>
#include <utility>

namespace acemd {
namespace {
bool validWidth(unsigned width) noexcept { return width == 1 || width == 2 || width == 4; }

bool fits(std::uint32_t value, unsigned width) noexcept
{
    return value < (std::uint64_t{1} << (8 * width));
}

std::uint32_t readValue(std::span<const std::uint8_t> bytes, unsigned offset, unsigned width) noexcept
{
    std::uint32_t value{};
    for (unsigned i = 0; i < width; ++i)
        value = (value << 8) | bytes[offset + i];
    return value;
}
} // namespace

bool validRamPatch(RamPatch patch) noexcept
{
    return validWidth(patch.width) && patch.address >= workRamCheatBase
        && patch.address - workRamCheatBase <= workRamSize - patch.width && fits(patch.value, patch.width);
}

bool writeRamPatch(std::span<std::uint8_t, workRamSize> ram, RamPatch patch) noexcept
{
    if (!validRamPatch(patch))
        return false;
    const auto offset = patch.address - workRamCheatBase;
    for (unsigned i = 0; i < patch.width; ++i)
        ram[offset + i] = static_cast<std::uint8_t>(patch.value >> (8 * (patch.width - 1 - i)));
    return true;
}

bool validCheat(const Cheat& cheat) noexcept
{
    return cheat.name.size() <= maxCheatName && cheat.name.find_first_not_of(u" \t") != std::u16string::npos
        && std::ranges::none_of(cheat.name, [](char16_t ch) { return ch < u' ' || ch == 0x7f; })
        && validRamPatch(cheat.patch);
}

void MemorySearch::capture(std::span<const std::uint8_t, workRamSize> ram)
{
    refreshed_.clear();
    if (current_.empty()) {
        current_.assign(ram.begin(), ram.end());
        reset(width_);
    } else {
        previous_ = current_;
        current_.assign(ram.begin(), ram.end());
    }
}

void MemorySearch::refresh(std::span<const std::uint8_t, workRamSize> ram)
{
    if (!current_.empty())
        refreshed_.assign(ram.begin(), ram.end());
}

void MemorySearch::reset(unsigned width)
{
    if (!validWidth(width))
        return;
    width_ = width;
    offsets_.resize(current_.size() < width ? 0 : current_.size() - width + 1);
    std::iota(offsets_.begin(), offsets_.end(), std::uint16_t{});
}

bool MemorySearch::filter(SearchCondition condition, std::uint32_t value)
{
    if (condition == SearchCondition::equal ? !fits(value, width_) : previous_.empty())
        return false;
    const auto& displayed = refreshed_.empty() ? current_ : refreshed_;
    std::erase_if(offsets_, [&](unsigned offset) {
        const auto current = readValue(displayed, offset, width_);
        const auto old = condition == SearchCondition::equal ? value : readValue(previous_, offset, width_);
        switch (condition) {
        case SearchCondition::equal: case SearchCondition::unchanged: return current != old;
        case SearchCondition::changed: return current == old;
        case SearchCondition::increased: return current <= old;
        case SearchCondition::decreased: return current >= old;
        }
        return false;
    });
    return true;
}

SearchResult MemorySearch::result(std::size_t index) const noexcept
{
    const auto offset = offsets_[index];
    const auto& displayed = refreshed_.empty() ? current_ : refreshed_;
    return {workRamCheatBase + offset, readValue(displayed, offset, width_),
        previous_.empty() ? std::nullopt : std::optional{readValue(previous_, offset, width_)}};
}

} // namespace acemd
