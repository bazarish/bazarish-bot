// Bazarish project (c) 2026
#include "SeederStore.hpp"

#include <nlohmann/json.hpp>

#include <stdexcept>

namespace bazarish::bot {

namespace {

constexpr std::int64_t kConfigRow = 1;
constexpr const char* kUserColumns = "fingerprint, service, quota, fileLimit, timerSeconds, since";
constexpr const char* kFileColumns = "fingerprint, infohash, peers, keys, size, acceptedAt, wantedAt";
constexpr const char* kHeldFileColumns = "f.fingerprint, f.infohash, f.peers, f.keys, f.size, f.acceptedAt,"
                                         " f.wantedAt, h.until IS NOT NULL, COALESCE(h.until, 0)";

std::int64_t asNumber(const std::uint64_t value)
{
    if (value > kMaxSeederQuota) {
        throw std::invalid_argument("seeder store: a size past what is kept");
    }
    return static_cast<std::int64_t>(value);
}

std::uint64_t asSize(const std::int64_t value)
{
    if (value < 0) {
        throw std::runtime_error("seeder store: a negative size");
    }
    return static_cast<std::uint64_t>(value);
}

std::int64_t asLimitNumber(const std::uint64_t value)
{
    if (value > kMaxSeederFileLimit) {
        throw std::invalid_argument("seeder store: a file limit past " + std::to_string(kMaxSeederFileLimit));
    }
    return static_cast<std::int64_t>(value);
}

SeederUser readUser(const Statement& row)
{
    SeederUser user;
    user.fingerprint = row.text(0);
    user.service = client::seederServiceFromName(row.text(1));
    user.quota = asSize(row.number(2));
    user.fileLimit = asSize(row.number(3));
    user.timerSeconds = row.number(4);
    user.since = row.number(5);
    return user;
}

SeedFile readFile(const Statement& row)
{
    SeedFile file;
    file.fingerprint = row.text(0);
    file.infoHash = row.text(1);
    file.peers = nlohmann::json::parse(row.text(2)).get<std::vector<std::string>>();
    file.keys = row.blob(3);
    file.quotaBytes = asSize(row.number(4));
    file.acceptedAt = row.number(5);
    file.wantedAt = row.number(6);
    if (row.number(7) != 0) {
        file.until = row.number(8);
    }
    return file;
}

}  // namespace

SeederStore::SeederStore(const std::filesystem::path& file)
    : database_(openDatabase(file, "seeder store"))
{
    database_.run("CREATE TABLE IF NOT EXISTS seeder_config (row INTEGER PRIMARY KEY,"
                  " autoAccept INTEGER NOT NULL, defaultQuota INTEGER NOT NULL, defaultFileLimit INTEGER NOT NULL)");
    // Remove after 2026-12-24, once the deployed bots seed each file from the sender's destination.
    if (Statement(database_, "SELECT 1 FROM pragma_table_info('seeder_users') WHERE name = 'keys'").step()) {
        database_.run("ALTER TABLE seeder_users DROP COLUMN keys");
        for (const char* const table : {"seeder_resume", "seeder_holds", "seeder_files"}) {
            database_.run(std::string("DROP TABLE IF EXISTS ") + table);
        }
    }
    database_.run("CREATE TABLE IF NOT EXISTS seeder_users (fingerprint TEXT PRIMARY KEY,"
                  " service TEXT NOT NULL, quota INTEGER NOT NULL, fileLimit INTEGER NOT NULL,"
                  " timerSeconds INTEGER NOT NULL, since INTEGER NOT NULL)");
    database_.run("CREATE TABLE IF NOT EXISTS seeder_files (fingerprint TEXT NOT NULL,"
                  " infohash TEXT NOT NULL, torrent BLOB NOT NULL, peers TEXT NOT NULL, keys BLOB NOT NULL,"
                  " size INTEGER NOT NULL, acceptedAt INTEGER NOT NULL, wantedAt INTEGER NOT NULL,"
                  " PRIMARY KEY (fingerprint, infohash))");
    database_.run("CREATE TABLE IF NOT EXISTS seeder_holds (fingerprint TEXT NOT NULL,"
                  " infohash TEXT NOT NULL, until INTEGER NOT NULL, PRIMARY KEY (fingerprint, infohash))");
    database_.run("CREATE TABLE IF NOT EXISTS seeder_resume (fingerprint TEXT NOT NULL,"
                  " infohash TEXT NOT NULL, have BLOB NOT NULL, PRIMARY KEY (fingerprint, infohash))");

    Statement seed(database_,
        "INSERT OR IGNORE INTO seeder_config (row, autoAccept, defaultQuota, defaultFileLimit) VALUES (?, ?, ?, ?)");
    const SeederConfig defaults;
    seed.bind(1, kConfigRow);
    seed.bind(2, std::int64_t{defaults.autoAccept ? 1 : 0});
    seed.bind(3, asNumber(defaults.defaultQuota));
    seed.bind(4, asLimitNumber(defaults.defaultFileLimit));
    (void)seed.step();
}

SeederConfig SeederStore::config() const
{
    Statement query(database_, "SELECT autoAccept, defaultQuota, defaultFileLimit FROM seeder_config WHERE row = ?");
    query.bind(1, kConfigRow);
    if (!query.step()) {
        throw std::runtime_error("seeder store: the configuration row is missing");
    }
    return SeederConfig{query.number(0) != 0, asSize(query.number(1)), asSize(query.number(2))};
}

void SeederStore::setConfig(const SeederConfig& config)
{
    Statement update(
        database_, "UPDATE seeder_config SET autoAccept = ?, defaultQuota = ?, defaultFileLimit = ? WHERE row = ?");
    update.bind(1, std::int64_t{config.autoAccept ? 1 : 0});
    update.bind(2, asNumber(config.defaultQuota));
    update.bind(3, asLimitNumber(config.defaultFileLimit));
    update.bind(4, kConfigRow);
    (void)update.step();
}

std::vector<SeederUser> SeederStore::users() const
{
    Statement query(database_, std::string("SELECT ") + kUserColumns + " FROM seeder_users ORDER BY since");
    std::vector<SeederUser> users;
    while (query.step()) {
        users.push_back(readUser(query));
    }
    return users;
}

std::optional<SeederUser> SeederStore::user(const std::string& fingerprint) const
{
    Statement query(database_, std::string("SELECT ") + kUserColumns + " FROM seeder_users WHERE fingerprint = ?");
    query.bind(1, fingerprint);
    if (!query.step()) {
        return std::nullopt;
    }
    return readUser(query);
}

void SeederStore::putUser(const SeederUser& user)
{
    Statement upsert(database_,
        std::string("INSERT OR REPLACE INTO seeder_users (") + kUserColumns + ") VALUES (?, ?, ?, ?, ?, ?)");
    upsert.bind(1, user.fingerprint);
    upsert.bind(2, client::seederServiceName(user.service));
    upsert.bind(3, asNumber(user.quota));
    upsert.bind(4, asLimitNumber(user.fileLimit));
    upsert.bind(5, user.timerSeconds);
    upsert.bind(6, user.since);
    (void)upsert.step();
}

void SeederStore::removeUser(const std::string& fingerprint)
{
    for (const char* const table : {"seeder_resume", "seeder_holds", "seeder_files", "seeder_users"}) {
        Statement remove(database_, std::string("DELETE FROM ") + table + " WHERE fingerprint = ?");
        remove.bind(1, fingerprint);
        (void)remove.step();
    }
}

std::vector<SeedFile> SeederStore::files(const std::string& fingerprint) const
{
    Statement query(database_,
        std::string("SELECT ") + kHeldFileColumns
            + " FROM seeder_files f LEFT JOIN seeder_holds h USING (fingerprint, infohash)"
              " WHERE f.fingerprint = ? ORDER BY f.wantedAt, f.acceptedAt, f.rowid");
    query.bind(1, fingerprint);
    std::vector<SeedFile> files;
    while (query.step()) {
        files.push_back(readFile(query));
    }
    return files;
}

Bytes SeederStore::torrentFile(const std::string& fingerprint, const std::string& infoHash) const
{
    Statement query(database_, "SELECT torrent FROM seeder_files WHERE fingerprint = ? AND infohash = ?");
    query.bind(1, fingerprint);
    query.bind(2, infoHash);
    if (!query.step()) {
        throw std::runtime_error("seeder store: no such file");
    }
    return query.blob(0);
}

void SeederStore::putFile(const SeedFile& file, const Bytes& torrentFile)
{
    Statement upsert(database_,
        std::string("INSERT OR REPLACE INTO seeder_files (") + kFileColumns
            + ", torrent) VALUES (?, ?, ?, ?, ?, ?, ?, ?)");
    upsert.bind(1, file.fingerprint);
    upsert.bind(2, file.infoHash);
    upsert.bind(3, nlohmann::json(file.peers).dump());
    upsert.bind(4, file.keys);
    upsert.bind(5, asNumber(file.quotaBytes));
    upsert.bind(6, file.acceptedAt);
    upsert.bind(7, file.wantedAt);
    upsert.bind(8, torrentFile);
    (void)upsert.step();
    if (file.until.has_value()) {
        Statement hold(database_, "INSERT OR REPLACE INTO seeder_holds (fingerprint, infohash, until) VALUES (?, ?, ?)");
        hold.bind(1, file.fingerprint);
        hold.bind(2, file.infoHash);
        hold.bind(3, *file.until);
        (void)hold.step();
    } else {
        Statement release(database_, "DELETE FROM seeder_holds WHERE fingerprint = ? AND infohash = ?");
        release.bind(1, file.fingerprint);
        release.bind(2, file.infoHash);
        (void)release.step();
    }
}

void SeederStore::wantFile(const std::string& fingerprint, const std::string& infoHash, const std::int64_t wantedAt)
{
    Statement update(database_, "UPDATE seeder_files SET wantedAt = ? WHERE fingerprint = ? AND infohash = ?");
    update.bind(1, wantedAt);
    update.bind(2, fingerprint);
    update.bind(3, infoHash);
    (void)update.step();
}

void SeederStore::removeFile(const std::string& fingerprint, const std::string& infoHash)
{
    for (const char* const table : {"seeder_resume", "seeder_holds", "seeder_files"}) {
        Statement remove(database_, std::string("DELETE FROM ") + table + " WHERE fingerprint = ? AND infohash = ?");
        remove.bind(1, fingerprint);
        remove.bind(2, infoHash);
        (void)remove.step();
    }
}

Bytes SeederStore::resume(const std::string& fingerprint, const std::string& infoHash) const
{
    Statement query(database_, "SELECT have FROM seeder_resume WHERE fingerprint = ? AND infohash = ?");
    query.bind(1, fingerprint);
    query.bind(2, infoHash);
    return query.step() ? query.blob(0) : Bytes();
}

void SeederStore::putResume(const std::string& fingerprint, const std::string& infoHash, const Bytes& have)
{
    Statement upsert(database_, "INSERT OR REPLACE INTO seeder_resume (fingerprint, infohash, have) VALUES (?, ?, ?)");
    upsert.bind(1, fingerprint);
    upsert.bind(2, infoHash);
    upsert.bind(3, have);
    (void)upsert.step();
}

std::uint64_t SeederStore::used(const std::string& fingerprint) const
{
    Statement query(database_, "SELECT COALESCE(SUM(size), 0) FROM seeder_files WHERE fingerprint = ?");
    query.bind(1, fingerprint);
    return query.step() ? asSize(query.number(0)) : 0;
}

std::uint64_t SeederStore::usedByAll() const
{
    Statement query(database_, "SELECT COALESCE(SUM(size), 0) FROM seeder_files");
    return query.step() ? asSize(query.number(0)) : 0;
}

}  // namespace bazarish::bot
