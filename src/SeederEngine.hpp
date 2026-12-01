// Bazarish project (c) 2026
#pragma once

#include "SeederStore.hpp"

#include <Seeder.hpp>
#include <Session.hpp>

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
inline constexpr std::int64_t kSeederAskSeedEveryMs = 10 * 60 * 1000;
inline constexpr std::int64_t kMsPerSecond = 1000;

struct SeederLink {
    std::function<void(const std::string& peer)> accept;
    std::function<void(const std::string& peer, const client::SeederState& state)> tell;
    std::function<void(const std::string& peer, const std::string& infoHash)> askToSeed;
    std::function<std::shared_ptr<bazarish::i2p::TorrentHost>(const Bytes& keys, const std::filesystem::path& stateDir)>
        openHost;
    std::function<void(const std::string& peer)> forget;
};

struct SeederUserView {
    SeederUser user;
    std::string host;
    std::uint64_t used = 0;
    std::size_t files = 0;
    std::size_t seeding = 0;
};

class SeederEngine {
public:
    using Clock = std::function<std::int64_t()>;

    SeederEngine(const std::filesystem::path& accountFile, SeederLink link, Clock clock);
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
    void removeUser(const std::string& fingerprint);

    void tick();

private:
    using Actions = std::vector<std::function<void()>>;
    using FileKey = std::pair<std::string, std::string>;

    SeederUser userLocked(const std::string& fingerprint);
    void seedLocked(const SeederUser& user, const client::IncomingMessage& message);
    void stopLocked(const std::string& fingerprint, const std::string& infoHash);
    void dropFileLocked(const SeedFile& file, std::optional<client::SeedPhase> told);
    void fitLocked(const SeederUser& user, std::uint64_t incoming);
    void addLocked(const std::shared_ptr<bazarish::i2p::TorrentHost>& host, const SeedFile& file);
    std::shared_ptr<bazarish::i2p::TorrentHost> hostLocked(const SeederUser& user);
    void closeHostLocked(const std::string& fingerprint);
    void pollLocked(const SeederUser& user, std::int64_t nowMs, Actions& actions);
    void noteLocked(const std::string& fingerprint, const client::SeedFileState& state);
    void flushLocked(const std::string& fingerprint, Actions& actions);
    std::filesystem::path userDir(const std::string& fingerprint) const;
    std::filesystem::path dataDir(const std::string& fingerprint) const;
    void run(Actions& actions);
    void loop();

    const std::filesystem::path root_;
    SeederStore store_;
    SeederLink link_;
    Clock clock_;

    mutable std::mutex mutex_;
    std::map<std::string, std::shared_ptr<bazarish::i2p::TorrentHost>> hosts_;
    std::map<FileKey, client::SeedFileState> live_;
    std::map<std::string, std::map<std::string, client::SeedFileState>> news_;
    std::set<std::string> headerNews_;
    // A state was sent and nothing has come from the account since.
    std::set<std::string> outstanding_;
    std::map<FileKey, std::int64_t> dialedAt_;
    std::map<FileKey, std::int64_t> askedAt_;

    std::condition_variable wake_;
    bool stopping_ = false;
    std::thread pump_;
};

}  // namespace bazarish::bot
