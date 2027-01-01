// Bazarish project (c) 2026
#include "Account.hpp"
#include "Database.hpp"
#include "DroppingSam.hpp"
#include "ServerSide.hpp"
#include "Settings.hpp"
#include "TestUtil.hpp"

#include <AccountManager.hpp>
#include <I2pRouter.hpp>
#include <Session.hpp>

#include <bazarish/FederationFrame.hpp>
#include <bazarish/Log.hpp>
#include <bazarish/ServerDescriptor.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <memory>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace fs = std::filesystem;
using namespace bazarish;
using namespace bazarish::bot;

namespace {

constexpr std::chrono::seconds kWatched{4};
constexpr int kMostPassesWatched = 2;

struct Host {
    explicit Host(const fs::path& state)
        : manager(state / "accounts")
        , settings(state / "settings.json")
        , server(state, i2p::Privacy::eMiddle, std::nullopt)
    {
        server.start();
    }

    std::shared_ptr<Account> add(const std::string& name, const Settings::AccountKind kind)
    {
        const client::AccountInfo info = manager.create(name, storedAccountKind(kind));
        CHECK(settings.claimFingerprint(info.id, info.fingerprint, kind).empty());
        const auto account = std::make_shared<Account>(
            info.id, info.file, settings, [this]() -> ServerSide& { return server; });
        account->open();
        account->awaitRunning({});
        return account;
    }

    client::AccountManager manager;
    Settings settings;
    ServerSide server;
};

std::vector<std::string> textsWith(const Account& account, const std::string& peer)
{
    std::vector<std::string> texts;
    for (const Line& line : account.conversation(peer, 0, 0)) {
        texts.push_back(line.text);
    }
    return texts;
}

bool holds(const std::vector<std::string>& texts, const std::string& text)
{
    return std::find(texts.begin(), texts.end(), text) != texts.end();
}

class Writer {
public:
    explicit Writer(Host& host)
        : server_(host.server)
        , info_(host.manager.create("Writer", AccountKind::eUser))
        , session_(client::Session::open(info_.file))
    {
        server_.admit(info_.fingerprint);
        const std::string address = server_.serveDestinationFor(info_.fingerprint, session_->addressKeys());
        client::ServerEndpoint endpoint;
        endpoint.serverFingerprint = server_.fingerprint();
        endpoint.facades.push_back(client::Facade{server_.host(), server_.port()});
        session_->connectServer(endpoint);
        session_->await(session_->registerSelfHosted(address));
        client::Session::LocalRoutes routes;
        routes.serves = [this](const std::string& dest) { return server_.servesLocally(dest); };
        routes.open = [this, address](const std::string& dest) { return server_.deliverLocally(dest, address); };
        session_->setLocalRoutes(std::move(routes));
    }

    void meet(const Account& other)
    {
        client::Session::ContactFetchContext context = session_->contactFetchContext();
        context.transport = [this](const std::string& dest, const std::string& op, const Bytes& sealed) {
            const std::shared_ptr<client::DeliveryStream> stream = server_.deliverLocally(dest, {});
            const FederationFetchResult reply = federationSendFetch(*stream, op, sealed);
            client::FetchOutcome outcome;
            outcome.ok = reply.ok;
            outcome.sealed = reply.sealed;
            outcome.errorCode = reply.errorCode;
            return outcome;
        };
        const client::Session::ContactCardResolved card = client::Session::resolveContactCard(
            context, {false, other.inviteUri(), "hello", {}}, [](client::Session::CardStep) {});
        CHECK(card.ok);
        (void)session_->commitContactAdd(card, {});
        CHECK(testutil::waitFor([this, &other]() {
            (void)session_->sync();
            return session_->canWriteTo(other.fingerprint());
        }));
    }

    void write(const std::string& peer, const std::string& text)
    {
        session_->sendMessage(peer, text, client::newMessageId(), {});
    }

    std::string show(const std::string& peer, const Bytes& picture)
    {
        const std::string id = client::newMessageId();
        session_->sendPicture(peer, picture, "me.jpg", "image/jpeg", id, {});
        return id;
    }

    const std::string& fingerprint() const { return info_.fingerprint; }

private:
    ServerSide& server_;
    const client::AccountInfo info_;
    const std::unique_ptr<client::Session> session_;
};

void checkFullDisk(Host& host, Writer& ann)
{
    const std::shared_ptr<Account> bea = host.add("Bea", Settings::AccountKind::eBot);
    const std::shared_ptr<Account> cid = host.add("Cid", Settings::AccountKind::eBot);
    ann.meet(*bea);
    ann.meet(*cid);

    const Database other = openDatabase(bea->file(), "test");
    other.run("CREATE TRIGGER deny BEFORE INSERT ON events BEGIN SELECT RAISE(ABORT, 'the disk is full'); END");
    ann.write(bea->fingerprint(), "while the disk is full");
    CHECK(testutil::waitFor([&bea]() { return bea->status().starts_with("failed: "); }));
    CHECK(bea->status().find("takes no writes") != std::string::npos);
    CHECK(!bea->running());

    ann.write(cid->fingerprint(), "to the account beside it");
    CHECK(testutil::waitFor([&]() { return holds(textsWith(*cid, ann.fingerprint()), "to the account beside it"); }));

    other.run("DROP TRIGGER deny");
    bea->open();
    bea->awaitRunning({});
    CHECK(testutil::waitFor([&]() { return holds(textsWith(*bea, ann.fingerprint()), "while the disk is full"); }));

    bea->close();
    cid->close();
}

void checkGroupKeepsOneCopy(Host& host, Writer& ann)
{
    const std::shared_ptr<Account> club = host.add("Club", Settings::AccountKind::eGroup);
    ann.meet(*club);
    const std::string id = ann.show(club->fingerprint(), Bytes{1, 2, 3});
    const auto posted = [&club, &id]() {
        const std::vector<Post> posts = club->group()->posts(1);
        return !posts.empty() && posts.front().id == id && !posts.front().media.empty();
    };
    CHECK(testutil::waitFor(posted));
    const Database other = openDatabase(club->file(), "test");
    CHECK(testutil::waitFor([&other, &id]() {
        Statement kept(other, "SELECT COUNT(*) FROM state WHERE name LIKE '%' || ?");
        kept.bind(1, id);
        return kept.step() && kept.number(0) == 0;
    }));
    CHECK(posted());
    club->close();
}

void checkUnacknowledgedLetter(Host& host, Writer& ann, const fs::path& state)
{
    const std::shared_ptr<Account> eve = host.add("Eve", Settings::AccountKind::eBot);
    ann.meet(*eve);
    const std::string reader = eve->fingerprint();
    const fs::path box = state / "server" / "storage" / "users" / reader;
    ann.write(reader, "a letter that is taken");
    CHECK(testutil::waitFor([&]() {
        return holds(textsWith(*eve, ann.fingerprint()), "a letter that is taken") && fs::is_empty(box / "blobs");
    }));
    eve->close();
    ann.write(reader, "a letter the server keeps");
    CHECK(testutil::waitFor([&box]() {
        return std::any_of(fs::directory_iterator(box / "blobs"), fs::directory_iterator(),
            [](const fs::directory_entry& entry) { return entry.path().extension() != ".tmp"; });
    }));

    fs::permissions(box / "blobs", fs::perms::owner_write, fs::perm_options::remove);
    std::atomic<int> failedPasses{0};
    log::setTap([&failedPasses](log::Level, std::string_view, const std::string_view message) {
        failedPasses += message.find("taking mail in failed") != std::string_view::npos ? 1 : 0;
    });
    eve->open();
    eve->awaitRunning({});
    CHECK(testutil::waitFor([&]() { return failedPasses > 0; }));
    CHECK(holds(textsWith(*eve, ann.fingerprint()), "a letter the server keeps"));
    std::this_thread::sleep_for(kWatched);
    CHECK(failedPasses <= kMostPassesWatched);

    fs::permissions(box / "blobs", fs::perms::owner_write, fs::perm_options::add);
    CHECK(testutil::waitFor([&box]() { return fs::is_empty(box / "blobs"); }));
    log::setTap({});
    const std::vector<std::string> texts = textsWith(*eve, ann.fingerprint());
    CHECK(std::count(texts.begin(), texts.end(), "a letter the server keeps") == 1);
    eve->close();
}

}  // namespace

int main()
try {
    const testutil::ScratchDir scratch("bot-account-storage");
    setSelfHostedFacadeOnLoopback(true);
    const testutil::DroppingSam sam;
    client::setSamTransport(testutil::DroppingSam::kHost, sam.port);
    Host host(scratch.path());
    Writer ann(host);
    checkFullDisk(host, ann);
    checkGroupKeepsOneCopy(host, ann);
    checkUnacknowledgedLetter(host, ann, scratch.path());
    host.server.stop();
    std::printf("TestAccountStorage ok\n");
    return 0;
} catch (...) {
    return testutil::failed();
}
