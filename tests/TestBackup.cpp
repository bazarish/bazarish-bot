// Bazarish project (c) 2026
#include "Backup.hpp"
#include "HostFiles.hpp"
#include "TestUtil.hpp"
#include <bazarish/Zip.hpp>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>

namespace fs = std::filesystem;
using bazarish::Bytes;
using namespace bazarish;
using namespace bazarish::bot;

namespace {

void write(const fs::path& file, const std::string& text, const fs::perms mode)
{
    fs::create_directories(file.parent_path());
    std::ofstream(file, std::ios::binary) << text;
    fs::permissions(file, mode);
}

std::string read(const fs::path& file)
{
    std::ifstream in(file, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

Bytes bytesOf(const std::string& text)
{
    return Bytes(text.begin(), text.end());
}

}  // namespace

int main()
try {
    const testutil::ScratchDir scratch("bot-backup-test");
    const fs::path& root = scratch.path();
    const fs::path from = root / "from";
    const fs::path to = root / "to";
    const fs::path config = root / "bot.json";
    const fs::perms secret = fs::perms::owner_read | fs::perms::owner_write;
    const fs::perms open = secret | fs::perms::group_read | fs::perms::others_read;
    write(from / "settings.json", "{\"accounts\": {}}", secret);
    write(from / "accounts" / "a.key", std::string("\0key\xff", 5), secret);
    write(from / "i2p" / "netDb" / "r1" / "routerInfo.dat", "a router record", open);
    write(from / "server" / "node" / "node.json", "node settings", open);
    write(from / kRestoreUpload, "an upload in progress", secret);
    write(from / bazarish::bot::kManageKeysFile, "the old host's address", secret);
    write(from / bazarish::bot::kManageNodeKeyFile, "the old host's node key", secret);
    write(config, "{\"operator\": \"me\"}", secret);

    write(from / "accounts" / ".seeder" / "a" / "data" / "film.bin", "seeded bytes", open);
    write(from / "accounts" / ".seeder" / "a" / "data" / "huge.bin", "", open);
    fs::resize_file(from / "accounts" / ".seeder" / "a" / "data" / "huge.bin", kMaxBackupBytes + 1);
    requireBackupFits(from);

    const Bytes archive = exportBackup(from, config, "0.0.1", 1780000000);
    checkBackup(archive);
    bool sawConfig = false;
    for (const ZipEntry& entry : unzipStored(archive)) {
        CHECK(entry.name.find(kRestoreUpload) == std::string::npos);
        CHECK(entry.name.find(".seeder") == std::string::npos);
        CHECK(entry.name.find(bazarish::bot::kManageKeysFile) == std::string::npos);
        CHECK(entry.name.find(bazarish::bot::kManageNodeKeyFile) == std::string::npos);
        sawConfig = sawConfig || entry.name == "config/bot.json";
    }
    CHECK(sawConfig);

    write(to / "settings.json", "{\"other\": true}", secret);
    write(to / "stale" / "left.db", "from before", secret);
    write(to / kRestoreUpload, "kept", secret);
    write(to / bazarish::bot::kManageKeysFile, "this host's address", secret);
    write(to / bazarish::bot::kLocalTokenFile, "this host's token", secret);
    write(to / bazarish::bot::kManageNodeKeyFile, "this host's node key", secret);
    restoreBackup(archive, to);
    CHECK(read(to / bazarish::bot::kManageKeysFile) == "this host's address");
    CHECK(read(to / bazarish::bot::kLocalTokenFile) == "this host's token");
    CHECK(read(to / bazarish::bot::kManageNodeKeyFile) == "this host's node key");
    CHECK(read(to / "settings.json") == "{\"accounts\": {}}");
    CHECK(read(to / "accounts" / "a.key") == std::string("\0key\xff", 5));
    CHECK(!fs::exists(to / "i2p"));
    CHECK(read(to / "server" / "node" / "node.json") == "node settings");
    CHECK(!fs::exists(to / "stale"));
    CHECK(!fs::exists(to / "bot.json"));
    CHECK(read(to / kRestoreUpload) == "kept");
    CHECK((fs::status(to / "accounts" / "a.key").permissions() & fs::perms::mask) == secret);
    CHECK((fs::status(to / "server" / "node" / "node.json").permissions() & fs::perms::mask)
        == secret);
    restoreBackup(zipStored({{"bazarish-bot-backup.json", bytesOf("{\"format\": 1}")},
                      {"state/shared.json", bytesOf("x"), static_cast<unsigned>(fs::perms::all)}}),
        to);
    CHECK((fs::status(to / "shared.json").permissions() & fs::perms::mask) == secret);

    Bytes tampered = archive;
    const std::string marker = "node settings";
    const auto at = std::search(tampered.begin(), tampered.end(), marker.begin(), marker.end());
    CHECK(at != tampered.end());
    *at = 'R';
    CHECK_THROWS(checkBackup(tampered));
    CHECK_THROWS(checkBackup(bytesOf("not an archive at all, just text")));
    const Bytes manifest = bytesOf("{\"format\": 1}");
    CHECK_THROWS(checkBackup(zipStored({{"state/x", bytesOf("x")}})));
    CHECK_THROWS(checkBackup(zipStored({{"bazarish-bot-backup.json", bytesOf("{\"format\": 2}")}})));
    CHECK_THROWS(checkBackup(zipStored(
        {{"bazarish-bot-backup.json", manifest}, {"state/../escaped", bytesOf("x")}})));
    CHECK_THROWS(checkBackup(zipStored(
        {{"bazarish-bot-backup.json", manifest}, {"elsewhere/x", bytesOf("x")}})));
    CHECK_THROWS(checkBackup(zipStored(
        {{"bazarish-bot-backup.json", manifest}, {"state//etc/passwd", bytesOf("x")}})));
    checkBackup(zipStored({{"bazarish-bot-backup.json", manifest}, {"state/ok", bytesOf("x")}}));

    write(from / "server" / "mail.bin", "", secret);
    fs::resize_file(from / "server" / "mail.bin", kMaxBackupBytes);
    CHECK_THROWS(requireBackupFits(from));

    std::fprintf(stderr, "TestBackup passed\n");
    return 0;
} catch (...) {
    return testutil::failed();
}
