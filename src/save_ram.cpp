#include "save_ram.h"

#include <fstream>
#include <stdexcept>
#include <string>

namespace acemd {

void loadSaveRam(const std::filesystem::path& path, std::span<std::uint8_t> bytes, std::string_view label)
{
    if (path.empty() || !std::filesystem::exists(path))
        return;
    std::ifstream save(path, std::ios::binary | std::ios::ate);
    const auto size = static_cast<std::streamsize>(bytes.size());
    if (save.tellg() != size)
        throw std::runtime_error(std::string(label) + " file size does not match (expected " + std::to_string(size) + " bytes)");
    save.seekg(0);
    if (!save.read(reinterpret_cast<char*>(bytes.data()), size))
        throw std::runtime_error("Could not read the complete " + std::string(label) + " file");
}

void replaceSaveRam(const std::filesystem::path& path, std::span<const std::uint8_t> bytes, std::string_view label)
{
    auto temporary = path;
    temporary += ".tmp";
    std::ofstream save(temporary, std::ios::binary | std::ios::trunc);
    if (!save)
        throw std::runtime_error("Could not open the temporary " + std::string(label) + " file");
    try {
        save.exceptions(std::ios::failbit | std::ios::badbit);
        save.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
        save.close();
        std::filesystem::rename(temporary, path);
    } catch (...) {
        save.exceptions(std::ios::goodbit);
        if (save.is_open())
            save.close();
        std::error_code cleanupError;
        std::filesystem::remove(temporary, cleanupError);
        throw;
    }
}

} // namespace acemd
