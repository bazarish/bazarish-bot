// Bazarish project (c) 2026
#include "SeederEngine.hpp"
#include "TestUtil.hpp"

#include <MessageTypes.hpp>
#include <TorrentBuild.hpp>

#include <bazarish/Crypto.hpp>
#include <bazarish/Descriptor.hpp>

#include <nlohmann/json.hpp>

#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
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
    explicit FakeHost(Gate& gate)
        : gate_(gate)
    {
    }

    std::string host() const override { return kPeer; }
    bool ready() const override { return true; }
    void add(const i2p::TorrentAdd& torrent) override
    {
        const i2p::TorrentMeta meta = i2p::readTorrentFile(torrent.torrentFile);
        const std::string infoHash = i2p::torrentHashText(meta.infoHash);
        if (refused.contains(infoHash)) {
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
    void findPeers(const i2p::TorrentHash&, const i2p::DhtNode&) override {}
    std::optional<i2p::DhtNode> dhtNode() const override { return std::nullopt; }
    Bytes dhtState() const override { return {}; }
    void addDhtPeer(const i2p::TorrentHash&, const std::string&) override {}
    void pingDhtNode(const i2p::DhtNode&) override {}
    void announceAndFind(const i2p::TorrentHash&, std::function<void(std::vector<std::string>)>) override {}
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
    std::set<std::string> refused;
    bool stopped = false;

private:
    Gate& gate_;
    std::map<std::string, i2p::TorrentState> states_;
};

struct Fake {
    std::vector<std::pair<std::string, client::SeederState>> told;
    std::vector<std::string> accepted;
    std::vector<std::string> asked;
    std::vector<std::string> forgotten;
    std::vector<std::shared_ptr<FakeHost>> hosts;
    int failedOpens = 0;
    Gate gate;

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
    link.tell = [&fake](const std::string& peer, const client::SeederState& state) {
        fake.told.emplace_back(peer, state);
    };
    link.askToSeed = [&fake](const std::string&, const std::string& infoHash) { fake.asked.push_back(infoHash); };
    link.openHost = [&fake](const Bytes&) {
        if (fake.failedOpens > 0) {
            --fake.failedOpens;
            throw std::runtime_error("no router yet");
        }
        fake.hosts.push_back(std::make_shared<FakeHost>(fake.gate));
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
    message.seedJson = client::seedRequestToJson(client::SeedRequest{torrent.file, {kPeer}}).dump();
    return message;
}

client::IncomingMessage heldSeedOf(const std::string& peer, const Torrent& torrent, const std::int64_t until)
{
    client::IncomingMessage message = from(peer, client::kTypeSeed);
    message.seedJson = client::seedRequestToJson(client::SeedRequest{torrent.file, {kPeer}, until}).dump();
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
    CHECK(states[0].host.empty());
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
    CHECK(states[0].host.size() > 0);

    engine.onIncoming(seedOf(ann, first));
    CHECK(fake.hosts.empty());
    states = fake.take(ann);
    CHECK(states.size() == 1);
    CHECK(states[0].used == first.charged);
    CHECK(fileIn(states[0], first.infoHash)->phase == client::SeedPhase::eConnecting);
    engine.tick();
    CHECK(fake.hosts.size() == 1);
    FakeHost& host = *fake.hosts[0];
    CHECK(host.holds(first.infoHash));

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
    CHECK(!host.holds(first.infoHash));
    CHECK(host.holds(second.infoHash) && host.holds(third.infoHash));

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
    CHECK(host.dials[second.infoHash] == 0);
    CHECK(fake.asked == std::vector<std::string>{second.infoHash});
    now += kSeederRedialMs;
    engine.tick();
    CHECK(host.dials[second.infoHash] == 1);
    CHECK(fake.asked.size() == 1);

    engine.setService(ann, client::SeederService::eSuspended);
    engine.onIncoming(from(ann, client::kTypeSeederAck));
    states = fake.take(ann);
    CHECK(states.size() == 1);
    CHECK(states[0].service == client::SeederService::eSuspended);
    CHECK(states[0].host.empty());
    CHECK(fileIn(states[0], second.infoHash)->phase == client::SeedPhase::ePaused);
    engine.tick();
    CHECK(host.stopped);
    CHECK(fake.hosts.size() == 1);

    engine.setService(ann, client::SeederService::eActive);
    engine.tick();
    CHECK(fake.hosts.size() == 2);
    CHECK(fake.hosts[1]->holds(second.infoHash));

    client::IncomingMessage timer = from(ann, client::kTypeChatTimer);
    timer.timerSeconds = kTimerSeconds;
    engine.onIncoming(timer);
    now += kTimerSeconds * kSecondMs;
    engine.tick();
    CHECK(!fake.hosts[1]->holds(second.infoHash));
    CHECK(filesOf(engine, ann) == 0);

    engine.onIncoming(seedOf(ann, third));
    engine.onIncoming(seedOf(ann, first));
    engine.tick();
    engine.onIncoming(stopOf(ann, {}, false));
    CHECK(filesOf(engine, ann) == 2);
    engine.onIncoming(stopOf(ann, third.infoHash, false));
    CHECK(filesOf(engine, ann) == 1);
    engine.tick();
    CHECK(!fake.hosts[1]->holds(third.infoHash));
    CHECK(fake.hosts[1]->holds(first.infoHash));
    engine.onIncoming(stopOf(ann, {}, true));
    CHECK(filesOf(engine, ann) == 0);
    engine.tick();
    CHECK(!fake.hosts[1]->holds(first.infoHash));

    engine.onIncoming(seedOf(ann, first));
    engine.removeUser(ann);
    CHECK(fake.forgotten == std::vector<std::string>{ann});
    CHECK(engine.users().empty());
    engine.tick();
    CHECK(fake.hosts[1]->stopped);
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
    FakeHost& host = *fake.hosts.at(0);
    CHECK(host.dataDirs.at(one.infoHash) == data / one.infoHash);
    CHECK(host.dataDirs.at(other.infoHash) == data / other.infoHash);
    engine.onIncoming(stopOf(bea, one.infoHash, false));
    engine.tick();
    CHECK(host.removed == std::vector<std::string>{one.infoHash});
    CHECK(host.holds(other.infoHash));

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
        FakeHost& host = *fake.hosts.at(0);
        CHECK(host.haves.at(file.infoHash).empty());
        host.state(file.infoHash).have = held;
        host.state(file.infoHash).left = kFileBytes / 2;
        engine.tick();
    }
    Fake fake;
    SeederEngine engine(dir / "resume.db", linkFor(fake), [&now]() { return now; });
    engine.tick();
    CHECK(fake.hosts.at(0)->haves.at(file.infoHash) == held);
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
    CHECK(fake.hosts[0]->holds(one.infoHash));
    engine.tick();
    CHECK(fake.hosts.size() == 2);

    FakeHost& danHost = *fake.hosts[0];
    danHost.refused.insert(two.infoHash);
    engine.onIncoming(seedOf(dan, two));
    engine.tick();
    CHECK(!danHost.holds(two.infoHash));
    danHost.refused.clear();
    engine.tick();
    CHECK(danHost.holds(two.infoHash));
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
    FakeHost& host = *fake.hosts.at(0);
    CHECK(host.holds(a.infoHash) && host.holds(b.infoHash) && host.holds(c.infoHash));

    later();
    host.state(a.infoHash).uploaded = kFileBytes;
    engine.tick();
    later();
    engine.onIncoming(seedOf(gus, d));
    engine.tick();
    CHECK(filesOf(engine, gus) == kThreeFiles);
    CHECK(!host.holds(b.infoHash));
    CHECK(host.holds(a.infoHash) && host.holds(c.infoHash) && host.holds(d.infoHash));

    later();
    engine.onIncoming(seedOf(gus, c));
    later();
    engine.onIncoming(seedOf(gus, e));
    engine.tick();
    CHECK(filesOf(engine, gus) == kThreeFiles);
    CHECK(!host.holds(a.infoHash));
    CHECK(host.holds(c.infoHash) && host.holds(d.infoHash) && host.holds(e.infoHash));

    engine.setFileLimit(gus, kManyFiles);
    engine.setQuota(gus, viewOf(engine, gus).used);
    later();
    host.state(c.infoHash).uploaded = kFileBytes;
    engine.tick();
    later();
    engine.onIncoming(seedOf(gus, f));
    engine.tick();
    CHECK(filesOf(engine, gus) == kThreeFiles);
    CHECK(!host.holds(d.infoHash));
    CHECK(host.holds(c.infoHash) && host.holds(e.infoHash) && host.holds(f.infoHash));

    later();
    engine.onIncoming(seedOf(gus, e));
    engine.setFileLimit(gus, 1);
    engine.tick();
    CHECK(filesOf(engine, gus) == 1);
    CHECK(host.holds(e.infoHash));
    CHECK(!host.holds(c.infoHash) && !host.holds(f.infoHash));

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
    FakeHost& host = *fake.hosts.at(0);
    CHECK(filesOf(engine, hal) == kTwoFiles);
    CHECK(host.holds(pinned.infoHash) && host.holds(newer.infoHash));
    CHECK(!host.holds(plain.infoHash));

    later();
    const std::int64_t storyCap = now + kMaxSeedHoldMs;
    engine.onIncoming(heldSeedOf(hal, story, now + kLongHoldMs));
    engine.tick();
    CHECK(host.holds(pinned.infoHash) && host.holds(story.infoHash));
    CHECK(!host.holds(newer.infoHash));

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
    CHECK(!host.holds(pinned.infoHash));
    CHECK(host.holds(story.infoHash));
    engine.onIncoming(from(hal, client::kTypeSeederAck));
    states = fake.take(hal);
    CHECK(states.size() == 1);
    CHECK(fileIn(states[0], pinned.infoHash)->phase == client::SeedPhase::eEvicted);

    now = storyCap - 1;
    engine.tick();
    CHECK(host.holds(story.infoHash));
    now = storyCap;
    engine.tick();
    CHECK(!host.holds(story.infoHash));
    CHECK(filesOf(engine, hal) == 0);
}

void checkHoldStore(const fs::path& dir)
{
    const std::int64_t now = 1000;
    const std::string ivy = Identity::generate().fingerprint();
    const Torrent held = torrentOf(dir, "held.bin", 'h');
    const Torrent loose = torrentOf(dir, "loose.bin", 'l');
    const fs::path file = dir / "hold-store.db";
    {
        SeederStore store(file);
        store.putFile(SeedFile{ivy, held.infoHash, {kPeer}, held.charged, now, now, now + kHoldMs}, held.file);
        store.putFile(SeedFile{ivy, loose.infoHash, {kPeer}, loose.charged, now, now + 1, std::nullopt}, loose.file);
    }
    SeederStore store(file);
    std::vector<SeedFile> files = store.files(ivy);
    CHECK(files.size() == kTwoFiles);
    CHECK(files[0].infoHash == held.infoHash && files[0].until == now + kHoldMs);
    CHECK(files[1].infoHash == loose.infoHash && !files[1].until.has_value());

    store.putFile(SeedFile{ivy, held.infoHash, {kPeer}, held.charged, now, now, std::nullopt}, held.file);
    CHECK(!store.files(ivy)[0].until.has_value());
    store.putFile(SeedFile{ivy, held.infoHash, {kPeer}, held.charged, now, now, now + kHoldMs}, held.file);
    store.removeFile(ivy, held.infoHash);
    store.putFile(SeedFile{ivy, held.infoHash, {kPeer}, held.charged, now, now, std::nullopt}, held.file);
    files = store.files(ivy);
    CHECK(files.size() == kTwoFiles);
    CHECK(!files[0].until.has_value() && !files[1].until.has_value());

    const client::SeedRequest request{held.file, {kPeer}, now + kHoldMs};
    const client::SeedRequest read = client::seedRequestFromJson(client::seedRequestToJson(request));
    CHECK(read.until == request.until && read.peers == request.peers && read.torrentFile == request.torrentFile);
    const nlohmann::json bare = client::seedRequestToJson(client::SeedRequest{held.file, {kPeer}});
    CHECK(!bare.contains("until"));
    CHECK(!client::seedRequestFromJson(bare).until.has_value());
    CHECK(client::seedPhaseName(client::SeedPhase::eNoRoom) == "no-room");
    CHECK(client::seedPhaseFromName("no-room") == client::SeedPhase::eNoRoom);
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
    checkUnlockedHost(dir);
    checkLimits(dir);
    checkHolds(dir);
    checkHoldStore(dir);
    return 0;
} catch (...) {
    return testutil::failed();
}
