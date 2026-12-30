// Bazarish project (c) 2026
#include "HttpFace.hpp"
#include "Backup.hpp"
#include "FileRules.hpp"
#include "KeyboardRules.hpp"
#include "PictureRules.hpp"
#include "SystemInfo.hpp"
#include <I2pFront.hpp>
#include "HostFiles.hpp"

#include <BuildVersion.hpp>
#include <QrSvg.hpp>
#include <bazarish/Address.hpp>
#include <bazarish/Bytes.hpp>
#include <bazarish/Catalog.hpp>
#include <bazarish/Clock.hpp>
#include <bazarish/HttpClient.hpp>
#include <bazarish/HttpResponses.hpp>
#include <bazarish/JsonRead.hpp>
#include <bazarish/ManageHello.hpp>
#include <bazarish/Log.hpp>
#include <bazarish/Limits.hpp>
#include <bazarish/Links.hpp>
#include <bazarish/ManageLink.hpp>
#include <bazarish/PrivateFile.hpp>
#include <bazarish/RegistryWallet.hpp>
#include <bazarish/Portal.hpp>

#include <nlohmann/json.hpp>
#include <openssl/crypto.h>

#include <algorithm>
#include <filesystem>
#include <vector>
#include <fstream>
#include <functional>
#include <iterator>
#include <memory>
#include <optional>
#include <set>
#include <stdexcept>
#include <string_view>
#include <thread>
#include <utility>

namespace bazarish::bot {

namespace fs = std::filesystem;

namespace {

constexpr std::int64_t kSessionSeconds = 12 * 60 * 60;
constexpr std::size_t kSessionSecretBytes = 32;
constexpr std::size_t kLocalTokenBytes = 32;
constexpr const char* kSessionCookie = "bazarish_bot";
constexpr int kDefaultWaitSeconds = 30;
constexpr char kCookieSeparator = ';';
constexpr char kCookieAssign = '=';
constexpr int kTooManyRequests = 429;
constexpr int kConflict = 409;
constexpr int kAccepted = 202;
constexpr std::uint64_t kCentsPerUsd = 100;
constexpr std::uint64_t kTwoDigitCents = 10;
constexpr int kDefaultPage = 50;
constexpr const char* kAccountPath = "/ui/accounts/{hex}";
constexpr const char* kStoragePath = "/v1/storage";
constexpr const char* kGroupPath = "/v1/group";
constexpr const char* kAvatarName = "avatar";
constexpr const char* kStatusPath = "/v1/status";
constexpr const char* kProfilePath = "/v1/profile";
constexpr const char* kTimerEvent = "timer";
constexpr char kLoopbackV4[] = "127.0.0.1";
constexpr char kLoopbackV6[] = "::1";
constexpr char kLocalhost[] = "localhost";

std::vector<std::string> answeredHosts(const Config& config)
{
    std::vector<std::string> hosts;
    if (config.listenHost == kLoopbackV6) {
        hosts.push_back("[" + config.listenHost + "]");
    } else {
        hosts.push_back(config.listenHost);
    }
    if (config.listenHost == kLoopbackV4 || config.listenHost == kLoopbackV6) {
        hosts.emplace_back(kLocalhost);
    }
    for (const std::string& place : config.consumer.place) {
        hosts.push_back(http::parseUrl(place).host);
    }
    return hosts;
}

std::string sessionSecret()
{
    return toHex(randomBytes(kSessionSecretBytes));
}

std::string backupFileName(const std::string& displayName)
{
    std::string name;
    for (const char c : displayName) {
        const bool plain = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z')
            || (c >= '0' && c <= '9') || c == '.' || c == '_' || c == '-';
        name += plain ? c : '_';
    }
    if (name.empty()) {
        name = "bazarish";
    }
    return name + ".bazarish";
}

http::Response failure(const int status, const std::string& message)
{
    return http::jsonResponse({{"error", message}}, status);
}

http::Response unstored(http::Response response)
{
    response.headers["Cache-Control"] = "no-store";
    return response;
}

http::Response avatarResponse(const Account& account)
{
    const Account::Avatar avatar = account.avatar();
    if (avatar.data.empty()) {
        return failure(404, "the account has no avatar");
    }
    http::Response response;
    response.body.assign(avatar.data.begin(), avatar.data.end());
    response.contentType = avatar.mime;
    response.headers["Cache-Control"] = "no-store";
    return response;
}

http::Response storeAvatar(Account& account, const http::Request& call, const nlohmann::json& answer)
{
    const nlohmann::json body = bazarish::parseJson(call.body);
    const PictureCheck picture = checkPicture(body.value("data", std::string()), kAvatarName);
    if (!picture.accepted) {
        return failure(picture.refusal, picture.problem);
    }
    account.setAvatar(picture.bytes, picture.mime);
    return http::jsonResponse(answer);
}

http::Response tokenRefused(const http::Request& request)
{
    return failure(401, request.hasHeader("authorization")
            ? "this token does not open the API"
            : "the API is opened by a token in the Authorization header");
}

nlohmann::json lineJson(const Line& line)
{
    nlohmann::json item = {
        {"id", line.id},
        {"peer", line.peer},
        {"outgoing", line.outgoing},
        {"type", line.type},
        {"text", line.text},
        {"sentAt", line.sentAt},
        {"edited", line.edited},
    };
    if (!line.status.empty()) {
        item["status"] = line.status;
    }
    if (!line.e2eId.empty()) {
        item["messageId"] = line.e2eId;
    }
    if (!line.replyTo.empty()) {
        item["replyTo"] = line.replyTo;
    }
    if (!line.keyboard.empty()) {
        item["keyboard"] = bazarish::parseJsonOrDiscarded(line.keyboard);
    }
    if (!line.reactions.empty()) {
        nlohmann::json reactions = nlohmann::json::array();
        for (const Reaction& reaction : line.reactions) {
            reactions.push_back({{"reactor", reaction.reactor}, {"emoji", reaction.emoji}});
        }
        item["reactions"] = reactions;
    }
    if (!line.author.empty()) {
        item["author"] = line.author;
    }
    if (line.fromHost) {
        item["fromHost"] = true;
    }
    if (line.file.has_value()) {
        nlohmann::json file = {{"name", line.file->name}, {"size", line.file->size}};
        for (const auto& [key, value] : {std::pair{"mime", std::cref(line.file->mime)},
                 std::pair{"sha256", std::cref(line.file->sha256)},
                 std::pair{"path", std::cref(line.file->path)}}) {
            if (!value.get().empty()) {
                file[key] = value.get();
            }
        }
        item["file"] = file;
    }
    return item;
}

nlohmann::json storageJson(const client::DatabaseFootprint& footprint)
{
    return {{"fileBytes", footprint.fileBytes}, {"freeBytes", footprint.freeBytes}};
}

std::int64_t keepOf(const http::Request& request)
{
    const nlohmann::json body = bazarish::parseJson(request.body);
    if (!body.contains("keep") || !body.at("keep").is_number_integer()) {
        throw std::invalid_argument("\"keep\" is how many of the newest lines stay");
    }
    return body.at("keep").get<std::int64_t>();
}

bool clearsForEveryone(const http::Request& request)
{
    const nlohmann::json body = bazarish::parseJson(request.body);
    if (!body.contains("everyone") || !body.at("everyone").is_boolean()) {
        throw std::invalid_argument("\"everyone\" says whether the chat goes on both sides");
    }
    return body.at("everyone").get<bool>();
}

nlohmann::json transferJson(const Transfer& transfer)
{
    nlohmann::json item = {
        {"peer", transfer.peer},
        {"messageId", transfer.messageId},
        {"direction", transfer.outgoing ? "send" : "receive"},
        {"state", transfer.state},
        {"bytes", transfer.bytes},
        {"total", transfer.total},
    };
    for (const auto& [key, value] : {std::pair{"stage", std::cref(transfer.stage)},
             std::pair{"error", std::cref(transfer.error)},
             std::pair{"path", std::cref(transfer.path)}}) {
        if (!value.get().empty()) {
            item[key] = value.get();
        }
    }
    return item;
}

nlohmann::json eventJson(const Event& event)
{
    nlohmann::json item = {
        {"id", event.id},
        {"kind", event.kind},
        {"peer", event.peer},
    };
    if (!event.messageId.empty()) {
        item["messageId"] = event.messageId;
    }
    if (!event.type.empty()) {
        item["type"] = event.type;
    }
    if (event.kind == kTimerEvent) {
        item["seconds"] = std::stoll(event.text);
    } else if (!event.text.empty()) {
        item["text"] = event.text;
    }
    if (!event.actor.empty()) {
        item["actor"] = event.actor;
    }
    if (event.at != 0) {
        item["sentAt"] = event.at;
    }
    if (!event.author.empty()) {
        item["author"] = event.author;
    }
    if (event.fromHost) {
        item["fromHost"] = true;
    }
    return item;
}

nlohmann::json eventsJson(const std::vector<Event>& events)
{
    nlohmann::json array = nlohmann::json::array();
    for (const Event& event : events) {
        array.push_back(eventJson(event));
    }
    return array;
}

nlohmann::json linesJson(const std::vector<Line>& lines)
{
    nlohmann::json array = nlohmann::json::array();
    for (const Line& line : lines) {
        array.push_back(lineJson(line));
    }
    return array;
}

nlohmann::json peersJson(const std::vector<Account::Peer>& peers)
{
    nlohmann::json array = nlohmann::json::array();
    for (const Account::Peer& peer : peers) {
        array.push_back({{"fingerprint", peer.fingerprint}, {"name", peer.name},
            {"pending", peer.pending}, {"accepting", peer.accepting},
            {"writable", peer.writable}});
    }
    return array;
}


std::uint64_t quotaOf(const nlohmann::json& value)
{
    if (!value.is_number_unsigned() || value.get<std::uint64_t>() > kMaxSeederQuota) {
        throw std::invalid_argument("a quota is a whole number of bytes, at most " + std::to_string(kMaxSeederQuota));
    }
    return value.get<std::uint64_t>();
}

std::uint64_t fileLimitOf(const nlohmann::json& value)
{
    if (!value.is_number_unsigned() || value.get<std::uint64_t>() > kMaxSeederFileLimit) {
        throw std::invalid_argument(
            "a file limit is a whole number of files, at most " + std::to_string(kMaxSeederFileLimit));
    }
    return value.get<std::uint64_t>();
}

nlohmann::json seederConfigJson(const SeederConfig& config)
{
    return {{"autoAccept", config.autoAccept}, {"defaultQuota", config.defaultQuota},
        {"defaultFileLimit", config.defaultFileLimit}};
}

nlohmann::json seederUsersJson(const std::vector<SeederUserView>& users)
{
    nlohmann::json rows = nlohmann::json::array();
    for (const SeederUserView& view : users) {
        rows.push_back({{"fingerprint", view.user.fingerprint},
            {"service", client::seederServiceName(view.user.service)}, {"quota", view.user.quota},
            {"fileLimit", view.user.fileLimit}, {"used", view.used}, {"files", view.files}, {"seeding", view.seeding},
            {"timerSeconds", view.user.timerSeconds}, {"since", view.user.since}});
    }
    return rows;
}

Settings::AccountKind kindParam(const nlohmann::json& body)
{
    const auto kind = accountKindFromName(body.value("kind", std::string("bot")));
    if (!kind) {
        throw std::runtime_error("an account is a \"bot\", a \"group\" or a \"seeder\"");
    }
    return *kind;
}

int intParam(const http::Request& request, const std::string& key, const int fallback)
{
    const std::string text = request.query(key);
    if (text.empty()) {
        return fallback;
    }
    try {
        return std::stoi(text);
    } catch (const std::exception&) {
        throw std::invalid_argument("\"" + key + "\" is not a number");
    }
}

std::int64_t longParam(const http::Request& request, const std::string& key)
{
    const std::string text = request.query(key);
    if (text.empty()) {
        return 0;
    }
    try {
        return std::stoll(text);
    } catch (const std::exception&) {
        throw std::invalid_argument("\"" + key + "\" is not a number");
    }
}

}  // namespace

std::optional<std::string> pollRefusal(const std::size_t heldByAccount, const std::size_t heldByHost)
{
    if (heldByAccount >= kMaxHeldPollsPerAccount) {
        return "this account already holds " + std::to_string(kMaxHeldPollsPerAccount) + " event polls";
    }
    if (heldByHost >= kMaxHeldPolls) {
        return "too many event polls are held";
    }
    return std::nullopt;
}

std::vector<std::string> cookieValues(const std::string& header, const std::string& name)
{
    std::vector<std::string> values;
    std::size_t at = 0;
    while (at < header.size()) {
        std::size_t end = header.find(kCookieSeparator, at);
        if (end == std::string::npos) {
            end = header.size();
        }
        std::string_view pair(header.data() + at, end - at);
        while (!pair.empty() && (pair.front() == ' ' || pair.front() == '\t')) {
            pair.remove_prefix(1);
        }
        const std::size_t assign = pair.find(kCookieAssign);
        if (assign != std::string_view::npos && pair.substr(0, assign) == name) {
            values.emplace_back(pair.substr(assign + 1));
        }
        at = end + 1;
    }
    return values;
}

std::optional<http::Response> HttpFace::answerEvents(const std::shared_ptr<Account>& account,
    const http::Request& request, http::Responder respond)
{
    std::int64_t since = 0;
    int wait = 0;
    try {
        since = longParam(request, "since");
        wait = intParam(request, "wait", kDefaultWaitSeconds);
    } catch (const std::invalid_argument& error) {
        return failure(400, error.what());
    }
    reapPolls(false);
    const std::lock_guard<std::mutex> lock(pollsMutex_);
    const std::size_t heldHere = static_cast<std::size_t>(std::count_if(polls_.begin(), polls_.end(),
        [&account](const Poll& poll) { return poll.account == account->id(); }));
    if (const std::optional<std::string> refusal = pollRefusal(heldHere, polls_.size())) {
        return failure(kTooManyRequests, *refusal);
    }
    const std::shared_ptr<std::atomic<bool>> done = std::make_shared<std::atomic<bool>>(false);
    std::thread poll([account, since, wait, respond = std::move(respond), done]() {
        try {
            const std::vector<Event> events = account->await(since, wait);
            respond(unstored(http::jsonResponse({{"events", eventsJson(events)},
                {"lastEventId", events.empty() ? since : events.back().id}})));
        } catch (const std::exception& error) {
            respond(failure(503, error.what()));
        }
        done->store(true);
    });
    polls_.push_back(Poll{std::move(poll), done, account->id()});
    return std::nullopt;
}

void HttpFace::reapPolls(const bool all)
{
    std::list<Poll> finished;
    {
        const std::lock_guard<std::mutex> lock(pollsMutex_);
        for (auto it = polls_.begin(); it != polls_.end();) {
            if (all || it->done->load()) {
                finished.splice(finished.end(), polls_, it++);
            } else {
                ++it;
            }
        }
    }
    for (Poll& poll : finished) {
        poll.thread.join();
    }
}

namespace {

http::Response addContact(Account& account, const nlohmann::json& body)
{
    const std::string text = body.value("text", std::string());
    if (body.contains("invite")) {
        return http::jsonResponse({{"fingerprint",
            account.addContact(false, body.at("invite").get<std::string>(), text)}});
    }
    if (body.contains("alias")) {
        return http::jsonResponse({{"fingerprint",
            account.addContact(true, body.at("alias").get<std::string>(), text)}});
    }
    if (body.contains("accept")) {
        account.acceptContact(body.at("accept").get<std::string>());
        return http::jsonResponse({{"accepted", body.at("accept")}});
    }
    return failure(400,
        "a contact is added by an \"invite\" or an \"alias\", or accepted by \"accept\"");
}

std::string usdText(const std::uint64_t microUsd)
{
    const std::uint64_t cents = microUsd / (registry::kMicroUsdPerUsd / kCentsPerUsd);
    const std::uint64_t fraction = cents % kCentsPerUsd;
    return std::to_string(cents / kCentsPerUsd) + (fraction < kTwoDigitCents ? ".0" : ".")
        + std::to_string(fraction);
}

nlohmann::json aliasWalletJson(const Account::AliasWallet& wallet)
{
    nlohmann::json deposits = nlohmann::json::array();
    for (const Account::AliasDeposit& deposit : wallet.deposits) {
        nlohmann::json row = {{"id", deposit.id}, {"address", deposit.address}, {"known", deposit.known},
            {"checks", deposit.checks}, {"credited", usdText(deposit.creditedMicroUsd)},
            {"leftoverMicroUsd", deposit.creditedMicroUsd - deposit.redeemedMicroUsd},
            {"takeable", deposit.takeableUsd}, {"feeUsd", deposit.cellFeeDueUsd}};
        if (!deposit.failure.empty()) {
            row["failure"] = deposit.failure;
        }
        if (deposit.microUsdPerXmr != 0) {
            row["rate"] = deposit.microUsdPerXmr;
            row["rateText"] = usdText(deposit.microUsdPerXmr);
            row["quoteUntil"] = deposit.quoteUntil;
        }
        deposits.push_back(std::move(row));
    }
    nlohmann::json gifts = nlohmann::json::array();
    for (const Account::AliasGift& gift : wallet.gifts) {
        gifts.push_back({{"id", gift.id}, {"usd", gift.usd}, {"at", gift.at}, {"until", gift.until}});
    }
    return {{"ready", wallet.ready}, {"storageFeeUsd", registry::kCellFeeUsd}, {"balanceUsd", wallet.balanceUsd}, {"deposits", deposits},
        {"gifts", gifts}, {"maxDeposits", registry::kMaxDeposits}};
}

nlohmann::json aliasesJson(const Account::Aliases& aliases)
{
    nlohmann::json held = nlohmann::json::array();
    for (const Account::Alias& alias : aliases.held) {
        held.push_back({{"alias", alias.alias}, {"word", alias.word}, {"notAfter", alias.notAfter},
            {"renewAfter", alias.renewAfter}, {"resolving", alias.resolving},
            {"live", alias.live}, {"priceUsd", alias.priceUsd}});
    }
    nlohmann::json body = {{"aliases", held}, {"checking", aliases.checking},
        {"renewalShort", aliases.renewalShort}, {"busy", aliases.busy}};
    if (aliases.checked) {
        body["checked"] = {{"ok", aliases.checked->ok}, {"note", aliases.checked->note}};
    }
    if (aliases.wallet) {
        body["wallet"] = aliasWalletJson(*aliases.wallet);
    }
    if (aliases.done) {
        nlohmann::json done = {{"action", aliases.done->action}, {"subject", aliases.done->subject},
            {"ok", aliases.done->ok}};
        if (!aliases.done->error.empty()) {
            done["error"] = aliases.done->error;
        }
        if (!aliases.done->code.empty()) {
            done["code"] = aliases.done->code;
        }
        if (aliases.done->storageUsd != 0) {
            done["storageUsd"] = aliases.done->storageUsd;
        }
        if (aliases.done->usd != 0) {
            done["usd"] = aliases.done->usd;
        }
        body["done"] = std::move(done);
    }
    return body;
}

nlohmann::json aliasPriceJson(const std::string& typed)
{
    const std::optional<AliasProblem> problem = aliasQueryProblem(typed);
    if (!problem.has_value()) {
        return {{"usd", client::Session::aliasPriceUsd(typed)}};
    }
    switch (*problem) {
    case AliasProblem::eNameLength:
        return {{"problem", "length"}, {"min", kAliasMinLength}, {"max", kAliasMaxLength}};
    case AliasProblem::eNameChars:
        return {{"problem", "chars"}};
    case AliasProblem::eWordLength:
    case AliasProblem::eWordChars:
    case AliasProblem::eWordEmpty:
        return {{"problem", "word"}, {"max", kAliasWordMaxLength}};
    }
    throw std::logic_error("unknown alias problem");
}

nlohmann::json consumerJson(const std::string& challenge)
{
    try {
        const service::LoginConsumer consumer = service::readLoginConsumer(challenge);
        return {{"ok", true}, {"name", consumer.name}, {"place", consumer.place},
            {"role", consumer.role}};
    } catch (const std::exception& error) {
        return {{"ok", false}, {"problem", error.what()}};
    }
}

nlohmann::json groupConfigJson(const GroupConfig& config)
{
    return {
        {"kind", groupKindName(config.kind)},
        {"joinMode", joinModeName(config.joinMode)},
        {"historySize", config.historySize},
        {"contactRequests", config.contactRequests},
        {"language", config.language},
        {"timer", config.timer},
    };
}

nlohmann::json linkJson(const Runtime::RouterReport& router)
{
    return {
        {"transport", router.transport == Settings::Transport::eSam ? "sam" : "embedded"},
        {"running", router.running},
        {"online", router.online},
    };
}

nlohmann::json membersJson(const std::vector<Member>& members)
{
    nlohmann::json rows = nlohmann::json::array();
    for (const Member& member : members) {
        rows.push_back({
            {"fingerprint", member.fingerprint},
            {"name", member.name},
            {"state", memberStateName(member.state)},
            {"admin", member.admin},
            {"contactable", member.contactable},
            {"joinedAt", member.joinedAt},
            {"offlineSince", member.offlineSince},
        });
    }
    return rows;
}

std::string nameOf(const std::vector<Member>& members, const std::string& fingerprint)
{
    for (const Member& member : members) {
        if (member.fingerprint == fingerprint) {
            return member.name;
        }
    }
    return {};
}

nlohmann::json accountJson(Account& account, Settings& settings)
{
    nlohmann::json tokens = nlohmann::json::array();
    for (const ApiToken& token : settings.tokens(account.id())) {
        tokens.push_back({{"name", token.name}, {"createdAt", token.createdAt}});
    }
    const bool running = account.running();
    const Account::PendingRouting owed = account.pendingRouting();
    return {
        {"id", account.id()},
        {"kind", accountKindName(account.kind())},
        {"acceptsContacts", settings.acceptsContacts(account.id())},
        {"history", settings.keepsHistory(account.id())},
        {"fingerprint", running ? account.fingerprint() : settings.fingerprintOf(account.id())},
        {"name", account.displayName()},
        {"destination", account.destination()},
        {"invite", running ? account.inviteUri() : std::string()},
        {"running", running},
        {"enabled", settings.enabled(account.id())},
        {"status", account.status()},
        {"statusText", running ? account.statusText() : std::string()},
        {"statusMaxChars", bazarish::kStatusMaxChars},
        {"pendingRouting", owed.contacts},
        {"pendingRegistry", owed.registry},
        {"tokens", tokens},
    };
}

enum class Verb { eGet, ePost, eDelete };

void addRoute(http::Server& server, const Verb verb, const std::string& path, http::Handler handler)
{
    switch (verb) {
    case Verb::eGet: server.get(path, std::move(handler)); return;
    case Verb::ePost: server.post(path, std::move(handler)); return;
    case Verb::eDelete: server.del(path, std::move(handler)); return;
    }
}

constexpr char kApiPrefix[] = "/v1";
constexpr char kManageLabel[] = "management";
constexpr char kApiLabel[] = "account API";
constexpr std::size_t kApiFirstCapture = 0;
constexpr std::size_t kOperatorFirstCapture = 1;

using AccountAction
    = std::function<http::Response(Account&, const http::Request&, std::size_t firstCapture)>;

struct SharedRoute {
    Verb verb;
    std::string tail;
    AccountAction action;
};

std::vector<SharedRoute> sharedRoutes()
{
    return {
        {Verb::eGet, "/contacts",
            [](Account& account, const http::Request&, std::size_t) {
                return http::jsonResponse(peersJson(account.contacts()));
            }},
        {Verb::ePost, "/contacts",
            [](Account& account, const http::Request& call, std::size_t) {
                return addContact(account, bazarish::parseJson(call.body));
            }},
        {Verb::eGet, "/chats",
            [](Account& account, const http::Request&, std::size_t) {
                return http::jsonResponse(linesJson(account.chats()));
            }},
        {Verb::ePost, "/chats/{b32}/clear",
            [](Account& account, const http::Request& call, const std::size_t first) {
                account.clearChat(call.captures.at(first), clearsForEveryone(call));
                return http::jsonResponse({{"cleared", call.captures.at(first)}});
            }},
        {Verb::eGet, "/storage",
            [](Account& account, const http::Request&, std::size_t) {
                return http::jsonResponse(storageJson(account.storage()));
            }},
        {Verb::ePost, "/storage/compact",
            [](Account& account, const http::Request&, std::size_t) {
                return http::jsonResponse(storageJson(account.compact()));
            }},
        {Verb::eGet, "/messages",
            [](Account& account, const http::Request& call, std::size_t) {
                const std::string peer = call.query("peer");
                if (peer.empty()) {
                    return failure(400, "\"peer\" names whose conversation to read");
                }
                return http::jsonResponse(linesJson(account.conversation(
                    peer, longParam(call, "before"), intParam(call, "limit", kDefaultPage))));
            }},
        {Verb::ePost, "/messages",
            [](Account& account, const http::Request& call, std::size_t) {
                const nlohmann::json body = bazarish::parseJson(call.body);
                const std::string peer = body.value("peer", std::string());
                const std::string text = body.value("text", std::string());
                if (peer.empty() || text.empty()) {
                    return failure(400, "a message is a \"peer\" and a \"text\"");
                }
                const std::string replyTo = body.value("replyTo", std::string());
                if (body.contains("keyboard") && !replyTo.empty()) {
                    return failure(400, "a message with a \"keyboard\" takes no \"replyTo\"");
                }
                return http::jsonResponse({{"messageId",
                    body.contains("keyboard")
                        ? account.sendKeyboard(peer, text, keyboardFromJson(body.at("keyboard")))
                        : account.sendText(peer, text, replyTo)}});
            }},
        {Verb::ePost, "/messages/{hex}",
            [](Account& account, const http::Request& call, const std::size_t first) {
                const nlohmann::json body = bazarish::parseJson(call.body);
                const std::string peer = body.value("peer", std::string());
                if (peer.empty()) {
                    return failure(400, "\"peer\" names whose conversation the message is in");
                }
                account.editMessage(peer, call.captures.at(first),
                    body.value("text", std::string()), keyboardOfEdit(body));
                return http::jsonResponse({{"edited", call.captures.at(first)}});
            }},
        {Verb::eDelete, "/messages/{hex}",
            [](Account& account, const http::Request& call, const std::size_t first) {
                const std::string peer = call.query("peer");
                if (peer.empty()) {
                    return failure(400, "\"peer\" names whose conversation the message is in");
                }
                account.deleteMessage(peer, call.captures.at(first));
                return http::jsonResponse({{"deleted", call.captures.at(first)}});
            }},
        {Verb::ePost, "/reactions",
            [](Account& account, const http::Request& call, std::size_t) {
                const nlohmann::json body = bazarish::parseJson(call.body);
                const std::string peer = body.value("peer", std::string());
                const std::string messageId = body.value("messageId", std::string());
                if (peer.empty() || messageId.empty()) {
                    return failure(
                        400, "a reaction is a \"peer\", a \"messageId\" and an \"emoji\"");
                }
                account.react(peer, messageId, body.value("emoji", std::string()));
                return http::jsonResponse({{"ok", true}});
            }},
        {Verb::eGet, "/seeder",
            [](Account& account, const http::Request&, std::size_t) {
                const std::shared_ptr<SeederEngine> seeder = account.seeder();
                return http::jsonResponse(
                    {{"config", seederConfigJson(seeder->config())}, {"users", seederUsersJson(seeder->users())}});
            }},
        {Verb::ePost, "/seeder",
            [](Account& account, const http::Request& call, std::size_t) {
                const nlohmann::json body = bazarish::parseJson(call.body);
                const std::shared_ptr<SeederEngine> seeder = account.seeder();
                SeederConfig config = seeder->config();
                if (body.contains("autoAccept")) {
                    config.autoAccept = body.at("autoAccept").get<bool>();
                }
                if (body.contains("defaultQuota")) {
                    config.defaultQuota = quotaOf(body.at("defaultQuota"));
                }
                if (body.contains("defaultFileLimit")) {
                    config.defaultFileLimit = fileLimitOf(body.at("defaultFileLimit"));
                }
                seeder->setConfig(config);
                return http::jsonResponse(seederConfigJson(seeder->config()));
            }},
        {Verb::ePost, "/seeder/users",
            [](Account& account, const http::Request& call, std::size_t) {
                const nlohmann::json body = bazarish::parseJson(call.body);
                const std::string fingerprint = body.value("fingerprint", std::string());
                const std::shared_ptr<SeederEngine> seeder = account.seeder();
                const bool hasService = body.contains("service");
                const bool hasQuota = body.contains("quota");
                const bool hasFileLimit = body.contains("fileLimit");
                const client::SeederService service = hasService
                    ? client::seederServiceFromName(body.at("service").get<std::string>())
                    : client::SeederService{};
                const std::uint64_t quota = hasQuota ? quotaOf(body.at("quota")) : 0;
                const std::uint64_t fileLimit = hasFileLimit ? fileLimitOf(body.at("fileLimit")) : 0;
                if (hasService) {
                    seeder->setService(fingerprint, service);
                }
                if (hasQuota) {
                    seeder->setQuota(fingerprint, quota);
                }
                if (hasFileLimit) {
                    seeder->setFileLimit(fingerprint, fileLimit);
                }
                return http::jsonResponse(seederUsersJson(seeder->users()));
            }},
        {Verb::eDelete, "/seeder/users/{segment}",
            [](Account& account, const http::Request& call, const std::size_t first) {
                account.seeder()->removeUser(call.captures.at(first));
                return http::jsonResponse({{"removed", call.captures.at(first)}});
            }},
        {Verb::eGet, "/group",
            [](Account& account, const http::Request&, std::size_t) {
                const std::shared_ptr<GroupEngine> group = account.group();
                nlohmann::json states = nlohmann::json::object();
                for (const Member& member : group->members()) {
                    states[memberStateName(member.state)]
                        = states.value(memberStateName(member.state), 0) + 1;
                }
                return http::jsonResponse({{"config", groupConfigJson(group->config())},
                    {"states", states}, {"requests", group->requests().size()}});
            }},
        {Verb::ePost, "/group",
            [](Account& account, const http::Request& call, std::size_t) {
                const nlohmann::json body = bazarish::parseJson(call.body);
                const std::shared_ptr<GroupEngine> group = account.group();
                GroupConfig config = group->config();
                if (body.contains("kind")) {
                    config.kind = groupKindFromName(body.at("kind").get<std::string>());
                }
                if (body.contains("joinMode")) {
                    config.joinMode = joinModeFromName(body.at("joinMode").get<std::string>());
                }
                if (body.contains("historySize")) {
                    config.historySize = body.at("historySize").get<std::int64_t>();
                }
                if (body.contains("contactRequests")) {
                    config.contactRequests = body.at("contactRequests").get<bool>();
                }
                if (body.contains("language")) {
                    config.language = body.at("language").get<std::string>();
                }
                if (body.contains("timer")) {
                    config.timer = body.at("timer").get<std::int64_t>();
                }
                group->setConfig(config);
                return http::jsonResponse(groupConfigJson(group->config()));
            }},
        {Verb::eGet, "/group/members",
            [](Account& account, const http::Request&, std::size_t) {
                return http::jsonResponse(membersJson(account.group()->members()));
            }},
        {Verb::ePost, "/group/members",
            [](Account& account, const http::Request& call, std::size_t) {
                const nlohmann::json body = bazarish::parseJson(call.body);
                const std::string fingerprint = body.value("fingerprint", std::string());
                const std::string action = body.value("action", std::string());
                const std::shared_ptr<GroupEngine> group = account.group();
                if (action == "admin" || action == "unadmin") {
                    group->setAdmin(fingerprint, action == "admin");
                } else if (action == "exclude") {
                    group->exclude(fingerprint);
                } else if (action == "block") {
                    group->block(fingerprint);
                } else if (action == "unblock") {
                    group->unblock(fingerprint);
                } else if (action == "contactable" || action == "uncontactable") {
                    group->setContactable(fingerprint, action == "contactable");
                } else {
                    return failure(400,
                        "the action is admin, unadmin, exclude, block, unblock, contactable or "
                        "uncontactable");
                }
                return http::jsonResponse(membersJson(group->members()));
            }},
        {Verb::eGet, "/group/requests",
            [](Account& account, const http::Request&, std::size_t) {
                const std::shared_ptr<GroupEngine> group = account.group();
                const std::vector<Member> members = group->members();
                nlohmann::json rows = nlohmann::json::array();
                for (const JoinRequest& asked : group->requests()) {
                    rows.push_back({{"number", asked.number}, {"fingerprint", asked.fingerprint},
                        {"name", nameOf(members, asked.fingerprint)}, {"intro", asked.intro},
                        {"at", asked.at}});
                }
                return http::jsonResponse(rows);
            }},
        {Verb::ePost, "/group/requests",
            [](Account& account, const http::Request& call, std::size_t) {
                const nlohmann::json body = bazarish::parseJson(call.body);
                account.group()->decide(
                    body.at("number").get<std::int64_t>(), body.at("allow").get<bool>());
                return http::jsonResponse({{"ok", true}});
            }},
        {Verb::eGet, "/group/posts",
            [](Account& account, const http::Request& call, std::size_t) {
                const std::shared_ptr<GroupEngine> group = account.group();
                const std::vector<Member> members = group->members();
                nlohmann::json rows = nlohmann::json::array();
                for (const Post& post : group->posts(intParam(call, "limit", kDefaultPage))) {
                    rows.push_back({{"id", post.id},
                        {"authorName", nameOf(members, post.author)}, {"type", post.type},
                        {"text", post.text}, {"sentAt", post.sentAt}, {"edited", post.edited},
                        {"deleted", post.deleted}, {"fromHost", post.author.empty()},
                        {"reactions", group->reactionCounts(post.id)}});
                }
                return http::jsonResponse(rows);
            }},
        {Verb::ePost, "/group/posts",
            [](Account& account, const http::Request& call, std::size_t) {
                const nlohmann::json body = bazarish::parseJson(call.body);
                return http::jsonResponse(
                    {{"id", account.postToGroup(body.value("text", std::string()))}});
            }},
        {Verb::eDelete, "/group/posts/{segment}",
            [](Account& account, const http::Request& call, const std::size_t first) {
                account.group()->deletePost(call.captures.at(first));
                return http::jsonResponse({{"ok", true}});
            }},
    };
}

}  // namespace

HttpFace::HttpFace(Runtime& runtime, std::filesystem::path assets)
    : runtime_(runtime)
    , admins_(runtime.config().path, runtime.config().admins, runtime.config().consumer)
    , assets_(std::move(assets))
    , sessions_(sessionSecret(), kSessionSeconds)
{
}

HttpFace::~HttpFace()
{
    stop();
    reapPolls(true);
}

std::shared_ptr<Account> HttpFace::accountForToken(const http::Request& request) const
{
    const std::string header = request.header("authorization");
    static const std::string kBearer = "Bearer ";
    if (header.size() <= kBearer.size() || header.compare(0, kBearer.size(), kBearer) != 0) {
        return nullptr;
    }
    return runtime_.accountForToken(header.substr(kBearer.size()));
}

std::optional<std::string> HttpFace::admitted(const Face face, const http::Request& request)
{
    if (face == Face::eI2p) {
        try {
            return auth::authorizeRequestTo(http::collectAuthHeaders(request), manageKey_->identity.fingerprint(),
                nowSeconds(), request.method, request.target, Bytes(request.body.begin(), request.body.end()),
                admins_.list(), replay_);
        } catch (const std::exception& error) {
            log::debug("a management call over I2P was refused: {}", error.what());
            return std::nullopt;
        }
    }
    for (const std::string& cookie : cookieValues(request.header("Cookie"), kSessionCookie)) {
        try {
            const std::string fingerprint = sessions_.verify(cookie, nowSeconds());
            if (admins_.contains(fingerprint)) {
                return fingerprint;
            }
        } catch (const std::exception& error) {
            log::debug("a session cookie was refused: {}", error.what());
        }
    }
    return std::nullopt;
}

bool HttpFace::localTokenGiven(const http::Request& request) const
{
    const std::string given = request.header(kLocalHeader);
    return !localToken_.empty() && given.size() == localToken_.size()
        && CRYPTO_memcmp(given.data(), localToken_.data(), given.size()) == 0;
}

std::string HttpFace::manageAddress() const
{
    return front_->address();
}

std::string HttpFace::manageKeyFingerprint() const
{
    return manageKey_->identity.fingerprint();
}

int HttpFace::start()
{
    http::Server::Options options;
    options.denyFraming = true;
    options.host = runtime_.config().listenHost;
    options.port = runtime_.config().listenPort;
    options.hosts = answeredHosts(runtime_.config());
    server_ = std::make_unique<http::Server>(options);

    const fs::path stateDir = runtime_.config().stateDir;
    manageKey_ = std::make_shared<const peer::NodeKey>(peer::loadOrMakeNodeKey(stateDir / kManageNodeKeyFile));
    http::Server::Options routes;
    routes.listen = false;
    manageRoutes_ = std::make_unique<http::Server>(routes);
    manageRoutes_->start();
    http::Server::Options inner;
    inner.port = 0;
    manageServer_ = std::make_unique<http::Server>(inner);
    peer::serve(*manageServer_, [key = manageKey_] { return key; }, *manageRoutes_);
    const int innerPort = manageServer_->start();
    managePort_ = innerPort;
    if (innerPort == 0) {
        throw std::runtime_error("cannot open the loopback listener behind the management address");
    }
    front_ = std::make_unique<server::I2pFront>(runtime_.sharedRouter(), server::I2pFront::keysAt(stateDir / kManageKeysFile),
        runtime_.settings().privacy(), kManageLabel, innerPort);
    localToken_ = toHex(randomBytes(kLocalTokenBytes));
    writePrivateFile(stateDir / kLocalTokenFile, localToken_);

    apiRoutes(*server_, std::string());
    operatorRoutes(*server_, Face::eBrowser);
    accountRoutes(*server_, Face::eBrowser);
    operatorRoutes(*manageRoutes_, Face::eI2p);
    accountRoutes(*manageRoutes_, Face::eI2p);
    for (const Runtime::Summary& summary : runtime_.accounts()) {
        const std::string keys = runtime_.settings().apiKeys(summary.id);
        if (!keys.empty()) {
            openApiFront(summary.id, i2p::Keys::fromBlob(fromBase64(keys)));
        }
    }
    const int bound = server_->start();
    if (bound == 0) {
        throw std::runtime_error("cannot answer on " + options.host + ":"
            + std::to_string(options.port));
    }
    return bound;
}

void HttpFace::openApiFront(const std::string& account, const i2p::Keys& keys)
{
    http::Server::Options inner;
    inner.port = 0;
    ApiFront opened;
    opened.server = std::make_unique<http::Server>(inner);
    apiRoutes(*opened.server, account);
    const int innerPort = opened.server->start();
    if (innerPort == 0) {
        throw std::runtime_error("cannot open the loopback listener behind the API address");
    }
    opened.front = std::make_unique<server::I2pFront>(runtime_.sharedRouter(), keys, runtime_.settings().privacy(),
        kApiLabel, innerPort);
    const std::lock_guard<std::mutex> lock(apiFrontsMutex_);
    apiFronts_[account] = std::move(opened);
}

void HttpFace::closeApiFront(const std::string& account)
{
    ApiFront closing;
    {
        const std::lock_guard<std::mutex> lock(apiFrontsMutex_);
        const auto found = apiFronts_.find(account);
        if (found == apiFronts_.end()) {
            return;
        }
        closing = std::move(found->second);
        apiFronts_.erase(found);
    }
    closing.front->stop();
    closing.server->stop();
}

nlohmann::json HttpFace::catalogJson(Account& account)
{
    const std::string id = account.id();
    const Settings::AccountKind kind = runtime_.settings().kind(id);
    if (kind != Settings::AccountKind::eBot && kind != Settings::AccountKind::eGroup) {
        throw std::runtime_error("only a bot or a group is shown in search");
    }
    const std::set<std::string> hidden = runtime_.settings().hiddenAliases(id);
    nlohmann::json aliases = nlohmann::json::array();
    std::set<std::string> shown;
    for (const Account::Alias& alias : account.aliases().held) {
        if (!alias.live) {
            continue;
        }
        const std::string key = catalogAliasKey(alias.alias, alias.word);
        aliases.push_back({{"alias", key}, {"shown", !hidden.contains(key)}});
        if (!hidden.contains(key)) {
            shown.insert(key);
        }
    }
    const std::string name = account.displayName();
    const std::string about = account.statusText();
    nlohmann::json described = {{"listed", runtime_.settings().listed(id)}, {"aliases", aliases},
        {"aliasLimit", catalog::kMaxAliases}, {"name", name}, {"about", about}};
    const std::optional<CatalogHost::Published> listing = runtime_.catalogState(account.fingerprint());
    if (listing.has_value()) {
        const std::set<std::string> published(listing->aliases.begin(), listing->aliases.end());
        const bool sameAliases = shown.size() > catalog::kMaxAliases ? published.size() == catalog::kMaxAliases
                                                                     : published == shown;
        described["card"] = {{"issuedAt", listing->issuedAt}, {"removed", listing->removed},
            {"leaving", !listing->farewell.empty()}, {"takenBy", listing->takenBy}, {"note", listing->note},
            {"expired", listing->issuedAt + catalog::kListingLifetimeSeconds <= static_cast<std::uint64_t>(nowSeconds())},
            {"changed", listing->name != name || listing->about != about || !sameAliases},
            {"powBytes", listing->powBytes}, {"miningBytes", listing->miningBytes},
            {"miningSince", listing->miningSince}, {"nextTryAt", listing->retryAt},
            {"noNodeAnswered", listing->note == kNoNodeAnswered},
            {"refreshAt", listing->issuedAt == 0 ? 0 : listing->issuedAt + catalog::kMinReissueSeconds}};
    }
    return described;
}

std::string HttpFace::apiAddressOf(const std::string& account)
{
    const std::lock_guard<std::mutex> lock(apiFrontsMutex_);
    const auto found = apiFronts_.find(account);
    return found == apiFronts_.end() ? std::string() : found->second.front->address();
}

void HttpFace::stop()
{
    std::vector<std::string> open;
    {
        const std::lock_guard<std::mutex> lock(apiFrontsMutex_);
        for (const auto& [account, front] : apiFronts_) {
            open.push_back(account);
        }
    }
    for (const std::string& account : open) {
        closeApiFront(account);
    }
    if (front_) {
        front_->stop();
        front_.reset();
    }
    if (manageServer_) {
        manageServer_->stop();
        manageServer_.reset();
    }
    if (manageRoutes_) {
        manageRoutes_->stop();
    }
    if (server_) {
        server_->stop();
        server_.reset();
    }
}

void HttpFace::apiRoutes(http::Server& server, const std::string& onlyAccount)
{
    using Handler = std::function<http::Response(Account&, const http::Request&)>;
    const auto holder = [this, onlyAccount](const http::Request& request) {
        std::shared_ptr<Account> account = accountForToken(request);
        if (account != nullptr && !onlyAccount.empty() && account->id() != onlyAccount) {
            return std::shared_ptr<Account>();
        }
        return account;
    };
    const auto guarded = [holder](const http::Request& request, const Handler& handler) {
        const std::shared_ptr<Account> account = holder(request);
        if (account == nullptr) {
            return tokenRefused(request);
        }
        const bool groupPath = request.path.starts_with(kGroupPath);
        if (account->kind() == Settings::AccountKind::eGroup && request.path != kStatusPath
            && !groupPath && !request.path.starts_with(kStoragePath)
            && !request.path.starts_with(kProfilePath)) {
            return failure(
                409, "a group answers /v1/status, /v1/profile, /v1/storage and /v1/group only");
        }
        if (account->kind() != Settings::AccountKind::eGroup && groupPath) {
            return failure(409, "only a group account has /v1/group");
        }
        if (!account->running() && request.path != kStatusPath) {
            return failure(503, "the account is not open: " + account->status());
        }
        try {
            return unstored(handler(*account, request));
        } catch (const client::StorageError& error) {
            account->storageFailed(error.what());
            return failure(503, "the account is not open: " + account->status());
        } catch (const std::exception& error) {
            return failure(400, error.what());
        }
    };

    const auto statusOf = [this](Account& account) {
        const std::string fingerprint = account.fingerprint();
        return http::jsonResponse({
            {"fingerprint",
                fingerprint.empty() ? runtime_.settings().fingerprintOf(account.id()) : fingerprint},
            {"name", account.displayName()},
            {"kind", accountKindName(account.kind())},
            {"enabled", runtime_.settings().enabled(account.id())},
            {"history", runtime_.settings().keepsHistory(account.id())},
            {"status", account.status()},
            {"destination", account.destination()},
            {"lastEventId", account.lastEventId()},
            {"link", linkJson(runtime_.routerReport())},
        });
    };

    server.get(kStatusPath, [guarded, statusOf](const http::Request& request) {
        return guarded(request, [statusOf](Account& account, const http::Request&) {
            return statusOf(account);
        });
    });

    server.post(kStatusPath, [this, guarded, statusOf](const http::Request& request) {
        return guarded(request, [this, statusOf](Account& account, const http::Request& call) {
            const nlohmann::json body = bazarish::parseJson(call.body);
            const bool switching = body.contains("enabled") && body.at("enabled").is_boolean();
            const bool keeping = body.contains("history") && body.at("history").is_boolean();
            if (!switching && !keeping) {
                return failure(400, "\"enabled\" or \"history\" is true or false");
            }
            if (keeping) {
                const bool keeps = body.at("history").get<bool>();
                runtime_.settings().setKeepsHistory(account.id(), keeps);
                account.setKeepsHistory(keeps);
            }
            if (switching) {
                runtime_.setEnabled(account.id(), body.at("enabled").get<bool>());
            }
            return statusOf(account);
        });
    });

    const auto profileOf = [](Account& account) {
        return http::jsonResponse({
            {"name", account.displayName()},
            {"statusText", account.statusText()},
            {"avatar", !account.avatar().data.empty()},
        });
    };

    server.get(kProfilePath, [guarded, profileOf](const http::Request& request) {
        return guarded(request, [profileOf](Account& account, const http::Request&) {
            return profileOf(account);
        });
    });

    server.post(kProfilePath, [guarded, profileOf](const http::Request& request) {
        return guarded(request, [profileOf](Account& account, const http::Request& call) {
            const nlohmann::json body = bazarish::parseJson(call.body);
            if (!body.contains("statusText") || !body.at("statusText").is_string()) {
                return failure(400, "\"statusText\" is a string; an empty one clears it");
            }
            account.setStatusText(body.at("statusText").get<std::string>());
            return profileOf(account);
        });
    });

    server.get(std::string(kProfilePath) + "/avatar", [guarded](const http::Request& request) {
        return guarded(request, [](Account& account, const http::Request&) {
            return avatarResponse(account);
        });
    });

    server.post(std::string(kProfilePath) + "/avatar", [guarded](const http::Request& request) {
        return guarded(request, [](Account& account, const http::Request& call) {
            return storeAvatar(account, call, {{"avatar", true}});
        });
    });

    server.del(std::string(kProfilePath) + "/avatar", [guarded](const http::Request& request) {
        return guarded(request, [](Account& account, const http::Request&) {
            account.setAvatar({}, {});
            return http::jsonResponse({{"avatar", false}});
        });
    });

    server.get("/v1/invite", [guarded](const http::Request& request) {
        return guarded(request, [](Account& account, const http::Request&) {
            return http::jsonResponse({{"invite", account.inviteUri()}});
        });
    });

    server.del("/v1/contacts/{b32}", [guarded](const http::Request& request) {
        return guarded(request, [](Account& account, const http::Request& call) {
            account.removeContact(call.captures.at(0));
            return http::jsonResponse({{"removed", call.captures.at(0)}});
        });
    });

    server.post("/v1/pictures", [guarded](const http::Request& request) {
        return guarded(request, [](Account& account, const http::Request& call) {
            const nlohmann::json body = bazarish::parseJson(call.body);
            const std::string peer = body.value("peer", std::string());
            if (peer.empty()) {
                return failure(400, "a picture is a \"peer\" and the bytes in \"data\"");
            }
            const PictureCheck picture = checkPicture(
                body.value("data", std::string()), body.value("name", std::string()));
            if (!picture.accepted) {
                return failure(picture.refusal, picture.problem);
            }
            return http::jsonResponse({{"messageId",
                account.sendPicture(peer, picture.bytes, picture.name, picture.mime,
                    body.value("replyTo", std::string()))}});
        });
    });

    const std::vector<std::filesystem::path> ownDirs
        = {runtime_.config().stateDir, runtime_.config().path.parent_path()};
    server.post("/v1/files", [guarded, ownDirs](const http::Request& request) {
        return guarded(request, [&ownDirs](Account& account, const http::Request& call) {
            const nlohmann::json body = bazarish::parseJson(call.body);
            const std::string peer = body.value("peer", std::string());
            const std::string path = body.value("path", std::string());
            if (peer.empty() || path.empty()) {
                return failure(400, "a file is a \"peer\" and the \"path\" it is read from");
            }
            const FileCheck source = checkSource(path, ownDirs);
            if (!source.accepted) {
                return failure(source.refusal, source.problem);
            }
            return http::jsonResponse({{"messageId",
                account.sendFile(peer, path, body.value("replyTo", std::string()))}});
        });
    });

    server.post("/v1/downloads", [guarded, ownDirs](const http::Request& request) {
        return guarded(request, [&ownDirs](Account& account, const http::Request& call) {
            const nlohmann::json body = bazarish::parseJson(call.body);
            const std::string peer = body.value("peer", std::string());
            const std::string messageId = body.value("messageId", std::string());
            const std::string path = body.value("path", std::string());
            if (peer.empty() || messageId.empty() || path.empty()) {
                return failure(400,
                    "a download is a \"peer\", the \"messageId\" of their file and the"
                    " \"path\" it is written to");
            }
            FileCheck check = checkTarget(path, ownDirs);
            if (check.accepted) {
                check = account.download(peer, messageId, path);
            }
            if (!check.accepted) {
                return failure(check.refusal, check.problem);
            }
            return http::jsonResponse({{"messageId", messageId}, {"path", path}});
        });
    });

    server.get("/v1/transfers", [guarded](const http::Request& request) {
        return guarded(request, [](Account& account, const http::Request&) {
            nlohmann::json listed = nlohmann::json::array();
            for (const Transfer& transfer : account.transfers()) {
                listed.push_back(transferJson(transfer));
            }
            return http::jsonResponse({{"transfers", listed}});
        });
    });

    server.get("/v1/transfers/{hex}", [guarded](const http::Request& request) {
        return guarded(request, [](Account& account, const http::Request& call) {
            const std::optional<Transfer> transfer
                = account.transfer(call.query("peer"), call.captures.at(0));
            if (!transfer.has_value()) {
                return failure(404, "no transfer of the message " + call.captures.at(0)
                        + " with \"peer\" " + call.query("peer") + " since the account opened");
            }
            return http::jsonResponse(transferJson(*transfer));
        });
    });

    server.del("/v1/transfers/{hex}", [guarded](const http::Request& request) {
        return guarded(request, [](Account& account, const http::Request& call) {
            if (!account.cancelTransfer(call.query("peer"), call.captures.at(0))) {
                return failure(404, "no transfer of the message " + call.captures.at(0)
                        + " with \"peer\" " + call.query("peer") + " is under way");
            }
            return http::jsonResponse({{"cancelled", call.captures.at(0)}});
        });
    });

    server.post("/v1/menu", [guarded](const http::Request& request) {
        return guarded(request, [](Account& account, const http::Request& call) {
            const nlohmann::json body = bazarish::parseJson(call.body);
            const std::string peer = body.value("peer", std::string());
            if (peer.empty() || !body.contains("items") || !body.at("items").is_array()) {
                return failure(400, "a menu is a \"peer\" and its \"items\"");
            }
            std::vector<client::BotMenuItem> items;
            for (const nlohmann::json& item : body.at("items")) {
                items.push_back(
                    {item.at("title").get<std::string>(), item.at("command").get<std::string>()});
            }
            return http::jsonResponse({{"sent", account.setMenu(peer, std::move(items))}});
        });
    });

    server.post("/v1/forward", [guarded](const http::Request& request) {
        return guarded(request, [](Account& account, const http::Request& call) {
            const nlohmann::json body = bazarish::parseJson(call.body);
            const std::string from = body.value("from", std::string());
            const std::string messageId = body.value("messageId", std::string());
            const std::string to = body.value("to", std::string());
            if (from.empty() || messageId.empty() || to.empty()) {
                return failure(400, "a forward is \"from\", \"messageId\" and \"to\"");
            }
            return http::jsonResponse({{"messageId", account.forward(from, messageId, to)}});
        });
    });

    server.get("/v1/chats/{b32}/timer", [guarded](const http::Request& request) {
        return guarded(request, [](Account& account, const http::Request& call) {
            return http::jsonResponse({{"seconds", account.chatTimer(call.captures.at(0))}});
        });
    });

    server.post("/v1/chats/{b32}/timer", [guarded](const http::Request& request) {
        return guarded(request, [](Account& account, const http::Request& call) {
            const nlohmann::json body = bazarish::parseJson(call.body);
            if (!body.contains("seconds") || !body.at("seconds").is_number_integer()) {
                return failure(400, "a timer is \"seconds\", a whole number");
            }
            const std::int64_t seconds = body.at("seconds").get<std::int64_t>();
            account.setChatTimer(call.captures.at(0), seconds);
            return http::jsonResponse({{"seconds", seconds}});
        });
    });

    server.post("/v1/chats/{b32}/trim", [guarded](const http::Request& request) {
        return guarded(request, [](Account& account, const http::Request& call) {
            return http::jsonResponse(
                {{"removed", account.trimChat(call.captures.at(0), keepOf(call))}});
        });
    });

    server.post("/v1/storage/trim", [guarded](const http::Request& request) {
        return guarded(request, [](Account& account, const http::Request& call) {
            return http::jsonResponse({{"removed", account.trimEveryChat(keepOf(call))}});
        });
    });

    for (const SharedRoute& shared : sharedRoutes()) {
        addRoute(server, shared.verb, kApiPrefix + shared.tail,
            [guarded, action = shared.action](const http::Request& request) {
                return guarded(request, [&action](Account& account, const http::Request& call) {
                    return action(account, call, kApiFirstCapture);
                });
            });
    }

    server.post("/v1/receipts", [guarded](const http::Request& request) {
        return guarded(request, [](Account& account, const http::Request& call) {
            const nlohmann::json body = bazarish::parseJson(call.body);
            const std::string peer = body.value("peer", std::string());
            const std::string messageId = body.value("messageId", std::string());
            if (peer.empty() || messageId.empty()) {
                return failure(400, "a receipt is a \"peer\" and a \"messageId\"");
            }
            account.confirmReceipt(peer, messageId);
            return http::jsonResponse({{"ok", true}});
        });
    });

    server.getAsync("/v1/events",
        [this, holder](const http::Request& request, http::Responder respond)
            -> std::optional<http::Response> {
            const std::shared_ptr<Account> account = holder(request);
            if (account == nullptr) {
                return tokenRefused(request);
            }
            if (account->kind() == Settings::AccountKind::eGroup) {
                return failure(
                    409, "a group relays its members itself; the API does not write for it");
            }
            if (!account->running()) {
                return failure(503, "the account is not open: " + account->status());
            }
            return answerEvents(account, request, std::move(respond));
        });
}

void HttpFace::operatorRoutes(http::Server& server, const Face face)
{
    using Handler = std::function<http::Response(const http::Request&)>;
    const auto operatorOnly = [this, face](const http::Request& request, const Handler& handler) {
        if (!admitted(face, request)) {
            return failure(401, "sign in first");
        }
        try {
            return unstored(handler(request));
        } catch (const std::exception& error) {
            return failure(400, error.what());
        }
    };

    server.get(kManageHelloPath, [](const http::Request&) {
        return http::jsonResponse({{"kind", kManageKindBot}, {"version", kBuildVersion}});
    });

    server.get("/ui/state", [this, face](const http::Request& request) {
        const std::optional<std::string> in = admitted(face, request);
        nlohmann::json state = {
            {"claimed", admins_.claimed()},
            {"signedIn", in.has_value()},
        };
        if (face == Face::eBrowser) {
            state["challenge"] = admins_.issueChallenge(nowSeconds());
        }
        if (in) {
            state["version"] = kBuildVersion;
            state["you"] = *in;
        }
        return unstored(http::jsonResponse(state));
    });

    server.get("/ui/admins", [this, face](const http::Request& request) {
        const std::optional<std::string> asker = admitted(face, request);
        if (!asker) {
            return failure(401, "sign in first");
        }
        return unstored(http::jsonResponse({{"admins", admins_.list()}, {"you", *asker}}));
    });

    server.del("/ui/admins/{segment}", [this, face](const http::Request& request) {
        const std::optional<std::string> asker = admitted(face, request);
        if (!asker) {
            return failure(401, "sign in first");
        }
        try {
            admins_.remove(request.captures.at(0), *asker);
            return http::jsonResponse({{"ok", true}});
        } catch (const std::exception& error) {
            return failure(400, error.what());
        }
    });

    server.post("/ui/admins/invites", [this, operatorOnly, face](const http::Request& request) {
        const auto invite = [this](const http::Request&) {
            const Admins::Invite made = admins_.invite(nowSeconds());
            const std::string link = manageLink(kBotHostKind, front_->address(), manageKeyFingerprint(), made.secret);
            return unstored(http::jsonResponse({{"link", link}, {"expiresAt", made.expiresAt}, {"qr", qr::svg(link)}}));
        };
        if (face == Face::eBrowser && localTokenGiven(request)) {
            return invite(request);
        }
        return operatorOnly(request, invite);
    });

    if (face == Face::eI2p) {
        server.post("/ui/admins/join", [this](const http::Request& request) {
            try {
                const std::string fingerprint = auth::verifyRequestTo(http::collectAuthHeaders(request),
                    manageKey_->identity.fingerprint(), nowSeconds(),
                    request.method, request.target, Bytes(request.body.begin(), request.body.end()), replay_);
                const nlohmann::json body = bazarish::parseJson(request.body);
                admins_.join(body.value("invite", std::string()), fingerprint, nowSeconds());
                return http::jsonResponse({{"ok", true}, {"you", fingerprint}});
            } catch (const std::exception& error) {
                log::warn("an admin invite was refused: {}", error.what());
                return failure(403, error.what());
            }
        });
    }

    if (face == Face::eBrowser) {
        server.post("/ui/login", [this](const http::Request& request) {
            try {
                const nlohmann::json body = bazarish::parseJson(request.body);
                const bool local = localTokenGiven(request);
                const std::string fingerprint = admins_.signIn(body.value("challenge", std::string()),
                    body.value("blob", std::string()), local, nowSeconds());
                http::Response response = http::jsonResponse({{"ok", true}});
                response.headers["Set-Cookie"] = std::string(kSessionCookie) + "="
                    + sessions_.issue(fingerprint, nowSeconds()) + "; Path=/; HttpOnly; SameSite=Strict";
                return response;
            } catch (const std::exception& error) {
                log::warn("panel sign-in refused: {}", error.what());
                return failure(401, error.what());
            }
        });

        server.post("/ui/logout", [this](const http::Request& request) {
            for (const std::string& cookie : cookieValues(request.header("Cookie"), kSessionCookie)) {
                sessions_.revoke(cookie, nowSeconds());
            }
            http::Response response = http::jsonResponse({{"ok", true}});
            response.headers["Set-Cookie"] = std::string(kSessionCookie) + "=; Path=/; HttpOnly; Max-Age=0";
            return response;
        });
    }

    server.get("/ui/settings", [this, operatorOnly](const http::Request& request) {
        return operatorOnly(request, [this](const http::Request&) {
            Settings& settings = runtime_.settings();
            return http::jsonResponse({
                {"transport", settings.transport() == Settings::Transport::eSam ? "sam"
                                                                                : "embedded"},
                {"samHost", settings.samHost()},
                {"samPort", settings.samPort()},
                {"privacy", std::string(privacyName(settings.privacy()))},
                {"transit", i2p::confOption(runtime_.i2pDirectory(), kRouterRole, "notransit") != "true"},
                {"listen", runtime_.config().listenHost + ":" + std::to_string(runtime_.config().listenPort)},
            });
        });
    });

    server.post("/ui/settings", [this, operatorOnly](const http::Request& request) {
        return operatorOnly(request, [this](const http::Request& call) {
            const nlohmann::json body = bazarish::parseJson(call.body);
            if (body.contains("transport")) {
                const std::string named = body.at("transport").get<std::string>();
                if (named != "sam" && named != "embedded") {
                    return failure(400, "the transport is \"embedded\" or \"sam\"");
                }
                runtime_.settings().setTransport(
                    named == "sam" ? Settings::Transport::eSam : Settings::Transport::eEmbedded,
                    body.value("samHost", std::string(kDefaultSamHost)),
                    body.value("samPort", kDefaultSamPort));
            }
            if (body.contains("privacy")) {
                const auto parsed = i2p::privacyFromString(body.at("privacy").get<std::string>());
                if (!parsed) {
                    return failure(400, "the tunnel length is minimal, middle or max");
                }
                runtime_.settings().setPrivacy(*parsed);
            }
            if (body.contains("transit")) {
                i2p::setConfOption(runtime_.i2pDirectory(), kRouterRole, "notransit",
                    body.at("transit").get<bool>() ? "false" : "true");
            }
            return http::jsonResponse({{"ok", true}});
        });
    });

    server.get("/ui/link", [this, operatorOnly](const http::Request& request) {
        return operatorOnly(request, [this](const http::Request&) {
            return http::jsonResponse(linkJson(runtime_.routerReport()));
        });
    });

    server.get("/ui/system", [this, operatorOnly](const http::Request& request) {
        return operatorOnly(request, [this](const http::Request&) {
            const Runtime::RouterReport router = runtime_.routerReport();
            const MemoryUse memory = memoryUse();
            const DiskUse disk = diskUse(runtime_.config().stateDir);
            nlohmann::json routerJson = {{"running", router.running}, {"online", router.online},
                {"counted", router.counted},
                {"destinations", router.destinations},
                {"readyDestinations", router.readyDestinations}};
            if (router.counted) {
                routerJson["inboundTunnels"] = router.inboundTunnels;
                routerJson["outboundTunnels"] = router.outboundTunnels;
                routerJson["transitTunnels"] = router.transitTunnels;
                routerJson["knownRouters"] = router.knownRouters;
                routerJson["floodfills"] = router.floodfills;
                routerJson["connections"] = router.connections;
            }
            return http::jsonResponse({
                {"version", kBuildVersion},
                {"uptimeSeconds", runtime_.uptimeSeconds()},
                {"transport", runtime_.settings().transport() == Settings::Transport::eSam
                        ? "sam"
                        : "embedded"},
                {"router", routerJson},
                {"memory", {{"residentBytes", memory.residentBytes},
                               {"peakBytes", memory.peakBytes}, {"totalBytes", memory.totalBytes}}},
                {"disk", {{"stateBytes", disk.stateBytes}, {"freeBytes", disk.freeBytes},
                             {"totalBytes", disk.totalBytes}}},
            });
        });
    });

    server.get("/ui/system/backup", [this, operatorOnly](const http::Request& request) {
        return operatorOnly(request, [this](const http::Request&) {
            const Bytes archive = runtime_.exportEverything();
            http::Response response;
            response.contentType = "application/zip";
            response.headers["Content-Disposition"]
                = "attachment; filename=\"bazarish-bot-backup.zip\"";
            response.body.assign(archive.begin(), archive.end());
            return response;
        });
    });

    server.post("/ui/system/restore", [this, operatorOnly](const http::Request& request) {
        return operatorOnly(request, [this](const http::Request& call) {
            const std::uint64_t offset = std::stoull(call.query("offset"));
            const fs::path upload = runtime_.config().stateDir / kRestoreUpload;
            const std::uint64_t held
                = offset == 0 || !fs::exists(upload) ? 0 : fs::file_size(upload);
            if (offset != held) {
                return failure(409, "the upload holds " + std::to_string(held) + " bytes");
            }
            if (offset + call.body.size() > kMaxBackupBytes) {
                return failure(413, "a backup is at most "
                        + std::to_string(kMaxBackupBytes / kMebibyte) + " MiB");
            }
            std::ofstream out(upload, std::ios::binary
                    | (offset == 0 ? std::ios::trunc : std::ios::app));
            fs::permissions(upload, fs::perms::owner_read | fs::perms::owner_write);
            out.write(call.body.data(), static_cast<std::streamsize>(call.body.size()));
            if (!out) {
                return failure(500, "the upload could not be written");
            }
            return http::jsonResponse({{"held", offset + call.body.size()}});
        });
    });

    server.post("/ui/system/restart", [this, operatorOnly](const http::Request& request) {
        return operatorOnly(request, [this](const http::Request&) {
            log::warn("the operator asked for a restart");
            restartAsked_();
            return http::jsonResponse({{"restarting", true}});
        });
    });

    server.post("/ui/system/restore/commit", [this, operatorOnly](const http::Request& request) {
        return operatorOnly(request, [this](const http::Request&) {
            const fs::path upload = runtime_.config().stateDir / kRestoreUpload;
            std::ifstream in(upload, std::ios::binary);
            if (!in) {
                return failure(409, "nothing has been uploaded");
            }
            checkBackup(Bytes(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()));
            log::warn("a backup was uploaded: restoring it and restarting");
            restoreReady_();
            return http::jsonResponse({{"restarting", true}});
        });
    });

    server.get("/ui/accounts", [this, operatorOnly](const http::Request& request) {
        return operatorOnly(request, [this](const http::Request&) {
            nlohmann::json array = nlohmann::json::array();
            for (const Runtime::Summary& summary : runtime_.accounts()) {
                array.push_back({
                    {"id", summary.id},
                    {"name", summary.name},
                    {"fingerprint", summary.fingerprint},
                    {"kind", accountKindName(summary.kind)},
                    {"running", summary.running},
                    {"enabled", runtime_.settings().enabled(summary.id)},
                    {"status", summary.status},
                });
            }
            return http::jsonResponse(array);
        });
    });

    server.post("/ui/accounts", [this, operatorOnly](const http::Request& request) {
        return operatorOnly(request, [this](const http::Request& call) {
            const nlohmann::json body = bazarish::parseJson(call.body);
            const std::string action = body.value("action", std::string());
            if (action == "create") {
                return http::jsonResponse({{"id",
                    runtime_.createAccount(body.value("name", std::string()), kindParam(body))}});
            }
            if (action == "import") {
                return http::jsonResponse({{"id",
                    runtime_.importAccount(fromBase64(body.value("bundle", std::string())),
                        body.value("bundlePassphrase", std::string()))}});
            }
            return failure(400, "the action is create or import");
        });
    });

    if (face == Face::eI2p) {
        return;
    }
    server.get("/", [this, face](const http::Request& request) {
        http::Response response;
        response.contentType = "text/html; charset=utf-8";
        response.body = assets_.file(admitted(face, request) ? "index.html" : "login.html").body;
        return response;
    });
    server.get("/assets/{asset}", [this, face](const http::Request& request) {
        try {
            const WebAssets::File& file = assets_.file(request.captures.at(0));
            http::Response response;
            response.contentType = file.contentType;
            response.body = file.body;
            return response;
        } catch (const std::exception&) {
            return failure(404, "no such file");
        }
    });
}

void HttpFace::accountRoutes(http::Server& server, const Face face)
{
    using Handler = std::function<http::Response(Account&, const http::Request&)>;
    const auto forAccount = [this, face](const http::Request& request, const Handler& handler) {
        if (!admitted(face, request)) {
            return failure(401, "sign in first");
        }
        try {
            const std::shared_ptr<Account> account = runtime_.account(request.captures.at(0));
            try {
                return unstored(handler(*account, request));
            } catch (const client::StorageError& error) {
                account->storageFailed(error.what());
                return failure(503, "the account is not open: " + account->status());
            }
        } catch (const std::exception& error) {
            return failure(400, error.what());
        }
    };
    const std::string base = kAccountPath;

    server.get(base, [this, forAccount](const http::Request& request) {
        return forAccount(request, [this](Account& account, const http::Request&) {
            nlohmann::json described = accountJson(account, runtime_.settings());
            described["apiAddress"] = apiAddressOf(account.id());
            return http::jsonResponse(described);
        });
    });

    server.post(base + "/api-address", [this, forAccount](const http::Request& request) {
        return forAccount(request, [this](Account& account, const http::Request&) {
            const std::lock_guard<std::mutex> lock(apiAddressMutex_);
            if (!runtime_.settings().apiKeys(account.id()).empty()) {
                return failure(409, "the account already has an API address");
            }
            const i2p::Keys keys = i2p::Keys::generate();
            openApiFront(account.id(), keys);
            try {
                runtime_.settings().setApiKeys(account.id(), toBase64(keys.blob()));
            } catch (...) {
                closeApiFront(account.id());
                throw;
            }
            return http::jsonResponse({{"apiAddress", apiAddressOf(account.id())}});
        });
    });

    server.del(base + "/api-address", [this, forAccount](const http::Request& request) {
        return forAccount(request, [this](Account& account, const http::Request&) {
            const std::lock_guard<std::mutex> lock(apiAddressMutex_);
            if (runtime_.settings().apiKeys(account.id()).empty()) {
                return failure(404, "the account has no API address");
            }
            closeApiFront(account.id());
            runtime_.settings().setApiKeys(account.id(), std::string());
            return http::jsonResponse({{"ok", true}});
        });
    });

    server.get(base + "/avatar", [forAccount](const http::Request& request) {
        return forAccount(request, [](Account& account, const http::Request&) {
            return avatarResponse(account);
        });
    });

    server.post(base + "/avatar", [forAccount](const http::Request& request) {
        return forAccount(request, [](Account& account, const http::Request& call) {
            return storeAvatar(account, call, {{"ok", true}});
        });
    });

    server.del(base + "/avatar", [forAccount](const http::Request& request) {
        return forAccount(request, [](Account& account, const http::Request&) {
            account.setAvatar({}, {});
            return http::jsonResponse({{"ok", true}});
        });
    });

    server.get(base + "/invite.svg", [forAccount](const http::Request& request) {
        return forAccount(request, [](Account& account, const http::Request&) {
            const std::string invite = account.running() ? account.inviteUri() : std::string();
            if (invite.empty()) {
                return failure(409, "the account has no invite while it is closed");
            }
            http::Response response;
            response.body = qr::svg(invite);
            response.contentType = "image/svg+xml";
            return response;
        });
    });

    server.post(base, [this, forAccount](const http::Request& request) {
        return forAccount(request, [this](Account& account, const http::Request& call) {
            const nlohmann::json body = bazarish::parseJson(call.body);
            const std::string action = body.value("action", std::string());
            if (action == "open") {
                if (!runtime_.settings().enabled(account.id())) {
                    return failure(409, "the account is switched off");
                }
                account.open();
                return http::jsonResponse({{"status", account.status()}});
            }
            if (action == "enable" || action == "disable") {
                runtime_.setEnabled(account.id(), action == "enable");
                return http::jsonResponse({{"status", account.status()}});
            }
            if (action == "rename") {
                account.rename(body.value("name", std::string()));
                return http::jsonResponse({{"name", body.value("name", std::string())}});
            }
            if (action == "set-status") {
                account.setStatusText(body.value("status", std::string()));
                return http::jsonResponse({{"statusText", account.statusText()}});
            }
            if (action == "new-address") {
                account.newAddress();
                return http::jsonResponse({{"address", account.destination()}});
            }
            if (action == "retry-routing") {
                account.retryRouting(body.value("peer", std::string()));
                return http::jsonResponse({{"sending", true}});
            }
            if (action == "history") {
                const bool keeps = body.at("keeps").get<bool>();
                runtime_.settings().setKeepsHistory(account.id(), keeps);
                account.setKeepsHistory(keeps);
                return http::jsonResponse({{"history", keeps}});
            }
            if (action == "accept-contacts" && account.kind() == Settings::AccountKind::eBot) {
                const bool accepts = body.at("accepts").get<bool>();
                runtime_.settings().setAcceptsContacts(account.id(), accepts);
                return http::jsonResponse({{"acceptsContacts", accepts}});
            }
            return failure(400,
                "the action is open, rename, new-address, retry-routing, history"
                " or accept-contacts");
        });
    });

    server.del(base, [this, face](const http::Request& request) {
        if (!admitted(face, request)) {
            return failure(401, "sign in first");
        }
        try {
            runtime_.removeAccount(request.captures.at(0));
            closeApiFront(request.captures.at(0));
            return http::jsonResponse({{"ok", true}});
        } catch (const std::exception& error) {
            return failure(400, error.what());
        }
    });

    server.post(base + "/export", [forAccount](const http::Request& request) {
        return forAccount(request, [](Account& account, const http::Request& call) {
            const nlohmann::json body = bazarish::parseJson(call.body);
            const Bytes bundle = account.exportBundle(body.value("bundlePassphrase", std::string()));
            http::Response response;
            response.contentType = "application/octet-stream";
            response.headers["Content-Disposition"]
                = "attachment; filename=\"" + backupFileName(account.displayName()) + "\"";
            response.body.assign(bundle.begin(), bundle.end());
            return response;
        });
    });

    server.post(base + "/tokens", [this, forAccount](const http::Request& request) {
        return forAccount(request, [this](Account& account, const http::Request& call) {
            const nlohmann::json body = bazarish::parseJson(call.body);
            const std::string name = body.value("name", std::string());
            if (name.empty()) {
                return failure(400, "a token is issued under a name");
            }
            const IssuedToken issued = runtime_.settings().issueToken(account.id(), name);
            return http::jsonResponse({{"name", issued.token.name}, {"token", issued.secret},
                {"createdAt", issued.token.createdAt}});
        });
    });

    server.del(base + "/tokens/{segment}", [this, forAccount](const http::Request& request) {
        return forAccount(request, [this](Account& account, const http::Request& call) {
            if (!runtime_.settings().revokeToken(account.id(), call.captures.at(1))) {
                return failure(404, "no token by that name");
            }
            return http::jsonResponse({{"ok", true}});
        });
    });

    server.post(base + "/sign", [forAccount](const http::Request& request) {
        return forAccount(request, [](Account& account, const http::Request& call) {
            const nlohmann::json body = bazarish::parseJson(call.body);
            const std::string challenge = body.value("challenge", std::string());
            nlohmann::json described = consumerJson(challenge);
            if (body.value("sign", false)) {
                if (!described.at("ok").get<bool>()) {
                    return failure(400, described.at("problem").get<std::string>());
                }
                described["signature"] = account.signLogin(challenge);
            }
            return http::jsonResponse(described);
        });
    });

    server.get(base + "/aliases", [forAccount](const http::Request& request) {
        return forAccount(request, [](Account& account, const http::Request&) {
            return http::jsonResponse(aliasesJson(account.aliases()));
        });
    });

    server.post(base + "/aliases", [forAccount](const http::Request& request) {
        return forAccount(request, [](Account& account, const http::Request& call) {
            const nlohmann::json body = bazarish::parseJson(call.body);
            if (body.value("check", false)) {
                account.checkAliases();
                return http::jsonResponse(aliasesJson(account.aliases()));
            }
            if (body.contains("price")) {
                return http::jsonResponse(aliasPriceJson(body.at("price").get<std::string>()));
            }
            if (body.contains("qr")) {
                return http::jsonResponse({{"svg", qr::svg(body.at("qr").get<std::string>())}});
            }
            if (body.contains("xmr")) {
                const nlohmann::json& asked = body.at("xmr");
                return http::jsonResponse({{"xmr", account.aliasDepositXmr(
                    asked.at("deposit").get<std::string>(), asked.at("usd").get<std::uint64_t>())}});
            }
            Account::AliasAction action;
            if (body.contains("alias") && body.contains("resolving")) {
                action.action = "point";
                action.subject = body.at("alias").get<std::string>();
                action.on = body.at("resolving").get<bool>();
            } else if (body.contains("action")) {
                action.action = body.at("action").get<std::string>();
                action.subject = body.value("subject", std::string());
                action.code = body.value("code", std::string());
                action.usd = body.value("usd", std::uint64_t{0});
            } else {
                return failure(400, "\"check\" asks the registry; \"alias\" with \"resolving\" points one "
                                    "here or nowhere; \"action\" starts a wallet action; \"price\", \"xmr\" "
                                    "and \"qr\" only answer");
            }
            if (!account.startAliasAction(action)) {
                return failure(kConflict, "another alias action is running on this account");
            }
            return http::jsonResponse(aliasesJson(account.aliases()), kAccepted);
        });
    });

    server.get(base + "/catalog", [this, forAccount](const http::Request& request) {
        return forAccount(request, [this](Account& account, const http::Request&) {
            return http::jsonResponse(catalogJson(account));
        });
    });

    server.post(base + "/catalog", [this, forAccount](const http::Request& request) {
        return forAccount(request, [this](Account& account, const http::Request& call) {
            const nlohmann::json body = bazarish::parseJson(call.body);
            if (body.contains("listed")) {
                runtime_.setListed(account.id(), body.at("listed").get<bool>());
                return http::jsonResponse(catalogJson(account));
            }
            if (body.contains("alias") && body.contains("shown")) {
                runtime_.settings().setAliasShown(
                    account.id(), body.at("alias").get<std::string>(), body.at("shown").get<bool>());
                return http::jsonResponse(catalogJson(account));
            }
            if (body.value("refresh", false)) {
                const std::optional<std::uint64_t> allowedAt = runtime_.refreshListing(account.id());
                if (allowedAt.has_value()) {
                    nlohmann::json refused = catalogJson(account);
                    refused["error"] = "the listing was published less than an hour ago";
                    refused["allowedAt"] = *allowedAt;
                    return http::jsonResponse(refused, 409);
                }
                return http::jsonResponse(catalogJson(account));
            }
            return failure(400, "\"listed\" shows or hides the account; \"alias\" with \"shown\" picks an alias;"
                                " \"refresh\" republishes now");
        });
    });

    for (const SharedRoute& shared : sharedRoutes()) {
        addRoute(server, shared.verb, base + shared.tail,
            [forAccount, action = shared.action](const http::Request& request) {
                return forAccount(request, [&action](Account& account, const http::Request& call) {
                    return action(account, call, kOperatorFirstCapture);
                });
            });
    }

    server.getAsync(base + "/events",
        [this, face](const http::Request& request, http::Responder respond)
            -> std::optional<http::Response> {
            if (!admitted(face, request)) {
                return failure(401, "sign in first");
            }
            std::shared_ptr<Account> account;
            try {
                account = runtime_.account(request.captures.at(0));
            } catch (const std::exception& error) {
                return failure(404, error.what());
            }
            if (!account->running()) {
                return failure(503, "the account is not open: " + account->status());
            }
            return answerEvents(account, request, std::move(respond));
        });
}

}  // namespace bazarish::bot
