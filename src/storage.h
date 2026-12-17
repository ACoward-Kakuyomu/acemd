#pragma once

#include "pad.h"
#include "cheats.h"

#include <array>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

struct sqlite3;

namespace acemd {

enum class Region;

using Bytes = std::vector<std::uint8_t>;
using PadKinds = std::array<PadKind, 2>;

struct BiosDigests {
    std::string sha256, sha512, sha1;
    bool operator==(const BiosDigests&) const = default;
};

struct BiosRegistration {
    std::filesystem::path path;
    Region region;
    std::string title;
    BiosDigests digests;
};

class Storage {
public:
    explicit Storage(const std::filesystem::path& path);
    ~Storage();
    Storage(const Storage&) = delete;
    Storage& operator=(const Storage&) = delete;

    enum class Kind { settings, sram, bram };
    std::optional<Bytes> read(Kind kind, std::string_view key);
    void write(Kind kind, std::string_view key, std::span<const std::uint8_t> data);
    void transaction(const std::function<void()>& writeRecords);
    std::optional<PadKinds> padKinds(std::string_view media);
    void savePadKinds(std::string_view media, const PadKinds& kinds);
    std::vector<Cheat> readCheats(std::string_view media);
    void saveCheats(std::string_view media, std::span<const Cheat> cheats);
    std::string cheatDocument(std::string_view media, std::span<const Cheat> cheats, bool exporting = false);
    std::optional<std::vector<Cheat>> parseCheatDocument(std::string_view media, std::string_view document);

    static constexpr unsigned stateSlotCount = 10;
    struct StateInfo {
        std::u16string savedAt;
        std::u16string title;
    };
    using StateSlots = std::array<std::optional<StateInfo>, stateSlotCount>;
    StateSlots stateSlots(std::string_view media);
    std::optional<Bytes> readState(std::string_view media, unsigned slot);
    void saveState(std::string_view media, unsigned slot, std::span<const std::uint8_t> data);
    void updateStateSnapshot(std::string_view media, unsigned slot, std::span<const std::uint8_t> data);
    void renameState(std::string_view media, unsigned slot, std::u16string_view title);
    std::vector<BiosRegistration> biosRegistrations();
    static constexpr std::string_view inputBindingsKey = "input-bindings";
    struct Setting {
        std::string_view key;
        std::span<const std::uint8_t> data;
    };
    void saveFrontendSettings(std::span<const BiosRegistration> entries,
        std::span<const std::uint8_t> inputBindings = {}, std::span<const Setting> settings = {});

private:
    struct Close { void operator()(sqlite3* db) const noexcept; };
    std::unique_ptr<sqlite3, Close> db_;
};

} // namespace acemd
