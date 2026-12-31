// Bazarish project (c) 2026
#include "CatalogHost.hpp"
#include "DroppingSam.hpp"
#include "TestUtil.hpp"

#include <bazarish/Clock.hpp>
#include <bazarish/Crypto.hpp>
#include <bazarish/HttpClient.hpp>
#include <bazarish/HttpResponses.hpp>
#include <bazarish/HttpServer.hpp>
#include <bazarish/RegistryAnchors.hpp>

#include <nlohmann/json.hpp>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <stop_token>
#include <string>
#include <thread>
#include <vector>


namespace fs = std::filesystem;
using namespace bazarish;
using namespace bazarish::bot;

namespace {

constexpr char kLocalHost[] = "127.0.0.1";
constexpr std::uint64_t kNow = 1'900'000'000;
constexpr std::size_t kB32Label = 52;
constexpr std::size_t kPowBytes = 32;
constexpr std::uint64_t kWeight = 7;
constexpr std::chrono::milliseconds kSettle{500};
constexpr std::chrono::seconds kPromptStop{5};

class Node {
public:
    Node(const char label, Bytes answer)
        : key_(std::make_shared<const peer::NodeKey>(peer::makeNodeKey()))
        , inner_(http::Server::Options{})
        , face_(http::Server::Options{})
        , host(std::string(kB32Label, label) + ".b32.i2p")
        , address(peer::formatAddress(peer::Address{host, key_->identity.fingerprint()}))
    {
        inner_.post(catalog::kPublishPath, [answer = std::move(answer)](const http::Request&) {
            http::Response response;
            response.body.assign(answer.begin(), answer.end());
            return response;
        });
        peer::serve(face_, [key = key_] { return key; }, inner_);
        port = face_.start();
    }
    ~Node() { face_.stop(); }

private:
    const std::shared_ptr<const peer::NodeKey> key_;
    http::Server inner_;
    http::Server face_;

public:
    const std::string host;
    const std::string address;
    int port = 0;
};

peer::RawAsk askLoopback(const std::map<std::string, int>& ports)
{
    return [ports](const std::string& host, const std::string& method, const std::string& path,
               const Bytes& body) -> std::optional<Bytes> {
        const http::ClientResponse response = http::request(kLocalHost, ports.at(host),
            http::ClientRequest{method, path, {}, std::string(body.begin(), body.end()), "application/octet-stream"},
            http::ClientOptions{});
        if (response.status != http::kStatusOk) {
            return std::nullopt;
        }
        return Bytes(response.body.begin(), response.body.end());
    };
}

catalog::PublishAnswer refusedWith(const std::uint64_t weight, const std::size_t zeroBytes)
{
    catalog::PublishAnswer answer;
    answer.refused = "full";
    Bytes pow(kPowBytes, 1);
    std::fill_n(pow.begin(), zeroBytes, 0);
    answer.floor = catalog::Floor{weight, pow};
    return answer;
}

void checkUnreadableAnswer(const fs::path& dir)
{
    catalog::PublishAnswer taken;
    taken.taken = true;
    const Node first('a', catalog::encodePublishAnswer(taken));
    const Node garbled('b', Bytes{0xff, 0x00});
    const Node third('c', catalog::encodePublishAnswer(taken));
    catalog::CatalogStore store(dir / "publish.db", registry::builtInRoot());
    std::vector<std::string> targets;
    std::map<std::string, int> ports;
    for (const Node* const node : {&first, &garbled, &third}) {
        store.notePeer(catalog::Peer{node->address}, kNow);
        targets.push_back(node->address);
        ports[node->host] = node->port;
    }
    const peer::RawAsk raw = askLoopback(ports);
    for (std::size_t round = 0; round < catalog::kNodeFailures; ++round) {
        const std::vector<catalog::PublishAnswer> answers = publishAt(store, targets, Bytes{1}, kNow, raw);
        CHECK(answers.size() == 2 && answers[0].taken && answers[1].taken);
    }
    const std::vector<catalog::Peer> left = store.peers(catalog::kKnownNodes, kNow);
    CHECK(left.size() == 2);
    CHECK(std::none_of(left.begin(), left.end(),
        [&garbled](const catalog::Peer& peer) { return peer.address == garbled.address; }));
}

void checkWorkAsked()
{
    catalog::PublishAnswer taken;
    taken.taken = true;
    CHECK(!zeroBytesToGetIn({}, kWeight).has_value());
    CHECK(!zeroBytesToGetIn({taken, refusedWith(kWeight, kPowBytes)}, kWeight).has_value());
    CHECK(!zeroBytesToGetIn({refusedWith(kWeight + 1, 3)}, kWeight).has_value());
    CHECK(zeroBytesToGetIn({refusedWith(kWeight, kPowBytes), refusedWith(kWeight, 3)}, kWeight) == 4);
    CHECK(zeroBytesToGetIn({refusedWith(kWeight, kPowBytes)}, kWeight) > kMaxMinedZeroBytes);
}

i2p::RouterConfig droppingRouter(const fs::path& dir, const testutil::DroppingSam& sam)
{
    i2p::RouterConfig config;
    config.dataDir = dir / "router";
    config.backend = i2p::Backend::eSam;
    config.samHost = testutil::DroppingSam::kHost;
    config.samControlPort = sam.port;
    return config;
}

void checkRelist(const fs::path& dir)
{
    const testutil::DroppingSam sam;
    i2p::Router router(droppingRouter(dir, sam));
    router.start();
    const auto later = static_cast<std::uint64_t>(nowSeconds()) + catalog::kDaySeconds;
    const auto leaving = [later](const bool sent) {
        return nlohmann::json{{"seq", 2}, {"issuedAt", 0}, {"nonce", 1}, {"republishAt", 0}, {"retryAt", later},
            {"content", ""}, {"removed", false}, {"farewell", "01"}, {"farewellSent", sent}};
    };
    fs::create_directories(dir / "catalog");
    std::ofstream(dir / "catalog" / "published.json")
        << nlohmann::json{{"sent", leaving(true)}, {"unsent", leaving(false)}}.dump();
    Settings settings(dir / "settings.json");
    CatalogHost host(router, dir, settings, []() { return std::vector<std::shared_ptr<Account>>(); });
    host.relist("unsent");
    CHECK(host.published("unsent")->farewell.empty());
    host.relist("sent");
    CHECK(host.published("sent")->farewell == Bytes{1});
    host.stop();
    router.stop();
}

void checkPromptStop(const fs::path& dir)
{
    const testutil::DroppingSam sam;
    i2p::Router router(droppingRouter(dir, sam));
    router.start();

    fs::create_directories(dir / "catalog");
    {
        catalog::CatalogStore store(dir / "catalog" / "catalog.db", registry::builtInRoot());
        store.notePeer(catalog::Peer{std::string(kB32Label, 'a') + ".b32.i2p#" + Identity::generate().fingerprint()},
            static_cast<std::uint64_t>(nowSeconds()));
    }
    std::ofstream(dir / "catalog" / "published.json")
        << nlohmann::json{{"fp", {{"seq", 1}, {"issuedAt", 0}, {"nonce", 1}, {"republishAt", 0}, {"retryAt", 0},
                                     {"content", ""}, {"removed", false}, {"farewell", "01"}}}}
               .dump();
    Settings settings(dir / "settings.json");
    CatalogHost host(router, dir, settings, []() { return std::vector<std::shared_ptr<Account>>(); });
    std::this_thread::sleep_for(kSettle);
    const auto asked = std::chrono::steady_clock::now();
    host.stop();
    CHECK(std::chrono::steady_clock::now() - asked < kPromptStop);
    CHECK(host.published("fp")->retryAt == 0);
    CHECK(host.published("fp")->farewellSent);
    router.stop();
}

}  // namespace

int main()
try {
    const testutil::ScratchDir scratch("catalog-host");
    checkWorkAsked();
    checkUnreadableAnswer(scratch.path());
    checkRelist(scratch.path() / "relist");
    checkPromptStop(scratch.path());
    std::printf("TestCatalogHost ok\n");
    return 0;
} catch (...) {
    return testutil::failed();
}
