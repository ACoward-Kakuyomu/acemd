#pragma once

#include <cstdint>
#include <filesystem>
#include <span>
#include <string_view>

namespace acemd {

void loadSaveRam(const std::filesystem::path& path, std::span<std::uint8_t> bytes, std::string_view label);
void replaceSaveRam(const std::filesystem::path& path, std::span<const std::uint8_t> bytes, std::string_view label);

} // namespace acemd
