// Bazarish project (c) 2026
#include "CatalogHost.hpp"

#include <FederationFetch.hpp>

#include <bazarish/Crypto.hpp>
#include <bazarish/Descriptor.hpp>
#include <bazarish/HttpResponses.hpp>
#include <bazarish/JsonRead.hpp>
#include <bazarish/Log.hpp>
#include <bazarish/PrivateFile.hpp>
#include <bazarish/RegistryAnchors.hpp>
#include <bazarish/RegistryReader.hpp>
#include <bazarish/RegistryRules.hpp>
#include <bazarish/SealedPeer.hpp>

#include <algorithm>
#include <chrono>
#include <random>

namespace bazarish::bot {

namespace {

constexpr char kCatalogDir[] = "catalog";
constexpr char kKeyFile[] = "node.key";
constexpr char kDatabaseFile[] = "catalog.db";
constexpr char kPublishedFile[] = "published.json";
constexpr char kLabel[] = "catalog";
constexpr std::chrono::seconds kTick{60};
constexpr std::chrono::seconds kSenderReady{120};
constexpr std::uint64_t kRepublishSeconds = 24 * 60 * 60;
constexpr std::uint64_t kRepublishJitterSeconds = 6 * 60 * 60;
constexpr std::uint64_t kFirstPublishJitterSeconds = 10 * 60;
constexpr std::uint64_t kRetrySeconds = 30 * 60;

std::uint64_t unixNow()
{
    return static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count());
}

std::filesystem::path catalogDir(const std::filesystem::path& stateDir)
{
    const std::filesystem::path dir = stateDir / kCatalogDir;
    std::filesystem::create_directories(dir);
    return dir;
}

std::uint64_t jitter(const std::uint64_t most)
{
    std::random_device device;
    return std::uniform_int_distribution<std::uint64_t>(0, most)(device);
}

bool listable(const Settings::AccountKind kind)
{
    return kind == Settings::AccountKind::eBot || kind == Settings::AccountKind::eGroup;
}

bool sameAddress(const Descriptor& a, const Descriptor& b)
{
    return a.fingerprint == b.fingerprint && a.dest == b.dest && a.cardKey == b.cardKey;
}

std::string contentOf(const catalog::ListingBody& body)
{
    nlohmann::json aliases = nlohmann::json::array();
    for (const AliasQuery& alias : body.aliases) {
        aliases.push_back({alias.name, alias.word});
    }
    const std::string text = nlohmann::json({{"kind", catalog::kindName(body.kind)}, {"name", body.name},
        {"about", body.about}, {"invite", body.invite}, {"aliases", aliases}})
                                 .dump();
    return toHex(sha256(Bytes(text.begin(), text.end())));
}

i2p::EndpointConfig senderEndpoint()
{
    i2p::EndpointConfig config;
    config.privacy = i2p::Privacy::eMax;
    config.published = false;
    config.label = kLabel;
    return config;
}

}  // namespace

CatalogHost::CatalogHost(
    i2p::Router& router, const std::filesystem::path& stateDir, Settings& settings, AccountList accounts)
    : router_(router)
    , dir_(catalogDir(stateDir))
    , settings_(settings)
    , accounts_(std::move(accounts))
    , store_(dir_ / kDatabaseFile, registry::builtInRoot())
{
    if (std::filesystem::exists(dir_ / kPublishedFile)) {
        const nlohmann::json held = parseJson(readFileText(dir_ / kPublishedFile));
        for (const auto& [fingerprint, entry] : held.items()) {
            Published published;
            published.seq = entry.at("seq").get<std::uint64_t>();
            published.issuedAt = entry.at("issuedAt").get<std::uint64_t>();
            published.nonce = entry.at("nonce").get<std::uint64_t>();
            published.republishAt = entry.at("republishAt").get<std::uint64_t>();
            published.retryAt = entry.at("retryAt").get<std::uint64_t>();
            published.content = entry.at("content").get<std::string>();
            published.removed = entry.at("removed").get<bool>();
            published_[fingerprint] = published;
        }
    }
    worker_ = std::jthread([this](const std::stop_token& stop) { run(stop); });
}

CatalogHost::~CatalogHost()
{
    stop();
}

void CatalogHost::wake()
{
    {
        const std::lock_guard<std::mutex> lock(mutex_);
        woken_ = true;
    }
    wake_.notify_all();
}

void CatalogHost::stop()
{
    if (worker_.joinable()) {
        worker_.request_stop();
        wake_.notify_all();
        worker_.join();
    }
    keepNode(false);
}

std::optional<CatalogHost::Published> CatalogHost::published(const std::string& fingerprint) const
{
    const std::lock_guard<std::mutex> lock(mutex_);
    const auto found = published_.find(fingerprint);
    if (found == published_.end()) {
        return std::nullopt;
    }
    return found->second;
}

std::optional<std::string> CatalogHost::nodeAddress() const
{
    const std::lock_guard<std::mutex> lock(mutex_);
    if (!node_) {
        return std::nullopt;
    }
    return node_->address();
}

void CatalogHost::save() const
{
    nlohmann::json held = nlohmann::json::object();
    for (const auto& [fingerprint, published] : published_) {
        held[fingerprint] = {{"seq", published.seq}, {"issuedAt", published.issuedAt}, {"nonce", published.nonce},
            {"republishAt", published.republishAt}, {"retryAt", published.retryAt}, {"content", published.content},
            {"removed", published.removed}};
    }
    writePrivateFile(dir_ / kPublishedFile, held.dump());
}

void CatalogHost::keepNode(const bool wanted)
{
    std::unique_ptr<catalog::CatalogNode> stopping;
    {
        const std::lock_guard<std::mutex> lock(mutex_);
        if (wanted == (node_ != nullptr)) {
            return;
        }
        if (!wanted) {
            stopping = std::move(node_);
        }
    }
    if (stopping) {
        stopping->stop();
        log::info("catalog: no public account is left, the node is down");
        return;
    }
    catalog::NodeConfig config = catalog::loadOrMakeNodeKeys(dir_ / kKeyFile);
    config.trackers = catalog::builtInTrackers();
    auto node = std::make_unique<catalog::CatalogNode>(router_, store_, config, unixNow);
    log::info("catalog: a public account is here, the node {} is up", node->address());
    const std::lock_guard<std::mutex> lock(mutex_);
    node_ = std::move(node);
}

void CatalogHost::run(const std::stop_token& stop)
{
    while (!stop.stop_requested()) {
        bool anyListed = false;
        for (const std::shared_ptr<Account>& account : accounts_()) {
            if (stop.stop_requested()) {
                return;
            }
            const std::string id = account->id();
            const bool listed = listable(settings_.kind(id)) && settings_.enabled(id) && settings_.listed(id);
            anyListed = anyListed || listed;
            if (!account->running()) {
                continue;
            }
            try {
                serve(*account, listed, unixNow(), stop);
            } catch (const std::exception& error) {
                log::info("catalog: account {}: {}", id, error.what());
            }
        }
        try {
            keepNode(anyListed);
        } catch (const std::exception& error) {
            log::warn("catalog: the node does not start: {}", error.what());
        }
        std::unique_lock<std::mutex> lock(mutex_);
        wake_.wait_for(lock, stop, kTick, [this] { return woken_; });
        woken_ = false;
    }
}

void CatalogHost::serve(Account& account, const bool listed, const std::uint64_t now, const std::stop_token& stop)
{
    const std::string fingerprint = account.fingerprint();
    std::optional<Published> known = published(fingerprint);
    if (!listed && (!known.has_value() || known->removed)) {
        return;
    }
    Published held = known.value_or(Published{});
    if (!known.has_value()) {
        held.retryAt = now + jitter(kFirstPublishJitterSeconds);
    }
    const auto keep = [this, &fingerprint, &held] {
        const std::lock_guard<std::mutex> lock(mutex_);
        published_[fingerprint] = held;
        save();
    };
    if (now < held.retryAt) {
        if (!known.has_value()) {
            keep();
        }
        return;
    }
    if (held.nonce == 0) {
        const std::optional<std::uint64_t> mined = catalog::minePow(
            account.catalogKeyId(), catalog::kPowMinZeroBytes, [&stop] { return stop.stop_requested(); });
        if (!mined.has_value()) {
            return;
        }
        held.nonce = *mined;
        keep();
    }

    std::optional<catalog::ListingParts> parts;
    std::string content;
    if (listed) {
        if (now < held.issuedAt + catalog::kMinReissueSeconds) {
            return;
        }
        catalog::ListingBody body = bodyOf(account, held, now);
        if (body.name.empty()) {
            return;
        }
        content = contentOf(body);
        if (content == held.content && !held.removed && now < held.republishAt) {
            return;
        }
        const std::vector<Bytes> answers = proveAliases(body, now);
        parts.emplace();
        parts->body = std::move(body);
        parts->nonce = held.nonce;
        catalog::attachAliasProofs(*parts, answers);
    } else {
        parts.emplace();
        parts->body = catalog::ListingBody{catalog::Kind::eBot, {}, {}, {}, {}, held.seq + 1, now, true};
        parts->nonce = held.nonce;
    }

    const Bytes wire = account.issueCatalogListing(*parts);
    const std::vector<catalog::PublishAnswer> answers = send(wire, now);
    std::optional<catalog::Floor> floor;
    held.takenBy = 0;
    held.note = answers.empty() ? "no catalog node answered" : std::string();
    for (const catalog::PublishAnswer& answer : answers) {
        if (answer.taken) {
            ++held.takenBy;
            continue;
        }
        held.note = answer.refused + ": " + answer.reason;
        if (answer.floor.has_value()) {
            floor = answer.floor;
        }
    }
    if (held.takenBy > 0) {
        held.seq = parts->body.seq;
        held.issuedAt = now;
        held.removed = parts->body.removed;
        held.content = content;
        held.retryAt = 0;
        held.republishAt = now + kRepublishSeconds - kRepublishJitterSeconds / 2 + jitter(kRepublishJitterSeconds);
        log::info("catalog: account {} {} on {} of {} nodes", account.id(),
            held.removed ? "left the catalog" : "is listed", held.takenBy, answers.size());
    } else {
        held.retryAt = now + kRetrySeconds + jitter(kRetrySeconds);
        log::info("catalog: account {} was not taken: {}", account.id(), held.note);
    }
    if (floor.has_value() && listed) {
        mineStronger(account, wire, *floor, held, now, stop);
    }
    keep();
}

void CatalogHost::mineStronger(Account& account, const Bytes& wire, const catalog::Floor& floor, Published& held,
    const std::uint64_t now, const std::stop_token& stop)
{
    if (catalog::checkListing(wire, registry::builtInRoot(), now).aliasWeight != floor.weight) {
        return;
    }
    const std::size_t stronger = catalog::leadingZeroBytes(floor.pow) + 1;
    log::info("catalog: the catalog is full, account {} mines work of {} zero bytes", account.id(), stronger);
    const std::optional<std::uint64_t> mined
        = catalog::minePow(account.catalogKeyId(), stronger, [&stop] { return stop.stop_requested(); });
    if (mined.has_value()) {
        held.nonce = *mined;
        held.retryAt = 0;
    }
}

catalog::ListingBody CatalogHost::bodyOf(Account& account, const Published& held, const std::uint64_t now) const
{
    catalog::ListingBody body{
        settings_.kind(account.id()) == Settings::AccountKind::eGroup ? catalog::Kind::eGroup : catalog::Kind::eBot,
        account.displayName(), account.statusText(), account.inviteUri(), {}, held.seq + 1, now, false};
    for (const Account::Alias& alias : account.aliases().held) {
        if (alias.live) {
            body.aliases.push_back(AliasQuery{alias.alias, alias.word});
        }
    }
    std::sort(body.aliases.begin(), body.aliases.end(), [](const AliasQuery& a, const AliasQuery& b) {
        return catalog::aliasWeightOf({a}) > catalog::aliasWeightOf({b});
    });
    if (body.aliases.size() > catalog::kMaxAliases) {
        body.aliases.resize(catalog::kMaxAliases);
    }
    return body;
}

std::vector<Bytes> CatalogHost::proveAliases(catalog::ListingBody& body, const std::uint64_t now)
{
    std::vector<Bytes> answers;
    if (body.aliases.empty()) {
        return answers;
    }
    const registry::RegistryLink link = client::registryLinkOverI2p(router_, settings_.privacy(), kLabel);
    const Descriptor own = parseDescriptor(body.invite);
    std::vector<AliasQuery> proven;
    for (const AliasQuery& alias : body.aliases) {
        const registry::NameSlot slot = registry::deriveSlot(alias);
        for (const std::string& host : link.readHosts) {
            const std::optional<Bytes> answer = link.get(host, registry::slotTarget(slot.slot));
            if (!answer.has_value()) {
                continue;
            }
            try {
                const registry::NameAnswer name = registry::nameFrom(slot,
                    registry::checkProvenAnswer(host, *answer, "leaf", registry::slotKey(slot.slot), true, link.root, now));
                if (name.state == registry::NameState::eDescriptor && sameAddress(parseDescriptor(name.descriptor), own)) {
                    proven.push_back(alias);
                    answers.push_back(*answer);
                } else {
                    log::info("catalog: an alias does not lead to this account");
                }
                break;
            } catch (const std::exception& error) {
                log::info("catalog: the proof of an alias from {} does not hold: {}", log::redact(host), error.what());
            }
        }
    }
    body.aliases = std::move(proven);
    return answers;
}

std::vector<catalog::PublishAnswer> CatalogHost::send(const Bytes& wire, const std::uint64_t now)
{
    const std::optional<std::string> own = nodeAddress();
    std::vector<std::string> targets;
    for (const catalog::Peer& peer : store_.peers(catalog::kKnownNodes, now)) {
        if (!own.has_value() || peer.address != *own) {
            targets.push_back(peer.address);
        }
        if (targets.size() == catalog::kPublishNodes) {
            break;
        }
    }
    std::vector<catalog::PublishAnswer> answers;
    if (targets.empty()) {
        return answers;
    }
    const std::shared_ptr<i2p::Endpoint> sender = router_.createEndpoint(senderEndpoint());
    if (!sender->waitReady(kSenderReady)) {
        sender->stop();
        return answers;
    }
    peer::Client client(peer::Padding::eNone);
    const peer::RawAsk raw = catalog::rawAskOver(sender);
    for (const std::string& target : targets) {
        const std::optional<tunnel::Response> answer
            = client.ask(peer::parseAddress(target), peer::requestFor("POST", catalog::kPublishPath, wire), raw);
        if (!answer.has_value() || answer->status != http::kStatusOk) {
            store_.peerFailed(target);
            continue;
        }
        store_.peerAnswered(target, now);
        answers.push_back(catalog::decodePublishAnswer(answer->body));
    }
    sender->stop();
    return answers;
}

}  // namespace bazarish::bot
