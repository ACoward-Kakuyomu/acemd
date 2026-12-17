#include "disc_image.h"

#include <libchdr/chd.h>
#include <algorithm>
#include <charconv>
#include <span>
#include <cstdio>
#include <cstring>
#include <limits>
#include <sstream>
#include <stdexcept>

namespace acemd {
namespace {
constexpr unsigned unit = 2448;
constexpr unsigned trackAlignment = 4;
constexpr int maxSectors = 100 * 60 * sectorsPerSecond;
constexpr unsigned headerSize = 124;

std::uint64_t be(const unsigned char* bytes, unsigned count)
{
    std::uint64_t value = 0;
    while (count--)
        value = (value << 8) | *bytes++;
    return value;
}

int seek(std::FILE* file, std::int64_t offset, int origin)
{
#ifdef _WIN32
    return _fseeki64(file, offset, origin);
#else
    return fseeko(file, offset, origin);
#endif
}

std::string field(std::istringstream& input, std::string_view key)
{
    std::string token;
    if (!(input >> token) || !token.starts_with(key) || token.size() == key.size())
        throw std::runtime_error("Invalid CHD track metadata");
    return token.substr(key.size());
}

} // namespace

struct DiscImage::Chd {
    std::unique_ptr<std::FILE, decltype(&std::fclose)> file{nullptr, std::fclose};
    std::unique_ptr<chd_file, decltype(&chd_close)> decoder{nullptr, chd_close};
    std::uint64_t fileSize{};
    std::vector<std::uint16_t> buffer;
    unsigned cached = std::numeric_limits<unsigned>::max();

    void read(std::uint64_t offset, std::span<unsigned char> bytes)
    {
        if (offset > fileSize || bytes.size() > fileSize - offset
            || seek(file.get(), offset, SEEK_SET) || std::fread(bytes.data(), 1, bytes.size(), file.get()) != bytes.size())
            throw std::runtime_error("Invalid or truncated CHD");
    }
};

DiscImage::DiscImage() = default;
DiscImage::~DiscImage() = default;
DiscImage::DiscImage(DiscImage&&) noexcept = default;
DiscImage& DiscImage::operator=(DiscImage&&) noexcept = default;

DiscImage DiscImage::loadChd(const std::filesystem::path& path)
{
    DiscImage disc;
    disc.cue_ = path;
    disc.chd_ = std::make_unique<Chd>();
    auto& chd = *disc.chd_;
#ifdef _WIN32
    std::FILE* opened{};
    _wfopen_s(&opened, path.c_str(), L"rb");
    chd.file.reset(opened);
#else
    chd.file.reset(std::fopen(path.c_str(), "rb"));
#endif
    if (!chd.file)
        throw std::runtime_error("Could not open CHD");
    chd.fileSize = std::filesystem::file_size(path);
    std::array<unsigned char, headerSize> header{};
    chd.read(0, header);
    if (std::memcmp(header.data(), "MComprHD", 8) || be(&header[8], 4) != headerSize
        || be(&header[12], 4) != 5 || std::ranges::any_of(std::span(header).subspan(104), [](auto b) { return b != 0; }))
        throw std::runtime_error("Expected a standalone CHD v5 image");
    const auto logical = be(&header[32], 8);
    const auto hunkBytes = be(&header[56], 4);
    if (be(&header[60], 4) != unit || !logical || logical % unit || logical / unit > maxSectors + 99 * 3
        || !hunkBytes || hunkBytes % unit || hunkBytes > 1024 * 1024)
        throw std::runtime_error("Invalid CHD CD geometry");
    const auto hunks = (logical + hunkBytes - 1) / hunkBytes;
    const auto mapOffset = be(&header[40], 8);
    const bool compressed = be(&header[16], 4) != 0;
    if (mapOffset < headerSize || mapOffset > chd.fileSize
        || (compressed ? 16 : hunks * 4) > chd.fileSize - mapOffset)
        throw std::runtime_error("Invalid CHD map");
    if (compressed) {
        std::array<unsigned char, 16> map{};
        chd.read(mapOffset, map);
        const auto bytes = be(map.data(), 4);
        if (!bytes || bytes > hunks * 16 + 1024 || bytes > chd.fileSize - mapOffset - map.size()
            || map[12] > 24 || map[13] > 32 || map[14] > 32)
            throw std::runtime_error("Invalid CHD compressed map");
    }

    int nextLba = 0;
    unsigned stored = 0, entries = 0;
    for (auto offset = be(&header[48], 8); offset;) {
        std::array<unsigned char, 16> meta{};
        if (offset < headerSize || ++entries > 1024)
            throw std::runtime_error("Invalid CHD metadata chain");
        chd.read(offset, meta);
        const auto length = be(&meta[5], 3);
        if (length > chd.fileSize - offset - meta.size())
            throw std::runtime_error("Truncated CHD metadata");
        const auto tag = be(meta.data(), 4);
        if (tag == CDROM_TRACK_METADATA2_TAG) {
            if (!length || length > 512 || disc.tracks_.size() == 99)
                throw std::runtime_error("Invalid CHD track descriptor");
            std::array<unsigned char, 512> data{};
            chd.read(offset + meta.size(), std::span(data).first(length));
            const std::string_view text(reinterpret_cast<const char*>(data.data()), length - (data[length - 1] == 0));
            std::istringstream input{std::string(text)};
            const auto track = field(input, "TRACK:");
            const auto type = field(input, "TYPE:");
            const auto subtype = field(input, "SUBTYPE:");
            const auto count = field(input, "FRAMES:");
            const auto gap = field(input, "PREGAP:");
            const auto pgtype = field(input, "PGTYPE:");
            const auto pgsub = field(input, "PGSUB:");
            const auto postgap = field(input, "POSTGAP:");
            std::string extra;
            if (track != std::to_string(disc.tracks_.size() + 1) || subtype != "NONE"
                || pgsub != "NONE" || postgap != "0" || (input >> extra))
                throw std::runtime_error("Unsupported CHD track layout");
            const auto decimal = [](const std::string& value) {
                unsigned result{};
                const auto end = value.data() + value.size();
                const auto parsed = std::from_chars(value.data(), end, result);
                if (parsed.ec != std::errc{} || parsed.ptr != end || result >= maxSectors)
                    throw std::runtime_error("Invalid CHD track length");
                return static_cast<int>(result);
            };
            const auto size = type == "MODE1" ? 2048u : static_cast<unsigned>(CdSector{}.size());
            if (type != "MODE1" && type != "MODE1_RAW" && type != "AUDIO")
                throw std::runtime_error("Unsupported CHD track type");
            const int frames = decimal(count), pregap = decimal(gap);
            const bool recorded = pgtype.starts_with('V');
            if (!frames || (recorded && (pregap >= frames || pgtype.substr(1) != type)))
                throw std::runtime_error("Invalid CHD pregap");
            if (disc.tracks_.empty())
                nextLba = -pregap;
            const int fileLba = nextLba + (recorded ? 0 : pregap);
            const int end = fileLba + frames;
            if (end >= maxSectors - leadIn)
                throw std::runtime_error("CHD lead-out exceeds CDD address range");
            disc.tracks_.push_back({nextLba, nextLba + pregap, end, type != "AUDIO"});
            disc.extents_.push_back({0, size, fileLba, static_cast<int>(stored)});
            nextLba = end;
            stored += (frames + trackAlignment - 1) / trackAlignment * trackAlignment;
        } else if (tag == CDROM_TRACK_METADATA_TAG || tag == GDROM_TRACK_METADATA_TAG || tag == GDROM_OLD_METADATA_TAG) {
            throw std::runtime_error("Unsupported CHD disc metadata");
        }
        offset = be(&meta[8], 8);
    }
    if (disc.tracks_.empty() || stored != logical / unit)
        throw std::runtime_error("CHD tracks do not cover the logical stream");

    static const core_file_callbacks callbacks{
        [](void* data) { return static_cast<Chd*>(data)->fileSize; },
        [](void* out, std::size_t size, std::size_t count, void* data) {
            return std::fread(out, size, count, static_cast<Chd*>(data)->file.get());
        },
        [](void*) { return 0; },
        [](void* data, std::int64_t offset, int origin) { return seek(static_cast<Chd*>(data)->file.get(), offset, origin); }
    };
    chd_file* decoder{};
    const auto error = chd_open_core_file_callbacks(&callbacks, &chd, CHD_OPEN_READ, nullptr, &decoder);
    if (error != CHDERR_NONE)
        throw std::runtime_error(std::string("CHD: ") + chd_error_string(error));
    chd.decoder.reset(decoder);

    // libchdr follows self-references recursively. Bound the chain before any guest reads.
    const auto* decoded = chd_get_header(decoder);
    std::vector<unsigned char> depth(compressed ? hunks : 0);
    for (unsigned i = 0; i < hunks; ++i) {
        const auto* entry = decoded->rawmap + i * decoded->mapentrybytes;
        if (!compressed) {
            const auto offset = be(entry, 4) * hunkBytes;
            if (offset && (offset < headerSize || offset > chd.fileSize || hunkBytes > chd.fileSize - offset))
                throw std::runtime_error("Invalid CHD hunk offset");
        } else {
            const auto offset = be(entry + 4, 6);
            const auto length = be(entry + 1, 3);
            if (entry[0] == 5 && offset < i && depth[offset] < 64) {
                depth[i] = depth[offset] + 1;
            } else if (entry[0] > 4 || (entry[0] == 4 && length != hunkBytes)
                || (entry[0] < 4 && !decoded->compression[entry[0]])
                || !length || length > hunkBytes || offset < headerSize || offset > chd.fileSize || length > chd.fileSize - offset) {
                throw std::runtime_error("Invalid CHD hunk or self-reference");
            }
        }
    }
    chd.buffer.resize(hunkBytes / sizeof(std::uint16_t));
    return disc;
}

bool DiscImage::readChd(unsigned sector, unsigned size, bool audio, std::uint8_t* destination)
{
    auto& chd = *chd_;
    const auto unitsPerHunk = static_cast<unsigned>(chd.buffer.size() * sizeof(std::uint16_t) / unit);
    const auto hunk = sector / unitsPerHunk;
    if (chd.cached != hunk) {
        chd.cached = std::numeric_limits<unsigned>::max();
        if (chd_read(chd.decoder.get(), hunk, chd.buffer.data()) != CHDERR_NONE)
            return false;
        chd.cached = hunk;
    }
    const auto* frame = reinterpret_cast<const std::uint8_t*>(chd.buffer.data()) + sector % unitsPerHunk * unit;
    if (audio) {
        for (unsigned i = 0; i < size; i += 2) {
            destination[i] = frame[i + 1];
            destination[i + 1] = frame[i];
        }
    } else {
        std::copy_n(frame, size, destination);
    }
    return true;
}

} // namespace acemd
