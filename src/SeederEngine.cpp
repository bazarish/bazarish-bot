// Bazarish project (c) 2026
#include "SeederEngine.hpp"

#include <KeyedDatabase.hpp>
#include <MessageTypes.hpp>

#include <bazarish/Clock.hpp>
#include <bazarish/I2p.hpp>
#include <bazarish/Log.hpp>

#include <nlohmann/json.hpp>

#include <algorithm>
#include <chrono>
#include <stdexcept>

#include <sys/stat.h>

namespace bazarish::bot {

namespace fs = std::filesystem;
namespace i2p = bazarish::i2p;

namespace {

// st_blocks counts in this unit whatever the file system's block is.
constexpr std::uint64_t kStatBlockBytes = 512;

std::uint64_t writtenBytes(const fs::path& directory)
{
    std::uint64_t written = 0;
    std::error_code absent;
    for (auto found = fs::recursive_directory_iterator(directory, absent);
         !absent && found != fs::recursive_directory_iterator(); found.increment(absent)) {
        struct stat file {};
        if (::lstat(found->path().c_str(), &file) == 0 && S_ISREG(file.st_mode)) {
            written += static_cast<std::uint64_t>(file.st_blocks) * kStatBlockBytes;
        }
    }
    return written;
}

int percentOf(const i2p::TorrentState& state)
{
    if (state.length == 0) {
        return 0;
    }
    const std::uint64_t have = state.length - std::min(state.left, state.length);
    return static_cast<int>(have * client::kFullPercent / state.length);
}

bool seedableKeys(const Bytes& keys)
{
    try {
        (void)i2p::Keys::fromBlob(keys);
        return true;
    } catch (const std::exception& error) {
        log::warn("seeder: a file came with keys that are not a destination: {}", error.what());
        return false;
    }
}

bool heldUntilLater(const SeedFile& file, const std::int64_t nowMs)
{
    return file.until.has_value() && *file.until > nowMs;
}

client::SeedFileState fileState(
    const std::string& infoHash, const std::map<std::string, i2p::TorrentState>& states)
{
    client::SeedFileState file{infoHash, client::SeedPhase::eConnecting, 0, 0};
    const auto found = states.find(infoHash);
    if (found == states.end()) {
        return file;
    }
    const i2p::TorrentState& state = found->second;
    file.peers = state.connections;
    if (state.phase == i2p::TorrentPhase::eSeeding || (state.length > 0 && state.left == 0)) {
        file.phase = client::SeedPhase::eSeeding;
        file.percent = client::kFullPercent;
    } else if (state.connections > 0 || state.downloaded > 0) {
        file.phase = client::SeedPhase::eFetching;
        file.percent = percentOf(state);
    }
    return file;
}

}  // namespace

fs::path seederRoot(const fs::path& accountFile)
{
    return accountFile.parent_path() / kSeederDirectory / accountFile.stem();
}

std::uint64_t freeBytesAt(const fs::path& directory)
{
    return fs::space(directory).available;
}

SeederEngine::SeederEngine(const fs::path& accountFile, SeederLink link, Clock clock, const std::uint64_t diskCap,
    FreeBytes freeBytes)
    : root_(seederRoot(accountFile))
    , store_(accountFile)
    , link_(std::move(link))
    , clock_(std::move(clock))
    , diskCap_(diskCap)
    , freeBytes_(std::move(freeBytes))
{
}

SeederEngine::~SeederEngine()
{
    stop();
}

void SeederEngine::start()
{
    pump_ = std::thread([this]() { loop(); });
}

void SeederEngine::stop()
{
    {
        const std::lock_guard<std::mutex> lock(mutex_);
        stopping_ = true;
    }
    wake_.notify_all();
    if (pump_.joinable()) {
        pump_.join();
    }
    std::map<FileKey, Hosted> hosts;
    std::vector<FileKey> doomed;
    std::set<std::string> forgotten;
    {
        const std::lock_guard<std::mutex> lock(mutex_);
        hosts = std::exchange(hosts_, {});
        doomed = std::exchange(doomed_, {});
        forgotten = std::exchange(forgotten_, {});
    }
    for (const auto& [file, hosted] : hosts) {
        try {
            hosted.host->stop();
        } catch (const std::exception& error) {
            log::warn("seeder: the host of {} for {} did not stop: {}", file.second, log::redact(file.first),
                error.what());
        }
    }
    for (const FileKey& file : doomed) {
        try {
            fs::remove_all(dataDir(file.first) / file.second);
        } catch (const std::exception& error) {
            log::warn("seeder: {} of {} stays on disk: {}", file.second, log::redact(file.first), error.what());
        }
    }
    for (const std::string& fingerprint : forgotten) {
        try {
            fs::remove_all(userDir(fingerprint));
        } catch (const std::exception& error) {
            log::warn("seeder: the files of {} stay on disk: {}", log::redact(fingerprint), error.what());
        }
    }
}

void SeederEngine::loop()
{
    std::unique_lock<std::mutex> lock(mutex_);
    while (!stopping_) {
        due_ = false;
        lock.unlock();
        try {
            tick();
        } catch (const client::StorageError& error) {
            link_.storageFailed(error.what());
            return;
        } catch (const std::exception& error) {
            log::warn("seeder: {}", error.what());
        }
        lock.lock();
        wake_.wait_for(lock, std::chrono::milliseconds(kSeederTickMs), [this]() { return stopping_ || due_; });
    }
}

void SeederEngine::dueLocked()
{
    due_ = true;
    wake_.notify_all();
}

void SeederEngine::run(Actions& actions)
{
    for (const std::function<void()>& action : actions) {
        try {
            action();
        } catch (const client::StorageError&) {
            throw;
        } catch (const std::exception& error) {
            log::warn("seeder: {}", error.what());
        }
    }
}

fs::path SeederEngine::userDir(const std::string& fingerprint) const
{
    return root_ / fingerprint;
}

fs::path SeederEngine::dataDir(const std::string& fingerprint) const
{
    return userDir(fingerprint) / "data";
}

void SeederEngine::onIncoming(const client::IncomingMessage& message)
{
    if (message.sentByUs) {
        return;
    }
    const std::string& peer = message.fromFingerprint;
    Actions actions;
    {
        const std::lock_guard<std::mutex> lock(mutex_);
        outstanding_.erase(peer);
        const std::string& type = message.contentType;
        if (type == client::kTypeContactRequest) {
            static_cast<void>(userLocked(peer));
            headerNews_.insert(peer);
            actions.push_back([this, peer]() { link_.accept(peer); });
        } else if (type == client::kTypeSeed) {
            if (!message.e2eId.empty()) {
                actions.push_back([this, peer, id = message.e2eId]() { link_.receipt(peer, id); });
            }
            seedLocked(userLocked(peer), message);
        } else if (type == client::kTypeSeedStop) {
            stopLocked(peer, message.refId, message.seedStopAll);
        } else if (type == client::kTypeChatTimer) {
            SeederUser user = userLocked(peer);
            user.timerSeconds = message.timerSeconds > 0 ? message.timerSeconds : 0;
            store_.putUser(user);
        }
        flushLocked(peer, actions);
    }
    run(actions);
}

SeederUser SeederEngine::userLocked(const std::string& fingerprint)
{
    if (std::optional<SeederUser> known = store_.user(fingerprint)) {
        return *known;
    }
    const SeederConfig config = store_.config();
    SeederUser user;
    user.fingerprint = fingerprint;
    user.service = config.autoAccept ? client::SeederService::eActive : client::SeederService::ePending;
    user.quota = config.defaultQuota;
    user.fileLimit = config.defaultFileLimit;
    user.since = clock_();
    store_.putUser(user);
    headerNews_.insert(fingerprint);
    log::info("seeder: a new account {} is {}", log::redact(fingerprint), client::seederServiceName(user.service));
    return user;
}

void SeederEngine::seedLocked(const SeederUser& user, const client::IncomingMessage& message)
{
    const client::SeedRequest request = client::seedRequestFromJson(nlohmann::json::parse(message.seedJson));
    const i2p::TorrentMeta meta = i2p::readTorrentFile(request.torrentFile);
    const std::string infoHash = i2p::torrentHashText(meta.infoHash);
    if (user.service != client::SeederService::eActive || !seedableKeys(request.keys)) {
        newsLocked(user.fingerprint, {infoHash, client::SeedPhase::eRefused, 0, 0});
        return;
    }
    const std::int64_t nowMs = clock_();
    const std::vector<SeedFile> held = store_.files(user.fingerprint);
    if (std::any_of(held.begin(), held.end(), [&](const SeedFile& file) { return file.infoHash == infoHash; })) {
        store_.wantFile(user.fingerprint, infoHash, nowMs);
        const auto known = live_.find({user.fingerprint, infoHash});
        noteLocked(user.fingerprint,
            known != live_.end() ? known->second : client::SeedFileState{infoHash, client::SeedPhase::eConnecting, 0, 0});
        return;
    }
    if (user.fileLimit == 0 || meta.length > user.quota || request.torrentFile.size() > user.quota - meta.length) {
        newsLocked(user.fingerprint, {infoHash, client::SeedPhase::eTooLarge, 0, 0});
        return;
    }
    const std::uint64_t charged = meta.length + request.torrentFile.size();
    const std::uint64_t usedByAll = store_.usedByAll();
    if (!roomLocked(user, charged, 1, nowMs) || usedByAll > diskCap_ || charged > diskCap_ - usedByAll
        || !diskTakesLocked(charged, evictedLocked(user, charged, 1, nowMs))) {
        newsLocked(user.fingerprint, {infoHash, client::SeedPhase::eNoRoom, 0, 0});
        return;
    }
    fitLocked(user, charged, 1, nowMs);
    std::optional<std::int64_t> until;
    if (request.until.has_value()) {
        until = std::min(*request.until, nowMs + kMaxSeedHoldMs);
    }
    store_.putFile(
        SeedFile{user.fingerprint, infoHash, request.peers, request.keys, charged, nowMs, nowMs, until},
        request.torrentFile);
    headerNews_.insert(user.fingerprint);
    noteLocked(user.fingerprint, {infoHash, client::SeedPhase::eConnecting, 0, 0});
    dueLocked();
}

bool SeederEngine::roomLocked(const SeederUser& user, const std::uint64_t incomingBytes,
    const std::uint64_t incomingFiles, const std::int64_t nowMs) const
{
    std::uint64_t heldBytes = 0;
    std::uint64_t heldFiles = 0;
    for (const SeedFile& file : store_.files(user.fingerprint)) {
        if (heldUntilLater(file, nowMs)) {
            heldBytes += file.quotaBytes;
            ++heldFiles;
        }
    }
    return heldBytes + incomingBytes <= user.quota && heldFiles + incomingFiles <= user.fileLimit;
}

bool SeederEngine::diskTakesLocked(
    const std::uint64_t incomingBytes, const std::vector<SeedFile>& evicted) const
{
    std::uint64_t available = freeBytes_(root_.parent_path().parent_path()) + writtenBytes(root_);
    for (const SeedFile& file : evicted) {
        available += file.quotaBytes;
    }
    return available >= store_.usedByAll() + incomingBytes + kDiskReserve;
}

std::vector<SeedFile> SeederEngine::evictedLocked(const SeederUser& user, const std::uint64_t incomingBytes,
    const std::uint64_t incomingFiles, const std::int64_t nowMs) const
{
    std::vector<SeedFile> evicted;
    const std::vector<SeedFile> held = store_.files(user.fingerprint);
    std::uint64_t used = store_.used(user.fingerprint);
    std::uint64_t count = held.size();
    for (const SeedFile& leastWanted : held) {
        if (used + incomingBytes <= user.quota && count + incomingFiles <= user.fileLimit) {
            break;
        }
        if (heldUntilLater(leastWanted, nowMs)) {
            continue;
        }
        evicted.push_back(leastWanted);
        used -= leastWanted.quotaBytes;
        --count;
    }
    return evicted;
}

void SeederEngine::fitLocked(const SeederUser& user, const std::uint64_t incomingBytes,
    const std::uint64_t incomingFiles, const std::int64_t nowMs)
{
    for (const SeedFile& leastWanted : evictedLocked(user, incomingBytes, incomingFiles, nowMs)) {
        dropFileLocked(leastWanted, client::SeedPhase::eEvicted);
    }
}

void SeederEngine::stopLocked(const std::string& fingerprint, const std::string& infoHash, const bool all)
{
    for (const SeedFile& file : store_.files(fingerprint)) {
        if (all || file.infoHash == infoHash) {
            dropFileLocked(file, std::nullopt);
        }
    }
}

void SeederEngine::expireLocked(const SeederUser& user, const std::int64_t nowMs)
{
    for (const SeedFile& file : store_.files(user.fingerprint)) {
        if (file.until.has_value() && *file.until <= nowMs) {
            dropFileLocked(file, client::SeedPhase::eEvicted);
        } else if (user.timerSeconds > 0 && file.acceptedAt + user.timerSeconds * kMillisPerSecond <= nowMs) {
            dropFileLocked(file, std::nullopt);
        }
    }
}

void SeederEngine::dropFileLocked(const SeedFile& file, const std::optional<client::SeedPhase> told)
{
    store_.removeFile(file.fingerprint, file.infoHash);
    const FileKey key{file.fingerprint, file.infoHash};
    live_.erase(key);
    dialedAt_.erase(key);
    askedAt_.erase(key);
    doomed_.push_back(key);
    if (told.has_value()) {
        newsLocked(file.fingerprint, {file.infoHash, *told, 0, 0});
    } else {
        news_[file.fingerprint].erase(file.infoHash);
    }
    headerNews_.insert(file.fingerprint);
    dueLocked();
    log::info("seeder: {} dropped for {}", file.infoHash, log::redact(file.fingerprint));
}

void SeederEngine::noteLocked(const std::string& fingerprint, const client::SeedFileState& state)
{
    live_[{fingerprint, state.infoHash}] = state;
    news_[fingerprint][state.infoHash] = state;
}

void SeederEngine::newsLocked(const std::string& fingerprint, const client::SeedFileState& state)
{
    news_[fingerprint][state.infoHash] = state;
}

void SeederEngine::flushLocked(const std::string& fingerprint, Actions& actions)
{
    if (outstanding_.contains(fingerprint)) {
        return;
    }
    const auto news = news_.find(fingerprint);
    const bool hasNews = news != news_.end() && !news->second.empty();
    if (!hasNews && !headerNews_.contains(fingerprint)) {
        return;
    }
    const std::optional<SeederUser> user = store_.user(fingerprint);
    if (!user.has_value()) {
        news_.erase(fingerprint);
        headerNews_.erase(fingerprint);
        return;
    }
    client::SeederState state;
    state.service = user->service;
    state.used = store_.used(fingerprint);
    state.quota = user->quota;
    if (hasNews) {
        auto& pending = news->second;
        while (!pending.empty() && state.files.size() < client::kMaxSeederFiles) {
            state.files.push_back(pending.begin()->second);
            pending.erase(pending.begin());
        }
    }
    headerNews_.erase(fingerprint);
    outstanding_.insert(fingerprint);
    actions.push_back([this, fingerprint, state]() {
        try {
            link_.tell(fingerprint, state);
        } catch (...) {
            const std::lock_guard<std::mutex> lock(mutex_);
            outstanding_.erase(fingerprint);
            headerNews_.insert(fingerprint);
            auto& pending = news_[fingerprint];
            for (const client::SeedFileState& file : state.files) {
                pending.try_emplace(file.infoHash, file);
            }
            throw;
        }
    });
}

SeederEngine::Plan SeederEngine::planLocked(const std::int64_t nowMs)
{
    Plan plan;
    const std::vector<SeederUser> users = store_.users();
    for (const SeederUser& user : users) {
        try {
            expireLocked(user, nowMs);
        } catch (const client::StorageError&) {
            throw;
        } catch (const std::exception& error) {
            log::warn("seeder: the timer of {} waits: {}", log::redact(user.fingerprint), error.what());
        }
    }
    plan.closing = std::exchange(closing_, {});
    plan.doomed = std::exchange(doomed_, {});
    plan.forgotten = std::exchange(forgotten_, {});
    const std::set<FileKey> dropping(plan.doomed.begin(), plan.doomed.end());
    for (const SeederUser& user : users) {
        if (user.service != client::SeederService::eActive) {
            continue;
        }
        try {
            const std::vector<SeedFile> files = store_.files(user.fingerprint);
            if (files.empty()) {
                continue;
            }
            Served served{user.fingerprint, {}, {}};
            const bool reopened = plan.closing.contains(user.fingerprint);
            for (const SeedFile& file : files) {
                served.held.push_back(file.infoHash);
                const FileKey key{user.fingerprint, file.infoHash};
                const bool added = !reopened && hosts_.contains(key) && !dropping.contains(key);
                if (!added) {
                    served.toAdd[file.infoHash] = {store_.torrentFile(user.fingerprint, file.infoHash), file.peers,
                        file.keys, store_.resume(user.fingerprint, file.infoHash)};
                }
            }
            plan.served.push_back(std::move(served));
        } catch (const client::StorageError&) {
            throw;
        } catch (const std::exception& error) {
            log::warn("seeder: the files of {} wait: {}", log::redact(user.fingerprint), error.what());
        }
    }
    return plan;
}

void SeederEngine::closeHosts(const std::string& fingerprint)
{
    for (auto hosted = hosts_.begin(); hosted != hosts_.end();) {
        if (hosted->first.first != fingerprint) {
            ++hosted;
            continue;
        }
        const std::shared_ptr<i2p::TorrentHost> host = hosted->second.host;
        const std::string infoHash = hosted->first.second;
        hosted = hosts_.erase(hosted);
        try {
            host->stop();
        } catch (const std::exception& error) {
            log::warn("seeder: the host of {} for {} did not stop: {}", infoHash, log::redact(fingerprint),
                error.what());
        }
    }
}

bool SeederEngine::heldLocked(const FileKey& file) const
{
    const std::vector<SeedFile> files = store_.files(file.first);
    return std::any_of(
        files.begin(), files.end(), [&](const SeedFile& held) { return held.infoHash == file.second; });
}

bool SeederEngine::hostsAny(const std::string& fingerprint) const
{
    return std::any_of(
        hosts_.begin(), hosts_.end(), [&](const auto& hosted) { return hosted.first.first == fingerprint; });
}

void SeederEngine::dropData(const FileKey& file)
{
    if (const auto hosted = hosts_.find(file); hosted != hosts_.end()) {
        const std::shared_ptr<i2p::TorrentHost> host = hosted->second.host;
        hosts_.erase(hosted);
        try {
            host->remove(i2p::torrentHashFromText(file.second), false);
        } catch (...) {
            host->stop();
            throw;
        }
        host->stop();
    }
    fs::remove_all(dataDir(file.first) / file.second);
}

void SeederEngine::sweepStrays(const std::string& fingerprint, const std::vector<std::string>& held) const
{
    const fs::path data = dataDir(fingerprint);
    if (!fs::exists(data)) {
        return;
    }
    for (const fs::directory_entry& entry : fs::directory_iterator(data)) {
        if (std::find(held.begin(), held.end(), entry.path().filename().string()) == held.end()) {
            fs::remove_all(entry.path());
        }
    }
}

std::optional<SeederEngine::Polled> SeederEngine::serve(const Served& served)
{
    const std::string& fingerprint = served.fingerprint;
    try {
        if (!hostsAny(fingerprint)) {
            sweepStrays(fingerprint, served.held);
        }
        Polled polled{fingerprint, {}, {}, {}};
        for (const auto& [infoHash, wanted] : served.toAdd) {
            const FileKey key{fingerprint, infoHash};
            try {
                if (const auto stale = hosts_.find(key); stale != hosts_.end()) {
                    stale->second.host->stop();
                    hosts_.erase(stale);
                }
                i2p::TorrentAdd add;
                add.torrentFile = wanted.torrentFile;
                add.infoHash = i2p::torrentHashFromText(infoHash);
                add.dataDir = dataDir(fingerprint) / infoHash;
                add.peers = wanted.peers;
                // Pieces named without their data on disk would be served as zeros.
                add.have = fs::exists(add.dataDir) ? wanted.have : Bytes();
                fs::create_directories(add.dataDir);
                const std::shared_ptr<i2p::TorrentHost> host = link_.openHost(wanted.keys);
                try {
                    host->add(add);
                } catch (...) {
                    host->stop();
                    throw;
                }
                hosts_.emplace(key, Hosted{host, 0});
                polled.added.insert(infoHash);
            } catch (const std::exception& error) {
                log::warn("seeder: {} of {} is not seeded yet: {}", infoHash, log::redact(fingerprint), error.what());
            }
        }
        for (auto& [key, hosted] : hosts_) {
            if (key.first != fingerprint) {
                continue;
            }
            for (i2p::TorrentState& state : hosted.host->states()) {
                const std::string infoHash = i2p::torrentHashText(state.infoHash);
                if (state.uploaded > hosted.uploaded) {
                    polled.uploading.insert(infoHash);
                }
                hosted.uploaded = state.uploaded;
                polled.states[infoHash] = std::move(state);
            }
        }
        return polled;
    } catch (const std::exception& error) {
        log::warn("seeder: no torrent host for {}: {}", log::redact(fingerprint), error.what());
        return std::nullopt;
    }
}

void SeederEngine::applyLocked(const Polled& polled, const std::int64_t nowMs, Actions& actions)
{
    const std::string& fingerprint = polled.fingerprint;
    const std::optional<SeederUser> user = store_.user(fingerprint);
    if (!user.has_value() || user->service != client::SeederService::eActive) {
        return;
    }
    for (const std::string& infoHash : polled.added) {
        dialedAt_[{fingerprint, infoHash}] = nowMs;
    }
    for (const SeedFile& file : store_.files(fingerprint)) {
        const auto hosted = hosts_.find({fingerprint, file.infoHash});
        if (hosted == hosts_.end()) {
            continue;
        }
        const std::shared_ptr<i2p::TorrentHost> host = hosted->second.host;
        if (polled.uploading.contains(file.infoHash)) {
            store_.wantFile(fingerprint, file.infoHash, nowMs);
        }
        if (const auto polledState = polled.states.find(file.infoHash); polledState != polled.states.end()
            && polledState->second.left > 0 && !polledState->second.have.empty()
            && polledState->second.have != store_.resume(fingerprint, file.infoHash)) {
            store_.putResume(fingerprint, file.infoHash, polledState->second.have);
        }
        const client::SeedFileState now = fileState(file.infoHash, polled.states);
        const FileKey key{fingerprint, file.infoHash};
        const auto known = live_.find(key);
        if (known == live_.end() || known->second != now) {
            noteLocked(fingerprint, now);
        }
        if (now.phase == client::SeedPhase::eSeeding || now.peers > 0) {
            continue;
        }
        if (nowMs - dialedAt_[key] >= kSeederRedialMs) {
            dialedAt_[key] = nowMs;
            actions.push_back([host, infoHash = file.infoHash, peers = file.peers]() {
                host->connect(i2p::torrentHashFromText(infoHash), peers);
            });
        }
        const auto asked = askedAt_.find(key);
        if (asked == askedAt_.end() || nowMs - asked->second >= client::kAskSeedEveryMs) {
            askedAt_[key] = nowMs;
            actions.push_back([this, fingerprint, infoHash = file.infoHash]() { link_.askToSeed(fingerprint, infoHash); });
        }
    }
}

void SeederEngine::tick()
{
    const std::int64_t nowMs = clock_();
    Plan plan;
    {
        const std::lock_guard<std::mutex> lock(mutex_);
        plan = planLocked(nowMs);
    }
    for (const std::string& fingerprint : plan.closing) {
        closeHosts(fingerprint);
    }
    for (const FileKey& file : plan.doomed) {
        try {
            dropData(file);
        } catch (const std::exception& error) {
            log::warn("seeder: {} of {} stays on disk: {}", file.second, log::redact(file.first), error.what());
            const std::lock_guard<std::mutex> lock(mutex_);
            if (!heldLocked(file)) {
                doomed_.push_back(file);
            }
        }
    }
    for (const std::string& fingerprint : plan.forgotten) {
        closeHosts(fingerprint);
        try {
            fs::remove_all(userDir(fingerprint));
        } catch (const std::exception& error) {
            log::warn("seeder: the files of {} stay on disk: {}", log::redact(fingerprint), error.what());
            const std::lock_guard<std::mutex> lock(mutex_);
            if (!store_.user(fingerprint).has_value()) {
                forgotten_.insert(fingerprint);
            }
        }
    }
    std::vector<Polled> polled;
    for (const Served& served : plan.served) {
        if (std::optional<Polled> one = serve(served)) {
            polled.push_back(std::move(*one));
        }
    }
    Actions actions;
    {
        const std::lock_guard<std::mutex> lock(mutex_);
        for (const Polled& one : polled) {
            try {
                applyLocked(one, nowMs, actions);
            } catch (const client::StorageError&) {
                throw;
            } catch (const std::exception& error) {
                log::warn("seeder: the state of {} is not read: {}", log::redact(one.fingerprint), error.what());
            }
        }
        for (const SeederUser& user : store_.users()) {
            try {
                flushLocked(user.fingerprint, actions);
            } catch (const client::StorageError&) {
                throw;
            } catch (const std::exception& error) {
                log::warn("seeder: no state for {}: {}", log::redact(user.fingerprint), error.what());
            }
        }
    }
    run(actions);
}

SeederConfig SeederEngine::config() const
{
    const std::lock_guard<std::mutex> lock(mutex_);
    return store_.config();
}

void SeederEngine::setConfig(const SeederConfig& config)
{
    const std::lock_guard<std::mutex> lock(mutex_);
    store_.setConfig(config);
}

std::vector<SeederUserView> SeederEngine::users() const
{
    const std::lock_guard<std::mutex> lock(mutex_);
    std::vector<SeederUserView> views;
    for (const SeederUser& user : store_.users()) {
        SeederUserView view;
        view.user = user;
        view.used = store_.used(user.fingerprint);
        const std::vector<SeedFile> files = store_.files(user.fingerprint);
        view.files = files.size();
        view.seeding = static_cast<std::size_t>(std::count_if(files.begin(), files.end(), [&](const SeedFile& file) {
            const auto known = live_.find({user.fingerprint, file.infoHash});
            return known != live_.end() && known->second.phase == client::SeedPhase::eSeeding;
        }));
        views.push_back(std::move(view));
    }
    return views;
}

void SeederEngine::setService(const std::string& fingerprint, const client::SeederService service)
{
    Actions actions;
    {
        const std::lock_guard<std::mutex> lock(mutex_);
        std::optional<SeederUser> user = store_.user(fingerprint);
        if (!user.has_value()) {
            throw std::invalid_argument("no such account at this seeder");
        }
        if (user->service == service) {
            return;
        }
        user->service = service;
        store_.putUser(*user);
        headerNews_.insert(fingerprint);
        const client::SeedPhase phase
            = service == client::SeederService::eActive ? client::SeedPhase::eConnecting : client::SeedPhase::ePaused;
        if (service != client::SeederService::eActive) {
            closing_.insert(fingerprint);
        }
        for (const SeedFile& file : store_.files(fingerprint)) {
            noteLocked(fingerprint, {file.infoHash, phase, 0, 0});
        }
        dueLocked();
        log::info("seeder: {} is now {}", log::redact(fingerprint), client::seederServiceName(service));
        flushLocked(fingerprint, actions);
    }
    run(actions);
}

void SeederEngine::setQuota(const std::string& fingerprint, const std::uint64_t quota)
{
    limitUser(fingerprint, [quota](SeederUser& user) { user.quota = quota; });
}

void SeederEngine::setFileLimit(const std::string& fingerprint, const std::uint64_t fileLimit)
{
    limitUser(fingerprint, [fileLimit](SeederUser& user) { user.fileLimit = fileLimit; });
}

void SeederEngine::limitUser(const std::string& fingerprint, const std::function<void(SeederUser&)>& change)
{
    Actions actions;
    {
        const std::lock_guard<std::mutex> lock(mutex_);
        std::optional<SeederUser> user = store_.user(fingerprint);
        if (!user.has_value()) {
            throw std::invalid_argument("no such account at this seeder");
        }
        change(*user);
        store_.putUser(*user);
        fitLocked(*user, 0, 0, clock_());
        headerNews_.insert(fingerprint);
        flushLocked(fingerprint, actions);
    }
    run(actions);
}

void SeederEngine::removeUser(const std::string& fingerprint)
{
    {
        const std::lock_guard<std::mutex> lock(mutex_);
        if (!store_.user(fingerprint).has_value()) {
            throw std::invalid_argument("no such account at this seeder");
        }
        for (const SeedFile& file : store_.files(fingerprint)) {
            const FileKey key{fingerprint, file.infoHash};
            live_.erase(key);
            dialedAt_.erase(key);
            askedAt_.erase(key);
        }
        store_.removeUser(fingerprint);
        news_.erase(fingerprint);
        headerNews_.erase(fingerprint);
        outstanding_.erase(fingerprint);
        closing_.insert(fingerprint);
        forgotten_.insert(fingerprint);
        dueLocked();
    }
    link_.forget(fingerprint);
    log::info("seeder: {} removed with every file", log::redact(fingerprint));
}

}  // namespace bazarish::bot
