#include "storage.h"
#include "cartridge.h"

#include <sqlite3.h>
#include <algorithm>
#include <stdexcept>

namespace acemd {
namespace {

constexpr int schemaVersion = 3;
constexpr std::string_view legacyPadDefaults = "pads";
constexpr std::string_view mediaPadPrefix = "media-pads:";
constexpr std::string_view cheatsPrefix = "cheats:";
constexpr int cheatDocumentVersion = 1;
constexpr std::string_view recordsSchema = "CREATE TABLE records("
    "kind INTEGER NOT NULL, media TEXT NOT NULL, data BLOB NOT NULL, "
    "PRIMARY KEY(kind, media)) STRICT";

void check(sqlite3* db, int result, int expected = SQLITE_OK)
{
    if (result != expected)
        throw std::runtime_error(std::string("acemd database: ") + (db ? sqlite3_errmsg(db) : sqlite3_errstr(result)));
}

using Statement = std::unique_ptr<sqlite3_stmt, decltype(&sqlite3_finalize)>;

void execute(sqlite3* db, const char* sql)
{
    check(db, sqlite3_exec(db, sql, nullptr, nullptr, nullptr));
}

Statement prepare(sqlite3* db, const char* sql)
{
    sqlite3_stmt* raw{};
    check(db, sqlite3_prepare_v2(db, sql, -1, &raw, nullptr));
    return Statement(raw, sqlite3_finalize);
}

Statement prepare(sqlite3* db, const char* sql, Storage::Kind kind, std::string_view key)
{
    auto stmt = prepare(db, sql);
    auto* raw = stmt.get();
    check(db, sqlite3_bind_int(raw, 1, static_cast<int>(kind)));
    check(db, sqlite3_bind_text64(raw, 2, key.data(), key.size(), SQLITE_TRANSIENT, SQLITE_UTF8));
    return stmt;
}

Statement prepareState(sqlite3* db, const char* sql, std::string_view media, unsigned slot)
{
    auto stmt = prepare(db, sql);
    check(db, sqlite3_bind_text64(stmt.get(), 1, media.data(), media.size(), SQLITE_TRANSIENT, SQLITE_UTF8));
    check(db, sqlite3_bind_int(stmt.get(), 2, static_cast<int>(slot)));
    return stmt;
}

void bindBlob(sqlite3* db, sqlite3_stmt* stmt, int index, std::span<const std::uint8_t> data)
{
    const auto result = data.empty() ? sqlite3_bind_zeroblob(stmt, index, 0)
        : sqlite3_bind_blob64(stmt, index, data.data(), data.size(), SQLITE_TRANSIENT);
    check(db, result);
}

std::optional<Bytes> readBlob(sqlite3* db, sqlite3_stmt* stmt)
{
    const auto result = sqlite3_step(stmt);
    if (result == SQLITE_DONE)
        return std::nullopt;
    check(db, result, SQLITE_ROW);
    const auto* data = static_cast<const std::uint8_t*>(sqlite3_column_blob(stmt, 0));
    const int length = sqlite3_column_bytes(stmt, 0);
    if (length && !data)
        throw std::runtime_error("Could not read acemd database record");
    return length ? Bytes(data, data + length) : Bytes{};
}

std::u16string readText(sqlite3_stmt* stmt, int column)
{
    const auto* text = static_cast<const char16_t*>(sqlite3_column_text16(stmt, column));
    return text ? std::u16string(text, sqlite3_column_bytes16(stmt, column) / sizeof(char16_t)) : std::u16string{};
}

std::string readUtf8(sqlite3_stmt* stmt, int column)
{
    const auto* text = reinterpret_cast<const char*>(sqlite3_column_text(stmt, column));
    if (!text)
        throw std::runtime_error("Could not read database text");
    return {text, static_cast<std::size_t>(sqlite3_column_bytes(stmt, column))};
}

bool prepareUnversioned(sqlite3* db)
{
    bool empty{};
    bool recognized{};
    {
        const auto stmt = prepare(db, "SELECT sql FROM sqlite_schema WHERE name NOT GLOB 'sqlite_*'");
        const auto result = sqlite3_step(stmt.get());
        empty = result == SQLITE_DONE;
        if (!empty) {
            check(db, result, SQLITE_ROW);
            const auto* sql = reinterpret_cast<const char*>(sqlite3_column_text(stmt.get(), 0));
            if (sql && recordsSchema == sql) {
                const auto next = sqlite3_step(stmt.get());
                if (next != SQLITE_ROW)
                    check(db, next, SQLITE_DONE);
                recognized = next == SQLITE_DONE;
            }
        }
    }
    if (!empty && !recognized)
        return false;
    if (empty)
        execute(db, recordsSchema.data());
    return true;
}

int initialize(sqlite3* db)
{
    execute(db, "BEGIN IMMEDIATE");
    const auto version = [&] {
        const auto stmt = prepare(db, "PRAGMA user_version");
        check(db, sqlite3_step(stmt.get()), SQLITE_ROW);
        return sqlite3_column_int(stmt.get(), 0);
    }();
    if (version == schemaVersion) {
        execute(db, "COMMIT");
        return version;
    }
    if (version != 1 && version != 2 && (version != 0 || !prepareUnversioned(db))) {
        execute(db, "ROLLBACK");
        return version;
    }
    if (version < 2) {
        const auto slotsSchema = std::string("CREATE TABLE save_states("
            "media TEXT NOT NULL, slot INTEGER NOT NULL CHECK(slot BETWEEN 1 AND ")
            + std::to_string(Storage::stateSlotCount) + "), data BLOB NOT NULL, saved_at TEXT,"
            " title TEXT NOT NULL DEFAULT '', PRIMARY KEY(media,slot)) STRICT";
        execute(db, slotsSchema.c_str());
        execute(db, "INSERT INTO save_states(media,slot,data) SELECT media,1,data FROM records WHERE kind=3;"
            " DELETE FROM records WHERE kind=3;");
    }
    execute(db, "CREATE TABLE mega_cd_bios("
        "position INTEGER PRIMARY KEY, path TEXT NOT NULL UNIQUE, region INTEGER NOT NULL, title TEXT NOT NULL,"
        " sha256 TEXT NOT NULL, sha512 TEXT NOT NULL, sha1 TEXT NOT NULL, UNIQUE(sha256,sha512,sha1)) STRICT");
    execute(db, ("PRAGMA user_version=" + std::to_string(schemaVersion)).c_str());
    execute(db, "COMMIT");
    return schemaVersion;
}

} // namespace

Storage::Storage(const std::filesystem::path& path)
{
    if (path.has_parent_path())
        std::filesystem::create_directories(path.parent_path());
    const auto utf8 = path.u8string();
    const auto open = [&] {
        sqlite3* db{};
        const auto result = sqlite3_open_v2(reinterpret_cast<const char*>(utf8.c_str()), &db,
            SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE, nullptr);
        db_.reset(db);
        check(db, result);
        check(db, sqlite3_busy_timeout(db, 1000));
        return initialize(db);
    };
    const auto version = open();
    if (version == schemaVersion)
        return;

    // Fold any committed WAL frames into the file before moving it on its own.
    {
        const auto stmt = prepare(db_.get(), "PRAGMA journal_mode=DELETE");
        check(db_.get(), sqlite3_step(stmt.get()), SQLITE_ROW);
        const auto* mode = reinterpret_cast<const char*>(sqlite3_column_text(stmt.get(), 0));
        if (!mode || std::string_view(mode) != "delete")
            throw std::runtime_error("Could not prepare the unsupported database for backup");
        check(db_.get(), sqlite3_step(stmt.get()), SQLITE_DONE);
    }
    db_.reset();
    auto base = path;
    base += ".unsupported-" + std::to_string(version);
    auto backup = base;
    for (unsigned suffix = 1; std::filesystem::exists(backup); ++suffix) {
        backup = base;
        backup += "." + std::to_string(suffix);
    }
    std::filesystem::rename(path, backup);

    if (open() != schemaVersion)
        throw std::runtime_error("Could not initialize the replacement acemd database");
}

Storage::~Storage() = default;
void Storage::Close::operator()(sqlite3* db) const noexcept { sqlite3_close(db); }

std::optional<Bytes> Storage::read(Kind kind, std::string_view key)
{
    const auto stmt = prepare(db_.get(), "SELECT data FROM records WHERE kind=?1 AND media=?2", kind, key);
    return readBlob(db_.get(), stmt.get());
}

std::optional<PadKinds> Storage::padKinds(std::string_view media)
{
    const auto saved = read(Kind::settings, media.empty() ? std::string(legacyPadDefaults)
        : std::string(mediaPadPrefix).append(media));
    if (!saved)
        return std::nullopt;
    PadKinds kinds{};
    if (saved->size() != kinds.size() || std::ranges::any_of(*saved, [](auto value) { return value > 1; }))
        throw std::runtime_error("Invalid database pad settings");
    std::ranges::transform(*saved, kinds.begin(), [](auto value) { return value ? PadKind::six : PadKind::three; });
    return kinds;
}

void Storage::savePadKinds(std::string_view media, const PadKinds& kinds)
{
    std::array<std::uint8_t, std::tuple_size_v<PadKinds>> values{};
    std::ranges::transform(kinds, values.begin(), [](auto kind) { return std::uint8_t(kind == PadKind::six); });
    write(Kind::settings, std::string(mediaPadPrefix).append(media), values);
}

std::string Storage::cheatDocument(std::string_view media, std::span<const Cheat> cheats, bool exporting)
{
    if (cheats.size() > maxCheats || !std::ranges::all_of(cheats, validCheat))
        throw std::runtime_error("Invalid cheat definitions");
    auto* db = db_.get();
    const auto row = prepare(db, "SELECT json_object('name',?1,'address',?2,'width',?3,'value',?4,'enabled',?5,'always',?6)");
    std::string rows = "[";
    for (const auto& cheat : cheats) {
        check(db, sqlite3_bind_text16(row.get(), 1, cheat.name.data(),
            static_cast<int>(cheat.name.size() * sizeof(char16_t)), SQLITE_TRANSIENT));
        check(db, sqlite3_bind_int64(row.get(), 2, cheat.patch.address));
        check(db, sqlite3_bind_int(row.get(), 3, cheat.patch.width));
        check(db, sqlite3_bind_int64(row.get(), 4, cheat.patch.value));
        check(db, sqlite3_bind_int(row.get(), 5, cheat.enabled && !exporting));
        check(db, sqlite3_bind_int(row.get(), 6, cheat.always));
        check(db, sqlite3_step(row.get()), SQLITE_ROW);
        if (rows.size() > 1)
            rows += ',';
        rows += readUtf8(row.get(), 0);
        check(db, sqlite3_reset(row.get()));
    }
    rows += ']';
    const auto result = prepare(db, "SELECT json_object('version',?1,'media',?2,'cheats',json(?3))");
    check(db, sqlite3_bind_int(result.get(), 1, cheatDocumentVersion));
    check(db, sqlite3_bind_text64(result.get(), 2, media.data(), media.size(), SQLITE_TRANSIENT, SQLITE_UTF8));
    check(db, sqlite3_bind_text64(result.get(), 3, rows.data(), rows.size(), SQLITE_TRANSIENT, SQLITE_UTF8));
    check(db, sqlite3_step(result.get()), SQLITE_ROW);
    return readUtf8(result.get(), 0);
}

std::optional<std::vector<Cheat>> Storage::parseCheatDocument(std::string_view media, std::string_view document)
{
    if (document.starts_with("\xef\xbb\xbf"))
        document.remove_prefix(3);
    if (document.empty() || document.size() > maxCheatDocumentBytes || document.find('\0') != std::string_view::npos)
        return std::nullopt;
    auto* db = db_.get();
    const auto bindDocument = [&](sqlite3_stmt* stmt) {
        check(db, sqlite3_bind_text64(stmt, 1, document.data(), document.size(), SQLITE_TRANSIENT, SQLITE_UTF8));
    };
    const auto header = prepare(db, "SELECT CASE WHEN json_valid(?1) THEN CASE WHEN json_type(?1,'$.version')='integer'"
        " AND json_extract(?1,'$.version')=?2 AND json_extract(?1,'$.media')=?3 AND json_type(?1,'$.cheats')='array'"
        " THEN json_array_length(?1,'$.cheats') ELSE -1 END ELSE -1 END");
    bindDocument(header.get());
    check(db, sqlite3_bind_int(header.get(), 2, cheatDocumentVersion));
    check(db, sqlite3_bind_text64(header.get(), 3, media.data(), media.size(), SQLITE_TRANSIENT, SQLITE_UTF8));
    check(db, sqlite3_step(header.get()), SQLITE_ROW);
    const auto count = sqlite3_column_int(header.get(), 0);
    if (count < 0 || count > static_cast<int>(maxCheats))
        return std::nullopt;

    const auto row = prepare(db, "SELECT json_extract(value,'$.name'), json_extract(value,'$.address'),"
        " json_extract(value,'$.width'), json_extract(value,'$.value'), json_extract(value,'$.enabled'),"
        " json_extract(value,'$.always') FROM json_each(?1,'$.cheats') WHERE type='object' ORDER BY key");
    bindDocument(row.get());
    std::vector<Cheat> cheats;
    for (auto result = sqlite3_step(row.get()); result != SQLITE_DONE; result = sqlite3_step(row.get())) {
        check(db, result, SQLITE_ROW);
        if (sqlite3_column_type(row.get(), 0) != SQLITE_TEXT)
            return std::nullopt;
        std::array<std::uint32_t, 5> fields;
        for (unsigned i = 0; i < fields.size(); ++i) {
            const auto value = sqlite3_column_int64(row.get(), i + 1);
            if (sqlite3_column_type(row.get(), i + 1) != SQLITE_INTEGER || value < 0 || value > UINT32_MAX)
                return std::nullopt;
            fields[i] = static_cast<std::uint32_t>(value);
        }
        Cheat cheat{readText(row.get(), 0), {fields[0], fields[1], fields[2]}, fields[3] == 1, fields[4] == 1};
        if (fields[3] > 1 || fields[4] > 1 || !validCheat(cheat))
            return std::nullopt;
        cheats.push_back(std::move(cheat));
    }
    if (cheats.size() != static_cast<unsigned>(count))
        return std::nullopt;
    return cheats;
}

std::vector<Cheat> Storage::readCheats(std::string_view media)
{
    const auto record = read(Kind::settings, std::string(cheatsPrefix).append(media));
    if (!record)
        return {};
    auto cheats = parseCheatDocument(media, {reinterpret_cast<const char*>(record->data()), record->size()});
    if (!cheats)
        throw std::runtime_error("Invalid saved cheat definitions");
    return std::move(*cheats);
}

void Storage::saveCheats(std::string_view media, std::span<const Cheat> cheats)
{
    const auto document = cheatDocument(media, cheats);
    write(Kind::settings, std::string(cheatsPrefix).append(media),
        {reinterpret_cast<const std::uint8_t*>(document.data()), document.size()});
}

void Storage::write(Kind kind, std::string_view key, std::span<const std::uint8_t> data)
{
    const auto stmt = prepare(db_.get(),
        "INSERT INTO records VALUES(?1,?2,?3) ON CONFLICT(kind,media) DO UPDATE SET data=excluded.data",
        kind, key);
    bindBlob(db_.get(), stmt.get(), 3, data);
    check(db_.get(), sqlite3_step(stmt.get()), SQLITE_DONE);
}

Storage::StateSlots Storage::stateSlots(std::string_view media)
{
    StateSlots slots;
    const auto stmt = prepare(db_.get(), "SELECT slot,saved_at,title FROM save_states WHERE media=?1");
    check(db_.get(), sqlite3_bind_text64(stmt.get(), 1, media.data(), media.size(), SQLITE_TRANSIENT, SQLITE_UTF8));
    auto result = sqlite3_step(stmt.get());
    for (; result == SQLITE_ROW; result = sqlite3_step(stmt.get())) {
        const auto slot = sqlite3_column_int(stmt.get(), 0);
        slots.at(slot - 1) = StateInfo{readText(stmt.get(), 1), readText(stmt.get(), 2)};
    }
    check(db_.get(), result, SQLITE_DONE);
    return slots;
}

std::optional<Bytes> Storage::readState(std::string_view media, unsigned slot)
{
    const auto stmt = prepareState(db_.get(), "SELECT data FROM save_states WHERE media=?1 AND slot=?2", media, slot);
    return readBlob(db_.get(), stmt.get());
}

void Storage::saveState(std::string_view media, unsigned slot, std::span<const std::uint8_t> data)
{
    const auto stmt = prepareState(db_.get(),
        "INSERT INTO save_states(media,slot,data,saved_at) VALUES(?1,?2,?3,datetime('now','localtime'))"
        " ON CONFLICT(media,slot) DO UPDATE SET data=excluded.data,saved_at=excluded.saved_at", media, slot);
    bindBlob(db_.get(), stmt.get(), 3, data);
    check(db_.get(), sqlite3_step(stmt.get()), SQLITE_DONE);
}

void Storage::updateStateSnapshot(std::string_view media, unsigned slot, std::span<const std::uint8_t> data)
{
    const auto stmt = prepareState(db_.get(), "UPDATE save_states SET data=?3 WHERE media=?1 AND slot=?2", media, slot);
    bindBlob(db_.get(), stmt.get(), 3, data);
    check(db_.get(), sqlite3_step(stmt.get()), SQLITE_DONE);
}

void Storage::renameState(std::string_view media, unsigned slot, std::u16string_view title)
{
    const auto stmt = prepareState(db_.get(), "UPDATE save_states SET title=?3 WHERE media=?1 AND slot=?2", media, slot);
    const auto* text = reinterpret_cast<const char*>(title.empty() ? u"" : title.data());
    check(db_.get(), sqlite3_bind_text64(stmt.get(), 3, text,
        title.size() * sizeof(char16_t), SQLITE_TRANSIENT, SQLITE_UTF16));
    check(db_.get(), sqlite3_step(stmt.get()), SQLITE_DONE);
}

std::vector<BiosRegistration> Storage::biosRegistrations()
{
    std::vector<BiosRegistration> entries;
    const auto stmt = prepare(db_.get(), "SELECT path,region,title,sha256,sha512,sha1 FROM mega_cd_bios ORDER BY position");
    int result;
    while ((result = sqlite3_step(stmt.get())) == SQLITE_ROW) {
        const auto region = sqlite3_column_int(stmt.get(), 1);
        if (region < static_cast<int>(Region::japan) || region > static_cast<int>(Region::japanPal))
            throw std::runtime_error("Invalid region in Mega CD BIOS registration");
        const auto path = readUtf8(stmt.get(), 0);
        entries.push_back({std::filesystem::path(std::u8string(path.begin(), path.end())), static_cast<Region>(region),
            readUtf8(stmt.get(), 2), {readUtf8(stmt.get(), 3), readUtf8(stmt.get(), 4), readUtf8(stmt.get(), 5)}});
    }
    check(db_.get(), result, SQLITE_DONE);
    return entries;
}

void Storage::transaction(const std::function<void()>& writeRecords)
{
    auto* db = db_.get();
    execute(db, "BEGIN IMMEDIATE");
    try {
        writeRecords();
        execute(db, "COMMIT");
    } catch (...) {
        sqlite3_exec(db, "ROLLBACK", nullptr, nullptr, nullptr);
        throw;
    }
}

void Storage::saveFrontendSettings(std::span<const BiosRegistration> entries,
    std::span<const std::uint8_t> inputBindings, std::span<const Setting> settings)
{
    auto* db = db_.get();
    transaction([&] {
        execute(db, "DELETE FROM mega_cd_bios");
        const auto stmt = prepare(db, "INSERT INTO mega_cd_bios VALUES(?1,?2,?3,?4,?5,?6,?7)");
        const auto bind = [&](int index, std::string_view text) {
            check(db, sqlite3_bind_text64(stmt.get(), index, text.data(), text.size(), SQLITE_TRANSIENT, SQLITE_UTF8));
        };
        for (std::size_t i = 0; i < entries.size(); ++i) {
            const auto& entry = entries[i];
            const auto path = entry.path.u8string();
            check(db, sqlite3_bind_int64(stmt.get(), 1, i));
            bind(2, {reinterpret_cast<const char*>(path.data()), path.size()});
            check(db, sqlite3_bind_int(stmt.get(), 3, static_cast<int>(entry.region)));
            bind(4, entry.title);
            bind(5, entry.digests.sha256);
            bind(6, entry.digests.sha512);
            bind(7, entry.digests.sha1);
            check(db, sqlite3_step(stmt.get()), SQLITE_DONE);
            check(db, sqlite3_reset(stmt.get()));
        }
        if (!inputBindings.empty())
            write(Kind::settings, inputBindingsKey, inputBindings);
        for (const auto& setting : settings)
            write(Kind::settings, setting.key, setting.data);
    });
}

} // namespace acemd
