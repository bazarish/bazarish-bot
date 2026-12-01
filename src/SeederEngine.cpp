// Bazarish project (c) 2026
#include "SeederEngine.hpp"

#include <MessageTypes.hpp>

#include <bazarish/I2p.hpp>
#include <bazarish/I2pAddress.hpp>
#include <bazarish/Log.hpp>

#include <nlohmann/json.hpp>

#include <algorithm>
#include <chrono>
#include <stdexcept>
#include <system_error>

namespace bazarish::bot {

namespace fs = std::filesystem;
namespace i2p = bazarish::i2p;

namespace {

// i2pd keeps a part file beside the data until the torrent is whole.
constexpr const char* kPartSuffix = ".part";

std::string hostOf(const Bytes& keys)
{
    return plainLeaseSetHost(i2p::Keys::fromBlob(keys).publicBase64());
}

int percentOf(const i2p::TorrentState& state)
{
    if (state.length == 0) {
        return 0;
    }
    const std::uint64_t have = state.length - std::min(state.left, state.length);
    return static_cast<int>(have * client::kFullPercent / state.length);
}

client::SeedFileState fileState(const std::string& infoHash, const i2p::TorrentState* state)
{
    client::SeedFileState file{infoHash, client::SeedPhase::eConnecting, 0, 0};
    if (state == nullptr) {
        return file;
    }
    file.peers = state->connections;
    if (state->phase == i2p::TorrentPhase::eSeeding || (state->length > 0 && state->left == 0)) {
        file.phase = client::SeedPhase::eSeeding;
        file.percent = client::kFullPercent;
    } else if (state->connections > 0 || state->downloaded > 0) {
        file.phase = client::SeedPhase::eFetching;
        file.percent = percentOf(*state);
    }
    return file;
}

}  // namespace

SeederEngine::SeederEngine(const fs::path& accountFile, SeederLink link, Clock clock)
    : root_(accountFile.parent_path() / ".seeder" / accountFile.stem())
    , store_(accountFile)
    , link_(std::move(link))
    , clock_(std::move(clock))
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
    const std::lock_guard<std::mutex> lock(mutex_);
    for (const auto& [fingerprint, host] : hosts_) {
        host->stop();
    }
    hosts_.clear();
}

void SeederEngine::loop()
{
    std::unique_lock<std::mutex> lock(mutex_);
    while (!stopping_) {
        lock.unlock();
        try {
            tick();
        } catch (const std::exception& error) {
            log::warn("seeder: {}", error.what());
        }
        lock.lock();
        wake_.wait_for(lock, std::chrono::milliseconds(kSeederTickMs), [this]() { return stopping_; });
    }
}

void SeederEngine::run(Actions& actions)
{
    for (const std::function<void()>& action : actions) {
        try {
            action();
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
            seedLocked(userLocked(peer), message);
        } else if (type == client::kTypeSeedStop) {
            stopLocked(peer, message.refId);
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
    user.keys = i2p::Keys::generate().blob();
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
    if (user.service != client::SeederService::eActive) {
        noteLocked(user.fingerprint, {infoHash, client::SeedPhase::eRefused, 0, 0});
        return;
    }
    const std::vector<SeedFile> held = store_.files(user.fingerprint);
    if (std::any_of(held.begin(), held.end(), [&](const SeedFile& file) { return file.infoHash == infoHash; })) {
        const auto known = live_.find({user.fingerprint, infoHash});
        noteLocked(user.fingerprint,
            known != live_.end() ? known->second : client::SeedFileState{infoHash, client::SeedPhase::eConnecting, 0, 0});
        return;
    }
    if (meta.length > user.quota) {
        noteLocked(user.fingerprint, {infoHash, client::SeedPhase::eTooLarge, 0, 0});
        return;
    }
    fitLocked(user, meta.length);
    const SeedFile file{user.fingerprint, infoHash, request.torrentFile, request.peers, meta.length, clock_()};
    store_.putFile(file);
    headerNews_.insert(user.fingerprint);
    noteLocked(user.fingerprint, {infoHash, client::SeedPhase::eConnecting, 0, 0});
    try {
        addLocked(hostLocked(user), file);
    } catch (const std::exception& error) {
        log::warn("seeder: the torrent waits for the router: {}", error.what());
    }
}

void SeederEngine::fitLocked(const SeederUser& user, const std::uint64_t incoming)
{
    std::uint64_t used = store_.used(user.fingerprint);
    for (const SeedFile& oldest : store_.files(user.fingerprint)) {
        if (used + incoming <= user.quota) {
            break;
        }
        dropFileLocked(oldest, client::SeedPhase::eEvicted);
        used -= oldest.size;
    }
}

void SeederEngine::stopLocked(const std::string& fingerprint, const std::string& infoHash)
{
    for (const SeedFile& file : store_.files(fingerprint)) {
        if (infoHash.empty() || file.infoHash == infoHash) {
            dropFileLocked(file, std::nullopt);
        }
    }
}

void SeederEngine::dropFileLocked(const SeedFile& file, const std::optional<client::SeedPhase> told)
{
    const i2p::TorrentMeta meta = i2p::readTorrentFile(file.torrentFile);
    const auto host = hosts_.find(file.fingerprint);
    if (host != hosts_.end()) {
        host->second->remove(meta.infoHash, true);
    } else {
        const fs::path data = dataDir(file.fingerprint) / fs::path(meta.name).filename();
        if (data.filename() == meta.name) {
            std::error_code ignored;
            fs::remove_all(data, ignored);
            fs::path part = data;
            part += kPartSuffix;
            fs::remove(part, ignored);
        }
    }
    store_.removeFile(file.fingerprint, file.infoHash);
    const FileKey key{file.fingerprint, file.infoHash};
    live_.erase(key);
    dialedAt_.erase(key);
    askedAt_.erase(key);
    if (told.has_value()) {
        noteLocked(file.fingerprint, {file.infoHash, *told, 0, 0});
    } else {
        news_[file.fingerprint].erase(file.infoHash);
    }
    headerNews_.insert(file.fingerprint);
    log::info("seeder: {} dropped for {}", file.infoHash, log::redact(file.fingerprint));
}

void SeederEngine::addLocked(const std::shared_ptr<i2p::TorrentHost>& host, const SeedFile& file)
{
    i2p::TorrentAdd add;
    add.torrentFile = file.torrentFile;
    add.infoHash = i2p::torrentHashFromText(file.infoHash);
    add.dataDir = dataDir(file.fingerprint);
    add.peers = file.peers;
    fs::create_directories(add.dataDir);
    host->add(add);
    dialedAt_[{file.fingerprint, file.infoHash}] = clock_();
}

std::shared_ptr<i2p::TorrentHost> SeederEngine::hostLocked(const SeederUser& user)
{
    const auto found = hosts_.find(user.fingerprint);
    if (found != hosts_.end()) {
        return found->second;
    }
    std::shared_ptr<i2p::TorrentHost> host = link_.openHost(user.keys, userDir(user.fingerprint) / "state");
    hosts_[user.fingerprint] = host;
    for (const SeedFile& file : store_.files(user.fingerprint)) {
        addLocked(host, file);
    }
    return host;
}

void SeederEngine::closeHostLocked(const std::string& fingerprint)
{
    const auto found = hosts_.find(fingerprint);
    if (found == hosts_.end()) {
        return;
    }
    found->second->stop();
    hosts_.erase(found);
}

void SeederEngine::noteLocked(const std::string& fingerprint, const client::SeedFileState& state)
{
    live_[{fingerprint, state.infoHash}] = state;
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
    state.host = user->service == client::SeederService::eActive ? hostOf(user->keys) : std::string();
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
    actions.push_back([this, fingerprint, state]() { link_.tell(fingerprint, state); });
}

void SeederEngine::pollLocked(const SeederUser& user, const std::int64_t nowMs, Actions& actions)
{
    std::vector<SeedFile> files = store_.files(user.fingerprint);
    if (user.timerSeconds > 0) {
        std::erase_if(files, [&](const SeedFile& file) {
            if (file.acceptedAt + user.timerSeconds * kMsPerSecond > nowMs) {
                return false;
            }
            dropFileLocked(file, std::nullopt);
            return true;
        });
    }
    if (user.service != client::SeederService::eActive || files.empty()) {
        return;
    }
    std::shared_ptr<i2p::TorrentHost> host;
    try {
        host = hostLocked(user);
    } catch (const std::exception& error) {
        log::info("seeder: no torrent host yet for {}: {}", log::redact(user.fingerprint), error.what());
        return;
    }
    std::map<std::string, i2p::TorrentState> states;
    for (i2p::TorrentState& state : host->states()) {
        states[i2p::torrentHashText(state.infoHash)] = std::move(state);
    }
    for (const SeedFile& file : files) {
        const auto found = states.find(file.infoHash);
        const client::SeedFileState now
            = fileState(file.infoHash, found == states.end() ? nullptr : &found->second);
        const FileKey key{user.fingerprint, file.infoHash};
        const auto known = live_.find(key);
        if (known == live_.end() || known->second != now) {
            noteLocked(user.fingerprint, now);
        }
        if (now.phase == client::SeedPhase::eSeeding || now.peers > 0) {
            continue;
        }
        if (nowMs - dialedAt_[key] >= kSeederRedialMs) {
            dialedAt_[key] = nowMs;
            host->connect(i2p::torrentHashFromText(file.infoHash), file.peers);
        }
        const auto asked = askedAt_.find(key);
        if (asked == askedAt_.end() || nowMs - asked->second >= kSeederAskSeedEveryMs) {
            askedAt_[key] = nowMs;
            actions.push_back([this, peer = user.fingerprint, infoHash = file.infoHash]() {
                link_.askToSeed(peer, infoHash);
            });
        }
    }
}

void SeederEngine::tick()
{
    Actions actions;
    {
        const std::lock_guard<std::mutex> lock(mutex_);
        const std::int64_t nowMs = clock_();
        for (const SeederUser& user : store_.users()) {
            pollLocked(user, nowMs, actions);
            flushLocked(user.fingerprint, actions);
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
        view.user.keys.clear();
        view.host = hostOf(user.keys);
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
        if (service == client::SeederService::eActive) {
            for (const SeedFile& file : store_.files(fingerprint)) {
                noteLocked(fingerprint, {file.infoHash, client::SeedPhase::eConnecting, 0, 0});
            }
        } else {
            closeHostLocked(fingerprint);
            for (const SeedFile& file : store_.files(fingerprint)) {
                noteLocked(fingerprint, {file.infoHash, client::SeedPhase::ePaused, 0, 0});
            }
        }
        log::info("seeder: {} is now {}", log::redact(fingerprint), client::seederServiceName(service));
        flushLocked(fingerprint, actions);
    }
    run(actions);
}

void SeederEngine::setQuota(const std::string& fingerprint, const std::uint64_t quota)
{
    Actions actions;
    {
        const std::lock_guard<std::mutex> lock(mutex_);
        std::optional<SeederUser> user = store_.user(fingerprint);
        if (!user.has_value()) {
            throw std::invalid_argument("no such account at this seeder");
        }
        user->quota = quota;
        store_.putUser(*user);
        fitLocked(*user, 0);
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
            dropFileLocked(file, std::nullopt);
        }
        closeHostLocked(fingerprint);
        store_.removeUser(fingerprint);
        news_.erase(fingerprint);
        headerNews_.erase(fingerprint);
        outstanding_.erase(fingerprint);
        std::error_code ignored;
        fs::remove_all(userDir(fingerprint), ignored);
    }
    link_.forget(fingerprint);
    log::info("seeder: {} removed with every file", log::redact(fingerprint));
}

}  // namespace bazarish::bot
