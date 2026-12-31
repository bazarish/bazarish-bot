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
#include <set>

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
    return toHex(keyDigest(Bytes(text.begin(), text.end())));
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

std::string catalogAliasKey(const std::string& alias, const std::string& word)
{
    return word.empty() ? alias : alias + "-" + word;
}

std::vector<catalog::PublishAnswer> publishAt(catalog::CatalogStore& store, const std::vector<std::string>& targets,
    const Bytes& wire, const std::uint64_t now, const peer::RawAsk& raw, const std::stop_token& stop)
{
    peer::Client client(peer::Padding::eNone);
    std::vector<catalog::PublishAnswer> answers;
    for (const std::string& target : targets) {
        const std::optional<tunnel::Response> answer
            = client.ask(peer::parseAddress(target), peer::requestFor("POST", catalog::kPublishPath, wire), raw);
        if (stop.stop_requested()) {
            break;
        }
        if (!answer.has_value() || answer->status != http::kStatusOk) {
            store.peerFailed(target);
            continue;
        }
        try {
            answers.push_back(catalog::decodePublishAnswer(answer->body));
        } catch (const std::exception& error) {
            log::info("catalog: the answer of {} does not read: {}", log::redact(target), error.what());
            store.peerFailed(target);
            continue;
        }
        store.peerAnswered(target, now);
    }
    return answers;
}

std::optional<std::size_t> zeroBytesToGetIn(
    const std::vector<catalog::PublishAnswer>& answers, const std::uint64_t aliasWeight)
{
    std::optional<std::size_t> easiest;
    for (const catalog::PublishAnswer& answer : answers) {
        if (answer.taken) {
            return std::nullopt;
        }
        if (answer.floor.has_value() && answer.floor->weight == aliasWeight) {
            const std::size_t stronger = catalog::leadingZeroBytes(answer.floor->pow) + 1;
            easiest = std::min(easiest.value_or(stronger), stronger);
        }
    }
    return easiest;
}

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
            published.powBytes = entry.value("powBytes", std::size_t{0});
            published.republishAt = entry.at("republishAt").get<std::uint64_t>();
            published.retryAt = entry.at("retryAt").get<std::uint64_t>();
            published.content = entry.at("content").get<std::string>();
            published.name = entry.value("name", std::string());
            published.about = entry.value("about", std::string());
            published.aliases = entry.value("aliases", std::vector<std::string>());
            published.removed = entry.at("removed").get<bool>();
            published.farewell = fromHex(entry.value("farewell", std::string()));
            published.farewellSent = entry.value("farewellSent", false);
            published.gone = entry.value("gone", false);
            published.takenBy = entry.value("takenBy", std::size_t{0});
            published.note = entry.value("note", std::string());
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
    std::map<std::string, Mining> stopping;
    {
        const std::lock_guard<std::mutex> lock(mutex_);
        stopping.swap(miners_);
    }
    stopping.clear();
    keepNode(false);
}

std::optional<CatalogHost::Published> CatalogHost::published(const std::string& fingerprint) const
{
    const std::lock_guard<std::mutex> lock(mutex_);
    const auto found = published_.find(fingerprint);
    if (found == published_.end()) {
        return std::nullopt;
    }
    Published held = found->second;
    const auto mining = miners_.find(fingerprint);
    if (mining != miners_.end() && !mining->second.done->load()) {
        held.miningBytes = mining->second.zeroBytes;
        held.miningSince = mining->second.since;
    }
    return held;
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
            {"powBytes", published.powBytes}, {"republishAt", published.republishAt}, {"retryAt", published.retryAt},
            {"content", published.content}, {"name", published.name}, {"about", published.about},
            {"aliases", published.aliases}, {"removed", published.removed}, {"farewell", toHex(published.farewell)},
            {"farewellSent", published.farewellSent}, {"gone", published.gone}, {"takenBy", published.takenBy}, {"note", published.note}};
    }
    writePrivateFile(dir_ / kPublishedFile, held.dump());
}

void CatalogHost::withdraw(Account& account, const bool gone)
{
    const std::string fingerprint = account.fingerprint();
    cancelMining(fingerprint);
    const std::lock_guard<std::mutex> lock(mutex_);
    const auto found = published_.find(fingerprint);
    if (found == published_.end()) {
        return;
    }
    Published& held = found->second;
    if (held.seq == 0) {
        published_.erase(found);
        save();
        return;
    }
    held.gone = held.gone || gone;
    if (held.removed || !held.farewell.empty()) {
        if (held.gone && held.removed) {
            published_.erase(found);
        }
        save();
        return;
    }
    const std::uint64_t now = unixNow();
    catalog::ListingParts parts;
    parts.body = catalog::ListingBody{catalog::Kind::eBot, {}, {}, {}, {}, held.seq + 1, now, true};
    parts.nonce = held.nonce;
    held.farewell = account.issueCatalogListing(parts);
    held.farewellSent = false;
    held.seq = parts.body.seq;
    held.retryAt = 0;
    save();
    log::info("catalog: account {} leaves the catalog", account.id());
    woken_ = true;
    wake_.notify_all();
}

void CatalogHost::relist(const std::string& fingerprint)
{
    {
        const std::lock_guard<std::mutex> lock(mutex_);
        const auto found = published_.find(fingerprint);
        if (found != published_.end() && !found->second.farewell.empty()) {
            // A catalog that took it holds a newer listing than ours: only the finished removal tells since when.
            if (!found->second.farewellSent) {
                found->second.farewell.clear();
            }
            found->second.retryAt = 0;
            save();
        }
    }
    wake();
}

std::optional<std::uint64_t> CatalogHost::refresh(const std::string& fingerprint)
{
    {
        const std::lock_guard<std::mutex> lock(mutex_);
        const auto found = published_.find(fingerprint);
        if (found == published_.end() || found->second.removed || !found->second.farewell.empty()) {
            throw std::runtime_error("the account is not in the catalog");
        }
        const std::uint64_t allowed = found->second.issuedAt + catalog::kMinReissueSeconds;
        if (unixNow() < allowed) {
            return allowed;
        }
        found->second.republishAt = 0;
        found->second.retryAt = 0;
        save();
    }
    wake();
    return std::nullopt;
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
    config.trackers = catalog::trackers();
    auto node = std::make_unique<catalog::CatalogNode>(router_, store_, config, unixNow);
    log::info("catalog: a public account is here, the node {} is up", node->address());
    const std::lock_guard<std::mutex> lock(mutex_);
    node_ = std::move(node);
}

void CatalogHost::startMining(const Account& account, const std::size_t zeroBytes)
{
    const std::string fingerprint = account.fingerprint();
    const Bytes keyId = account.catalogKeyId();
    const std::string id = account.id();
    const std::lock_guard<std::mutex> lock(mutex_);
    if (miners_.contains(fingerprint)) {
        return;
    }
    Mining& mining = miners_[fingerprint];
    mining.zeroBytes = zeroBytes;
    mining.since = unixNow();
    mining.done = std::make_shared<std::atomic<bool>>(false);
    log::info("catalog: account {} started mining proof of work, difficulty {} zero bytes", id, zeroBytes);
    mining.thread = std::jthread([this, fingerprint, keyId, id, zeroBytes, done = mining.done](
                                     const std::stop_token& stop) {
        const auto started = std::chrono::steady_clock::now();
        try {
            const std::optional<std::uint64_t> mined
                = catalog::minePow(keyId, zeroBytes, [&stop] { return stop.stop_requested(); });
            if (!mined.has_value()) {
                log::info("catalog: account {} stopped mining proof of work", id);
                done->store(true);
                return;
            }
            {
                const std::lock_guard<std::mutex> held(mutex_);
                const auto found = published_.find(fingerprint);
                if (found != published_.end() && zeroBytes > found->second.powBytes) {
                    found->second.nonce = *mined;
                    found->second.powBytes = zeroBytes;
                    found->second.retryAt = 0;
                    found->second.republishAt = 0;
                    save();
                }
            }
            log::info("catalog: account {} finished mining proof of work, difficulty {} zero bytes, in {} s", id,
                zeroBytes,
                std::chrono::duration_cast<std::chrono::seconds>(std::chrono::steady_clock::now() - started).count());
        } catch (const std::exception& error) {
            log::warn("catalog: account {} failed mining proof of work: {}", id, error.what());
        }
        done->store(true);
        wake();
    });
}

void CatalogHost::cancelMining(const std::string& fingerprint)
{
    std::optional<Mining> stopping;
    {
        const std::lock_guard<std::mutex> lock(mutex_);
        const auto found = miners_.find(fingerprint);
        if (found == miners_.end()) {
            return;
        }
        stopping = std::move(found->second);
        miners_.erase(found);
    }
}

void CatalogHost::reapMiners()
{
    std::vector<Mining> finished;
    {
        const std::lock_guard<std::mutex> lock(mutex_);
        for (auto it = miners_.begin(); it != miners_.end();) {
            if (it->second.done->load()) {
                finished.push_back(std::move(it->second));
                it = miners_.erase(it);
            } else {
                ++it;
            }
        }
    }
}

void CatalogHost::run(const std::stop_token& stop)
{
    while (!stop.stop_requested()) {
        reapMiners();
        try {
            sendFarewells(unixNow(), stop);
        } catch (const std::exception& error) {
            log::info("catalog: a farewell is not sent: {}", error.what());
        }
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

void CatalogHost::sendFarewells(const std::uint64_t now, const std::stop_token& stop)
{
    std::vector<std::pair<std::string, Bytes>> due;
    {
        const std::lock_guard<std::mutex> lock(mutex_);
        for (auto& [fingerprint, held] : published_) {
            if (!held.farewell.empty() && now >= held.retryAt) {
                due.emplace_back(fingerprint, held.farewell);
                held.farewellSent = true;
            }
        }
        if (!due.empty()) {
            save();
        }
    }
    for (const auto& [fingerprint, wire] : due) {
        const std::vector<catalog::PublishAnswer> answers = send(wire, now, stop);
        if (answers.empty() && stop.stop_requested()) {
            return;
        }
        const std::size_t taken = static_cast<std::size_t>(std::count_if(
            answers.begin(), answers.end(), [](const catalog::PublishAnswer& answer) { return answer.taken; }));
        const std::lock_guard<std::mutex> lock(mutex_);
        const auto found = published_.find(fingerprint);
        if (found == published_.end() || found->second.farewell != wire) {
            continue;
        }
        Published& held = found->second;
        if (taken == 0) {
            held.note = answers.empty() ? kNoNodeAnswered : answers.front().refused + ": " + answers.front().reason;
            held.retryAt = now + kRetrySeconds + jitter(kRetrySeconds);
            log::info("catalog: a farewell was not taken: {}", held.note);
            save();
            continue;
        }
        log::info("catalog: a listing left the catalog on {} of {} nodes", taken, answers.size());
        if (held.gone) {
            published_.erase(found);
        } else {
            held.farewell.clear();
            held.removed = true;
            held.issuedAt = now;
            held.takenBy = taken;
            held.note.clear();
            held.retryAt = 0;
        }
        save();
    }
}

void CatalogHost::serve(
    Account& account, const bool listed, const std::uint64_t now, const std::stop_token& stop)
{
    const std::string fingerprint = account.fingerprint();
    const std::optional<Published> known = published(fingerprint);
    if (!listed) {
        if (known.has_value() && !known->removed && known->farewell.empty()) {
            withdraw(account, false);
        } else {
            cancelMining(fingerprint);
        }
        return;
    }
    if (known.has_value() && !known->farewell.empty()) {
        return;
    }
    if (!known.has_value()) {
        const std::lock_guard<std::mutex> lock(mutex_);
        Published fresh;
        fresh.retryAt = now + jitter(kFirstPublishJitterSeconds);
        published_[fingerprint] = fresh;
        save();
        return;
    }
    const Published& held = *known;
    if (now < held.retryAt) {
        return;
    }
    if (held.nonce == 0) {
        startMining(account, catalog::kPowMinZeroBytes);
        return;
    }
    if (now < held.issuedAt + catalog::kMinReissueSeconds) {
        return;
    }
    catalog::ListingBody body = bodyOf(account, held, now);
    if (body.name.empty()) {
        return;
    }
    const std::string content = contentOf(body);
    if (content == held.content && !held.removed && now < held.republishAt) {
        return;
    }
    const std::vector<Bytes> proofs = proveAliases(body, now, stop);
    catalog::ListingParts parts;
    parts.body = std::move(body);
    parts.nonce = held.nonce;
    catalog::attachAliasProofs(parts, proofs);
    {
        const std::lock_guard<std::mutex> lock(mutex_);
        Published& slot = published_.at(fingerprint);
        if (!slot.farewell.empty()) {
            return;
        }
        parts.body.seq = slot.seq + 1;
        slot.seq = parts.body.seq;
        save();
    }

    const Bytes wire = account.issueCatalogListing(parts);
    const std::vector<catalog::PublishAnswer> answers = send(wire, now, stop);
    if (answers.empty() && stop.stop_requested()) {
        return;
    }
    std::size_t takenBy = 0;
    std::string note = answers.empty() ? kNoNodeAnswered : std::string();
    for (const catalog::PublishAnswer& answer : answers) {
        if (answer.taken) {
            ++takenBy;
            continue;
        }
        note = answer.refused + ": " + answer.reason;
    }
    {
        const std::lock_guard<std::mutex> lock(mutex_);
        Published& slot = published_.at(fingerprint);
        slot.note = note;
        if (takenBy > 0) {
            slot.takenBy = takenBy;
            slot.issuedAt = now;
            slot.removed = false;
            slot.content = contentOf(parts.body);
            slot.name = parts.body.name;
            slot.about = parts.body.about;
            slot.aliases.clear();
            for (const AliasQuery& alias : parts.body.aliases) {
                slot.aliases.push_back(catalogAliasKey(alias.name, alias.word));
            }
            slot.retryAt = 0;
            slot.republishAt = now + kRepublishSeconds - kRepublishJitterSeconds / 2 + jitter(kRepublishJitterSeconds);
            log::info("catalog: account {} is listed on {} of {} nodes", account.id(), takenBy, answers.size());
        } else {
            slot.retryAt = now + kRetrySeconds + jitter(kRetrySeconds);
            log::info("catalog: account {} was not taken: {}", account.id(), note);
        }
        save();
    }
    const std::optional<std::size_t> stronger
        = zeroBytesToGetIn(answers, catalog::checkListing(wire, registry::builtInRoot(), now).aliasWeight);
    if (!stronger.has_value()) {
        return;
    }
    if (*stronger > kMaxMinedZeroBytes) {
        log::info("catalog: the catalog is full, and a proof of work of {} zero bytes is not mined for account {}",
            *stronger, account.id());
        return;
    }
    log::info("catalog: the catalog is full, account {} needs a stronger proof of work", account.id());
    startMining(account, *stronger);
}

catalog::ListingBody CatalogHost::bodyOf(Account& account, const Published& held, const std::uint64_t now) const
{
    catalog::ListingBody body{
        settings_.kind(account.id()) == Settings::AccountKind::eGroup ? catalog::Kind::eGroup : catalog::Kind::eBot,
        account.displayName(), account.statusText(), account.inviteUri(), {}, held.seq + 1, now, false};
    const std::set<std::string> hidden = settings_.hiddenAliases(account.id());
    for (const Account::Alias& alias : account.aliases().held) {
        if (alias.live && !hidden.contains(catalogAliasKey(alias.alias, alias.word))) {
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

std::vector<Bytes> CatalogHost::proveAliases(
    catalog::ListingBody& body, const std::uint64_t now, const std::stop_token& stop)
{
    std::vector<Bytes> answers;
    if (body.aliases.empty()) {
        return answers;
    }
    const registry::RegistryLink link
        = client::registryLinkOverI2p(router_, settings_.privacy(), kLabel, client::registryFloorIn(dir_), stop);
    std::vector<std::string> hosts = link.readHosts;
    shuffleSecurely(hosts);
    const Descriptor own = parseDescriptor(body.invite);
    std::vector<AliasQuery> proven;
    for (const AliasQuery& alias : body.aliases) {
        const registry::NameSlot slot = registry::deriveSlot(alias);
        for (const std::string& host : hosts) {
            const std::optional<Bytes> answer = link.get(host, registry::slotTarget(slot.slot));
            if (!answer.has_value()) {
                continue;
            }
            try {
                const registry::NameAnswer name = registry::nameFrom(slot,
                    registry::checkProvenAnswer(host, *answer, "leaf", registry::slotKey(slot.slot), true, link.root, now));
                if (name.head.head.time + catalog::kAliasProofMaxAgeSeconds < now) {
                    log::info("catalog: {} holds a head too old to prove an alias", log::redact(host));
                    continue;
                }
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

std::vector<catalog::PublishAnswer> CatalogHost::send(
    const Bytes& wire, const std::uint64_t now, const std::stop_token& stop)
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
    if (targets.empty()) {
        return {};
    }
    const std::shared_ptr<i2p::Endpoint> sender = router_.createEndpoint(senderEndpoint());
    const std::stop_callback onStop(stop, [&sender]() { sender->stop(); });
    std::vector<catalog::PublishAnswer> answers;
    if (sender->waitReady(kSenderReady, stop)) {
        answers = publishAt(store_, targets, wire, now, catalog::rawAskOver(sender), stop);
    }
    sender->stop();
    return answers;
}

}  // namespace bazarish::bot
