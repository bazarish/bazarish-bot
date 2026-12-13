// Bazarish project (c) 2026
#include "Runtime.hpp"

#include "Backup.hpp"

#include <BuildVersion.hpp>
#include <I2pRouter.hpp>

#include <bazarish/Clock.hpp>
#include <bazarish/Log.hpp>
#include <bazarish/ServerDescriptor.hpp>

#include <chrono>
#include <filesystem>
#include <functional>
#include <optional>
#include <stdexcept>
#include <utility>

namespace bazarish::bot {

namespace fs = std::filesystem;

namespace {

constexpr const char* kAccountsDirectory = "accounts";
constexpr const char* kI2pDirectory = "i2p";

}  // namespace

Runtime::Runtime(Config config)
    : config_(std::move(config))
    , settings_(config_.stateDir / "settings.json")
    , manager_(config_.stateDir / kAccountsDirectory)
{
    bazarish::setSelfHostedFacadeOnLoopback(true);
    manager_.discardInterruptedImports();
    for (const client::AccountInfo& info : manager_.list()) {
        const std::lock_guard<std::mutex> lock(accountsMutex_);
        accounts_[info.id] = std::make_shared<Account>(
            info.id, info.file, settings_, [this]() -> ServerSide& { return serverSide(); });
    }
}

std::filesystem::path Runtime::i2pDirectory() const
{
    return config_.stateDir / kI2pDirectory;
}

Runtime::~Runtime()
{
    stop();
}

i2p::Router& Runtime::router()
{
    client::setRouterRole(kRouterRole);
    client::setTunnelPrivacy(settings_.privacy());
    if (settings_.transport() == Settings::Transport::eSam) {
        client::setSamTransport(settings_.samHost(), settings_.samPort());
    }
    return client::sharedI2pRouter(i2pDirectory());
}

ServerSide& Runtime::serverSide()
{
    const std::lock_guard<std::mutex> lock(hostMutex_);
    if (mailbox_ == nullptr) {
        if (settings_.transport() == Settings::Transport::eSam) {
            log::info("transport: SAM at {}:{}", settings_.samHost(), settings_.samPort());
        } else {
            log::info("transport: a router of our own under {}",
                i2pDirectory().string());
        }
        i2p::Router& shared = router();
        auto mailbox = std::make_unique<ServerSide>(
            config_.stateDir, settings_.privacy(), std::ref(shared));
        mailbox->start();
        mailbox_ = std::move(mailbox);
    }
    return *mailbox_;
}

std::vector<Runtime::Summary> Runtime::accounts() const
{
    std::vector<Summary> summaries;
    const std::lock_guard<std::mutex> lock(accountsMutex_);
    for (const auto& [id, account] : accounts_) {
        Summary summary;
        summary.id = id;
        summary.kind = settings_.kind(id);
        summary.running = account->running();
        summary.status = account->status();
        summary.name = account->displayName();
        summary.fingerprint
            = summary.running ? account->fingerprint() : settings_.fingerprintOf(id);
        summaries.push_back(std::move(summary));
    }
    return summaries;
}

std::shared_ptr<Account> Runtime::account(const std::string& id)
{
    const std::lock_guard<std::mutex> lock(accountsMutex_);
    const auto found = accounts_.find(id);
    if (found == accounts_.end()) {
        throw std::runtime_error("there is no account " + id);
    }
    return found->second;
}

std::shared_ptr<Account> Runtime::accountForToken(const std::string& secret)
{
    const std::optional<ApiToken> token = settings_.tokenFor(secret);
    if (!token) {
        return nullptr;
    }
    const std::lock_guard<std::mutex> lock(accountsMutex_);
    const auto found = accounts_.find(token->account);
    return found == accounts_.end() ? nullptr : found->second;
}

std::string Runtime::adopt(const client::AccountInfo& info, const Settings::AccountKind kind)
{
    const std::string held = settings_.claimFingerprint(info.id, info.fingerprint, kind);
    if (!held.empty()) {
        manager_.remove(info.id);
        throw std::runtime_error("this account is already here as " + held);
    }
    const auto added = std::make_shared<Account>(
        info.id, info.file, settings_, [this]() -> ServerSide& { return serverSide(); });
    {
        const std::lock_guard<std::mutex> lock(accountsMutex_);
        accounts_[info.id] = added;
    }
    log::info("account {} added as a {}", info.id, accountKindName(kind));
    added->open();
    return info.id;
}

std::string Runtime::createAccount(const std::string& name, const Settings::AccountKind kind)
{
    if (kind == Settings::AccountKind::eSeeder && !serverSide().runsTorrents()) {
        throw std::runtime_error("a seeder needs the built-in I2P router: SAM runs no torrents");
    }
    return adopt(manager_.create(name, storedAccountKind(kind)), kind);
}

std::string Runtime::importAccount(const Bytes& bundle, const std::string& bundlePassphrase)
{
    const Settings::AccountKind kind =
        hostedAccountKind(client::Session::bundleKind(bundle, bundlePassphrase));
    return adopt(manager_.import(std::string(), bundle, bundlePassphrase), kind);
}

void Runtime::removeAccount(const std::string& id)
{
    const std::shared_ptr<Account> removed = account(id);
    const bool running = removed->running();
    const std::string fingerprint = running ? removed->fingerprint() : settings_.fingerprintOf(id);
    if (!running && serverSide().holdsAccount(fingerprint)) {
        throw std::runtime_error("open the account first: its server copy is closed from inside it");
    }
    if (running) {
        {
            const std::lock_guard<std::mutex> lock(catalogMutex_);
            if (catalog_ != nullptr) {
                catalog_->withdraw(*removed, true);
            }
        }
        removed->closeOnServer();
    }
    {
        const std::lock_guard<std::mutex> lock(accountsMutex_);
        accounts_.erase(id);
    }
    removed->close();
    serverSide().forget(fingerprint);
    manager_.remove(id);
    settings_.forgetAccount(id);
    log::info("account {} removed", id);
}

void Runtime::openAll()
{
    std::vector<std::shared_ptr<Account>> held;
    {
        const std::lock_guard<std::mutex> lock(accountsMutex_);
        for (const auto& [id, account] : accounts_) {
            held.push_back(account);
        }
    }
    for (const std::shared_ptr<Account>& account : held) {
        if (!settings_.enabled(account->id())) {
            log::info("account {} is switched off", account->id());
            const std::string fingerprint = settings_.fingerprintOf(account->id());
            if (!fingerprint.empty()) {
                serverSide().takeDown(fingerprint);
            }
            continue;
        }
        try {
            account->open();
        } catch (const std::exception& error) {
            log::info("account {} stays closed: {}", account->id(), error.what());
        }
    }
    const std::lock_guard<std::mutex> lock(catalogMutex_);
    if (catalog_ == nullptr) {
        catalog_ = std::make_unique<CatalogHost>(router(), config_.stateDir, settings_, [this]() {
            std::vector<std::shared_ptr<Account>> all;
            const std::lock_guard<std::mutex> held(accountsMutex_);
            for (const auto& [id, account] : accounts_) {
                all.push_back(account);
            }
            return all;
        });
    }
}

void Runtime::stop()
{
    {
        const std::lock_guard<std::mutex> lock(catalogMutex_);
        catalog_.reset();
    }
    std::map<std::string, std::shared_ptr<Account>> closing;
    {
        const std::lock_guard<std::mutex> lock(accountsMutex_);
        closing.swap(accounts_);
    }
    std::vector<std::shared_ptr<Account>> all;
    for (auto& [id, account] : closing) {
        all.push_back(account);
    }
    closeAll(all);
    const std::lock_guard<std::mutex> lock(hostMutex_);
    if (mailbox_) {
        mailbox_->stop();
        mailbox_.reset();
    }
}

void Runtime::closeAll(const std::vector<std::shared_ptr<Account>>& accounts)
{
    std::vector<std::thread> closers;
    for (const std::shared_ptr<Account>& account : accounts) {
        closers.emplace_back([account]() { account->close(); });
    }
    for (std::thread& closer : closers) {
        closer.join();
    }
}

std::int64_t Runtime::uptimeSeconds() const
{
    return std::chrono::duration_cast<std::chrono::seconds>(
        std::chrono::steady_clock::now() - startedAt_)
        .count();
}

Runtime::RouterReport Runtime::routerReport()
{
    RouterReport report;
    report.transport = settings_.transport();
    const std::optional<std::reference_wrapper<i2p::Router>> running = client::sharedI2pRouterIfRunning();
    if (!running.has_value()) {
        return report;
    }
    i2p::Router& engine = running->get();
    report.running = engine.running();
    report.online = report.running && engine.ready();
    report.counted = engine.capabilities().routerCounters;
    if (report.counted) {
        report.inboundTunnels = engine.inboundTunnels();
        report.outboundTunnels = engine.outboundTunnels();
        report.transitTunnels = engine.transitTunnels();
        report.knownRouters = engine.knownRouters();
        report.floodfills = engine.floodfills();
        for (const i2p::TransportPeer& peer : engine.transportPeers()) {
            ++report.connections[peer.transport];
        }
    }
    for (const i2p::LocalDestination& destination : engine.localDestinations()) {
        ++report.destinations;
        report.readyDestinations += destination.ready ? 1 : 0;
    }
    return report;
}

void Runtime::setEnabled(const std::string& id, const bool enabled)
{
    const std::shared_ptr<Account> account = this->account(id);
    settings_.setEnabled(id, enabled);
    log::info("account {} switched {}", id, enabled ? "on" : "off");
    if (enabled) {
        account->open();
        const std::lock_guard<std::mutex> lock(catalogMutex_);
        if (catalog_ != nullptr && settings_.listed(id)) {
            catalog_->relist(account->fingerprint());
        }
        return;
    }
    if (account->running()) {
        const std::lock_guard<std::mutex> lock(catalogMutex_);
        if (catalog_ != nullptr) {
            catalog_->withdraw(*account, false);
        }
    }
    account->close();
    const std::string fingerprint = settings_.fingerprintOf(id);
    if (!fingerprint.empty()) {
        serverSide().takeDown(fingerprint);
    }
}

void Runtime::setListed(const std::string& id, const bool listed)
{
    const std::shared_ptr<Account> account = this->account(id);
    const Settings::AccountKind kind = settings_.kind(id);
    if (kind != Settings::AccountKind::eBot && kind != Settings::AccountKind::eGroup) {
        throw std::runtime_error("only a bot or a group is shown in search");
    }
    settings_.setListed(id, listed);
    log::info("account {} {} search", id, listed ? "is shown in" : "leaves");
    const std::lock_guard<std::mutex> lock(catalogMutex_);
    if (catalog_ == nullptr) {
        return;
    }
    if (listed) {
        catalog_->relist(account->fingerprint());
    } else {
        catalog_->wake();
    }
}

std::optional<std::uint64_t> Runtime::refreshListing(const std::string& id)
{
    const std::shared_ptr<Account> account = this->account(id);
    const std::lock_guard<std::mutex> lock(catalogMutex_);
    if (catalog_ == nullptr) {
        throw std::runtime_error("the catalog is not running");
    }
    return catalog_->refresh(account->fingerprint());
}

std::optional<CatalogHost::Published> Runtime::catalogState(const std::string& fingerprint)
{
    const std::lock_guard<std::mutex> lock(catalogMutex_);
    if (catalog_ == nullptr) {
        return std::nullopt;
    }
    return catalog_->published(fingerprint);
}

void Runtime::quiesced(const std::function<void()>& work)
{
    const std::lock_guard<std::mutex> maintenance(maintenanceMutex_);
    std::vector<std::shared_ptr<Account>> all;
    {
        const std::lock_guard<std::mutex> lock(accountsMutex_);
        for (const auto& [id, account] : accounts_) {
            all.push_back(account);
        }
    }
    std::vector<std::shared_ptr<Account>> wereOpen;
    for (const std::shared_ptr<Account>& account : all) {
        if (account->live()) {
            wereOpen.push_back(account);
        }
    }
    closeAll(all);
    const auto reopen = [&wereOpen]() {
        for (const std::shared_ptr<Account>& account : wereOpen) {
            account->open();
        }
    };
    try {
        work();
    } catch (...) {
        reopen();
        throw;
    }
    reopen();
}

Bytes Runtime::exportEverything()
{
    Bytes archive;
    quiesced([this, &archive]() {
        std::vector<std::shared_ptr<Account>> all;
        {
            const std::lock_guard<std::mutex> lock(accountsMutex_);
            for (const auto& [id, account] : accounts_) {
                all.push_back(account);
            }
        }
        for (const std::shared_ptr<Account>& account : all) {
            account->eraseEndedEpochKeys();
        }
        archive = exportBackup(config_.stateDir, config_.path, kBuildVersion, nowSeconds());
    });
    return archive;
}

}  // namespace bazarish::bot
