#include "media_identity.h"

#include <windows.h>
#include <bcrypt.h>
#include <array>
#include <fstream>
#include <stdexcept>
#include <vector>

namespace acemd::win32 {
namespace {

void check(NTSTATUS result)
{
    if (result < 0)
        throw std::runtime_error("Could not calculate media hash");
}

class MediaHash {
    struct Algorithm {
        BCRYPT_ALG_HANDLE handle{};
        ~Algorithm() { if (handle) BCryptCloseAlgorithmProvider(handle, 0); }
    } algorithm_;
    struct Hash {
        BCRYPT_HASH_HANDLE handle{};
        ~Hash() { if (handle) BCryptDestroyHash(handle); }
    } hash_;
public:
    explicit MediaHash(LPCWSTR algorithm)
    {
        check(BCryptOpenAlgorithmProvider(&algorithm_.handle, algorithm, nullptr, 0));
        check(BCryptCreateHash(algorithm_.handle, &hash_.handle, nullptr, 0, nullptr, 0, 0));
    }

    void update(std::span<const std::uint8_t> bytes)
    {
        check(BCryptHashData(hash_.handle, const_cast<PUCHAR>(bytes.data()), static_cast<ULONG>(bytes.size()), 0));
    }

    std::string finish(ULONG length)
    {
        std::array<unsigned char, 64> digest{};
        check(BCryptFinishHash(hash_.handle, digest.data(), length, 0));
        constexpr std::string_view hex = "0123456789abcdef";
        std::string result;
        result.reserve(length * 2);
        for (const auto byte : std::span(digest).first(length)) {
            result.push_back(hex[byte >> 4]);
            result.push_back(hex[byte & 15]);
        }
        return result;
    }
};

} // namespace

std::string mediaIdentity(const std::filesystem::path& path)
{
    std::ifstream input(path, std::ios::binary);
    if (!input)
        throw std::runtime_error("Could not read media for SHA-256");
    MediaHash hash(BCRYPT_SHA256_ALGORITHM);
    std::vector<unsigned char> buffer(1024 * 1024);
    while (input) {
        input.read(reinterpret_cast<char*>(buffer.data()), buffer.size());
        hash.update(std::span(buffer).first(static_cast<std::size_t>(input.gcount())));
    }
    if (input.bad() || !input.eof())
        throw std::runtime_error("Could not finish reading media for SHA-256");
    return hash.finish(32);
}

std::string mediaIdentity(std::span<const std::uint8_t> bytes)
{
    MediaHash hash(BCRYPT_SHA256_ALGORITHM);
    hash.update(bytes);
    return hash.finish(32);
}

BiosDigests biosDigests(std::span<const std::uint8_t> bytes)
{
    const auto digest = [&](LPCWSTR algorithm, ULONG length) {
        MediaHash hash(algorithm);
        hash.update(bytes);
        return hash.finish(length);
    };
    return {digest(BCRYPT_SHA256_ALGORITHM, 32), digest(BCRYPT_SHA512_ALGORITHM, 64),
        digest(BCRYPT_SHA1_ALGORITHM, 20)};
}

} // namespace acemd::win32
