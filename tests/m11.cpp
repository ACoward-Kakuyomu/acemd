#include "replay.h"
#include "storage.h"

#include <sqlite3.h>

#include <algorithm>
#include <fstream>
#include <iostream>
#include <stdexcept>

using namespace acemd;

namespace {
void require(bool condition, const char* message)
{
    if (!condition)
        throw std::runtime_error(message);
}

auto openTestDatabase(const std::filesystem::path& path)
{
    sqlite3* raw{};
    const auto utf8 = path.u8string();
    const auto result = sqlite3_open_v2(reinterpret_cast<const char*>(utf8.c_str()), &raw,
        SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE, nullptr);
    std::unique_ptr<sqlite3, decltype(&sqlite3_close)> db(raw, sqlite3_close);
    require(result == SQLITE_OK, "Could not open database fixture");
    return db;
}

int queryInt(sqlite3* db, const char* sql)
{
    sqlite3_stmt* raw{};
    const auto result = sqlite3_prepare_v2(db, sql, -1, &raw, nullptr);
    const std::unique_ptr<sqlite3_stmt, decltype(&sqlite3_finalize)> statement(raw, sqlite3_finalize);
    require(result == SQLITE_OK && sqlite3_step(raw) == SQLITE_ROW, "Could not query database fixture");
    return sqlite3_column_int(raw, 0);
}

void testDatabaseVersions(const std::filesystem::path& directory, bool versioned)
{
    auto folder = directory / "versions";
    for (unsigned suffix = 1; !std::filesystem::create_directory(folder); ++suffix)
        folder = directory / ("versions-" + std::to_string(suffix));
    const auto path = folder / "legacy.sqlite3";
    {
        const auto db = openTestDatabase(path);
        require(sqlite3_exec(db.get(),
            "CREATE TABLE IF NOT EXISTS records("
            "kind INTEGER NOT NULL, media TEXT NOT NULL, data BLOB NOT NULL, "
            "PRIMARY KEY(kind, media)) STRICT;"
            "INSERT INTO records VALUES(0,'pads',x'0001'),(1,'cart',x'a5'),(2,'bios',x'5a'),(3,'disc',x'414d4401');",
            nullptr, nullptr, nullptr) == SQLITE_OK, "Could not create pre-versioning database");
        if (versioned)
            require(sqlite3_exec(db.get(), "PRAGMA user_version=1", nullptr, nullptr, nullptr) == SQLITE_OK,
                "Could not create v1 database");
    }
    {
        Storage db(path);
        require(db.read(Storage::Kind::settings, "pads") == Bytes{0, 1}
            && db.read(Storage::Kind::sram, "cart") == Bytes{0xa5}
            && db.read(Storage::Kind::bram, "bios") == Bytes{0x5a}
            && db.readState("disc", 1) == Bytes{'A', 'M', 'D', 1},
            "Migration lost existing database records");
        const auto slots = db.stateSlots("disc");
        require(slots.front() && slots.front()->savedAt.empty() && slots.front()->title.empty()
            && std::count(slots.begin(), slots.end(), std::nullopt) == 9,
            "Legacy state did not migrate to slot 1 with unknown date");
    }
    {
        const auto db = openTestDatabase(path);
        require(queryInt(db.get(), "PRAGMA user_version") == 3, "Legacy database was not stamped with schema v3");
        require(sqlite3_exec(db.get(), "PRAGMA journal_mode=WAL; PRAGMA user_version=9;"
            "UPDATE records SET data=x'f1' WHERE kind=1;", nullptr, nullptr, nullptr) == SQLITE_OK,
            "Could not put the future database update in WAL");
        require(sqlite3_db_config(db.get(), SQLITE_DBCONFIG_NO_CKPT_ON_CLOSE, 1, nullptr) == SQLITE_OK,
            "Could not retain WAL for the future database fixture");
    }
    auto wal = path;
    wal += "-wal";
    require(std::filesystem::file_size(wal) > 32, "Future database fixture must contain WAL frames");
    auto backup = path;
    backup += ".unsupported-9";
    auto numberedBackup = backup;
    numberedBackup += ".1";
    std::ofstream(backup, std::ios::binary).put('x');
    {
        Storage db(path);
        require(!db.read(Storage::Kind::settings, "pads") && !db.read(Storage::Kind::sram, "cart")
            && !db.read(Storage::Kind::bram, "bios") && !db.readState("disc", 1),
            "Unsupported database contents leaked into the new database");
        db.write(Storage::Kind::settings, "pads", Bytes{1, 0});
    }
    require(std::ifstream(backup, std::ios::binary).get() == 'x', "An earlier backup was overwritten");
    require(std::filesystem::exists(numberedBackup), "No backup for the unsupported database");
    const auto saved = openTestDatabase(numberedBackup);
    require(queryInt(saved.get(), "PRAGMA user_version") == 9
        && queryInt(saved.get(), "SELECT count(*) FROM records") == 3
        && queryInt(saved.get(), "SELECT count(*) FROM save_states WHERE slot=1 AND data=x'414d4401'") == 1
        && queryInt(saved.get(), "SELECT count(*) FROM records WHERE kind=1 AND data=x'f1'") == 1,
        "Quarantine lost the future schema version or its records");
    const auto replacement = openTestDatabase(path);
    require(queryInt(replacement.get(), "PRAGMA user_version") == 3, "Replacement database was not stamped with schema v3");
}

void testBiosRegistrations(const std::filesystem::path& path)
{
    {
        Storage db(path);
        db.saveState("bios-test", 10, Bytes{7});
        db.renameState("bios-test", 10, u"state");
    }
    {
        const auto previous = openTestDatabase(path);
        require(sqlite3_exec(previous.get(), "DROP TABLE mega_cd_bios; PRAGMA user_version=2",
            nullptr, nullptr, nullptr) == SQLITE_OK, "Could not create the v2 fixture");
    }
    const BiosRegistration japan{std::filesystem::path(u8"\u65E5\u672C.bin"), Region::japan,
        "Mega CD 1", {"first256", "first512", "first1"}};
    const BiosRegistration otherJapan{"other.bin", Region::japan, "Mega CD 2", {"second256", "second512", "second1"}};
    const BiosRegistration europe{"eu.bin", Region::europe, "Mega CD PAL", {"third256", "third512", "third1"}};
    {
        Storage db(path);
        require(db.biosRegistrations().empty() && db.readState("bios-test", 10) == Bytes{7}
            && db.stateSlots("bios-test").back()->title == u"state", "v2 migration lost existing state data");
        db.saveFrontendSettings(std::array{japan, europe, otherJapan});
        db.saveFrontendSettings(std::array{europe, otherJapan, japan}, Bytes{1, 2});
        auto duplicate = japan;
        duplicate.path = "renamed.bin";
        bool refused = false;
        try { db.saveFrontendSettings(std::array{japan, duplicate}, Bytes{3}); }
        catch (const std::runtime_error&) { refused = true; }
        require(refused, "The same BIOS fingerprints were accepted twice");
    }
    Storage db(path);
    require(db.read(Storage::Kind::settings, Storage::inputBindingsKey) == Bytes{1, 2},
        "Frontend settings did not persist with the BIOS list");
    const auto entries = db.biosRegistrations();
    require(entries.size() == 3 && entries[0].path == europe.path && entries[1].path == otherJapan.path
        && entries[2].path == japan.path && entries[2].title == japan.title && entries[2].region == Region::japan
        && entries[2].digests == japan.digests, "Priority changes or rollback did not preserve the BIOS list");
}

void testCheats(const std::filesystem::path& path, const std::filesystem::path& rom)
{
    const RamPatch patch{0xff1234, 2, 0x1234};
    auto machine = Machine(Cartridge::load(rom));
    require(machine.applyWorkRamPatch(patch) && machine.workRam()[0x1234] == 0x12
        && machine.workRam()[0x1235] == 0x34, "RAM patch was not big-endian");
    require(!machine.applyWorkRamPatch({0xffffff, 2, 0}) && !machine.applyWorkRamPatch({0xfeffff, 1, 0})
        && !machine.applyWorkRamPatch({0xff0000, 1, 256}), "An invalid RAM patch was accepted");
    machine.reset();
    machine.runUntil(1000, std::span(&patch, 1));
    require(machine.workRam()[0x1234] == 0, "A recurring patch ran before the first frame completed");
    machine.runUntil(machine.clockHz() / 10, std::span(&patch, 1));
    require(machine.frame().number > 1 && machine.workRam()[0x1234] == 0x12, "Recurring patch did not run at a frame boundary");

    constexpr RamPatch searchPatch{0xff1234, 4, 0x12345678};
    require(machine.applyWorkRamPatch(searchPatch), "Could not set up unique search fixture");
    MemorySearch search;
    search.capture(machine.workRam());
    search.reset(searchPatch.width);
    require(!search.filter(SearchCondition::increased), "Compared RAM without a previous capture");
    require(search.filter(SearchCondition::equal, searchPatch.value) && search.size() == 1
        && search.result(0).address == searchPatch.address, "A big-endian search did not locate the patch");
    constexpr std::uint32_t updatedValue = 0x23456789;
    require(machine.applyWorkRamPatch({searchPatch.address, searchPatch.width, updatedValue}), "Could not change search fixture");
    search.refresh(machine.workRam());
    search.capture(machine.workRam());
    require(search.filter(SearchCondition::increased) && search.size() == 1
        && search.result(0).previous == searchPatch.value && search.result(0).current == updatedValue,
        "Search comparison did not retain the previous capture after applying a cheat");

    const std::vector<Cheat> definitions{{u"HP \u2605 \"test\"", patch, true, true}};
    { Storage db(path); db.saveCheats("md:one", definitions); }
    Storage db(path);
    require(db.readCheats("md:one") == definitions && db.readCheats("md:two").empty(), "Cheats did not persist per medium");
    const auto exported = db.cheatDocument("md:one", definitions, true);
    auto disabled = definitions;
    disabled.front().enabled = false;
    require(db.parseCheatDocument("md:one", exported) == disabled, "JSON export kept an enabled patch or lost data");
    require(!db.parseCheatDocument("md:two", exported) && !db.parseCheatDocument("md:one", "{"),
        "A foreign or malformed cheat document was accepted");
}

void testMediaPadKinds(const std::filesystem::path& path)
{
    const PadKinds defaults{PadKind::six, PadKind::three};
    const PadKinds cartridge{PadKind::three, PadKind::six};
    const PadKinds disc{PadKind::six, PadKind::six};
    {
        Storage db(path);
        db.write(Storage::Kind::settings, "pads", Bytes{1, 0});
        require(db.padKinds({}) == defaults && !db.padKinds("md:unused"), "Legacy pad defaults are not media settings");
        db.savePadKinds("md:cart", cartridge);
        db.savePadKinds("cd:disc-image", disc);
        db.saveState("cd:bios-a:disc-image", 1, Bytes{0xa1});
        db.saveState("cd:bios-b:disc-image", 1, Bytes{0xb2});
    }
    Storage db(path);
    require(db.padKinds("md:cart") == cartridge && db.padKinds("cd:disc-image") == disc
        && db.padKinds({}) == defaults && db.readState("cd:bios-a:disc-image", 1) == Bytes{0xa1}
        && db.readState("cd:bios-b:disc-image", 1) == Bytes{0xb2},
        "Media pad settings or BIOS-specific states were not independent after reopening");
}

void testStateSlots(const std::filesystem::path& path)
{
    constexpr auto title = u"\u65E5\u672C\u8A9E & title";
    {
        Storage db(path);
        for (unsigned slot = 1; slot <= Storage::stateSlotCount; ++slot)
            db.saveState("media", slot, Bytes{static_cast<std::uint8_t>(slot)});
        const auto sql = openTestDatabase(path);
        require(queryInt(sql.get(), "SELECT count(*) FROM save_states"
            " WHERE media='media' AND abs(strftime('%s',saved_at)-strftime('%s',datetime('now','localtime'))) <= 30") == 10,
            "Slots did not record the local time");
        require(sqlite3_exec(sql.get(), "UPDATE save_states SET saved_at='2000-01-02 03:04:05'"
            " WHERE media='media' AND slot=10", nullptr, nullptr, nullptr) == SQLITE_OK, "Could not set fixture date");
        db.renameState("media", 10, title);
        require(db.readState("media", 10) == Bytes{10}, "Title edit changed the snapshot");
        db.updateStateSnapshot("media", 10, Bytes{42});
        const auto upgraded = db.stateSlots("media").back();
        require(upgraded && upgraded->savedAt == u"2000-01-02 03:04:05" && upgraded->title == title
            && db.readState("media", 10) == Bytes{42}, "Snapshot upgrade failed to preserve its metadata");
        db.saveState("media", 10, Bytes{43});
        db.saveState("other-media", 10, Bytes{1});
    }
    Storage db(path);
    for (unsigned slot = 1; slot < Storage::stateSlotCount; ++slot)
        require(db.readState("media", slot) == Bytes{static_cast<std::uint8_t>(slot)}, "State slots overlapped");
    const auto saved = db.stateSlots("media").back();
    const auto other = db.stateSlots("other-media").back();
    require(db.readState("media", 10) == Bytes{43} && saved && saved->title == title
        && saved->savedAt != u"2000-01-02 03:04:05" && saved->savedAt.size() == 19
        && db.readState("other-media", 10) == Bytes{1} && !db.readState("other-media", 1)
        && other && other->title.empty(), "Title, snapshot or media isolation was lost");
    db.renameState("media", 10, u"");
    require(db.stateSlots("media").back()->title.empty(), "Title could not be cleared");
}

void testState(Storage& db, const std::filesystem::path& path, bool cd)
{
    const auto create = [&]() {
        return cd ? std::make_unique<Machine>(CdBios::load(path))
            : std::make_unique<Machine>(Cartridge::load(path));
    };
    auto before = create();
    const auto key = cd ? "test-bios" : "test-cartridge";
    const auto kind = cd ? Storage::Kind::bram : Storage::Kind::sram;
    require(!before->batteryRam().empty(), "Test media must have battery RAM");
    before->batteryRam().front() = 0x47;
    before->reset();
    before->runUntil(300);
    before->setPadKind(1, PadKind::six);
    before->setPadButtons(0, padBit(PadButton::a));
    before->runUntil(912355);
    before->setPadButtons(0, 0);
    db.write(kind, key, before->batteryRam());
    // This change has no virtual-time input event that an input replay could reproduce.
    before->batteryRam().back() ^= 0x31;
    db.saveState(key, 1, before->saveState(key));

    auto restored = create();
    const auto state = db.readState(key, 1);
    require(state.has_value(), "State was not written to SQLite");
    auto bad = *state;
    bad.pop_back();
    bool rejected = false;
    restored->runUntil(72'000);
    const auto checkpoint = restored->saveState(key);
    try { restored->loadState(bad, key); }
    catch (const std::runtime_error&) { rejected = true; }
    require(rejected && restored->saveState(key) == checkpoint, "Truncated state damaged a running machine");
    rejected = false;
    try { restored->loadState(*state, "another title"); }
    catch (const std::runtime_error&) { rejected = true; }
    require(rejected && restored->saveState(key) == checkpoint, "State from another title was accepted");

    bad = *state;
    bad[3] = 99;
    db.saveState(key, 2, bad);
    rejected = false;
    try { restored->loadState(*db.readState(key, 2), key); }
    catch (const std::runtime_error& error) { rejected = std::string_view(error.what()) == "Unsupported quick-save version"; }
    require(rejected && restored->saveState(key) == checkpoint
        && db.readState(key, 2) == bad && db.readState(key, 1) == state,
        "Unsupported state affected the running machine or another slot");

    // Append one byte to a valid payload and extend its FNV-1a checksum.
    // The decoder will reject this after reading the machine and must roll back.
    bad = *state;
    auto tail = bad.size() - 8;
    std::uint64_t hash{};
    for (unsigned i = 0; i < 8; ++i)
        hash |= std::uint64_t(bad[tail + i]) << (8 * i);
    bad.insert(bad.begin() + tail, 0);
    ++tail;
    hash *= 1099511628211ull;
    for (unsigned i = 0; i < 8; ++i)
        bad[tail + i] = static_cast<std::uint8_t>(hash >> (8 * i));
    const auto queuedAudio = restored->audioFrames().size();
    rejected = false;
    try { restored->loadState(bad, key); }
    catch (const std::runtime_error&) { rejected = true; }
    require(rejected && restored->saveState(key) == checkpoint && restored->audioFrames().size() == queuedAudio,
        "Late state validation failure changed a running machine");

    require(!restored->loadState(*state, key), "The current snapshot format was flagged for migration");
    require(restored->padKind(1) == PadKind::six, "Pad configuration was not restored");
    require(restored->diagnostics() == before->diagnostics()
        && std::ranges::equal(restored->workRam(), before->workRam())
        && std::ranges::equal(restored->batteryRam(), before->batteryRam())
        && restored->frame().hash() == before->frame().hash(), "Quick save did not reproduce guest state");
    require(restored->audioFrames().empty(), "Previously played audio was queued on quick load");
    require(restored->saveState(key) == *state, "Restored snapshot did not round trip");
    before->clearAudioFrames();
    before->runUntil(2'300'000);
    restored->runUntil(2'300'000);
    require(restored->diagnostics() == before->diagnostics() && restored->frame().hash() == before->frame().hash()
        && std::ranges::equal(restored->audioFrames(), before->audioFrames()), "Execution diverged after quick load");
}

void testLegacyState(const std::filesystem::path& path)
{
    Machine machine(Cartridge::load(path));
    Bytes old{'A', 'M', 'D', 1};
    const auto append = [&](std::uint64_t value, unsigned width) {
        for (unsigned i = 0; i < width; ++i)
            old.push_back(static_cast<std::uint8_t>(value >> (8 * i)));
    };
    append(20'000, 8);
    append(machine.batteryRam().size(), 4);
    append(0x1000, 2);
    append(0, 2);
    old.insert(old.end(), machine.batteryRam().size(), 0x47);
    append(12'345, 8);
    append(0x1000, 2);
    append(0x1000, 2);

    require(isLegacyState(old), "Legacy format was not detected");
    loadLegacyState(machine, old);
    require(machine.diagnostics().ticks == 20'000 && machine.padKind(1) == PadKind::six
        && machine.workRam()[13] == 0x47, "Legacy inputs or initial SRAM were lost");
    const auto converted = machine.saveState("legacy-cart");
    machine.reset();
    machine.loadState(converted, "legacy-cart");
    require(!isLegacyState(converted) && machine.saveState("legacy-cart") == converted,
        "The converted state could not be loaded directly");
}

void testActiveAudio(const std::filesystem::path& path, bool filtered)
{
    Machine uninterrupted(Cartridge::load(path));
    Machine saved(Cartridge::load(path));
    Machine restored(Cartridge::load(path));
    if (filtered) {
        for (auto* machine : {&uninterrupted, &saved, &restored}) {
            machine->setAnalogSettings({AnalogProfile::md1Late});
            machine->runUntil(800'000);
            machine->setAnalogSettings({AnalogProfile::md1Early});
        }
    }
    constexpr auto captured = 821'623;
    constexpr auto finish = 2'345'678;
    uninterrupted.runUntil(captured);
    uninterrupted.clearAudioFrames();
    uninterrupted.runUntil(finish);
    saved.runUntil(captured);
    const auto state = saved.saveState("active-audio");
    saved.clearAudioFrames();
    saved.runUntil(finish);
    restored.loadState(state, "active-audio");
    restored.runUntil(finish);
    require(std::ranges::any_of(uninterrupted.audioFrames(), [](auto p) { return p.left || p.right; }),
        "Snapshot audio fixture must produce sound");
    require(std::ranges::equal(saved.audioFrames(), uninterrupted.audioFrames())
        && std::ranges::equal(restored.audioFrames(), uninterrupted.audioFrames()),
        "Saving or restoring an active sound chip changed subsequent PCM");
}

void testActiveCd(const std::filesystem::path& fixture, AnalogSettings settings)
{
    const auto create = [&]() {
        return std::make_unique<Machine>(CdBios::load(fixture / "audio-bios.bin"),
            DiscImage::load(fixture / "audio.cue"));
    };
    auto saved = create();
    auto restored = create();
    saved->setAnalogSettings(settings);
    restored->setAnalogSettings(settings);
    constexpr auto captured = 9'765'431;
    constexpr auto finish = 23'456'789;
    saved->runUntil(captured);
    require(saved->diagnostics().cd->dmaBytes == 3 && saved->audioFrames().back().right != 0,
        "Snapshot fixture must have transferred data and be playing CD-DA");
    const auto state = saved->saveState("active-disc");
    restored->loadState(state, "active-disc");
    require(restored->saveState("active-disc") == state, "Mounted disc state did not round trip");
    saved->clearAudioFrames();
    saved->runUntil(finish);
    restored->runUntil(finish);
    require(restored->diagnostics() == saved->diagnostics()
        && std::ranges::equal(restored->audioFrames(), saved->audioFrames()),
        "CDD, CDC, PCM or CD-DA diverged after restoring a playing disc");
}

void writeChd(const std::filesystem::path& path)
{
    constexpr unsigned unit = 2448, hunk = unit * 4;
    Bytes bytes(hunk * 3);
    const auto be = [&](unsigned offset, std::uint64_t value, unsigned width) {
        while (width) {
            bytes[offset + --width] = static_cast<std::uint8_t>(value);
            value >>= 8;
        }
    };
    const auto put = [&](unsigned offset, std::string_view value) {
        std::ranges::copy(value, bytes.begin() + offset);
    };
    constexpr std::string_view descriptors[] = {
        "TRACK:1 TYPE:MODE1 SUBTYPE:NONE FRAMES:2 PREGAP:0 PGTYPE:MODE1 PGSUB:NONE POSTGAP:0",
        "TRACK:2 TYPE:AUDIO SUBTYPE:NONE FRAMES:1 PREGAP:1 PGTYPE:MODE1 PGSUB:NONE POSTGAP:0"
    };
    put(0, "MComprHD");
    be(8, 124, 4); be(12, 5, 4);
    be(32, 2 * hunk, 8); be(40, 124, 8); be(48, 132, 8); be(56, hunk, 4); be(60, unit, 4);
    be(124, 1, 4); be(128, 2, 4);
    unsigned offset = 132;
    for (unsigned i = 0; i < 2; ++i) {
        put(offset, "CHT2");
        be(offset + 5, descriptors[i].size() + 1, 3);
        const auto next = offset + 16 + static_cast<unsigned>(descriptors[i].size()) + 1;
        be(offset + 8, i == 0 ? next : 0, 8);
        put(offset + 16, descriptors[i]);
        offset = next;
    }
    bytes[hunk] = 0xd2;
    bytes[hunk + unit] = 0x97;
    bytes[2 * hunk] = 0x81;
    bytes[2 * hunk + 1] = 0x23;
    std::ofstream file(path, std::ios::binary);
    file.write(reinterpret_cast<const char*>(bytes.data()), bytes.size());
    file.close();
    require(static_cast<bool>(file), "Could not write synthetic CHD");
}

void compareDisc(const std::filesystem::path& cue, const std::filesystem::path& chd)
{
    auto reference = DiscImage::load(cue);
    auto compressed = DiscImage::load(chd);
    require(reference.tracks().size() == compressed.tracks().size(), "CHD track count differs from CUE");
    for (unsigned i = 0; i < reference.tracks().size(); ++i) {
        const auto& a = reference.tracks()[i];
        const auto& b = compressed.tracks()[i];
        require(a.first == b.first && a.start == b.start && a.end == b.end && a.data == b.data,
            "CHD track layout differs from CUE");
    }
    for (int lba = reference.tracks().front().first; lba < reference.leadOut(); ++lba) {
        CdSector expected{}, actual{};
        const bool data = reference.tracks()[reference.trackAt(lba)].data;
        require(data ? (reference.readData(lba, expected) && compressed.readData(lba, actual))
            : (reference.readAudio(lba, expected) && compressed.readAudio(lba, actual)), "Could not read comparison sector");
        // Materialized Mode 1 pregaps can include EDC/ECC that acemd does not synthesize.
        const auto comparable = data ? 16 + 2048 : expected.size();
        if (!std::ranges::equal(std::span(actual).first(comparable), std::span(expected).first(comparable)))
            throw std::runtime_error("Decoded CHD sector differs from CUE at LBA " + std::to_string(lba));
    }
}
} // namespace

#ifdef _WIN32
int wmain(int argc, wchar_t** argv)
#else
int main(int argc, char** argv)
#endif
{
    try {
        if (argc == 4 && std::filesystem::path(argv[1]) == "--compare-disc") {
            compareDisc(argv[2], argv[3]);
            return 0;
        }
        if (argc != 6)
            return 2;
        const auto directory = std::filesystem::path(argv[3]);
        std::filesystem::create_directories(directory);
        const auto dbPath = directory / "settings.sqlite3";
        testDatabaseVersions(directory, false);
        testDatabaseVersions(directory, true);
        testStateSlots(directory / "state-slots.sqlite3");
        testBiosRegistrations(directory / "bios-registrations.sqlite3");
        testMediaPadKinds(directory / "media-pads.sqlite3");
        testCheats(directory / "cheats.sqlite3", argv[1]);
        testLegacyState(argv[1]);
        testActiveAudio(argv[4], false);
        testActiveAudio(argv[4], true);
        testActiveCd(argv[5], {});
        testActiveCd(argv[5], {.cd = AnalogProfile::mcd1Pcm});
        testActiveCd(argv[5], {.cd = AnalogProfile::mcd2Sources});
        testActiveCd(argv[5], {AnalogProfile::md2Va3, AnalogProfile::mcd2Sources});
        testActiveCd(argv[5], {AnalogProfile::md2Va3, AnalogProfile::mcd2Sources, AnalogOutput::cdRca});
        testActiveCd(argv[5], {.output = AnalogOutput::cdRcaCable});
        {
            Storage db(dbPath);
            const Bytes padSettings{0, 1};
            db.write(Storage::Kind::settings, "pads", padSettings);
            testState(db, argv[1], false);
            testState(db, argv[2], true);
        }
        {
            Storage db(dbPath);
            const auto sram = db.read(Storage::Kind::sram, "test-cartridge");
            const auto bram = db.read(Storage::Kind::bram, "test-bios");
            require(db.read(Storage::Kind::settings, "pads") == Bytes{0, 1}
                && sram && !sram->empty() && sram->front() == 0x5a
                && bram && !bram->empty() && bram->front() == 0xa5
                && !db.readState("another-disc", 1), "Database reopen or media isolation failed");
        }

        const auto chdPath = directory / "mixed.CHD";
        writeChd(chdPath);
        auto disc = DiscImage::load(chdPath);
        CdSector sector{};
        require(disc.tracks().size() == 2 && disc.tracks()[1].first == 2 && disc.tracks()[1].start == 3
            && disc.leadOut() == 4, "CHD track padding or pregap leaked into the TOC");
        require(disc.readData(0, sector) && sector[15] == 1 && sector[16] == 0xd2
            && disc.readData(1, sector) && sector[16] == 0x97, "CHD MODE1 data payload was incorrect");
        require(disc.readAudio(2, sector) && std::ranges::all_of(sector, [](auto byte) { return byte == 0; })
            && disc.readAudio(3, sector) && sector[0] == 0x23 && sector[1] == 0x81
            && !disc.readAudio(4, sector), "CHD audio endian, pregap or lead-out was incorrect");
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
