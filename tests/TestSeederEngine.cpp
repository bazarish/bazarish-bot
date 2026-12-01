// Bazarish project (c) 2026
#include "SeederEngine.hpp"
#include "TestUtil.hpp"

#include <MessageTypes.hpp>
#include <TorrentBuild.hpp>

#include <bazarish/Crypto.hpp>
#include <bazarish/Descriptor.hpp>

#include <nlohmann/json.hpp>

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace fs = std::filesystem;
using namespace bazarish;
using namespace bazarish::bot;

namespace {

constexpr std::uint64_t kFileBytes = 1000;
constexpr std::uint64_t kQuota = 2500;
constexpr std::int64_t kTimerSeconds = 60;
constexpr std::int64_t kSecondMs = 1000;
constexpr int kHalfPercent = 50;
constexpr int kTwoPeers = 2;
constexpr const char* kPeer = "dlkbeyqjykssca6o7qlbwgq4fr2hry7kw2ursn2sh3lt3acox6gqaaaa.b32.i2p";

class FakeHost final : public i2p::TorrentHost {
public:
    std::string host() const override { return kPeer; }
    bool ready() const override { return true; }
    void add(const i2p::TorrentAdd& torrent) override
    {
        const i2p::TorrentMeta meta = i2p::readTorrentFile(torrent.torrentFile);
        i2p::TorrentState state;
        state.infoHash = meta.infoHash;
        state.length = meta.length;
        state.left = meta.length;
        state.phase = i2p::TorrentPhase::eDownloading;
        states_[i2p::torrentHashText(meta.infoHash)] = state;
    }
    void connect(const i2p::TorrentHash& infoHash, const std::vector<std::string>&) override
    {
        ++dials[i2p::torrentHashText(infoHash)];
    }
    void findPeers(const i2p::TorrentHash&, const i2p::DhtNode&) override {}
    std::optional<i2p::DhtNode> dhtNode() const override { return std::nullopt; }
    void addDhtPeer(const i2p::TorrentHash&, const std::string&) override {}
    std::vector<i2p::TorrentState> states() const override
    {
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
    bool stopped = false;

private:
    std::map<std::string, i2p::TorrentState> states_;
};

struct Fake {
    std::vector<std::pair<std::string, client::SeederState>> told;
    std::vector<std::string> accepted;
    std::vector<std::string> asked;
    std::vector<std::string> forgotten;
    std::vector<std::shared_ptr<FakeHost>> hosts;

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
    link.openHost = [&fake](const Bytes&, const fs::path&) {
        fake.hosts.push_back(std::make_shared<FakeHost>());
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
};

Torrent torrentOf(const fs::path& dir, const std::string& name, const char fill)
{
    const fs::path path = dir / name;
    std::ofstream(path, std::ios::binary) << std::string(kFileBytes, fill);
    const client::BuiltTorrent built = client::buildTorrent(path, {}, name);
    return Torrent{built.content, i2p::torrentHashText(built.infoHash)};
}

client::IncomingMessage seedOf(const std::string& peer, const Torrent& torrent)
{
    client::IncomingMessage message = from(peer, client::kTypeSeed);
    message.seedJson = client::seedRequestToJson(client::SeedRequest{torrent.file, {kPeer}}).dump();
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

}  // namespace

int main()
try {
    const testutil::ScratchDir scratch("seeder");
    const fs::path& dir = scratch.path();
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
    CHECK(fake.hosts.empty());

    engine.setService(ann, client::SeederService::eActive);
    CHECK(fake.take(ann).empty());
    engine.onIncoming(from(ann, client::kTypeSeederAck));
    states = fake.take(ann);
    CHECK(states.size() == 1);
    CHECK(states[0].service == client::SeederService::eActive);
    CHECK(states[0].host.size() > 0);

    engine.onIncoming(seedOf(ann, first));
    CHECK(fake.hosts.size() == 1);
    FakeHost& host = *fake.hosts[0];
    CHECK(host.holds(first.infoHash));
    states = fake.take(ann);
    CHECK(states.size() == 1);
    CHECK(states[0].used == kFileBytes);
    CHECK(fileIn(states[0], first.infoHash)->phase == client::SeedPhase::eConnecting);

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
    CHECK(states[0].used == 2 * kFileBytes);
    CHECK(!host.holds(first.infoHash));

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
    engine.setQuota(ann, kQuota);
    fake.take(ann);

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
    CHECK(host.stopped);
    engine.onIncoming(from(ann, client::kTypeSeederAck));
    states = fake.take(ann);
    CHECK(states.size() == 1);
    CHECK(states[0].service == client::SeederService::eSuspended);
    CHECK(states[0].host.empty());
    CHECK(fileIn(states[0], second.infoHash)->phase == client::SeedPhase::ePaused);
    engine.tick();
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
    CHECK(engine.users().at(0).files == 0);

    engine.onIncoming(seedOf(ann, third));
    engine.onIncoming(from(ann, client::kTypeSeedStop));
    CHECK(engine.users().at(0).files == 0);
    CHECK(!fake.hosts[1]->holds(third.infoHash));

    engine.onIncoming(seedOf(ann, first));
    engine.removeUser(ann);
    CHECK(fake.forgotten == std::vector<std::string>{ann});
    CHECK(engine.users().empty());
    return 0;
} catch (...) {
    return testutil::failed();
}
