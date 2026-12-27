// Bazarish project (c) 2026
#include "SeederEngine.hpp"
#include "TestUtil.hpp"

#include <MessageTypes.hpp>
#include <TorrentBuild.hpp>

#include <bazarish/Crypto.hpp>
#include <bazarish/Descriptor.hpp>

#include <nlohmann/json.hpp>

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <future>
#include <limits>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace fs = std::filesystem;
using namespace bazarish;
using namespace bazarish::bot;

namespace {

constexpr std::uint64_t kFileBytes = 1000;
constexpr std::uint64_t kQuota = 2500;
constexpr std::uint64_t kRoomyQuota = 100 * kFileBytes;
constexpr std::uint64_t kThreeFiles = 3;
constexpr std::uint64_t kManyFiles = 100;
constexpr std::int64_t kTimerSeconds = 60;
constexpr std::int64_t kSecondMs = 1000;
constexpr std::int64_t kHoldMs = kSecondsPerHour * kMillisPerSecond;
constexpr std::int64_t kLongHoldDays = 10;
constexpr std::int64_t kLongHoldMs = kLongHoldDays * kSecondsPerDay * kMillisPerSecond;
constexpr std::uint64_t kTwoFiles = 2;
constexpr int kHalfPercent = 50;
constexpr std::chrono::seconds kFailurePatience{30};
constexpr int kTwoPeers = 2;
// A bitfield byte: the first and third pieces in.
constexpr unsigned char kHeldPieces = 0xA0;
constexpr const char* kPeer = "dlkbeyqjykssca6o7qlbwgq4fr2hry7kw2ursn2sh3lt3acox6gqaaaa.b32.i2p";

class Gate {
public:
    void close()
    {
        const std::lock_guard<std::mutex> lock(mutex_);
        closed_ = true;
    }
    void open()
    {
        {
            const std::lock_guard<std::mutex> lock(mutex_);
            closed_ = false;
        }
        changed_.notify_all();
    }
    void pass()
    {
        std::unique_lock<std::mutex> lock(mutex_);
        waiting_ = true;
        changed_.notify_all();
        changed_.wait(lock, [this]() { return !closed_; });
        waiting_ = false;
    }
    void awaitWaiter()
    {
        std::unique_lock<std::mutex> lock(mutex_);
        changed_.wait(lock, [this]() { return waiting_; });
    }

private:
    std::mutex mutex_;
    std::condition_variable changed_;
    bool closed_ = false;
    bool waiting_ = false;
};

class FakeHost final : public i2p::TorrentHost {
public:
    FakeHost(Gate& gate, const std::set<std::string>& refused)
        : gate_(gate)
        , refused_(refused)
    {
    }

    std::string host() const override { return kPeer; }
    bool ready() const override { return true; }
    void add(const i2p::TorrentAdd& torrent) override
    {
        const i2p::TorrentMeta meta = i2p::readTorrentFile(torrent.torrentFile);
        const std::string infoHash = i2p::torrentHashText(meta.infoHash);
        if (refused_.contains(infoHash)) {
            throw std::runtime_error("the engine would not take it");
        }
        i2p::TorrentState state;
        state.infoHash = meta.infoHash;
        state.length = meta.length;
        state.left = meta.length;
        state.phase = i2p::TorrentPhase::eDownloading;
        states_[infoHash] = state;
        dataDirs[infoHash] = torrent.dataDir;
        haves[infoHash] = torrent.have;
    }
    void connect(const i2p::TorrentHash& infoHash, const std::vector<std::string>&) override
    {
        ++dials[i2p::torrentHashText(infoHash)];
    }
    std::vector<i2p::TorrentState> states() const override
    {
        gate_.pass();
        std::vector<i2p::TorrentState> all;
        for (const auto& [hash, state] : states_) {
            all.push_back(state);
        }
        return all;
    }
    Bytes torrentFile(const i2p::TorrentHash&) const override { return {}; }
    void remove(const i2p::TorrentHash& infoHash, bool) override
    {
        if (refuseRemove) {
            throw std::runtime_error("the engine would not let it go");
        }
        states_.erase(i2p::torrentHashText(infoHash));
        removed.push_back(i2p::torrentHashText(infoHash));
    }
    void stop() override { stopped = true; }

    i2p::TorrentState& state(const std::string& infoHash) { return states_.at(infoHash); }
    bool holds(const std::string& infoHash) const { return states_.contains(infoHash); }

    std::map<std::string, int> dials;
    std::vector<std::string> removed;
    std::map<std::string, fs::path> dataDirs;
    std::map<std::string, Bytes> haves;
    bool stopped = false;
    bool refuseRemove = false;

private:
    Gate& gate_;
    const std::set<std::string>& refused_;
    std::map<std::string, i2p::TorrentState> states_;
};

struct Fake {
    std::vector<std::pair<std::string, client::SeederState>> told;
    std::vector<std::string> accepted;
    std::vector<std::pair<std::string, std::string>> receipts;
    std::vector<std::string> asked;
    std::vector<std::string> forgotten;
    std::vector<std::shared_ptr<FakeHost>> hosts;
    std::vector<Bytes> openedKeys;
    std::set<std::string> refused;
    int failedOpens = 0;
    int failedTells = 0;
    Gate gate;

    FakeHost* liveHostOf(const std::string& infoHash) const
    {
        for (const std::shared_ptr<FakeHost>& host : hosts) {
            if (!host->stopped && host->holds(infoHash)) {
                return host.get();
            }
        }
        return nullptr;
    }
    bool holds(const std::string& infoHash) const { return liveHostOf(infoHash) != nullptr; }
    FakeHost& hostOf(const std::string& infoHash) const
    {
        FakeHost* const host = liveHostOf(infoHash);
        if (host == nullptr) {
            throw std::runtime_error("no host holds " + infoHash);
        }
        return *host;
    }
    std::vector<std::string> removed() const
    {
        std::vector<std::string> all;
        for (const std::shared_ptr<FakeHost>& host : hosts) {
            all.insert(all.end(), host->removed.begin(), host->removed.end());
        }
        return all;
    }
    bool allStopped() const
    {
        return std::all_of(hosts.begin(), hosts.end(), [](const auto& host) { return host->stopped; });
    }

    std::vector<client::SeederState> take(const std::string& peer)
    {
        std::vector<client::SeederState> taken;
        std::erase_if(told, [&](const auto& entry) {
            if (entry.first != peer) {
                return false;
            }
            taken.push_back(entry.second);
            return true;
        });
        return taken;
    }
};

SeederLink linkFor(Fake& fake)
{
    SeederLink link;
    link.accept = [&fake](const std::string& peer) { fake.accepted.push_back(peer); };
    link.receipt = [&fake](const std::string& peer, const std::string& messageId) {
        fake.receipts.emplace_back(peer, messageId);
    };
    link.tell = [&fake](const std::string& peer, const client::SeederState& state) {
        if (fake.failedTells > 0) {
            --fake.failedTells;
            throw std::runtime_error("no route to the account");
        }
        fake.told.emplace_back(peer, state);
    };
    link.askToSeed = [&fake](const std::string&, const std::string& infoHash) { fake.asked.push_back(infoHash); };
    link.openHost = [&fake](const Bytes& keys) {
        if (fake.failedOpens > 0) {
            --fake.failedOpens;
            throw std::runtime_error("no router yet");
        }
        fake.openedKeys.push_back(keys);
        fake.hosts.push_back(std::make_shared<FakeHost>(fake.gate, fake.refused));
        return fake.hosts.back();
    };
    link.forget = [&fake](const std::string& peer) { fake.forgotten.push_back(peer); };
    return link;
}

client::IncomingMessage from(const std::string& peer, const std::string& type)
{
    client::IncomingMessage message;
    message.fromFingerprint = peer;
    message.contentType = type;
    message.e2eId = client::newMessageId();
    return message;
}

struct Torrent {
    Bytes file;
    std::string infoHash;
    std::uint64_t charged = 0;
};

Torrent torrentOf(const fs::path& dir, const std::string& name, const char fill)
{
    const fs::path folder = dir / (name + "-" + fill);
    fs::create_directories(folder);
    const fs::path path = folder / name;
    std::ofstream(path, std::ios::binary) << std::string(kFileBytes, fill);
    const client::BuiltTorrent built = client::buildTorrent(path, {}, name);
    return Torrent{built.content, i2p::torrentHashText(built.infoHash), kFileBytes + built.content.size()};
}

client::IncomingMessage seedOf(const std::string& peer, const Torrent& torrent)
{
    client::IncomingMessage message = from(peer, client::kTypeSeed);
    message.seedJson
        = client::seedRequestToJson(client::SeedRequest{torrent.file, {kPeer}, i2p::Keys::generate().blob()}).dump();
    return message;
}

client::IncomingMessage heldSeedOf(const std::string& peer, const Torrent& torrent, const std::int64_t until)
{
    client::IncomingMessage message = from(peer, client::kTypeSeed);
    message.seedJson
        = client::seedRequestToJson(client::SeedRequest{torrent.file, {kPeer}, i2p::Keys::generate().blob(), until})
              .dump();
    return message;
}

client::IncomingMessage stopOf(const std::string& peer, const std::string& infoHash, const bool all)
{
    client::IncomingMessage message = from(peer, client::kTypeSeedStop);
    message.refId = infoHash;
    message.seedStopAll = all;
    return message;
}

std::optional<client::SeedFileState> fileIn(const client::SeederState& state, const std::string& infoHash)
{
    for (const client::SeedFileState& file : state.files) {
        if (file.infoHash == infoHash) {
            return file;
        }
    }
    return std::nullopt;
}

SeederUserView viewOf(const SeederEngine& engine, const std::string& fingerprint)
{
    for (const SeederUserView& view : engine.users()) {
        if (view.user.fingerprint == fingerprint) {
            return view;
        }
    }
    throw std::runtime_error("no such user");
}

std::size_t filesOf(const SeederEngine& engine, const std::string& fingerprint)
{
    return viewOf(engine, fingerprint).files;
}

void checkLifecycle(const fs::path& dir)
{
    std::int64_t now = 1000;
    Fake fake;
    const std::string ann = Identity::generate().fingerprint();
    const Torrent first = torrentOf(dir, "first.bin", 'a');
    const Torrent second = torrentOf(dir, "second.bin", 'b');
    const Torrent third = torrentOf(dir, "third.bin", 'c');

    SeederEngine engine(dir / "seeder.db", linkFor(fake), [&now]() { return now; });
    engine.setConfig(SeederConfig{false, kQuota});

    engine.onIncoming(from(ann, client::kTypeContactRequest));
    CHECK(fake.accepted == std::vector<std::string>{ann});
    std::vector<client::SeederState> states = fake.take(ann);
    CHECK(states.size() == 1);
    CHECK(states[0].service == client::SeederService::ePending);
    CHECK(states[0].quota == kQuota);

    engine.onIncoming(seedOf(ann, first));
    states = fake.take(ann);
    CHECK(states.size() == 1);
    CHECK(fileIn(states[0], first.infoHash)->phase == client::SeedPhase::eRefused);
    engine.tick();
    CHECK(fake.hosts.empty());

    engine.setService(ann, client::SeederService::eActive);
    CHECK(fake.take(ann).empty());
    engine.onIncoming(from(ann, client::kTypeSeederAck));
    states = fake.take(ann);
    CHECK(states.size() == 1);
    CHECK(states[0].service == client::SeederService::eActive);

    const client::IncomingMessage firstSeed = seedOf(ann, first);
    engine.onIncoming(firstSeed);
    CHECK(fake.hosts.empty());
    CHECK(fake.receipts.back() == std::make_pair(ann, firstSeed.e2eId));
    states = fake.take(ann);
    CHECK(states.size() == 1);
    CHECK(states[0].used == first.charged);
    CHECK(fileIn(states[0], first.infoHash)->phase == client::SeedPhase::eConnecting);
    engine.tick();
    CHECK(fake.hosts.size() == 1);
    CHECK(fake.holds(first.infoHash));
    CHECK(fake.openedKeys.at(0) == client::seedRequestFromJson(nlohmann::json::parse(firstSeed.seedJson)).keys);
    std::printf("TestSeederEngine: a file is seeded from the destination its sender made for it\n");
    FakeHost& host = fake.hostOf(first.infoHash);

    host.state(first.infoHash).connections = 1;
    host.state(first.infoHash).downloaded = kFileBytes / 2;
    host.state(first.infoHash).left = kFileBytes / 2;
    engine.tick();
    CHECK(fake.take(ann).empty());
    engine.onIncoming(from(ann, client::kTypeSeederAck));
    states = fake.take(ann);
    CHECK(states.size() == 1);
    CHECK(fileIn(states[0], first.infoHash)->phase == client::SeedPhase::eFetching);
    CHECK(fileIn(states[0], first.infoHash)->percent == kHalfPercent);

    host.state(first.infoHash).left = 0;
    host.state(first.infoHash).connections = kTwoPeers;
    host.state(first.infoHash).phase = i2p::TorrentPhase::eSeeding;
    engine.tick();
    engine.onIncoming(from(ann, client::kTypeSeederAck));
    states = fake.take(ann);
    CHECK(states.size() == 1);
    CHECK(fileIn(states[0], first.infoHash)->phase == client::SeedPhase::eSeeding);
    CHECK(fileIn(states[0], first.infoHash)->peers == kTwoPeers);

    engine.onIncoming(seedOf(ann, second));
    fake.take(ann);
    engine.onIncoming(seedOf(ann, third));
    states = fake.take(ann);
    CHECK(states.size() == 1);
    CHECK(fileIn(states[0], first.infoHash)->phase == client::SeedPhase::eEvicted);
    CHECK(fileIn(states[0], third.infoHash)->phase == client::SeedPhase::eConnecting);
    CHECK(states[0].used == second.charged + third.charged);
    engine.tick();
    CHECK(!fake.holds(first.infoHash));
    CHECK(fake.holds(second.infoHash) && fake.holds(third.infoHash));
    CHECK(&fake.hostOf(second.infoHash) != &fake.hostOf(third.infoHash));

    engine.setQuota(ann, kFileBytes / 2);
    engine.onIncoming(from(ann, client::kTypeSeederAck));
    states = fake.take(ann);
    CHECK(states.size() == 1);
    CHECK(states[0].used == 0);
    CHECK(fileIn(states[0], second.infoHash)->phase == client::SeedPhase::eEvicted);
    CHECK(fileIn(states[0], third.infoHash)->phase == client::SeedPhase::eEvicted);
    engine.onIncoming(seedOf(ann, first));
    states = fake.take(ann);
    CHECK(fileIn(states[0], first.infoHash)->phase == client::SeedPhase::eTooLarge);
    engine.setQuota(ann, kFileBytes);
    engine.onIncoming(seedOf(ann, first));
    states = fake.take(ann);
    CHECK(fileIn(states[0], first.infoHash)->phase == client::SeedPhase::eTooLarge);
    engine.setQuota(ann, kQuota);
    fake.take(ann);

    CHECK_THROWS(engine.setQuota(ann, std::numeric_limits<std::uint64_t>::max()));
    CHECK_THROWS(engine.setConfig(SeederConfig{false, std::numeric_limits<std::uint64_t>::max()}));
    CHECK(engine.users().at(0).user.quota == kQuota);
    CHECK(engine.config().defaultQuota == kQuota);

    fake.asked.clear();
    engine.onIncoming(seedOf(ann, second));
    fake.take(ann);
    engine.tick();
    CHECK(fake.hostOf(second.infoHash).dials[second.infoHash] == 0);
    CHECK(fake.asked == std::vector<std::string>{second.infoHash});
    now += kSeederRedialMs;
    engine.tick();
    CHECK(fake.hostOf(second.infoHash).dials[second.infoHash] == 1);
    CHECK(fake.asked.size() == 1);

    engine.setService(ann, client::SeederService::eSuspended);
    engine.onIncoming(from(ann, client::kTypeSeederAck));
    states = fake.take(ann);
    CHECK(states.size() == 1);
    CHECK(states[0].service == client::SeederService::eSuspended);
    CHECK(fileIn(states[0], second.infoHash)->phase == client::SeedPhase::ePaused);
    const std::size_t opened = fake.hosts.size();
    engine.tick();
    CHECK(fake.allStopped());
    CHECK(fake.hosts.size() == opened);

    engine.setService(ann, client::SeederService::eActive);
    engine.tick();
    CHECK(fake.hosts.size() == opened + 1);
    CHECK(fake.holds(second.infoHash));

    client::IncomingMessage timer = from(ann, client::kTypeChatTimer);
    timer.timerSeconds = kTimerSeconds;
    engine.onIncoming(timer);
    now += kTimerSeconds * kSecondMs;
    engine.tick();
    CHECK(!fake.holds(second.infoHash));
    CHECK(filesOf(engine, ann) == 0);

    engine.onIncoming(seedOf(ann, third));
    engine.onIncoming(seedOf(ann, first));
    engine.tick();
    engine.onIncoming(stopOf(ann, {}, false));
    CHECK(filesOf(engine, ann) == 2);
    engine.onIncoming(stopOf(ann, third.infoHash, false));
    CHECK(filesOf(engine, ann) == 1);
    engine.tick();
    CHECK(!fake.holds(third.infoHash));
    CHECK(fake.holds(first.infoHash));
    engine.onIncoming(stopOf(ann, {}, true));
    CHECK(filesOf(engine, ann) == 0);
    engine.tick();
    CHECK(!fake.holds(first.infoHash));
    CHECK(fake.allStopped());

    engine.onIncoming(seedOf(ann, first));
    engine.tick();
    CHECK(fake.holds(first.infoHash));
    engine.removeUser(ann);
    CHECK(fake.forgotten == std::vector<std::string>{ann});
    CHECK(engine.users().empty());
    engine.tick();
    CHECK(fake.allStopped());
}

void checkPaths(const fs::path& dir)
{
    const std::int64_t now = 1000;
    Fake fake;
    const std::string bea = Identity::generate().fingerprint();
    const Torrent one = torrentOf(dir, "same.bin", 'x');
    const Torrent other = torrentOf(dir, "same.bin", 'y');
    CHECK(one.infoHash != other.infoHash);

    const fs::path data = dir / ".seeder" / "paths" / bea / "data";
    const fs::path stray = data / "left-behind";
    fs::create_directories(stray);
    std::ofstream(stray / "old.bin") << "old";

    SeederEngine engine(dir / "paths.db", linkFor(fake), [&now]() { return now; });
    engine.setConfig(SeederConfig{true, kQuota});
    engine.onIncoming(seedOf(bea, one));
    engine.onIncoming(seedOf(bea, other));
    engine.tick();
    CHECK(!fs::exists(stray));
    CHECK(fake.hostOf(one.infoHash).dataDirs.at(one.infoHash) == data / one.infoHash);
    CHECK(fake.hostOf(other.infoHash).dataDirs.at(other.infoHash) == data / other.infoHash);
    engine.onIncoming(stopOf(bea, one.infoHash, false));
    engine.tick();
    CHECK(fake.removed() == std::vector<std::string>{one.infoHash});
    CHECK(!fs::exists(data / one.infoHash));
    CHECK(fake.holds(other.infoHash));

    engine.setService(bea, client::SeederService::eSuspended);
    engine.tick();
    std::ofstream(data / other.infoHash / "same.bin") << "kept bytes";
    engine.onIncoming(stopOf(bea, other.infoHash, false));
    engine.tick();
    CHECK(!fs::exists(data / other.infoHash));
}

void checkResume(const fs::path& dir)
{
    const std::int64_t now = 1000;
    const std::string cid = Identity::generate().fingerprint();
    const Torrent file = torrentOf(dir, "coming.bin", 'r');
    const Bytes held{kHeldPieces};
    {
        Fake fake;
        SeederEngine engine(dir / "resume.db", linkFor(fake), [&now]() { return now; });
        engine.setConfig(SeederConfig{true, kQuota});
        engine.onIncoming(seedOf(cid, file));
        engine.tick();
        FakeHost& host = fake.hostOf(file.infoHash);
        CHECK(host.haves.at(file.infoHash).empty());
        host.state(file.infoHash).have = held;
        host.state(file.infoHash).left = kFileBytes / 2;
        engine.tick();
    }
    Fake fake;
    SeederEngine engine(dir / "resume.db", linkFor(fake), [&now]() { return now; });
    engine.tick();
    CHECK(fake.hostOf(file.infoHash).haves.at(file.infoHash) == held);
    std::printf("TestSeederEngine: a fetch goes on after a restart from the pieces its database names\n");
}

void checkFailures(const fs::path& dir)
{
    std::int64_t now = 1000;
    Fake fake;
    const std::string cat = Identity::generate().fingerprint();
    const std::string dan = Identity::generate().fingerprint();
    const Torrent one = torrentOf(dir, "one.bin", 'o');
    const Torrent two = torrentOf(dir, "two.bin", 't');

    SeederEngine engine(dir / "failures.db", linkFor(fake), [&now]() { return now; });
    engine.setConfig(SeederConfig{true, kQuota});
    engine.onIncoming(seedOf(cat, one));
    now += 1;
    engine.onIncoming(seedOf(dan, one));
    fake.take(cat);
    fake.take(dan);
    engine.onIncoming(from(cat, client::kTypeSeederAck));
    engine.onIncoming(from(dan, client::kTypeSeederAck));

    fake.failedOpens = 1;
    engine.tick();
    CHECK(fake.hosts.size() == 1);
    CHECK(fake.holds(one.infoHash));
    engine.tick();
    CHECK(fake.hosts.size() == 2);

    fake.refused.insert(two.infoHash);
    engine.onIncoming(seedOf(dan, two));
    engine.tick();
    CHECK(!fake.holds(two.infoHash));
    CHECK(fake.hosts.back()->stopped);
    fake.refused.clear();
    engine.tick();
    CHECK(fake.holds(two.infoHash));

    fake.take(dan);
    const std::size_t opened = fake.hosts.size();
    const Torrent three = torrentOf(dir, "three.bin", 'k');
    client::IncomingMessage keyless = from(dan, client::kTypeSeed);
    keyless.seedJson = client::seedRequestToJson(client::SeedRequest{three.file, {kPeer}, Bytes{1, 2, 3}}).dump();
    engine.onIncoming(from(dan, client::kTypeSeederAck));
    engine.onIncoming(keyless);
    engine.onIncoming(from(dan, client::kTypeSeederAck));
    const std::vector<client::SeederState> states = fake.take(dan);
    CHECK(!states.empty() && fileIn(states.back(), three.infoHash)->phase == client::SeedPhase::eRefused);
    engine.tick();
    CHECK(fake.hosts.size() == opened);
    std::printf("TestSeederEngine: a file whose keys are not a destination is refused\n");
}

void checkStubbornHost(const fs::path& dir)
{
    const std::int64_t now = 1000;
    Fake fake;
    const std::string joe = Identity::generate().fingerprint();
    const Torrent one = torrentOf(dir, "stubborn.bin", 'u');
    SeederEngine engine(dir / "stubborn.db", linkFor(fake), [&now]() { return now; });
    engine.setConfig(SeederConfig{true, kQuota});
    engine.onIncoming(seedOf(joe, one));
    engine.tick();
    FakeHost& host = fake.hostOf(one.infoHash);
    host.refuseRemove = true;
    const fs::path data = dir / ".seeder" / "stubborn" / joe / "data" / one.infoHash;
    std::ofstream(data / "stubborn.bin") << "kept bytes";

    engine.onIncoming(stopOf(joe, one.infoHash, false));
    engine.tick();
    CHECK(host.stopped);
    CHECK(!fake.holds(one.infoHash));
    CHECK(fs::exists(data));
    engine.tick();
    CHECK(!fs::exists(data));
    std::printf("TestSeederEngine: a host that will not let a file go is stopped and the file goes next tick\n");
}

void checkLostTell(const fs::path& dir)
{
    const std::int64_t now = 1000;
    Fake fake;
    const std::string kim = Identity::generate().fingerprint();
    const Torrent one = torrentOf(dir, "untold.bin", 'v');
    SeederEngine engine(dir / "untold.db", linkFor(fake), [&now]() { return now; });
    engine.setConfig(SeederConfig{true, kQuota});

    fake.failedTells = 1;
    engine.onIncoming(seedOf(kim, one));
    CHECK(fake.told.empty());
    engine.tick();
    const std::vector<client::SeederState> states = fake.take(kim);
    CHECK(states.size() == 1);
    CHECK(fileIn(states[0], one.infoHash).has_value());
    std::printf("TestSeederEngine: a state that could not be sent is sent again\n");
}

void checkUnlockedHost(const fs::path& dir)
{
    const std::int64_t now = 1000;
    Fake fake;
    const std::string fay = Identity::generate().fingerprint();
    const Torrent one = torrentOf(dir, "slow.bin", 's');
    SeederEngine engine(dir / "slow.db", linkFor(fake), [&now]() { return now; });
    engine.setConfig(SeederConfig{true, kQuota});
    engine.onIncoming(seedOf(fay, one));

    fake.gate.close();
    std::thread pump([&engine]() { engine.tick(); });
    fake.gate.awaitWaiter();
    CHECK(engine.users().size() == 1);
    engine.onIncoming(from(fay, client::kTypeSeederAck));
    engine.setQuota(fay, kQuota);
    fake.gate.open();
    pump.join();
}

void checkLimits(const fs::path& dir)
{
    std::int64_t now = 1000;
    Fake fake;
    const std::string gus = Identity::generate().fingerprint();
    const Torrent a = torrentOf(dir, "a.bin", '1');
    const Torrent b = torrentOf(dir, "b.bin", '2');
    const Torrent c = torrentOf(dir, "c.bin", '3');
    const Torrent d = torrentOf(dir, "d.bin", '4');
    const Torrent e = torrentOf(dir, "e.bin", '5');
    const Torrent f = torrentOf(dir, "f.bin", '6');
    const auto later = [&now]() { now += kSecondMs; };

    SeederEngine engine(dir / "limits.db", linkFor(fake), [&now]() { return now; });
    engine.setConfig(SeederConfig{true, kRoomyQuota, kThreeFiles});
    CHECK(engine.config().defaultFileLimit == kThreeFiles);
    engine.onIncoming(seedOf(gus, a));
    CHECK(viewOf(engine, gus).user.fileLimit == kThreeFiles);
    later();
    engine.onIncoming(seedOf(gus, b));
    later();
    engine.onIncoming(seedOf(gus, c));
    engine.tick();
    CHECK(fake.holds(a.infoHash) && fake.holds(b.infoHash) && fake.holds(c.infoHash));

    later();
    fake.hostOf(a.infoHash).state(a.infoHash).uploaded = kFileBytes;
    engine.tick();
    later();
    engine.onIncoming(seedOf(gus, d));
    engine.tick();
    CHECK(filesOf(engine, gus) == kThreeFiles);
    CHECK(!fake.holds(b.infoHash));
    CHECK(fake.holds(a.infoHash) && fake.holds(c.infoHash) && fake.holds(d.infoHash));

    later();
    engine.onIncoming(seedOf(gus, c));
    later();
    engine.onIncoming(seedOf(gus, e));
    engine.tick();
    CHECK(filesOf(engine, gus) == kThreeFiles);
    CHECK(!fake.holds(a.infoHash));
    CHECK(fake.holds(c.infoHash) && fake.holds(d.infoHash) && fake.holds(e.infoHash));

    engine.setFileLimit(gus, kManyFiles);
    engine.setQuota(gus, viewOf(engine, gus).used);
    later();
    fake.hostOf(c.infoHash).state(c.infoHash).uploaded = kFileBytes;
    engine.tick();
    later();
    engine.onIncoming(seedOf(gus, f));
    engine.tick();
    CHECK(filesOf(engine, gus) == kThreeFiles);
    CHECK(!fake.holds(d.infoHash));
    CHECK(fake.holds(c.infoHash) && fake.holds(e.infoHash) && fake.holds(f.infoHash));

    later();
    engine.onIncoming(seedOf(gus, e));
    engine.setFileLimit(gus, 1);
    engine.tick();
    CHECK(filesOf(engine, gus) == 1);
    CHECK(fake.holds(e.infoHash));
    CHECK(!fake.holds(c.infoHash) && !fake.holds(f.infoHash));

    CHECK_THROWS(engine.setFileLimit(gus, kMaxSeederFileLimit + 1));
    CHECK_THROWS(engine.setConfig(SeederConfig{true, kRoomyQuota, kMaxSeederFileLimit + 1}));
    CHECK(viewOf(engine, gus).user.fileLimit == 1);
    CHECK(engine.config().defaultFileLimit == kThreeFiles);

    fake.take(gus);
    engine.setFileLimit(gus, 0);
    CHECK(filesOf(engine, gus) == 0);
    engine.onIncoming(from(gus, client::kTypeSeederAck));
    std::vector<client::SeederState> states = fake.take(gus);
    CHECK(states.size() == 1);
    CHECK(fileIn(states[0], e.infoHash)->phase == client::SeedPhase::eEvicted);
    engine.onIncoming(seedOf(gus, a));
    states = fake.take(gus);
    CHECK(states.size() == 1);
    CHECK(fileIn(states[0], a.infoHash)->phase == client::SeedPhase::eTooLarge);
    CHECK(filesOf(engine, gus) == 0);
}

void checkHolds(const fs::path& dir)
{
    std::int64_t now = 1000;
    Fake fake;
    const std::string hal = Identity::generate().fingerprint();
    const Torrent pinned = torrentOf(dir, "pinned.bin", 'p');
    const Torrent plain = torrentOf(dir, "plain.bin", 'q');
    const Torrent newer = torrentOf(dir, "newer.bin", 'r');
    const Torrent story = torrentOf(dir, "story.bin", 's');
    const Torrent late = torrentOf(dir, "late.bin", 't');
    const auto later = [&now]() { now += kSecondMs; };

    SeederEngine engine(dir / "holds.db", linkFor(fake), [&now]() { return now; });
    engine.setConfig(SeederConfig{true, kRoomyQuota, kTwoFiles});
    const std::int64_t pinnedUntil = now + kHoldMs;
    engine.onIncoming(heldSeedOf(hal, pinned, pinnedUntil));
    later();
    engine.onIncoming(seedOf(hal, plain));
    later();
    engine.onIncoming(seedOf(hal, newer));
    engine.tick();
    CHECK(filesOf(engine, hal) == kTwoFiles);
    CHECK(fake.holds(pinned.infoHash) && fake.holds(newer.infoHash));
    CHECK(!fake.holds(plain.infoHash));

    later();
    const std::int64_t storyCap = now + kMaxSeedHoldMs;
    engine.onIncoming(heldSeedOf(hal, story, now + kLongHoldMs));
    engine.tick();
    CHECK(fake.holds(pinned.infoHash) && fake.holds(story.infoHash));
    CHECK(!fake.holds(newer.infoHash));

    fake.take(hal);
    later();
    engine.onIncoming(seedOf(hal, late));
    std::vector<client::SeederState> states = fake.take(hal);
    CHECK(states.size() == 1);
    CHECK(fileIn(states[0], late.infoHash)->phase == client::SeedPhase::eNoRoom);
    CHECK(!fileIn(states[0], pinned.infoHash).has_value());
    CHECK(filesOf(engine, hal) == kTwoFiles);

    engine.setFileLimit(hal, 1);
    engine.setQuota(hal, kFileBytes);
    CHECK(filesOf(engine, hal) == kTwoFiles);
    engine.setQuota(hal, kRoomyQuota);
    engine.setFileLimit(hal, kTwoFiles);

    now = pinnedUntil;
    engine.tick();
    CHECK(!fake.holds(pinned.infoHash));
    CHECK(fake.holds(story.infoHash));
    engine.onIncoming(from(hal, client::kTypeSeederAck));
    states = fake.take(hal);
    CHECK(states.size() == 1);
    CHECK(fileIn(states[0], pinned.infoHash)->phase == client::SeedPhase::eEvicted);

    now = storyCap - 1;
    engine.tick();
    CHECK(fake.holds(story.infoHash));
    now = storyCap;
    engine.tick();
    CHECK(!fake.holds(story.infoHash));
    CHECK(filesOf(engine, hal) == 0);
}

void checkDiskCap(const fs::path& dir)
{
    std::int64_t now = 1000;
    Fake fake;
    const std::string ann = Identity::generate().fingerprint();
    const std::string bob = Identity::generate().fingerprint();
    const Torrent first = torrentOf(dir, "cap-1.bin", 'u');
    const Torrent second = torrentOf(dir, "cap-2.bin", 'v');
    const Torrent third = torrentOf(dir, "cap-3.bin", 'w');
    const auto later = [&now]() { now += kSecondMs; };

    SeederEngine engine(dir / "cap.db", linkFor(fake), [&now]() { return now; }, first.charged + second.charged);
    engine.setConfig(SeederConfig{true, kRoomyQuota, kManyFiles});
    engine.onIncoming(seedOf(ann, first));
    later();
    engine.onIncoming(seedOf(bob, second));
    CHECK(filesOf(engine, ann) == 1 && filesOf(engine, bob) == 1);

    fake.take(bob);
    later();
    engine.onIncoming(seedOf(bob, third));
    const std::vector<client::SeederState> states = fake.take(bob);
    CHECK(states.size() == 1);
    CHECK(fileIn(states[0], third.infoHash)->phase == client::SeedPhase::eNoRoom);
    CHECK(filesOf(engine, bob) == 1);

    later();
    engine.onIncoming(stopOf(ann, first.infoHash, false));
    CHECK(filesOf(engine, ann) == 0);
    later();
    engine.onIncoming(seedOf(bob, third));
    CHECK(filesOf(engine, bob) == kTwoFiles);
}

void checkHoldStore(const fs::path& dir)
{
    const std::int64_t now = 1000;
    const std::string ivy = Identity::generate().fingerprint();
    const Torrent held = torrentOf(dir, "held.bin", 'h');
    const Torrent loose = torrentOf(dir, "loose.bin", 'l');
    const fs::path file = dir / "hold-store.db";
    const Bytes keys = i2p::Keys::generate().blob();
    {
        SeederStore store(file);
        store.putFile(SeedFile{ivy, held.infoHash, {kPeer}, keys, held.charged, now, now, now + kHoldMs}, held.file);
        store.putFile(
            SeedFile{ivy, loose.infoHash, {kPeer}, keys, loose.charged, now, now + 1, std::nullopt}, loose.file);
    }
    SeederStore store(file);
    std::vector<SeedFile> files = store.files(ivy);
    CHECK(files.size() == kTwoFiles);
    CHECK(files[0].infoHash == held.infoHash && files[0].until == now + kHoldMs && files[0].keys == keys);
    CHECK(files[1].infoHash == loose.infoHash && !files[1].until.has_value());

    store.putFile(SeedFile{ivy, held.infoHash, {kPeer}, keys, held.charged, now, now, std::nullopt}, held.file);
    CHECK(!store.files(ivy)[0].until.has_value());
    store.putFile(SeedFile{ivy, held.infoHash, {kPeer}, keys, held.charged, now, now, now + kHoldMs}, held.file);
    store.removeFile(ivy, held.infoHash);
    store.putFile(SeedFile{ivy, held.infoHash, {kPeer}, keys, held.charged, now, now, std::nullopt}, held.file);
    files = store.files(ivy);
    CHECK(files.size() == kTwoFiles);
    CHECK(!files[0].until.has_value() && !files[1].until.has_value());

    const client::SeedRequest request{held.file, {kPeer}, keys, now + kHoldMs};
    const client::SeedRequest read = client::seedRequestFromJson(client::seedRequestToJson(request));
    CHECK(read.until == request.until && read.peers == request.peers && read.torrentFile == request.torrentFile
        && read.keys == keys);
    const nlohmann::json bare = client::seedRequestToJson(client::SeedRequest{held.file, {kPeer}, keys});
    CHECK(!bare.contains("until"));
    CHECK(!client::seedRequestFromJson(bare).until.has_value());
    CHECK(client::seedPhaseName(client::SeedPhase::eNoRoom) == "no-room");
    CHECK(client::seedPhaseFromName("no-room") == client::SeedPhase::eNoRoom);
}

void checkFreeDisk(const fs::path& dir)
{
    std::int64_t now = 1000;
    Fake fake;
    const std::string ann = Identity::generate().fingerprint();
    const Torrent first = torrentOf(dir, "disk-1.bin", 'x');
    const Torrent second = torrentOf(dir, "disk-2.bin", 'y');
    const Torrent third = torrentOf(dir, "disk-3.bin", 'z');
    std::uint64_t freeBytes = kDiskReserve + first.charged;
    SeederEngine engine(dir / "disk.db", linkFor(fake), [&now]() { return now; }, kMaxSeederDisk,
        [&freeBytes](const fs::path&) { return freeBytes; });
    engine.setConfig(SeederConfig{true, kRoomyQuota, kManyFiles});
    const auto answerTo = [&](const Torrent& torrent) {
        now += kSecondMs;
        fake.take(ann);
        engine.onIncoming(from(ann, client::kTypeSeederAck));
        engine.onIncoming(seedOf(ann, torrent));
        return fileIn(fake.take(ann).back(), torrent.infoHash)->phase;
    };
    CHECK(answerTo(first) == client::SeedPhase::eConnecting);
    CHECK(answerTo(second) == client::SeedPhase::eNoRoom);
    CHECK(filesOf(engine, ann) == 1);

    freeBytes += second.charged;
    CHECK(answerTo(second) == client::SeedPhase::eConnecting);

    const fs::path data = dir / ".seeder" / "disk" / ann / "data" / first.infoHash;
    fs::create_directories(data);
    std::ofstream(data / "disk-1.bin") << std::string(first.charged, 'x');
    CHECK(answerTo(third) == client::SeedPhase::eConnecting);

    freeBytes = 0;
    engine.setFileLimit(ann, kThreeFiles);
    const Torrent fourth = torrentOf(dir, "disk-4.bin", 'w');
    CHECK(answerTo(fourth) == client::SeedPhase::eNoRoom);
    CHECK(filesOf(engine, ann) == kThreeFiles);
}

void checkLostData(const fs::path& dir)
{
    const std::int64_t now = 1000;
    const std::string cid = Identity::generate().fingerprint();
    const Torrent file = torrentOf(dir, "lost.bin", 'q');
    {
        Fake fake;
        SeederEngine engine(dir / "lost.db", linkFor(fake), [&now]() { return now; });
        engine.setConfig(SeederConfig{true, kQuota});
        engine.onIncoming(seedOf(cid, file));
        engine.tick();
        fake.hostOf(file.infoHash).state(file.infoHash).have = Bytes{kHeldPieces};
        engine.tick();
    }
    fs::remove_all(seederRoot(dir / "lost.db"));
    Fake fake;
    SeederEngine engine(dir / "lost.db", linkFor(fake), [&now]() { return now; });
    engine.tick();
    CHECK(fake.hostOf(file.infoHash).haves.at(file.infoHash).empty());
}

void checkStorageFailure(const fs::path& dir)
{
    const fs::path file = dir / "denied.db";
    Fake fake;
    SeederLink link = linkFor(fake);
    std::promise<std::string> failure;
    link.storageFailed = [&failure](const std::string& reason) { failure.set_value(reason); };
    std::int64_t now = 1000;
    SeederEngine engine(file, std::move(link), [&now]() { return now; });
    engine.setConfig(SeederConfig{true, kQuota});
    const std::string ann = Identity::generate().fingerprint();
    client::IncomingMessage timer = from(ann, client::kTypeChatTimer);
    timer.timerSeconds = kTimerSeconds;
    engine.onIncoming(timer);
    engine.onIncoming(seedOf(ann, torrentOf(dir, "denied.bin", 'd')));
    openDatabase(file, "trigger")
        .run("CREATE TRIGGER deny BEFORE DELETE ON seeder_files BEGIN SELECT RAISE(ABORT, 'the disk is full'); END");
    now += kTimerSeconds * kMillisPerSecond;
    engine.start();
    std::future<std::string> told = failure.get_future();
    CHECK(told.wait_for(kFailurePatience) == std::future_status::ready);
    engine.stop();
}

}  // namespace

int main()
try {
    const testutil::ScratchDir scratch("seeder");
    const fs::path& dir = scratch.path();
    checkLifecycle(dir);
    checkPaths(dir);
    checkResume(dir);
    checkFailures(dir);
    checkStubbornHost(dir);
    checkLostTell(dir);
    checkUnlockedHost(dir);
    checkLimits(dir);
    checkHolds(dir);
    checkDiskCap(dir);
    checkHoldStore(dir);
    checkFreeDisk(dir);
    checkLostData(dir);
    checkStorageFailure(dir);
    return 0;
} catch (...) {
    return testutil::failed();
}
