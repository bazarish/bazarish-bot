// Bazarish project (c) 2026
#include "HttpFace.hpp"
#include "Runtime.hpp"
#include "Settings.hpp"
#include "HttpTestUtil.hpp"
#include "TestUtil.hpp"

#include <AccountManager.hpp>
#include <LoginSigner.hpp>

#include <bazarish/ManageHello.hpp>
#include <bazarish/AccountKind.hpp>
#include <bazarish/Auth.hpp>
#include <bazarish/Clock.hpp>
#include <bazarish/Crypto.hpp>
#include <bazarish/HttpClient.hpp>
#include <bazarish/JsonRead.hpp>

#include <nlohmann/json.hpp>

#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <string>
#include <tuple>
#include <vector>

namespace fs = std::filesystem;
namespace http = bazarish::http;

namespace {

using testutil::Headers;
using testutil::call;
using testutil::sealedCall;

constexpr int kOk = 200;
constexpr int kBadRequest = 400;
constexpr int kUnauthorized = 401;
constexpr int kForbidden = 403;
constexpr int kNotFound = 404;
constexpr int kConflict = 409;
constexpr int kUnavailable = 503;
constexpr char kMessageId[] = "00112233445566778899aabbccddeeff";

http::ClientResponse login(const int port, const bazarish::Identity& operatorKey, const Headers& extra)
{
    const http::ClientResponse state = call(port, "GET", "/ui/state");
    CHECK(state.status == kOk);
    const std::string challenge
        = bazarish::parseJson(state.body).at("challenge").get<std::string>();
    const nlohmann::json body = {{"challenge", challenge},
        {"blob", bazarish::client::signLoginChallenge(operatorKey, challenge)}};
    return call(port, "POST", "/ui/login", extra, body.dump());
}

Headers signIn(const int port, const bazarish::Identity& operatorKey, const Headers& extra = {})
{
    const http::ClientResponse in = login(port, operatorKey, extra);
    CHECK(in.status == kOk);
    const std::string cookie = in.headers.at("set-cookie");
    return Headers{{"Cookie", cookie.substr(0, cookie.find(';'))}};
}

Headers signedBy(const std::string& host, const bazarish::Identity& key, const std::string& method,
    const std::string& target, const std::string& body = {})
{
    return bazarish::auth::signRequestTo(
        key, host, bazarish::nowSeconds(), method, target, bazarish::Bytes(body.begin(), body.end()));
}

std::string readText(const fs::path& path)
{
    std::ifstream in(path);
    return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

bool says(const http::ClientResponse& response, const int status, const std::string& words)
{
    return response.status == status && response.body.find(words) != std::string::npos;
}

void checkHelpers()
{
    using bazarish::bot::cookieValues;
    using bazarish::bot::kMaxHeldPolls;
    using bazarish::bot::kMaxHeldPollsPerAccount;
    using bazarish::bot::pollRefusal;
    CHECK(cookieValues("a=1; bazarish_bot=x;\tbazarish_bot=y; bazarish_botz=q; bazarish_bot", "bazarish_bot")
        == (std::vector<std::string>{"x", "y"}));
    CHECK(cookieValues("", "bazarish_bot").empty());
    CHECK(!pollRefusal(0, 0));
    CHECK(!pollRefusal(kMaxHeldPollsPerAccount - 1, kMaxHeldPolls - 1));
    CHECK(pollRefusal(kMaxHeldPollsPerAccount, 0));
    CHECK(pollRefusal(0, kMaxHeldPolls));
}

}  // namespace

int main()
try {
    checkHelpers();
    const testutil::ScratchDir scratch("bot-face");
    const fs::path& dir = scratch.path();
    bazarish::bot::Config config;
    config.path = dir / "bot.json";
    {
        std::ofstream out(config.path);
        out << "{}";
    }
    config.stateDir = dir / "state";
    config.listenHost = "127.0.0.1";
    config.consumer = {"Bazarish bot", {"http://127.0.0.1"}, "Operator"};
    const std::string id = bazarish::client::AccountManager(config.stateDir / "accounts")
                               .create("Face", bazarish::AccountKind::eBot)
                               .id;
    const std::string groupId = bazarish::client::AccountManager(config.stateDir / "accounts")
                                    .create("Club", bazarish::AccountKind::eChat)
                                    .id;
    const bazarish::client::AccountInfo seeds
        = bazarish::client::AccountManager(config.stateDir / "accounts").create("Seeds", bazarish::AccountKind::eSeeder);
    const bazarish::Identity operatorKey = bazarish::Identity::generate();
    {
        bazarish::bot::Runtime runtime(config);
        const std::string secret = runtime.settings().issueToken(id, "test").secret;
        bazarish::bot::HttpFace face(runtime, BAZARISH_BOT_SOURCE_DIR "/web");
        const int port = face.start();

        const Headers bearer = {{"Authorization", "Bearer " + secret}};
        CHECK(call(port, "GET", "/v1/messages?peer=x").status == kUnauthorized);
        CHECK(says(call(port, "GET", "/v1/messages?peer=x", bearer), kUnavailable, "not open"));
        CHECK(says(call(port, "POST", "/v1/storage/compact", bearer), kUnavailable, "not open"));
        CHECK(says(call(port, "POST", "/v1/storage/trim", bearer, R"({"keep":1})"), kUnavailable,
            "not open"));
        CHECK(says(call(port, "POST", "/v1/chats/p/trim", bearer, R"({"keep":1})"), kUnavailable,
            "not open"));
        CHECK(says(call(port, "DELETE", std::string("/v1/messages/") + kMessageId, bearer),
            kUnavailable, "not open"));

        CHECK(call(port, "GET", "/v1/profile").status == kUnauthorized);
        for (const auto& [verb, path, body] : std::vector<std::tuple<std::string, std::string,
                 std::string>>{{"GET", "/v1/profile", ""},
                 {"POST", "/v1/profile", R"({"statusText":"busy"})"},
                 {"GET", "/v1/profile/avatar", ""},
                 {"POST", "/v1/profile/avatar", R"({"data":""})"},
                 {"DELETE", "/v1/profile/avatar", ""}}) {
            CHECK(says(call(port, verb, path, bearer, body), kUnavailable, "not open"));
        }

        CHECK(says(call(port, "GET", "/v1/group", bearer), kConflict, "only a group account"));
        CHECK(says(call(port, "POST", "/v1/group/posts", bearer, R"({"text":"hi"})"), kConflict,
            "only a group account"));
        runtime.settings().rememberAccount(
            groupId, "fp-club", bazarish::bot::Settings::AccountKind::eGroup);
        const Headers groupBearer
            = {{"Authorization", "Bearer " + runtime.settings().issueToken(groupId, "g").secret}};
        CHECK(says(call(port, "GET", "/v1/messages?peer=x", groupBearer), kConflict,
            "a group answers"));
        CHECK(says(call(port, "GET", "/v1/events?since=0", groupBearer), kConflict, "a group"));
        for (const auto& [verb, path, body] : std::vector<std::tuple<std::string, std::string,
                 std::string>>{{"GET", "/v1/group", ""},
                 {"POST", "/v1/group", R"({"joinMode":"open"})"},
                 {"GET", "/v1/group/members", ""},
                 {"POST", "/v1/group/members", R"({"fingerprint":"f","action":"admin"})"},
                 {"GET", "/v1/group/requests", ""},
                 {"POST", "/v1/group/requests", R"({"number":1,"allow":true})"},
                 {"GET", "/v1/group/posts", ""},
                 {"POST", "/v1/group/posts", R"({"text":"hi"})"},
                 {"DELETE", "/v1/group/posts/p", ""},
                 {"GET", "/v1/profile", ""},
                 {"POST", "/v1/profile", R"({"statusText":"open"})"},
                 {"POST", "/v1/profile/avatar", R"({"data":""})"}}) {
            CHECK(says(call(port, verb, path, groupBearer, body), kUnavailable, "not open"));
        }
        CHECK(call(port, "POST", "/v1/posts", groupBearer, R"({"text":"hi"})").status
            == kNotFound);

        const std::string base = "/ui/accounts/" + id;
        CHECK(call(port, "GET", base + "/contacts").status == kUnauthorized);
        CHECK(login(port, operatorKey, {}).status == kUnauthorized);
        CHECK(login(port, operatorKey, {{"X-Bazarish-Local", "not the token"}}).status == kUnauthorized);
        const Headers cookie
            = signIn(port, operatorKey, {{"X-Bazarish-Local", readText(config.stateDir / "manage.token")}});
        CHECK(says(call(port, "GET", base + "/messages", cookie), kBadRequest,
            "names whose conversation to read"));
        CHECK(says(call(port, "POST", base + "/messages", cookie, R"({"text":"hi"})"),
            kBadRequest, "a message is a"));
        CHECK(says(call(port, "POST", base + "/messages", cookie,
                       R"({"peer":"p","text":"hi","keyboard":[],"replyTo":"r"})"),
            kBadRequest, "takes no"));
        CHECK(says(call(port, "POST", base + "/messages/" + kMessageId, cookie,
                       R"({"text":"hi"})"),
            kBadRequest, "names whose conversation the message is in"));
        CHECK(says(call(port, "POST", base + "/messages/" + kMessageId, cookie,
                       R"({"peer":"p","text":"hi","keyboard":"ping"})"),
            kBadRequest, "array of rows"));
        CHECK(says(call(port, "POST", base + "/messages", cookie,
                       R"({"peer":"p","text":"hi","keyboard":[["ping"]]})"),
            kBadRequest, "a button is"));
        CHECK(says(call(port, "DELETE", base + "/messages/" + kMessageId, cookie), kBadRequest,
            "names whose conversation the message is in"));
        CHECK(says(call(port, "POST", base + "/reactions", cookie, R"({"peer":"p"})"),
            kBadRequest, "a reaction is"));
        CHECK(call(port, "GET", base + "/messages?peer=p", cookie).status != kUnauthorized);
        const std::string session = cookie.at("Cookie");
        for (const std::string& jar : {"bazarish_bot=tossed; " + session, session + "; bazarish_bot=tossed",
                 "other=1; " + session + "; " + session}) {
            const http::ClientResponse tossed = call(port, "GET", base, Headers{{"Cookie", jar}});
            CHECK(tossed.status == kOk);
            CHECK(tossed.headers.at("cache-control") == "no-store");
        }
        CHECK(call(port, "GET", base, Headers{{"Cookie", "bazarish_bot=tossed"}}).status == kUnauthorized);
        const http::ClientResponse backup = call(port, "GET", "/ui/system/backup", cookie);
        CHECK(backup.status == kOk);
        CHECK(backup.headers.at("cache-control") == "no-store");
        CHECK(nlohmann::json::parse(call(port, "GET", base, cookie).body).at("history") == true);
        runtime.settings().rememberAccount(
            id, "fp-face", bazarish::bot::Settings::AccountKind::eBot);
        const http::ClientResponse status = call(port, "GET", "/v1/status", bearer);
        CHECK(status.status == kOk);
        CHECK(status.headers.at("cache-control") == "no-store");
        CHECK(call(port, "POST", base, cookie, R"({"action":"history","keeps":false})").status
            == kOk);
        CHECK(!runtime.settings().keepsHistory(id));
        CHECK(says(call(port, "POST", base, cookie, R"({"action":"nothing"})"), kBadRequest,
            "history"));

        const std::string aliases = base + "/aliases";
        const nlohmann::json priced
            = nlohmann::json::parse(call(port, "POST", aliases, cookie, R"({"price":"bazar"})").body);
        CHECK(priced.at("usd").get<std::uint64_t>() > 0);
        CHECK(nlohmann::json::parse(call(port, "POST", aliases, cookie, R"({"price":"ba zar"})").body)
                  .at("problem")
            == "chars");
        CHECK(nlohmann::json::parse(call(port, "POST", aliases, cookie, R"({"price":"bazar-"})").body)
                  .at("problem")
            == "word");
        CHECK(nlohmann::json::parse(call(port, "POST", aliases, cookie, R"({"qr":"monero:4abc"})").body)
                  .at("svg")
                  .get<std::string>()
                  .starts_with("<svg"));
        CHECK(says(call(port, "POST", aliases, cookie, R"({"action":"fly"})"), kBadRequest,
            "unknown alias action"));
        CHECK(says(call(port, "POST", aliases, cookie, R"({"action":"buy","subject":"ba zar"})"),
            kBadRequest, "Latin letters"));
        CHECK(says(call(port, "POST", aliases, cookie, R"({"action":"offer","subject":"bazar"})"),
            kBadRequest, "code"));
        CHECK(says(call(port, "POST", aliases, cookie, R"({"action":"tokens.give"})"), kBadRequest,
            "usd"));
        CHECK(says(call(port, "POST", aliases, cookie, R"({"action":"buy","subject":"bazar"})"),
            kBadRequest, "not open"));
        CHECK(says(call(port, "POST", aliases, cookie, R"({"xmr":{"deposit":"d","usd":10}})"),
            kBadRequest, "not been read"));
        CHECK(says(call(port, "POST", aliases, cookie, R"({"nothing":true})"), kBadRequest,
            "starts a wallet action"));
        const nlohmann::json idle = nlohmann::json::parse(call(port, "GET", aliases, cookie).body);
        CHECK(idle.at("busy") == "");
        CHECK(!idle.contains("wallet"));

        const std::string apiAddress = nlohmann::json::parse(
            call(port, "POST", base + "/api-address", cookie).body).at("apiAddress").get<std::string>();
        CHECK(call(port, "DELETE", base, cookie).status == kBadRequest);
        CHECK(nlohmann::json::parse(call(port, "GET", base, cookie).body).at("apiAddress") == apiAddress);

        runtime.settings().rememberAccount(
            seeds.id, seeds.fingerprint, bazarish::bot::Settings::AccountKind::eSeeder);
        const fs::path seeded = bazarish::bot::seederRoot(seeds.file) / "data";
        fs::create_directories(seeded);
        std::ofstream(seeded / "film.bin") << "seeded bytes";
        CHECK(call(port, "DELETE", "/ui/accounts/" + seeds.id, cookie).status == kOk);
        CHECK(!fs::exists(seeded.parent_path()));

        CHECK(call(port, "POST", "/ui/logout", cookie).status == kOk);
        CHECK(call(port, "GET", base + "/messages?peer=p", cookie).status == kUnauthorized);

        const int manage = face.managePort();
        CHECK(call(manage, "GET", "/ui/admins", signedBy(face.manageKeyFingerprint(), operatorKey, "GET", "/ui/admins")).status == kNotFound);
        const http::ClientResponse nodeCard = call(manage, "GET", bazarish::peer::kCardPath);
        CHECK(bazarish::peer::cardFingerprint(bazarish::Bytes(nodeCard.body.begin(), nodeCard.body.end()))
            == face.manageKeyFingerprint());
        const bazarish::Identity secondKey = bazarish::Identity::generate();
        CHECK(sealedCall(manage, "GET", "/").status == kNotFound);
        const http::ClientResponse hello = sealedCall(manage, "GET", bazarish::kManageHelloPath);
        CHECK(hello.status == kOk);
        CHECK(bazarish::parseJson(hello.body).at("kind") == bazarish::kManageKindBot);
        CHECK(sealedCall(manage, "POST", "/ui/login").status == kNotFound);
        CHECK(sealedCall(manage, "GET", "/ui/admins", cookie).status == kUnauthorized);
        CHECK(sealedCall(manage, "GET", "/ui/admins", signedBy(secondKey.fingerprint(), operatorKey, "GET", "/ui/admins"))
                  .status
            == kUnauthorized);
        CHECK(sealedCall(manage, "GET", "/ui/admins", signedBy(face.manageKeyFingerprint(), operatorKey, "GET", "/ui/admins")).status == kOk);
        CHECK(sealedCall(manage, "GET", "/ui/admins", signedBy(face.manageKeyFingerprint(), secondKey, "GET", "/ui/admins")).status == kUnauthorized);
        const Headers replayed = signedBy(face.manageKeyFingerprint(), operatorKey, "GET", "/ui/system");
        CHECK(sealedCall(manage, "GET", "/ui/system", replayed).status == kOk);
        CHECK(sealedCall(manage, "GET", "/ui/system", replayed).status == kUnauthorized);
        CHECK(sealedCall(manage, "GET", base, signedBy(face.manageKeyFingerprint(), operatorKey, "GET", base)).status == kOk);

        CHECK(call(port, "POST", "/ui/admins/invites").status == kUnauthorized);
        CHECK(call(port, "POST", "/ui/admins/invites", {{"X-Bazarish-Local", "wrong"}}).status == kUnauthorized);
        const std::string token = readText(config.stateDir / "manage.token");
        const http::ClientResponse invited = call(port, "POST", "/ui/admins/invites", {{"X-Bazarish-Local", token}});
        CHECK(invited.headers.at("cache-control") == "no-store");
        CHECK(call(port, "POST", "/ui/admins/invites", {{"X-Bazarish-Local", token + "0"}}).status
            == kUnauthorized);
        CHECK(call(port, "POST", "/ui/admins/invites", {{"X-Bazarish-Local", token.substr(1)}}).status
            == kUnauthorized);
        const nlohmann::json invite = bazarish::parseJson(invited.body);
        const std::string link = invite.at("link").get<std::string>();
        CHECK(link.starts_with("https://bazari.sh/#bots?v=1&dest=" + face.manageAddress() + "&key="
            + face.manageKeyFingerprint() + "&invite="));
        CHECK(invite.at("qr").get<std::string>().starts_with("<svg"));
        const std::string inviteSecret = link.substr(link.find("&invite=") + std::string("&invite=").size());
        const std::string join = nlohmann::json{{"invite", inviteSecret}}.dump();
        CHECK(sealedCall(manage, "POST", "/ui/admins/join", {}, join).status == kForbidden);
        CHECK(sealedCall(manage, "POST", "/ui/admins/join", signedBy(face.manageKeyFingerprint(), secondKey, "POST", "/ui/admins/join", join), join)
                  .status
            == kOk);
        CHECK(sealedCall(manage, "POST", "/ui/admins/join", signedBy(face.manageKeyFingerprint(), secondKey, "POST", "/ui/admins/join", join), join)
                  .status
            == kForbidden);
        const nlohmann::json listed = bazarish::parseJson(
            sealedCall(manage, "GET", "/ui/admins", signedBy(face.manageKeyFingerprint(), secondKey, "GET", "/ui/admins")).body);
        CHECK(listed.at("admins").size() == 2);
        CHECK(listed.at("you") == secondKey.fingerprint());

        const std::string self = "/ui/admins/" + secondKey.fingerprint();
        CHECK(sealedCall(manage, "DELETE", self, signedBy(face.manageKeyFingerprint(), secondKey, "DELETE", self)).status == kBadRequest);
        const std::string first = "/ui/admins/" + operatorKey.fingerprint();
        CHECK(sealedCall(manage, "DELETE", first, signedBy(face.manageKeyFingerprint(), secondKey, "DELETE", first)).status == kOk);
        CHECK(sealedCall(manage, "GET", "/ui/admins", signedBy(face.manageKeyFingerprint(), operatorKey, "GET", "/ui/admins")).status == kUnauthorized);
        CHECK(call(port, "GET", "/ui/admins", cookie).status == kUnauthorized);

        face.stop();
        runtime.stop();
    }
    return 0;
} catch (...) {
    return testutil::failed();
}
