// Bazarish project (c) 2026
#pragma once

#include "SeederStore.hpp"

#include <Seeder.hpp>
#include <Session.hpp>

#include <bazarish/Clock.hpp>
#include <bazarish/I2pTorrents.hpp>

#include <condition_variable>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace bazarish::bot {

inline constexpr std::int64_t kSeederTickMs = 5 * 1000;
inline constexpr std::int64_t kSeederRedialMs = 30 * 1000;
inline constexpr std::int64_t kMaxSeedHoldDays = 3;
inline constexpr std::int64_t kMaxSeedHoldMs = kMaxSeedHoldDays * kSecondsPerDay * kMillisPerSecond;
inline constexpr char kSeederDirectory[] = ".seeder";
inline constexpr std::uint64_t kDiskReserveGigabytes = 2;
inline constexpr std::uint64_t kDiskReserve = kDiskReserveGigabytes * kBytesPerGigabyte;

std::filesystem::path seederRoot(const std::filesystem::path& accountFile);
std::uint64_t freeBytesAt(const std::filesystem::path& directory);

struct SeederLink {
    std::function<void(const std::string& peer)> accept;
    std::function<void(const std::string& peer, const std::string& messageId)> receipt;
    std::function<void(const std::string& peer, const client::SeederState& state)> tell;
    std::function<void(const std::string& peer, const std::string& infoHash)> askToSeed;
    std::function<std::shared_ptr<bazarish::i2p::TorrentHost>(const Bytes& keys)> openHost;
    std::function<void(const std::string& peer)> forget;
    std::function<void(const std::string& reason)> storageFailed;
};

struct SeederUserView {
    SeederUser user;
    std::uint64_t used = 0;
    std::size_t files = 0;
    std::size_t seeding = 0;
};

class SeederEngine {
public:
    using Clock = std::function<std::int64_t()>;

    using FreeBytes = std::function<std::uint64_t(const std::filesystem::path& directory)>;

    SeederEngine(const std::filesystem::path& accountFile, SeederLink link, Clock clock,
        std::uint64_t diskCap = kMaxSeederDisk, FreeBytes freeBytes = freeBytesAt);
    ~SeederEngine();

    SeederEngine(const SeederEngine&) = delete;
    SeederEngine& operator=(const SeederEngine&) = delete;

    void start();
    void stop();

    void onIncoming(const client::IncomingMessage& message);

    SeederConfig config() const;
    void setConfig(const SeederConfig& config);
    std::vector<SeederUserView> users() const;
    void setService(const std::string& fingerprint, client::SeederService service);
    void setQuota(const std::string& fingerprint, std::uint64_t quota);
    void setFileLimit(const std::string& fingerprint, std::uint64_t fileLimit);
    void removeUser(const std::string& fingerprint);

    void tick();

private:
    using Actions = std::vector<std::function<void()>>;
    using FileKey = std::pair<std::string, std::string>;

    struct Hosted {
        std::shared_ptr<bazarish::i2p::TorrentHost> host;
        std::uint64_t uploaded = 0;
    };
    struct Wanted {
        Bytes torrentFile;
        std::vector<std::string> peers;
        Bytes keys;
        Bytes have;
    };
    struct Served {
        std::string fingerprint;
        std::vector<std::string> held;
        std::map<std::string, Wanted> toAdd;
    };
    struct Polled {
        std::string fingerprint;
        std::map<std::string, bazarish::i2p::TorrentState> states;
        std::set<std::string> added;
        std::set<std::string> uploading;
    };
    struct Plan {
        std::set<std::string> closing;
        std::vector<FileKey> doomed;
        std::set<std::string> forgotten;
        std::vector<Served> served;
    };

    SeederUser userLocked(const std::string& fingerprint);
    void seedLocked(const SeederUser& user, const client::IncomingMessage& message);
    void stopLocked(const std::string& fingerprint, const std::string& infoHash, bool all);
    void dropFileLocked(const SeedFile& file, std::optional<client::SeedPhase> told);
    bool roomLocked(
        const SeederUser& user, std::uint64_t incomingBytes, std::uint64_t incomingFiles, std::int64_t nowMs) const;
    std::vector<SeedFile> evictedLocked(const SeederUser& user, std::uint64_t incomingBytes,
        std::uint64_t incomingFiles, std::int64_t nowMs) const;
    bool diskTakesLocked(std::uint64_t incomingBytes, const std::vector<SeedFile>& evicted) const;
    void fitLocked(
        const SeederUser& user, std::uint64_t incomingBytes, std::uint64_t incomingFiles, std::int64_t nowMs);
    void limitUser(const std::string& fingerprint, const std::function<void(SeederUser&)>& change);
    void expireLocked(const SeederUser& user, std::int64_t nowMs);
    Plan planLocked(std::int64_t nowMs);
    std::optional<Polled> serve(const Served& served);
    void applyLocked(const Polled& polled, std::int64_t nowMs, Actions& actions);
    void closeHosts(const std::string& fingerprint);
    bool heldLocked(const FileKey& file) const;
    bool hostsAny(const std::string& fingerprint) const;
    void dropData(const FileKey& file);
    void sweepStrays(const std::string& fingerprint, const std::vector<std::string>& held) const;
    void noteLocked(const std::string& fingerprint, const client::SeedFileState& state);
    void newsLocked(const std::string& fingerprint, const client::SeedFileState& state);
    void flushLocked(const std::string& fingerprint, Actions& actions);
    void dueLocked();
    std::filesystem::path userDir(const std::string& fingerprint) const;
    std::filesystem::path dataDir(const std::string& fingerprint) const;
    void run(Actions& actions);
    void loop();

    const std::filesystem::path root_;
    SeederStore store_;
    SeederLink link_;
    Clock clock_;
    const std::uint64_t diskCap_;
    const FreeBytes freeBytes_;

    mutable std::mutex mutex_;
    std::map<FileKey, Hosted> hosts_;
    std::map<FileKey, client::SeedFileState> live_;
    std::map<std::string, std::map<std::string, client::SeedFileState>> news_;
    std::set<std::string> headerNews_;
    // A state was sent and nothing has come from the account since.
    std::set<std::string> outstanding_;
    std::map<FileKey, std::int64_t> dialedAt_;
    std::map<FileKey, std::int64_t> askedAt_;
    std::set<std::string> closing_;
    std::vector<FileKey> doomed_;
    std::set<std::string> forgotten_;

    std::condition_variable wake_;
    bool due_ = false;
    bool stopping_ = false;
    std::thread pump_;
};

}  // namespace bazarish::bot
