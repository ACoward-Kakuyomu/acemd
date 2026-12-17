#pragma once

#include "storage.h"

#include <filesystem>
#include <string>

namespace acemd::win32 {

std::string mediaIdentity(const std::filesystem::path& path);
std::string mediaIdentity(std::span<const std::uint8_t> bytes);
BiosDigests biosDigests(std::span<const std::uint8_t> bytes);

} // namespace acemd::win32
