#include "cartridge.h"
#include "save_ram.h"

#include <miniz.h>

#include <algorithm>
#include <array>
#include <fstream>
#include <limits>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>

namespace acemd {
namespace {

constexpr std::size_t headerEnd = 0x200;
constexpr std::size_t extraMemory = 0x1b0;

bool validSize(std::uint64_t size)
{
    return size >= headerEnd && size <= Cartridge::addressSpace && size % 2 == 0;
}

void validateSize(std::uint64_t size)
{
    if (!validSize(size))
        throw std::runtime_error("ROM must be an even-sized raw image between 512 bytes and 4 MiB");
}

constexpr auto asciiMatches = [](auto c, char lower) {
    return (c >= 'A' && c <= 'Z' ? c + ('a' - 'A') : c) == lower;
};

bool zipPath(const std::filesystem::path& path)
{
    return std::ranges::equal(path.extension().u8string(), std::string_view(".zip"), asciiMatches);
}

std::size_t readArchive(void* context, mz_uint64 offset, void* data, std::size_t size)
{
    if (offset > static_cast<mz_uint64>(std::numeric_limits<std::streamoff>::max())
        || size > static_cast<std::size_t>(std::numeric_limits<std::streamsize>::max()))
        return 0;
    auto& file = *static_cast<std::ifstream*>(context);
    file.clear();
    file.seekg(static_cast<std::streamoff>(offset));
    file.read(static_cast<char*>(data), static_cast<std::streamsize>(size));
    return static_cast<std::size_t>(file.gcount());
}

Region detectRegion(const std::vector<std::uint8_t>& bytes)
{
    const auto mask = regionMask(std::span(bytes).subspan<regionFieldOffset, regionFieldSize>());
    if (mask & 4) return Region::northAmerica;
    if (mask & 1) return Region::japan;
    if (mask & 8) return Region::europe;
    if (mask & 2) return Region::japanPal;
    return Region::northAmerica;
}

} // namespace

Cartridge Cartridge::loadZip(const std::filesystem::path& path)
{
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    const auto size = file.tellg();
    if (size < 0)
        throw std::runtime_error("Could not open the cartridge ZIP archive");
    mz_zip_archive zip{};
    zip.m_pRead = readArchive;
    zip.m_pIO_opaque = &file;
    if (!mz_zip_reader_init(&zip, static_cast<mz_uint64>(size), MZ_ZIP_FLAG_DO_NOT_SORT_CENTRAL_DIRECTORY))
        throw std::runtime_error("Invalid cartridge ZIP archive");
    struct CloseArchive {
        mz_zip_archive& zip;
        ~CloseArchive() { mz_zip_reader_end(&zip); }
    } closer{zip};

    const auto count = mz_zip_reader_get_num_files(&zip);
    for (mz_uint index = 0; index < count; ++index) {
        mz_zip_archive_file_stat entry{};
        if (!mz_zip_reader_file_stat(&zip, index, &entry) || entry.m_is_directory || !entry.m_is_supported
            || !validSize(entry.m_uncomp_size))
            continue;
        const auto nameLength = mz_zip_reader_get_filename(&zip, index, nullptr, 0);
        if (nameLength <= 1)
            continue;
        std::string name(nameLength, '\0');
        mz_zip_reader_get_filename(&zip, index, name.data(), nameLength);
        name.pop_back();
        if (name.size() >= 4) {
            const auto extension = std::string_view(name).substr(name.size() - 4);
            if (std::ranges::equal(extension, std::string_view(".cue"), asciiMatches)
                || std::ranges::equal(extension, std::string_view(".chd"), asciiMatches))
                continue;
        }

        std::vector<std::uint8_t> bytes(static_cast<std::size_t>(entry.m_uncomp_size));
        if (!mz_zip_reader_extract_to_mem(&zip, index, bytes.data(), bytes.size(), 0))
            continue;
        const auto raw = std::string_view(reinterpret_cast<const char*>(bytes.data()), bytes.size());
        // Disc ID can have the same SEGA header as a cartridge.
        if (raw.substr(0x100).starts_with("SEGA")
            && !raw.starts_with("SEGADISCSYSTEM") && !raw.substr(16).starts_with("SEGADISCSYSTEM")
            && !raw.starts_with("MComprHD")) {
            Cartridge cartridge(std::move(bytes));
            cartridge.zipEntryName_ = std::move(name);
            return cartridge;
        }
    }
    throw std::runtime_error("No supported Mega Drive cartridge found in the ZIP archive");
}

unsigned regionMask(std::span<const std::uint8_t, regionFieldSize> source) noexcept
{
    std::array<char, regionFieldSize> field{};
    std::transform(source.begin(), source.end(), field.begin(), [](std::uint8_t value) {
        return static_cast<char>(value >= 'a' && value <= 'z' ? value - 'a' + 'A' : value);
    });
    const std::string_view countryField(field.data(), field.size());
    constexpr std::string_view padding(" \0", 2);
    const auto first = countryField.find_first_not_of(padding);
    if (first == std::string_view::npos)
        return 0;
    const auto country = countryField.substr(first, countryField.find_last_not_of(padding) - first + 1);
    if (country.starts_with("EUR")) return 8;
    if (country.starts_with("JAP")) return 1;
    if (country.starts_with("USA")) return 4;

    unsigned mask{};
    for (const auto c : country) {
        switch (c) {
        case 'J': mask |= 1; break;
        case 'U': mask |= 4; break;
        case 'E': mask |= 8; break;
        default:
            if (country.size() == 1) {
                if (c >= '0' && c <= '9')
                    mask = static_cast<unsigned>(c - '0');
                else if (c >= 'A' && c <= 'F')
                    mask = static_cast<unsigned>(c - 'A' + 10);
            }
        }
    }
    return mask;
}

Cartridge::Cartridge(std::vector<std::uint8_t> bytes)
    : bytes_(std::move(bytes)), region_(detectRegion(bytes_))
{
    const auto* header = bytes_.data() + extraMemory;
    if (header[0] != 'R' || header[1] != 'A' || (header[2] & 0xe7) != 0xe0 || header[3] != 0x20)
        return;
    const unsigned lanes = (header[2] >> 3) & 3;
    if (lanes == 1)
        return;
    const auto longword = [](const std::uint8_t* data) {
        return (static_cast<std::uint32_t>(data[0]) << 24) | (static_cast<std::uint32_t>(data[1]) << 16)
            | (static_cast<std::uint32_t>(data[2]) << 8) | data[3];
    };
    const auto start = longword(header + 4);
    const auto end = longword(header + 8);
    if (start < 0x200000 || end < start || end >= addressSpace)
        return;
    if (lanes != 0 && ((start & 1) != (lanes & 1) || (end & 1) != (lanes & 1)))
        return;
    sramStart_ = start;
    sramEnd_ = end;
    sramStride_ = lanes == 0 ? 1 : 2;
    sram_.resize((end - start) / sramStride_ + 1, 0xff);
    reset();
}

Cartridge Cartridge::load(const std::filesystem::path& path, bool persistSram)
{
    auto cartridge = zipPath(path) ? loadZip(path) : loadRaw(path);
    if (persistSram && !cartridge.sram_.empty()) {
        cartridge.sramPath_ = path;
        cartridge.sramPath_ += ".srm";
        loadSaveRam(cartridge.sramPath_, cartridge.sram_, "SRAM");
    }
    return cartridge;
}

Cartridge Cartridge::loadRaw(const std::filesystem::path& path)
{
    if (zipPath(path))
        throw std::runtime_error("ZIP archives are supported only for Mega Drive cartridges");
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    const auto length = file.tellg();
    if (length < 0)
        throw std::runtime_error("Could not open or measure ROM file");

    validateSize(static_cast<std::uint64_t>(length));
    std::vector<std::uint8_t> bytes(static_cast<std::size_t>(length));
    file.seekg(0);
    if (!file.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(bytes.size())))
        throw std::runtime_error("Could not read the complete ROM file");

    return Cartridge(std::move(bytes));
}

Cartridge Cartridge::fromBytes(std::vector<std::uint8_t> bytes)
{
    validateSize(bytes.size());
    return Cartridge(std::move(bytes));
}

std::uint8_t Cartridge::read(std::uint32_t address) const noexcept
{
    if (const auto index = sramIndex(address))
        return sram_[*index];
    return address < bytes_.size() ? bytes_[address] : 0xff;
}

void Cartridge::write(std::uint32_t address, std::uint8_t value) noexcept
{
    if (address == sramControl && !sram_.empty()) {
        sramMapped_ = (value & 1) != 0;
        sramProtected_ = (value & 2) != 0;
    } else if (!sramProtected_) {
        if (const auto index = sramIndex(address); index && sram_[*index] != value) {
            sram_[*index] = value;
            sramDirty_ = true;
        }
    }
}

void Cartridge::reset() noexcept
{
    sramMapped_ = !sram_.empty() && sramStart_ >= bytes_.size();
    sramProtected_ = false;
}

std::optional<std::size_t> Cartridge::sramIndex(std::uint32_t address) const noexcept
{
    if (!sramMapped_ || address < sramStart_ || address > sramEnd_)
        return std::nullopt;
    const auto offset = address - sramStart_;
    if (offset % sramStride_ != 0)
        return std::nullopt;
    return offset / sramStride_;
}

void Cartridge::saveSram()
{
    if (!sramDirty_ || sramPath_.empty())
        return;

    replaceSaveRam(sramPath_, sram_, "SRAM");
    sramDirty_ = false;
}

} // namespace acemd
