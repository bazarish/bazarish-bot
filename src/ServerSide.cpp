// Bazarish project (c) 2026
#include "ServerSide.hpp"

#include "LocalDelivery.hpp"

#include <BuildVersion.hpp>
#include <StateIdentity.hpp>

#include <bazarish/Bytes.hpp>
#include <bazarish/Certificates.hpp>
#include <bazarish/Clock.hpp>
#include <bazarish/I2p.hpp>
#include <bazarish/Limits.hpp>
#include <bazarish/Log.hpp>
#include <bazarish/PrivateFile.hpp>
#include <bazarish/Tls.hpp>



#include <filesystem>
#include <stdexcept>

namespace bazarish::bot {

namespace fs = std::filesystem;

namespace {

// The server keeps a served address's keys as PEM text by design.
std::string textOf(const SecretBytes& pem)
{
    return std::string(pem.bytes().begin(), pem.bytes().end());
}

constexpr const char* kMailboxHost = "127.0.0.1";
constexpr int kOwnDelegationDays = static_cast<int>(bazarish::kMaxDelegationDays);
constexpr std::uint64_t kOwnQuotaBytes = 4ULL * 1024 * 1024 * 1024;

std::int64_t renewalFrom(const std::int64_t expires)
{
    const std::int64_t term = kOwnDelegationDays * bazarish::kSecondsPerDay;
    return expires
        - static_cast<std::int64_t>(static_cast<double>(term) * bazarish::kDelegationRenewAtFraction);
}

bool renewalDue(const std::int64_t expires, const std::int64_t now)
{
    return now > renewalFrom(expires);
}

}  // namespace

ServerSide::ServerSide(fs::path stateDir, const i2p::Privacy privacy,
    const std::optional<std::reference_wrapper<i2p::Router>> router)
    : stateDir_(std::move(stateDir))
    , privacy_(privacy)
    , router_(router)
    , host_(kMailboxHost)
    , identity_(std::make_shared<const Identity>(
          server::loadOrCreateIdentity(stateDir_ / "server")))
    , sealing_(std::make_shared<Key>(server::loadOrCreateSealingKey(stateDir_ / "server")))
    , fingerprint_(identity_->fingerprint())
{
    const fs::path serverDir = stateDir_ / "server";
    storage_ = std::make_unique<server::DiskStorage>(serverDir / "storage");
    gate_ = std::make_unique<server::EventGate>();

    server::DeliveryEngineOptions engineOptions;
    engineOptions.onDelivered = [this](const std::string& user) { gate_->notify(user); };
    engine_ = std::make_unique<server::DeliveryEngine>(*storage_, engineOptions);

    card_ = ServerCard::issue(*identity_, ServerCard::Service::eMessaging,
        Key::fromPublicDer(sealing_->publicDer()));

    subscriptions_ = std::make_unique<service::SubscriptionStore>(serverDir / "node");
    grants_ = std::make_unique<service::GrantStore>(serverDir / "node");
    service::NodeSettings::Values nodeValues;
    nodeValues.requireApproval = false;
    nodeValues.defaultQuotaBytes = kOwnQuotaBytes;
    nodeSettings_ = std::make_shared<service::NodeSettings>(
        serverDir / "node" / "node.json", nodeValues);

    const auto nodeSealing
        = std::make_shared<Key>(server::loadOrCreateSealingKey(serverDir / "node"));
    const tls::Credential credential = tls::selfSigned(serverDir);
    service::AccountApiOptions accountOptions;
    accountOptions.serverFingerprint = fingerprint_;
    accountOptions.sealingKey = nodeSealing;
    accountOptions.nodeCardDer = ServerCard::issue(*identity_, ServerCard::Service::eServerService,
        Key::fromPublicDer(nodeSealing->publicDer()));
    accountOptions.tlsCertificate = credential.certificate.string();
    accountOptions.tlsKey = credential.key.string();
    accountOptions.version = kBuildVersion;
    accountOptions.settings = nodeSettings_;
    accountOptions.logins = std::make_shared<service::LoginMailbox>();
    accountOptions.admitsUser = [this](const std::string& user) {
        const std::lock_guard<std::mutex> lock(ownMutex_);
        return own_.count(user) != 0;
    };
    accountOptions.pushes = std::make_shared<service::PushQueue>(serverDir / "node",
        *subscriptions_, *accountOptions.userLocks,
        service::PushQueue::Delivery{
            .quota =
                [this](const std::string& user, const std::uint64_t quotaBytes) {
                    storage_->setUserQuota(user, quotaBytes);
                    return service::PushOutcome::eDelivered;
                },
            .card =
                [this](const std::string& user) {
                    nodeCards_->forget(user);
                    return service::PushOutcome::eDelivered;
                },
            .takeDownAddress =
                [this](const std::string& user) {
                    nodeCards_->forget(user);
                    destinations_->forget(user);
                    return service::PushOutcome::eDelivered;
                },
            .forget =
                [this](const std::string& user) {
                    nodeCards_->forget(user);
                    destinations_->forget(user);
                    storage_->forgetUser(user);
                    return service::PushOutcome::eDelivered;
                }});
    accounts_ = std::make_unique<service::AccountApi>(*subscriptions_, *grants_, accountOptions);
}

ServerSide::~ServerSide()
{
    stop();
}

void ServerSide::start()
{
    nodePort_ = accounts_->bind(host_, 0);
    if (nodePort_ <= 0) {
        throw std::runtime_error("the server service cannot take a port on " + host_);
    }

    const tls::Credential credential = tls::selfSigned(stateDir_ / "server");

    server::HttpApiOptions options;
    options.version = kBuildVersion;
    options.tlsCertificate = credential.certificate.string();
    options.tlsKey = credential.key.string();
    options.defaultQuotaBytes = kOwnQuotaBytes;
    options.serverCardDer = card_;
    options.fingerprint = fingerprint_;
    options.sealingKey = sealing_;
    options.identity = identity_;
    options.assignDestination
        = [this](const std::string& user) -> server::DestinationAssignment {
        const server::PerUserDestinations::Assignment assigned
            = destinations_->assignmentFor(user, nowSeconds());
        return {assigned.dest, assigned.state, assigned.transientExpires};
    };
    nodeCards_ = std::make_shared<server::NodeCards>(
        server::NodeAddress{host_, nodePort_, true, credential.pin}, identity_);
    destinations_ = std::make_unique<server::PerUserDestinations>(router_, *engine_,
        stateDir_ / "server", privacy_,
        [cards = nodeCards_](const std::string& fingerprint) { return cards->card(fingerprint); },
        std::function<void()>{});
    destinations_->reloadPersisted(nowSeconds());
    options.accountRevocation
        = [cards = nodeCards_](const std::string& user) { return cards->revocation(user); };
    options.accountCard = [cards = nodeCards_](const std::string& user) -> std::optional<Bytes> {
        const std::optional<server::HeldCard> held = cards->card(user);
        if (!held.has_value()) {
            return std::nullopt;
        }
        return held->der;
    };
    api_ = std::make_unique<server::HttpApi>(*storage_, *gate_, options);
    destinations_->watchUsers(api_->overviewChanged());
    mailboxPort_ = api_->bind(host_, 0);
    if (mailboxPort_ <= 0) {
        throw std::runtime_error("the mailbox cannot take a port on " + host_);
    }

    facade::FacadeOptions facadeOptions;
    facadeOptions.messaging = {host_, mailboxPort_, credential.pin};
    facadeOptions.serverService = {host_, nodePort_, credential.pin};
    facadeOptions.version = kBuildVersion;
    facade_ = std::make_unique<facade::Facade>(facadeOptions);
    facadePort_ = facade_->bind(host_, 0);
    if (facadePort_ <= 0) {
        throw std::runtime_error("the facade cannot take a port on " + host_);
    }

    log::info("server up on {}: mailbox {}, accounts {}, facade {}", host_, mailboxPort_,
        nodePort_, facadePort_);
}

void ServerSide::admit(const std::string& fingerprint)
{
    const std::lock_guard<std::mutex> lock(ownMutex_);
    own_.insert(fingerprint);
}

bool ServerSide::holdsAccount(const std::string& fingerprint) const
{
    return !storage_->listClients(fingerprint).empty();
}

void ServerSide::endMailWait(const std::string& account)
{
    gate_->notify(account);
}

void ServerSide::stop()
{
    if (facade_) {
        facade_->stop();
    }
    if (accounts_) {
        accounts_->stop();
    }
    if (api_) {
        api_->stop();
    }
}

fs::path ServerSide::keyFileFor(const std::string& account) const
{
    return stateDir_ / "server" / "destinations" / (account + ".key");
}

std::string ServerSide::serveDestinationFor(
    const std::string& account, const client::AddressKeys& keys)
{
    const fs::path keyFile = keyFileFor(account);
    // Raised again, an address leaves a dead lease set that senders keep using: a live one stays.
    const std::int64_t held = destinations_->heldUntil(account);
    const std::shared_ptr<Key> served = destinations_->assignmentFor(account, nowSeconds()).sealingKey;
    const bool sameKeys
        = served && served->publicDer() == Key::fromPrivatePem(textOf(keys.sealingPem)).publicDer();
    if (held > 0 && sameKeys && fs::exists(keyFile) && !renewalDue(held, nowSeconds())) {
        {
            const std::lock_guard<std::mutex> lock(expiresMutex_);
            destinationExpires_[account] = held;
        }
        return destinations_->assignmentFor(account, nowSeconds()).dest;
    }
    std::string blob;
    if (fs::exists(keyFile)) {
        blob = readFileText(keyFile);
    } else {
        blob = toBase64(bazarish::i2p::Keys::generate().blob());
        fs::create_directories(keyFile.parent_path());
        writePrivateFile(keyFile, blob);
    }
    const bazarish::i2p::Keys delegated
        = bazarish::i2p::Keys::fromBlob(fromBase64(blob)).issueTransient(kOwnDelegationDays);
    {
        const std::lock_guard<std::mutex> lock(expiresMutex_);
        destinationExpires_[account] = delegated.transientExpires();
    }
    destinations_->provision(account, toBase64(delegated.blob()), delegated.transientExpires(),
        textOf(keys.sealingPem), textOf(keys.signingPem));
    return destinations_->assignmentFor(account, nowSeconds()).dest;
}

std::optional<std::int64_t> ServerSide::destinationRenewalAt(const std::string& account) const
{
    const std::lock_guard<std::mutex> lock(expiresMutex_);
    const auto found = destinationExpires_.find(account);
    if (found == destinationExpires_.end()) {
        return std::nullopt;
    }
    return renewalFrom(found->second) + 1;
}

std::string ServerSide::replaceDestinationFor(
    const std::string& account, const client::AddressKeys& keys)
{
    std::error_code ignored;
    fs::remove(keyFileFor(account), ignored);
    return serveDestinationFor(account, keys);
}

std::string ServerSide::destination(const std::string& account) const
{
    {
        const std::lock_guard<std::mutex> lock(expiresMutex_);
        if (destinationExpires_.count(account) == 0) {
            return {};
        }
    }
    return destinations_->assignmentFor(account, nowSeconds()).dest;
}

bool ServerSide::servesLocally(const std::string& destination) const
{
    if (destination.empty() || destinations_ == nullptr) {
        return false;
    }
    return destinations_->directTargetFor(destination).has_value();
}

std::shared_ptr<client::DeliveryStream> ServerSide::deliverLocally(
    const std::string& toDest, const std::string& fromDest)
{
    const std::shared_ptr<LocalPipe> pipe = std::make_shared<LocalPipe>();
    std::jthread serving([this, pipe, toDest, fromDest]() {
        LocalServerEnd end(pipe);
        try {
            if (!destinations_->serveDirect(toDest, fromDest, end)) {
                log::warn("a local delivery found no account serving {}", toDest);
            }
        } catch (const std::exception& error) {
            log::warn("a local delivery to {} broke off: {}", toDest, error.what());
        }
        pipe->close();
    });
    return std::make_shared<LocalDeliveryStream>(pipe, std::move(serving));
}

void ServerSide::takeDown(const std::string& account)
{
    {
        const std::lock_guard<std::mutex> lock(expiresMutex_);
        destinationExpires_.erase(account);
    }
    destinations_->forget(account);
}

void ServerSide::forget(const std::string& account)
{
    {
        const std::lock_guard<std::mutex> lock(expiresMutex_);
        destinationExpires_.erase(account);
    }
    destinations_->forget(account);
    storage_->forgetUser(account);
    std::error_code ignored;
    fs::remove(keyFileFor(account), ignored);
}

}  // namespace bazarish::bot
