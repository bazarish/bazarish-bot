// Bazarish project (c) 2026
#include "SeederStore.hpp"

#include <nlohmann/json.hpp>

#include <stdexcept>

namespace bazarish::bot {

namespace {

constexpr std::int64_t kConfigRow = 1;
constexpr const char* kUserColumns = "fingerprint, service, quota, timerSeconds, keys, since";
constexpr const char* kFileColumns = "fingerprint, infohash, peers, size, acceptedAt";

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

SeederUser readUser(const Statement& row)
{
    SeederUser user;
    user.fingerprint = row.text(0);
    user.service = client::seederServiceFromName(row.text(1));
    user.quota = asSize(row.number(2));
    user.timerSeconds = row.number(3);
    user.keys = row.blob(4);
    user.since = row.number(5);
    return user;
}

SeedFile readFile(const Statement& row)
{
    SeedFile file;
    file.fingerprint = row.text(0);
    file.infoHash = row.text(1);
    file.peers = nlohmann::json::parse(row.text(2)).get<std::vector<std::string>>();
    file.quotaBytes = asSize(row.number(3));
    file.acceptedAt = row.number(4);
    return file;
}

}  // namespace

SeederStore::SeederStore(const std::filesystem::path& file)
    : database_(openDatabase(file, "seeder store"))
{
    database_.run("CREATE TABLE IF NOT EXISTS seeder_config (row INTEGER PRIMARY KEY,"
                  " autoAccept INTEGER NOT NULL, defaultQuota INTEGER NOT NULL)");
    database_.run("CREATE TABLE IF NOT EXISTS seeder_users (fingerprint TEXT PRIMARY KEY,"
                  " service TEXT NOT NULL, quota INTEGER NOT NULL, timerSeconds INTEGER NOT NULL,"
                  " keys BLOB NOT NULL, since INTEGER NOT NULL)");
    database_.run("CREATE TABLE IF NOT EXISTS seeder_files (fingerprint TEXT NOT NULL,"
                  " infohash TEXT NOT NULL, torrent BLOB NOT NULL, peers TEXT NOT NULL,"
                  " size INTEGER NOT NULL, acceptedAt INTEGER NOT NULL, PRIMARY KEY (fingerprint, infohash))");

    Statement seed(database_, "INSERT OR IGNORE INTO seeder_config (row, autoAccept, defaultQuota) VALUES (?, ?, ?)");
    const SeederConfig defaults;
    seed.bind(1, kConfigRow);
    seed.bind(2, std::int64_t{defaults.autoAccept ? 1 : 0});
    seed.bind(3, asNumber(defaults.defaultQuota));
    (void)seed.step();
}

SeederConfig SeederStore::config() const
{
    Statement query(database_, "SELECT autoAccept, defaultQuota FROM seeder_config WHERE row = ?");
    query.bind(1, kConfigRow);
    if (!query.step()) {
        throw std::runtime_error("seeder store: the configuration row is missing");
    }
    return SeederConfig{query.number(0) != 0, asSize(query.number(1))};
}

void SeederStore::setConfig(const SeederConfig& config)
{
    Statement update(database_, "UPDATE seeder_config SET autoAccept = ?, defaultQuota = ? WHERE row = ?");
    update.bind(1, std::int64_t{config.autoAccept ? 1 : 0});
    update.bind(2, asNumber(config.defaultQuota));
    update.bind(3, kConfigRow);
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
    upsert.bind(4, user.timerSeconds);
    upsert.bind(5, user.keys);
    upsert.bind(6, user.since);
    (void)upsert.step();
}

void SeederStore::removeUser(const std::string& fingerprint)
{
    for (const char* const table : {"seeder_files", "seeder_users"}) {
        Statement remove(database_, std::string("DELETE FROM ") + table + " WHERE fingerprint = ?");
        remove.bind(1, fingerprint);
        (void)remove.step();
    }
}

std::vector<SeedFile> SeederStore::files(const std::string& fingerprint) const
{
    Statement query(database_,
        std::string("SELECT ") + kFileColumns + " FROM seeder_files WHERE fingerprint = ? ORDER BY acceptedAt, rowid");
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
        std::string("INSERT OR REPLACE INTO seeder_files (") + kFileColumns + ", torrent) VALUES (?, ?, ?, ?, ?, ?)");
    upsert.bind(1, file.fingerprint);
    upsert.bind(2, file.infoHash);
    upsert.bind(3, nlohmann::json(file.peers).dump());
    upsert.bind(4, asNumber(file.quotaBytes));
    upsert.bind(5, file.acceptedAt);
    upsert.bind(6, torrentFile);
    (void)upsert.step();
}

void SeederStore::removeFile(const std::string& fingerprint, const std::string& infoHash)
{
    Statement remove(database_, "DELETE FROM seeder_files WHERE fingerprint = ? AND infohash = ?");
    remove.bind(1, fingerprint);
    remove.bind(2, infoHash);
    (void)remove.step();
}

std::uint64_t SeederStore::used(const std::string& fingerprint) const
{
    Statement query(database_, "SELECT COALESCE(SUM(size), 0) FROM seeder_files WHERE fingerprint = ?");
    query.bind(1, fingerprint);
    return query.step() ? asSize(query.number(0)) : 0;
}

}  // namespace bazarish::bot
