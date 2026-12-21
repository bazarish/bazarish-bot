// Bazarish project (c) 2026
#pragma once

#include "Database.hpp"

#include <Seeder.hpp>

#include <bazarish/Bytes.hpp>

#include <cstdint>
#include <filesystem>
#include <limits>
#include <optional>
#include <string>
#include <vector>

namespace bazarish::bot {

inline constexpr std::uint64_t kBytesPerGigabyte = 1024ULL * 1024 * 1024;
inline constexpr std::uint64_t kDefaultSeederQuotaGigabytes = 10;
inline constexpr std::uint64_t kDefaultSeederQuota = kDefaultSeederQuotaGigabytes * kBytesPerGigabyte;
inline constexpr std::uint64_t kMaxSeederQuota = static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max());
inline constexpr std::uint64_t kDefaultSeederFileLimit = 1000;
inline constexpr std::uint64_t kMaxSeederFileLimit = 100000;
inline constexpr std::uint64_t kMaxSeederDiskGigabytes = 100;
inline constexpr std::uint64_t kMaxSeederDisk = kMaxSeederDiskGigabytes * kBytesPerGigabyte;

struct SeederConfig {
    bool autoAccept = false;
    std::uint64_t defaultQuota = kDefaultSeederQuota;
    std::uint64_t defaultFileLimit = kDefaultSeederFileLimit;
};

struct SeederUser {
    std::string fingerprint;
    client::SeederService service = client::SeederService::ePending;
    std::uint64_t quota = 0;
    std::uint64_t fileLimit = 0;
    std::int64_t timerSeconds = 0;
    std::int64_t since = 0;
};

struct SeedFile {
    std::string fingerprint;
    std::string infoHash;
    std::vector<std::string> peers;
    Bytes keys;
    std::uint64_t quotaBytes = 0;
    std::int64_t acceptedAt = 0;
    std::int64_t wantedAt = 0;
    std::optional<std::int64_t> until;
};

class SeederStore {
public:
    explicit SeederStore(const std::filesystem::path& file);

    SeederConfig config() const;
    void setConfig(const SeederConfig& config);

    std::vector<SeederUser> users() const;
    std::optional<SeederUser> user(const std::string& fingerprint) const;
    void putUser(const SeederUser& user);
    void removeUser(const std::string& fingerprint);

    // Least wanted first.
    std::vector<SeedFile> files(const std::string& fingerprint) const;
    Bytes torrentFile(const std::string& fingerprint, const std::string& infoHash) const;
    void putFile(const SeedFile& file, const Bytes& torrentFile);
    void wantFile(const std::string& fingerprint, const std::string& infoHash, std::int64_t wantedAt);
    void removeFile(const std::string& fingerprint, const std::string& infoHash);
    // The pieces of a file being fetched, as a BitTorrent bitfield; empty when none are kept.
    Bytes resume(const std::string& fingerprint, const std::string& infoHash) const;
    void putResume(const std::string& fingerprint, const std::string& infoHash, const Bytes& have);
    std::uint64_t used(const std::string& fingerprint) const;
    std::uint64_t usedByAll() const;

private:
    Database database_;
};

}  // namespace bazarish::bot
