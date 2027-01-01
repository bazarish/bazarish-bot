// Bazarish project (c) 2026
#include "Account.hpp"
#include "KeyboardRules.hpp"
#include "MenuRules.hpp"

#include <ApiClient.hpp>
#include <KeyedDatabase.hpp>
#include <ServiceSchedule.hpp>
#include <TorrentBuild.hpp>

#include <bazarish/Address.hpp>
#include <bazarish/Bytes.hpp>
#include <bazarish/Clock.hpp>
#include <bazarish/Limits.hpp>
#include <bazarish/Log.hpp>
#include <bazarish/PathText.hpp>
#include <bazarish/RegistryWallet.hpp>

#include <algorithm>
#include <chrono>
#include <exception>
#include <filesystem>
#include <limits>
#include <optional>
#include <stdexcept>
#include <string_view>
#include <utility>

namespace bazarish::bot {

namespace fs = std::filesystem;

namespace {

constexpr int kMaxWaitSeconds = 60;
constexpr const char* kClosed = "closed";
constexpr const char* kStarting = "starting";
constexpr const char* kRunning = "running";
constexpr std::string_view kFailedPrefix = "failed: ";
constexpr std::string_view kStorageFailure = "the account stopped, its database takes no writes: ";
constexpr const char* kNotLeftStatus = "failed: this message did not leave this device";
constexpr std::int64_t kMaxKeptLines = std::numeric_limits<int>::max();

int keptLines(const std::int64_t keep)
{
    if (keep < 0 || keep > kMaxKeptLines) {
        std::string problem = "\"keep\" is a whole number from 0 to ";
        problem += std::to_string(kMaxKeptLines);
        throw std::invalid_argument(problem);
    }
    return static_cast<int>(keep);
}

std::size_t liveAliases(const client::Session& session)
{
    const std::vector<client::Session::AliasHolding> held = session.aliasNames();
    return static_cast<std::size_t>(std::count_if(held.begin(), held.end(),
        [](const client::Session::AliasHolding& holding) { return holding.bound && holding.live; }));
}

constexpr std::int64_t kSecondsPerDay = 24 * 3600;
constexpr std::int64_t kRenewalNoticeDays = 30;
constexpr std::uint64_t kAliasTermYears = 1;

constexpr std::string_view kAliasRefresh = "refresh";
constexpr std::string_view kAliasPoint = "point";
constexpr std::string_view kDepositOpen = "deposit.open";
constexpr std::string_view kDepositQuote = "deposit.quote";
constexpr std::string_view kDepositCheck = "deposit.check";
constexpr std::string_view kDepositRedeem = "deposit.redeem";
constexpr std::string_view kDepositRemove = "deposit.remove";
constexpr std::string_view kAliasBuy = "buy";
constexpr std::string_view kAliasRenew = "renew";
constexpr std::string_view kAliasReceive = "receive";
constexpr std::string_view kAliasOffer = "offer";
constexpr std::string_view kAliasAccept = "accept";
constexpr std::string_view kTokensGive = "tokens.give";
constexpr std::string_view kTokensTake = "tokens.take";
constexpr std::string_view kCellMake = "cell.make";
constexpr std::string_view kGiftCode = "gift.code";
constexpr std::string_view kGiftReturn = "gift.return";

bool renewalShort(
    const std::vector<Account::Alias>& held, const std::optional<Account::AliasWallet>& wallet)
{
    if (!wallet.has_value()) {
        return false;
    }
    const std::int64_t renewingBy = nowSeconds() + kRenewalNoticeDays * kSecondsPerDay;
    std::uint64_t due = 0;
    for (const Account::Alias& alias : held) {
        if (alias.notAfter <= renewingBy) {
            due += alias.priceUsd;
        }
    }
    return due > wallet->balanceUsd;
}

void takeDepositState(Account::AliasDeposit& row, const client::Session::AliasDeposit& state)
{
    row.id = state.id;
    row.address = state.address;
    row.known = true;
    row.creditedMicroUsd = state.creditedMicroUsd;
    row.redeemedMicroUsd = state.redeemedMicroUsd;
    row.takeableUsd = state.takeableUsd;
    row.cellFeeDueUsd = state.cellFeeDueUsd;
}

void requireAliasQuery(const std::string& typed)
{
    const std::optional<AliasProblem> problem = aliasQueryProblem(typed);
    if (!problem.has_value()) {
        return;
    }
    switch (*problem) {
    case AliasProblem::eNameLength:
        throw std::invalid_argument("an alias is " + std::to_string(kAliasMinLength) + " to "
            + std::to_string(kAliasMaxLength) + " characters long");
    case AliasProblem::eNameChars:
        throw std::invalid_argument("an alias holds only Latin letters and digits");
    case AliasProblem::eWordLength:
    case AliasProblem::eWordChars:
    case AliasProblem::eWordEmpty:
        throw std::invalid_argument("the word after the dash is 1 to "
            + std::to_string(kAliasWordMaxLength) + " Latin letters and digits");
    }
    throw std::logic_error("unknown alias problem");
}

void requireField(const std::string& value, const std::string_view field, const std::string_view action)
{
    if (value.empty()) {
        throw std::invalid_argument(
            "\"" + std::string(action) + "\" needs \"" + std::string(field) + "\"");
    }
}

void checkAliasAction(const Account::AliasAction& request)
{
    const std::string& action = request.action;
    if (action == kAliasRefresh || action == kDepositOpen || action == kCellMake) {
        return;
    }
    if (action == kAliasPoint || action == kAliasRenew || action == kDepositQuote || action == kDepositCheck
        || action == kDepositRedeem || action == kDepositRemove || action == kGiftCode
        || action == kGiftReturn) {
        requireField(request.subject, "subject", action);
        return;
    }
    if (action == kAliasBuy || action == kAliasReceive) {
        requireField(request.subject, "subject", action);
        requireAliasQuery(request.subject);
        return;
    }
    if (action == kAliasOffer || action == kAliasAccept) {
        requireField(request.subject, "subject", action);
        requireField(request.code, "code", action);
        if (action == kAliasAccept) {
            requireAliasQuery(request.subject);
        }
        return;
    }
    if (action == kTokensGive) {
        if (request.usd == 0) {
            throw std::invalid_argument("\"tokens.give\" needs \"usd\", whole dollars above zero");
        }
        return;
    }
    if (action == kTokensTake) {
        requireField(request.code, "code", action);
        return;
    }
    throw std::invalid_argument("unknown alias action \"" + action + "\"");
}

}  // namespace

Account::Account(
    std::string id, fs::path accountFile, Settings& settings, ServerSideFn serverSide)
    : id_(std::move(id))
    , accountFile_(std::move(accountFile))
    , settings_(settings)
    , serverSide_(std::move(serverSide))
    , status_(kClosed)
{
}

Account::~Account()
{
    close();
}

bool Account::running() const
{
    const std::lock_guard<std::mutex> lock(stateMutex_);
    return status_ == kRunning;
}

void Account::awaitRunning(const std::stop_token& stop) const
{
    std::unique_lock<std::mutex> lock(stateMutex_);
    statusChanged_.wait(lock, stop,
        [this]() { return status_ == kRunning || status_.starts_with(kFailedPrefix); });
    if (status_.starts_with(kFailedPrefix)) {
        throw std::runtime_error("account " + id_ + " did not come up: "
            + status_.substr(kFailedPrefix.size()));
    }
}

bool Account::live() const
{
    const std::lock_guard<std::mutex> lock(stateMutex_);
    return status_ == kRunning || status_ == kStarting;
}

std::string Account::status() const
{
    const std::lock_guard<std::mutex> lock(stateMutex_);
    return status_;
}

client::TransferEventFn Account::transferHandler(
    const std::shared_ptr<Transfers>& transfers, const std::shared_ptr<Transcript>& transcript)
{
    return [this, transfers, transcript](const client::TransferEvent& event) {
        const std::optional<Transfer> moved = transfers->note(event);
        if (!moved.has_value()) {
            return;
        }
        try {
            if (!moved->outgoing && moved->state == transferStateName(client::TransferState::eDone)) {
                transcript->keepFileAt(moved->peer, moved->messageId, moved->path);
            }
            transcript->noteTransfer(moved->peer, moved->messageId, moved->state);
        } catch (const client::StorageError& error) {
            storageFailed(error.what());
        }
        wakeup_->wake();
    };
}

void Account::storageFailed(const std::string& reason)
{
    {
        const std::lock_guard<std::mutex> lock(stateMutex_);
        if (status_ != kRunning && status_ != kStarting) {
            return;
        }
        status_ = std::string(kFailedPrefix) + std::string(kStorageFailure) + reason;
    }
    log::error("account {}: {}{}", id_, kStorageFailure, reason);
    statusChanged_.notify_all();
    wakeup_->wake();
}

bool Account::attempt(const std::string_view what, const std::function<void()>& work)
{
    try {
        work();
        return true;
    } catch (const client::StorageError& error) {
        storageFailed(error.what());
    } catch (const std::exception& error) {
        log::warn("account {}: {}: {}", id_, what, error.what());
    }
    return false;
}

void Account::open()
{
    const std::lock_guard<std::mutex> lifecycle(lifecycleMutex_);
    if (live()) {
        return;
    }
    shutDown();
    {
        const std::lock_guard<std::mutex> lock(stateMutex_);
        status_ = kStarting;
    }
    stopping_ = false;
    mailGate_.restart();
    starter_ = std::thread([this]() {
        try {
            bringUp();
        } catch (const std::exception& error) {
            log::error("account {}: cannot bring it up: {}", id_, error.what());
            {
                const std::lock_guard<std::mutex> lock(stateMutex_);
                status_ = std::string(kFailedPrefix) + error.what();
            }
            statusChanged_.notify_all();
        }
    });
}

void Account::bringUp()
{
    ServerSide& mailbox = serverSide_();
    log::info("account {}: opening", id_);
    if (client::Session::storedKind(accountFile_, std::string{})
        != storedAccountKind(settings_.kind(id_))) {
        throw std::runtime_error("this account was created as another kind of account");
    }
    std::unique_ptr<client::Session> session = client::Session::open(accountFile_);
    applyKind(*session);
    session->setDeviceSync(false);
    const std::string fingerprint = session->fingerprint();
    settings_.rememberAccount(id_, fingerprint, settings_.kind(id_));
    mailbox.admit(fingerprint);

    const std::string destination = mailbox.serveDestinationFor(fingerprint, session->addressKeys());
    log::info("account {}: destination {}", id_,
        destination.empty() ? "still building" : destination);

    client::ServerEndpoint endpoint;
    endpoint.serverFingerprint = mailbox.fingerprint();
    endpoint.facades.push_back(client::Facade{mailbox.host(), mailbox.port()});
    session->connectServer(endpoint);
    session->await(session->registerSelfHosted(destination));
    client::Session::LocalRoutes routes;
    routes.serves = [serverSide = serverSide_](const std::string& toDest) {
        return serverSide().servesLocally(toDest);
    };
    routes.open = [serverSide = serverSide_, fingerprint](const std::string& toDest) {
        ServerSide& side = serverSide();
        return side.deliverLocally(toDest, side.destination(fingerprint));
    };
    session->setLocalRoutes(std::move(routes));
    session->setAcceptCalls(false);
    log::info("account {}: registered and up", id_);
    const client::Session::ContactFetchContext waiterContext = session->contactFetchContext();
    const std::shared_ptr<client::LoginSigner> signer = session->loginSigner();
    noteAliases(*session);

    auto transcript
        = std::make_shared<Transcript>(accountFile_, fingerprint, settings_.keepsHistory(id_));
    if (!settings_.keepsHistory(id_)) {
        (void)transcript->trimEveryChat(0);
    }
    auto transfers = std::make_shared<Transfers>();
    session->setFileSource(files_);
    session->setTransferHandler(transferHandler(transfers, transcript));
    session->onServerAnswered([this]() { mailGate_.serverAnswered(); });
    session->onCourierNews([wakeup = wakeup_]() { wakeup->wake(); });
    session->openOutboxWhenAnswered(mailGate_);
    std::shared_ptr<GroupEngine> group;
    if (settings_.kind(id_) == Settings::AccountKind::eGroup) {
        group = std::make_shared<GroupEngine>(
            accountFile_, groupLink(session->relayFitter()), []() { return nowMillis(); });
        session->setGroupBlockSource(
            [engine = std::weak_ptr<GroupEngine>(group)](const std::string& peer) {
                const std::shared_ptr<GroupEngine> held = engine.lock();
                if (held == nullptr) {
                    throw std::runtime_error("the group is closed");
                }
                return held->blockFor(peer);
            });
        group->setKeepsHistory(settings_.keepsHistory(id_));
    }
    std::shared_ptr<SeederEngine> seeder;
    if (settings_.kind(id_) == Settings::AccountKind::eSeeder) {
        seeder = std::make_shared<SeederEngine>(accountFile_, seederLink(), []() { return nowMillis(); });
    }

    lastAliasErrandMs_ = 0;
    lastRenewalMs_ = 0;
    aliasesAnswered_ = false;
    {
        const std::lock_guard<std::mutex> lock(stateMutex_);
        fingerprint_ = fingerprint;
        name_ = session->displayName();
        signer_ = signer;
    }
    std::shared_ptr<GroupEngine> started;
    std::shared_ptr<SeederEngine> seeding;
    {
        const std::lock_guard<std::mutex> lock(sessionMutex_);
        mailbox_ = std::ref(mailbox);
        session_ = std::move(session);
        transcript_ = std::move(transcript);
        transfers_ = std::move(transfers);
        group_ = std::move(group);
        seeder_ = std::move(seeder);
        started = group_;
        seeding = seeder_;
        for (const client::UnsentRow& row : transcript_->unfinished()) {
            if (!session_->watchDelivery(row.peer, row.e2eId, statusWatch(row.peer, row.e2eId))) {
                transcript_->setStatus(row.peer, row.e2eId, kNotLeftStatus);
            }
        }
    }
    if (started != nullptr) {
        started->start();
    }
    if (seeding != nullptr) {
        seeding->start();
    }
    {
        const std::lock_guard<std::mutex> lock(stateMutex_);
        if (!stopping_ && status_ == kStarting) {
            status_ = kRunning;
        }
    }
    statusChanged_.notify_all();
    maintainer_ = std::thread([this]() { maintain(); });
    eventWaiter_ = std::thread([this, waiterContext]() { waitForEvents(waiterContext); });
}

void Account::close()
{
    const std::lock_guard<std::mutex> lifecycle(lifecycleMutex_);
    shutDown();
}

void Account::shutDown()
{
    {
        const std::lock_guard<std::mutex> lock(wakeup_->mutex);
        stopping_ = true;
    }
    mailGate_.stop();
    {
        const std::lock_guard<std::mutex> lock(sessionMutex_);
        if (mailbox_.has_value() && session_ != nullptr) {
            mailbox_->get().endMailWait(session_->fingerprint());
        }
        // A held wait has no end of its own: only its link going down ends it.
        if (session_ != nullptr) {
            session_->releaseI2pLinks();
            session_->stopRegistryWork();
        }
    }
    if (starter_.joinable()) {
        starter_.join();
    }
    wakeup_->wake();
    if (maintainer_.joinable()) {
        maintainer_.join();
    }
    if (eventWaiter_.joinable()) {
        eventWaiter_.join();
    }
    std::thread errand;
    std::thread action;
    {
        const std::lock_guard<std::mutex> lock(errandMutex_);
        errand = std::move(aliasErrand_);
        action = std::move(aliasAction_);
    }
    if (errand.joinable()) {
        errand.join();
    }
    if (action.joinable()) {
        action.join();
    }
    std::shared_ptr<GroupEngine> group;
    {
        const std::lock_guard<std::mutex> lock(sessionMutex_);
        group = group_;
    }
    if (group != nullptr) {
        group->stop();
    }
    std::shared_ptr<SeederEngine> seeder;
    {
        const std::lock_guard<std::mutex> lock(sessionMutex_);
        seeder = seeder_;
    }
    if (seeder != nullptr) {
        seeder->stop();
    }
    std::unique_ptr<client::Session> session;
    {
        const std::lock_guard<std::mutex> lock(stateMutex_);
        if (status_ == kRunning || status_ == kStarting) {
            status_ = kClosed;
        }
        signer_.reset();
        aliases_ = {};
        aliasDepositsSeen_.clear();
    }
    {
        const std::lock_guard<std::mutex> lock(sessionMutex_);
        session = std::move(session_);
        transcript_.reset();
        transfers_.reset();
    }
    session.reset();
    {
        const std::lock_guard<std::mutex> lock(sessionMutex_);
        group_.reset();
        seeder_.reset();
    }
}

GroupLink Account::groupLink(client::RelayFitter fitting)
{
    const auto watching = [](GroupLink::Outcome done) {
        client::DeliveryWatch watch;
        watch.onOutcome = std::move(done);
        return watch;
    };
    GroupLink link;
    link.accept = [this](const std::string& peer) {
        const std::lock_guard<std::mutex> lock(sessionMutex_);
        openSession().acceptContactRequest(peer);
    };
    link.tell = [this, watching](const std::string& peer, const std::string& text,
                    const client::InlineKeyboard& keyboard, GroupLink::Outcome done) {
        const std::string id = client::newMessageId();
        const std::lock_guard<std::mutex> lock(sessionMutex_);
        if (keyboard.empty()) {
            openSession().sendMessage(peer, text, id, watching(std::move(done)));
        } else {
            openSession().sendInteractive(peer, text, keyboard, id, watching(std::move(done)));
        }
        return id;
    };
    link.retell = [this](const std::string& peer, const std::string& id, const std::string& text,
                      const client::InlineKeyboard& keyboard) {
        const std::lock_guard<std::mutex> lock(sessionMutex_);
        openSession().sendEdit(peer, id, text, keyboard);
    };
    link.relay = [this](const std::string& peer, const std::vector<client::RelayedPost>& posts,
                     client::DeliveryWatch watch) {
        const std::lock_guard<std::mutex> lock(sessionMutex_);
        openSession().relayPosts(peer, posts, watch);
    };
    link.receipt = [this](const std::string& peer, const std::string& messageId) {
        const std::lock_guard<std::mutex> lock(sessionMutex_);
        openSession().sendReceipt(peer, messageId);
    };
    link.state = [this, watching](const std::string& peer, GroupLink::Outcome done) {
        const std::lock_guard<std::mutex> lock(sessionMutex_);
        openSession().sendGroupState(peer, watching(std::move(done)));
    };
    link.descriptor = [this](const std::string& peer) {
        const std::lock_guard<std::mutex> lock(sessionMutex_);
        return openSession().contactInviteUri(peer);
    };
    link.name = [this](const std::string& peer) {
        const std::lock_guard<std::mutex> lock(sessionMutex_);
        return openSession().contactDisplayName(peer);
    };
    link.forget = [this](const std::string& peer) {
        const std::lock_guard<std::mutex> lock(sessionMutex_);
        openSession().removeContact(peer);
    };
    link.withdraw = [this](const std::string& peer) {
        const std::lock_guard<std::mutex> lock(sessionMutex_);
        openSession().withdrawDeliveries(peer);
    };
    link.fitting = std::move(fitting);
    link.media = [this](const std::string& id, const std::string& type) {
        const std::lock_guard<std::mutex> lock(sessionMutex_);
        client::Session& session = openSession();
        if (type == client::kTypeImage) {
            return session.picture(id);
        }
        if (type == client::kTypeFile || type == client::kTypeVideo) {
            return session.fileBytes(id);
        }
        return session.voice(id);
    };
    link.askToSeed = [this](const std::string& peer, const std::string& infoHash) {
        const std::lock_guard<std::mutex> lock(sessionMutex_);
        openSession().askToSeed(peer, infoHash);
    };
    link.storageFailed = [this](const std::string& reason) { storageFailed(reason); };
    return link;
}

SeederLink Account::seederLink()
{
    SeederLink link;
    link.accept = [this](const std::string& peer) {
        const std::lock_guard<std::mutex> lock(sessionMutex_);
        openSession().acceptContactRequest(peer);
    };
    link.receipt = [this](const std::string& peer, const std::string& messageId) {
        const std::lock_guard<std::mutex> lock(sessionMutex_);
        openSession().sendReceipt(peer, messageId);
    };
    link.tell = [this](const std::string& peer, const client::SeederState& state) {
        const std::lock_guard<std::mutex> lock(sessionMutex_);
        openSession().sendSeederState(peer, state, client::newMessageId(), {});
    };
    link.askToSeed = [this](const std::string& peer, const std::string& infoHash) {
        const std::lock_guard<std::mutex> lock(sessionMutex_);
        openSession().askToSeed(peer, infoHash);
    };
    link.openHost = [this](const Bytes& keys) {
        const std::lock_guard<std::mutex> lock(sessionMutex_);
        return openSession().openSeedHost(keys);
    };
    link.forget = [this](const std::string& peer) {
        const std::lock_guard<std::mutex> lock(sessionMutex_);
        openSession().removeContact(peer);
    };
    link.storageFailed = [this](const std::string& reason) { storageFailed(reason); };
    return link;
}

std::shared_ptr<SeederEngine> Account::seeder() const
{
    const std::lock_guard<std::mutex> lock(sessionMutex_);
    if (seeder_ == nullptr) {
        throw std::runtime_error("this account is not a seeder, or it is not open");
    }
    return seeder_;
}

std::string Account::postToGroup(const std::string& text)
{
    const std::string id = client::newMessageId();
    group()->hostPost(id, text);
    return id;
}

std::shared_ptr<GroupEngine> Account::group() const
{
    const std::lock_guard<std::mutex> lock(sessionMutex_);
    if (group_ == nullptr) {
        throw std::runtime_error("this account is not a group, or it is not open");
    }
    return group_;
}

void Account::closeOnServer()
{
    const std::lock_guard<std::mutex> lock(sessionMutex_);
    openSession().await(openSession().closeAccountOnServer());
}

Settings::AccountKind Account::kind() const
{
    return settings_.kind(id_);
}

void Account::applyKind(client::Session& session) const
{
    const bool group = settings_.kind(id_) == Settings::AccountKind::eGroup;
    session.setOutboundAddressing(group ? client::OutboundAddressing::eOneForAll
                                        : client::OutboundAddressing::eOnePerCorrespondent);
    if (group) {
        session.setDeliveryWorkers(kMaxRelaysInFlight + client::kDeliveryWorkers);
    }
}

Bytes Account::exportBundle(const std::string& bundlePassphrase)
{
    const std::lock_guard<std::mutex> lock(sessionMutex_);
    return openSession().exportAccountBytes(bundlePassphrase);
}

void Account::eraseEndedEpochKeys()
{
    const std::lock_guard<std::mutex> lifecycle(lifecycleMutex_);
    const std::lock_guard<std::mutex> lock(sessionMutex_);
    if (session_ != nullptr) {
        session_->eraseEndedEpochKeys();
        return;
    }
    // A session on its way up erases them as it opens.
    if (live()) {
        return;
    }
    static_cast<void>(client::Session::open(accountFile_, std::string()));
}

void Account::rename(const std::string& name)
{
    {
        const std::lock_guard<std::mutex> lock(sessionMutex_);
        openSession().setDisplayName(name);
    }
    const std::lock_guard<std::mutex> lock(stateMutex_);
    name_ = name;
}

void Account::setKeepsHistory(const bool keeps)
{
    const std::lock_guard<std::mutex> lock(sessionMutex_);
    if (transcript_ == nullptr) {
        return;
    }
    transcript_->setKeepsHistory(keeps);
    if (!keeps) {
        (void)transcript_->trimEveryChat(0);
    }
    if (group_ != nullptr) {
        group_->setKeepsHistory(keeps);
    }
}

void Account::setAvatar(const Bytes& data, const std::string& mime)
{
    const std::lock_guard<std::mutex> lock(sessionMutex_);
    openSession().setAvatar(data, mime);
}

void Account::setStatusText(const std::string& text)
{
    const std::lock_guard<std::mutex> lock(sessionMutex_);
    openSession().setStatus(text);
}

std::string Account::statusText() const
{
    const std::lock_guard<std::mutex> lock(sessionMutex_);
    return openSession().status();
}

Account::Avatar Account::avatar() const
{
    const std::lock_guard<std::mutex> lock(sessionMutex_);
    const client::Session& session = openSession();
    return Avatar{session.avatar(), session.avatarMime()};
}

void Account::newAddress()
{
    const std::lock_guard<std::mutex> lock(sessionMutex_);
    client::Session& session = openSession();
    session.issueAddressKeys();
    const std::string address = mailbox_->get().replaceDestinationFor(fingerprint(), session.addressKeys());
    if (address.empty()) {
        throw std::runtime_error("the mailbox serves no destination for the new address");
    }
    const bool moved = session.await(session.refreshOwnCard());
    log::info("account {}: address replaced, card re-issued with {}", id_, address);
    if (moved) {
        session.announceNewRouting();
        if (session.aliasServicingDue()) {
            startAliasErrand(session.aliasErrandContext(), false);
        }
    }
}

void Account::maintain()
{
    const std::string fingerprint = this->fingerprint();
    while (!stopping_ && running()) {
        std::uint64_t seen = 0;
        {
            const std::lock_guard<std::mutex> lock(wakeup_->mutex);
            seen = wakeup_->events;
        }

        const std::optional<std::int64_t> renewalAt
            = client::cadencedAtMs(client::secondToMs(mailbox_->get().destinationRenewalAt(fingerprint)),
                lastRenewalMs_);
        if (renewalAt.has_value() && nowMillis() >= *renewalAt) {
            lastRenewalMs_ = nowMillis();
            (void)attempt("delegation not re-issued", [this, &fingerprint]() {
                const std::lock_guard<std::mutex> lock(sessionMutex_);
                if (session_ != nullptr) {
                    mailbox_->get().serveDestinationFor(fingerprint, session_->addressKeys());
                    log::info("account {}: delegation re-issued for {}", id_,
                        mailbox_->get().destination(fingerprint));
                }
            });
        }

        const bool flushed = attempt("echoes not flushed, next try on the next event", [this]() {
            const std::lock_guard<std::mutex> lock(sessionMutex_);
            if (session_ != nullptr) {
                session_->flushPendingEchoes();
            }
        });

        const bool sweepDone = attempt("expired messages not removed, next try on the next event", [this]() {
            bool swept = false;
            {
                const std::lock_guard<std::mutex> lock(sessionMutex_);
                swept = transcript_ != nullptr && transcript_->sweepExpired(nowMillis());
            }
            if (swept) {
                wakeup_->wake();
            }
        });

        (void)attempt("alias servicing not started", [this]() {
            std::optional<client::Session::AliasErrandContext> errand;
            {
                const std::lock_guard<std::mutex> lock(sessionMutex_);
                const std::optional<std::int64_t> aliasAt = aliasAttemptAtMs();
                if (aliasAt.has_value() && nowMillis() >= *aliasAt) {
                    errand = session_->aliasErrandContext();
                }
            }
            if (errand) {
                startAliasErrand(std::move(*errand), false);
            }
        });

        std::optional<std::chrono::milliseconds> wait;
        {
            const std::lock_guard<std::mutex> lock(sessionMutex_);
            const std::int64_t now = nowMillis();
            wait = client::waitForSoonest(now,
                {!flushed || session_ == nullptr
                        ? std::nullopt
                        : client::atMsAfter(now, session_->untilNextDue()),
                    !sweepDone || transcript_ == nullptr ? std::nullopt
                                                          : transcript_->nextExpiryAt(),
                    client::cadencedAtMs(
                        client::secondToMs(mailbox_->get().destinationRenewalAt(fingerprint)),
                        lastRenewalMs_),
                    aliasAttemptAtMs()});
        }
        const auto woken = [this, seen]() { return stopping_.load() || wakeup_->events != seen; };
        std::unique_lock<std::mutex> lock(wakeup_->mutex);
        if (wait.has_value()) {
            wakeup_->changed.wait_for(lock, *wait, woken);
        } else {
            wakeup_->changed.wait(lock, woken);
        }
    }
}

std::optional<std::int64_t> Account::aliasAttemptAtMs() const
{
    if (session_ == nullptr) {
        return std::nullopt;
    }
    const std::optional<std::int64_t> dueAtMs = aliasesAnswered_
        ? client::secondToMs(session_->aliasServiceDueAt())
        : std::optional<std::int64_t>(0);
    return client::cadencedAtMs(dueAtMs, lastAliasErrandMs_);
}

Account::PendingRouting Account::pendingRouting() const
{
    const std::lock_guard<std::mutex> lock(sessionMutex_);
    if (session_ == nullptr) {
        return {};
    }
    const client::Session::RoutingFanout queued = session_->routingFanout();
    return {queued.contacts, queued.registry};
}

void Account::retryRouting(const std::string& peer)
{
    const std::lock_guard<std::mutex> lock(sessionMutex_);
    openSession().retryRoutingTo(peer);
}

client::Session& Account::openSession() const
{
    if (session_ == nullptr) {
        throw std::runtime_error("the account is not open");
    }
    return *session_;
}

void Account::waitForEvents(const client::Session::ContactFetchContext& context)
{
    std::unique_ptr<client::Client> waiter;
    bool serverWasDown = false;
    bool answered = false;
    bool drained = false;
    while (!stopping_ && running()) {
        bool draining = false;
        mailGate_.asking();
        try {
            if (waiter == nullptr) {
                waiter = client::Session::makeEventClient(context);
            }
            const std::vector<client::PendingEntry> waiting = client::Session::waitForMail(*waiter,
                answered ? client::Client::MailWait::eHeld : client::Client::MailWait::eAtOnce,
                *context.keptMail, *context.devices);
            if (stopping_ || !running()) {
                return;
            }
            if (!drained || !waiting.empty()) {
                draining = true;
                drainMailbox();
                drained = true;
            }
            answered = true;
            mailGate_.answered();
            if (serverWasDown) {
                log::info("account {}: the server behind the facade answers again", id_);
            }
            serverWasDown = false;
        } catch (const client::StorageError& error) {
            storageFailed(error.what());
            return;
        } catch (const std::exception& error) {
            answered = false;
            log::info("account {}: {} failed: {}", id_, draining ? "taking mail in" : "mail wait", error.what());
            if (draining) {
                // What the server answered to this very pass is no cause for the next one.
                mailGate_.asking();
            }
            if (const auto* refusal = dynamic_cast<const client::ApiError*>(&error);
                refusal != nullptr && refusal->code == ErrorCode::eClientUnregistered) {
                registerAgain();
            }
            const bool serverDown = waiter != nullptr && waiter->serverBehindFacadeDown();
            if (serverDown && !serverWasDown) {
                log::warn("account {}: the facade answers but its server is down", id_);
            }
            serverWasDown = serverDown;
            const client::MailWaitCause cause = serverDown
                ? mailGate_.awaitServer()
                : mailGate_.awaitCause(
                    waiter != nullptr ? waiter->facadeLookups() : client::FacadeLookups{});
            if (cause == client::MailWaitCause::eStopped) {
                return;
            }
            log::info("account {}: asking for mail again: {}", id_,
                client::mailWaitCauseName(cause));
            if (waiter != nullptr) {
                waiter->liftStandOff();
            }
        }
    }
}

void Account::drainMailbox()
{
    std::vector<client::IncomingMessage> arrived;
    {
        const std::lock_guard<std::mutex> lock(sessionMutex_);
        if (session_ == nullptr) {
            return;
        }
        arrived = session_->sync(false);
    }
    std::exception_ptr unacknowledged;
    for (const client::IncomingMessage& item : arrived) {
        try {
            takeIncoming(item);
        } catch (const client::StorageError&) {
            throw;
        } catch (const std::exception& error) {
            log::warn("account {}: a letter that cannot be taken in is dropped: {}", id_, error.what());
        }
        try {
            acknowledge(item);
        } catch (const client::StorageError&) {
            throw;
        } catch (const std::exception&) {
            // error-hiding: allowed - rethrown once every letter is taken in
            unacknowledged = std::current_exception();
        }
    }
    if (unacknowledged != nullptr) {
        std::rethrow_exception(unacknowledged);
    }
}

void Account::takeIncoming(const client::IncomingMessage& item)
{
    std::shared_ptr<GroupEngine> group;
    std::shared_ptr<SeederEngine> seeder;
    {
        const std::lock_guard<std::mutex> lock(sessionMutex_);
        group = group_;
        seeder = seeder_;
    }
    if (group != nullptr) {
        group->onIncoming(item);
        const std::lock_guard<std::mutex> lock(sessionMutex_);
        openSession().dropMedia(item.e2eId);
        return;
    }
    if (seeder != nullptr) {
        seeder->onIncoming(item);
    }
    bool wrote = false;
    {
        const std::lock_guard<std::mutex> lock(sessionMutex_);
        wrote = transcript_ != nullptr && storeIncoming(item);
    }
    if (wrote) {
        wakeup_->wake();
    }
}

void Account::acknowledge(const client::IncomingMessage& item)
{
    const std::lock_guard<std::mutex> lock(sessionMutex_);
    if (session_ != nullptr && !item.pendingId.empty()) {
        session_->await(session_->ackPending(item.pendingId));
    }
}

void Account::registerAgain()
{
    (void)attempt("registering again", [this]() {
        const std::lock_guard<std::mutex> lock(sessionMutex_);
        openSession().await(openSession().registerSelfHosted(mailbox_->get().destination(fingerprint())));
        log::info("account {}: registered again", id_);
        mailGate_.registered();
    });
}

bool Account::storeIncoming(const client::IncomingMessage& item)
{
    const Transcript::Taken taken = transcript_->takeIn(item);
    if (taken.added && !item.sentByUs) {
        const std::optional<client::BotMenu> menu = transcript_->menu(item.fromFingerprint);
        if (owesMenu(menu, item)) {
            openSession().sendMenu(item.fromFingerprint, *menu);
            log::info("account {}: menu {} sent again to {}", id_, menu->id,
                log::redact(item.fromFingerprint));
        }
    }
    if (item.contentType == client::kTypeContactRequest && !item.sentByUs
        && settings_.acceptsContacts(id_)) {
        openSession().acceptContactRequest(item.fromFingerprint);
    }
    return taken.wrote;
}

std::string Account::destination() const
{
    const std::lock_guard<std::mutex> lock(stateMutex_);
    return status_ == kRunning ? mailbox_->get().destination(fingerprint_) : std::string();
}

std::string Account::fingerprint() const
{
    const std::lock_guard<std::mutex> lock(stateMutex_);
    return fingerprint_;
}

void Account::refuseOwnFingerprint(const std::string& peer) const
{
    if (peer == fingerprint()) {
        throw std::invalid_argument("a bot account has no chat with itself");
    }
}

std::string Account::displayName() const
{
    const std::lock_guard<std::mutex> lock(stateMutex_);
    return name_;
}

std::string Account::inviteUri() const
{
    const std::lock_guard<std::mutex> lock(sessionMutex_);
    return openSession().inviteUri();
}

Bytes Account::issueCatalogListing(const catalog::ListingParts& parts) const
{
    const std::lock_guard<std::mutex> lock(sessionMutex_);
    return openSession().issueCatalogListing(parts);
}

Bytes Account::catalogKeyId() const
{
    const std::lock_guard<std::mutex> lock(sessionMutex_);
    return openSession().catalogKeyId();
}

std::vector<Account::Peer> Account::contacts() const
{
    const std::lock_guard<std::mutex> lock(sessionMutex_);
    client::Session& session = openSession();
    std::vector<Peer> peers;
    for (const std::string& fingerprint : session.contactFingerprints()) {
        peers.push_back({fingerprint, session.contactDisplayName(fingerprint),
            session.contactIsPending(fingerprint), session.contactAcceptInFlight(fingerprint),
            session.canWriteTo(fingerprint)});
    }
    return peers;
}

std::vector<Line> Account::conversation(
    const std::string& peer, const std::int64_t before, const int limit) const
{
    const std::lock_guard<std::mutex> lock(sessionMutex_);
    if (transcript_ == nullptr) {
        throw std::runtime_error("the account is not open");
    }
    return transcript_->conversation(peer, before, limit);
}

std::vector<Line> Account::chats() const
{
    const std::lock_guard<std::mutex> lock(sessionMutex_);
    if (transcript_ == nullptr) {
        throw std::runtime_error("the account is not open");
    }
    return transcript_->latestPerPeer();
}

client::DeliveryWatch Account::statusWatch(const std::string& peer, const std::string& messageId)
{
    client::DeliveryWatch watch;
    watch.onOutcome = [this, transcript = std::weak_ptr<Transcript>(transcript_), peer, messageId](
                          const client::OutboundCourier::Outcome& outcome) {
        const std::string status = outcome.stored
            ? std::string("delivered")
            : "failed: "
                + (outcome.errorMessage.empty() ? outcome.errorCode : outcome.errorMessage);
        (void)attempt("a delivery status is not stored", [&]() {
            if (const std::shared_ptr<Transcript> held = transcript.lock()) {
                held->setStatus(peer, messageId, status);
            }
        });
        wakeup_->wake();
    };
    return watch;
}

std::string Account::sendText(const std::string& peer, const std::string& text,
    const std::string& replyTo, const bool forwarded)
{
    Line line;
    line.peer = peer;
    line.type = client::kTypeText;
    line.text = text;
    line.replyTo = replyTo;
    return sendLine(std::move(line),
        [&](client::Session& session, const std::string& id, const client::DeliveryWatch& watch,
            const std::string& after) {
            session.sendMessage(peer, text, id, watch, replyTo, forwarded, after);
        });
}

std::string Account::forward(
    const std::string& fromPeer, const std::string& messageId, const std::string& toPeer)
{
    refuseOwnFingerprint(toPeer);
    std::optional<Line> original;
    {
        const std::lock_guard<std::mutex> lock(sessionMutex_);
        (void)openSession();
        original = transcript_->find(fromPeer, messageId);
    }
    if (!original.has_value()) {
        throw std::invalid_argument("no message " + messageId + " in that conversation");
    }
    if (original->type != "text") {
        throw std::invalid_argument("only a text message can be forwarded");
    }
    return sendText(toPeer, original->text, {}, true);
}

std::string Account::sendKeyboard(
    const std::string& peer, const std::string& text, const client::InlineKeyboard& keyboard)
{
    Line line;
    line.peer = peer;
    line.type = client::kTypeText;
    line.text = text;
    line.keyboard = client::inlineKeyboardJson(keyboard);
    return sendLine(std::move(line),
        [&](client::Session& session, const std::string& id, const client::DeliveryWatch& watch,
            const std::string& after) {
            session.sendInteractive(peer, text, keyboard, id, watch, after);
        });
}

std::string Account::sendPicture(const std::string& peer, const Bytes& bytes,
    const std::string& name, const std::string& mime, const std::string& replyTo)
{
    Line line;
    line.peer = peer;
    line.type = client::kTypeImage;
    line.text = name;
    line.replyTo = replyTo;
    return sendLine(std::move(line),
        [&](client::Session& session, const std::string& id, const client::DeliveryWatch& watch,
            const std::string& after) {
            session.sendPicture(peer, bytes, name, mime, id, watch, replyTo, false, after);
        });
}

std::string Account::sendFile(
    const std::string& peer, const std::string& path, const std::string& replyTo)
{
    Line line;
    line.peer = peer;
    line.type = client::kTypeFile;
    line.text = files_->name(path);
    const std::uintmax_t size = std::filesystem::file_size(pathFromUtf8(path));
    line.file = FileInfo{line.text, size, {}, {}, path};
    line.replyTo = replyTo;
    const bool torrent = size > kMaxMediaBytes || line.text.size() > kMaxMediaNameBytes;
    const std::string key = torrent ? toHex(randomBytes(client::kTorrentKeyBytes)) : std::string();
    return sendLine(std::move(line),
        [&](client::Session& session, const std::string& id, const client::DeliveryWatch& watch,
            const std::string& after) {
            session.sendFile(peer, path, id, watch, replyTo, false, after, {}, key);
        });
}

std::string Account::sendLine(Line line, const SendFn& send)
{
    refuseOwnFingerprint(line.peer);
    line.e2eId = client::newMessageId();
    line.status = "sending";
    line.outgoing = true;
    {
        const std::lock_guard<std::mutex> lock(sessionMutex_);
        client::Session& session = openSession();
        line.sentAt = nowMillis();
        const Transcript::Placement placed = transcript_->placeOutgoing(line.peer, line.sentAt);
        line.orderKey = placed.orderKey;
        send(session, line.e2eId, statusWatch(line.peer, line.e2eId), placed.after);
        transcript_->append(line);
    }
    wakeup_->wake();
    return line.e2eId;
}

FileCheck Account::download(
    const std::string& peer, const std::string& messageId, const std::string& path)
{
    const std::lock_guard<std::mutex> lock(sessionMutex_);
    client::Session& session = openSession();
    const std::optional<Line> line = transcript_->find(peer, messageId);
    if (!line.has_value() || line->outgoing || !line->file.has_value()) {
        return FileCheck{false, kFileMissing, "no file came in the message " + messageId};
    }
    if (transfers_->active(peer, messageId)) {
        return FileCheck{false, kFileInTheWay, "this file is already on its way"};
    }
    transfers_->expect(peer, messageId, path);
    if (const std::optional<Bytes> carried = session.fileBytes(messageId); carried.has_value()) {
        const std::unique_ptr<client::FileOutput> out = openNewTarget(pathFromUtf8(path));
        out->write(*carried);
        out->finish();
        const client::TransferEvent done{messageId, peer, client::TransferState::eDone,
            carried->size(), carried->size(), {}, client::TransferStage::eNone};
        transferHandler(transfers_, transcript_)(done);
        return FileCheck{true, 0, {}};
    }
    try {
        session.requestFile(
            peer, messageId, line->file->sha256, pathFromUtf8(path));
    } catch (const std::exception& error) {
        (void)transfers_->note(client::TransferEvent{messageId, peer,
            client::TransferState::eFailed, 0, 0, error.what(), client::TransferStage::eNone});
        throw;
    }
    return FileCheck{true, 0, {}};
}

std::vector<Transfer> Account::transfers() const
{
    const std::lock_guard<std::mutex> lock(sessionMutex_);
    return transfers_ == nullptr ? std::vector<Transfer>() : transfers_->all();
}

std::optional<Transfer> Account::transfer(
    const std::string& peer, const std::string& messageId) const
{
    const std::lock_guard<std::mutex> lock(sessionMutex_);
    return transfers_ == nullptr ? std::nullopt : transfers_->find(peer, messageId);
}

bool Account::cancelTransfer(const std::string& peer, const std::string& messageId)
{
    const std::lock_guard<std::mutex> lock(sessionMutex_);
    client::Session& session = openSession();
    if (!transfers_->active(peer, messageId)) {
        return false;
    }
    session.cancelTransfer(messageId);
    return true;
}

bool Account::setMenu(const std::string& peer, std::vector<client::BotMenuItem> items)
{
    const std::lock_guard<std::mutex> lock(sessionMutex_);
    client::Session& session = openSession();
    const std::optional<client::BotMenu> menu
        = replacingMenu(transcript_->menu(peer), std::move(items));
    if (!menu) {
        return false;
    }
    session.sendMenu(peer, *menu);
    transcript_->setMenu(peer, *menu);
    return true;
}

void Account::clearChat(const std::string& peer, const bool forEveryone)
{
    {
        const std::lock_guard<std::mutex> lock(sessionMutex_);
        client::Session& session = openSession();
        if (forEveryone) {
            session.sendChatClear(peer);
        }
        transcript_->clearPeer(peer);
    }
    wakeup_->wake();
}

void Account::setChatTimer(const std::string& peer, const std::int64_t seconds)
{
    if (kind() == Settings::AccountKind::eGroup) {
        throw std::invalid_argument("a group carries no auto-delete timer");
    }
    if (!client::isChatTimerChoice(seconds)) {
        throw std::invalid_argument("not an auto-delete timer a chat can carry");
    }
    {
        const std::lock_guard<std::mutex> lock(sessionMutex_);
        openSession().sendChatTimer(peer, seconds);
        transcript_->setTimer(peer, seconds);
    }
    wakeup_->wake();
}

std::int64_t Account::chatTimer(const std::string& peer) const
{
    const std::lock_guard<std::mutex> lock(sessionMutex_);
    if (transcript_ == nullptr) {
        throw std::runtime_error("the account is not open");
    }
    return transcript_->timer(peer);
}

client::DatabaseFootprint Account::storage() const
{
    const std::lock_guard<std::mutex> lock(sessionMutex_);
    if (transcript_ == nullptr) {
        throw std::runtime_error("the account is not open");
    }
    return transcript_->footprint();
}

client::DatabaseFootprint Account::compact()
{
    const std::lock_guard<std::mutex> lock(sessionMutex_);
    if (transcript_ == nullptr) {
        throw std::runtime_error("the account is not open");
    }
    transcript_->rebuild();
    return transcript_->footprint();
}

std::int64_t Account::trimChat(const std::string& peer, const std::int64_t keep)
{
    const int kept = keptLines(keep);
    const std::lock_guard<std::mutex> lock(sessionMutex_);
    if (transcript_ == nullptr) {
        throw std::runtime_error("the account is not open");
    }
    return transcript_->trimChat(peer, kept);
}

std::int64_t Account::trimEveryChat(const std::int64_t keep)
{
    const int kept = keptLines(keep);
    const std::lock_guard<std::mutex> lock(sessionMutex_);
    if (transcript_ == nullptr) {
        throw std::runtime_error("the account is not open");
    }
    return transcript_->trimEveryChat(kept);
}

void Account::acceptContact(const std::string& peer)
{
    const std::lock_guard<std::mutex> lock(sessionMutex_);
    openSession().acceptContactRequest(peer);
}

void Account::removeContact(const std::string& peer)
{
    const std::lock_guard<std::mutex> lock(sessionMutex_);
    openSession().removeContactEverywhere(peer);
}

std::string Account::addContact(
    const bool byAlias, const std::string& inviteOrAlias, const std::string& text)
{
    client::Session::ContactFetchContext context;
    {
        const std::lock_guard<std::mutex> lock(sessionMutex_);
        context = openSession().contactFetchContext();
    }
    const client::Session::ContactCardResolved resolved = client::Session::resolveContactCard(
        context, {byAlias, inviteOrAlias, text, {}}, [](client::Session::CardStep) {});
    if (!resolved.ok) {
        throw std::runtime_error(resolved.error);
    }
    client::DeliveryWatch watch;
    watch.onOutcome = [this, peer = resolved.fingerprint](
                          const client::OutboundCourier::Outcome& outcome) {
        if (!outcome.stored) {
            log::info("account {}: contact request to {} not taken: {}", id_, log::redact(peer),
                outcome.errorMessage.empty() ? outcome.errorCode : outcome.errorMessage);
        }
        (void)attempt("a contact request is not settled", [this, &peer, &outcome]() {
            const std::lock_guard<std::mutex> lock(sessionMutex_);
            if (session_ != nullptr) {
                session_->settleContactRequest(peer, outcome);
            }
        });
    };
    const std::lock_guard<std::mutex> lock(sessionMutex_);
    return openSession().commitContactAdd(resolved, watch);
}

std::string Account::signLogin(const std::string& challenge) const
{
    std::shared_ptr<client::LoginSigner> signer;
    {
        const std::lock_guard<std::mutex> lock(stateMutex_);
        signer = signer_;
    }
    if (signer == nullptr) {
        throw std::runtime_error("the account is not open");
    }
    return signer->sign(challenge);
}

Account::Aliases Account::aliases() const
{
    const std::lock_guard<std::mutex> lock(stateMutex_);
    return aliases_;
}

void Account::noteAliases(const client::Session& session)
{
    std::vector<Alias> held;
    for (const client::Session::AliasHolding& holding : session.aliasNames()) {
        held.push_back({holding.alias, holding.word, holding.notAfter, holding.renewAfter, holding.bound,
            holding.bound && holding.live, client::Session::aliasPriceUsd(holding.alias)});
    }
    const std::lock_guard<std::mutex> lock(stateMutex_);
    aliases_.held = std::move(held);
    aliases_.renewalShort = renewalShort(aliases_.held, aliases_.wallet);
}

void Account::noteAliasWallet(client::Session::AliasWork& work, const bool withNewest)
{
    if (!work.primary()) {
        return;
    }
    AliasWallet wallet;
    wallet.balanceUsd = work.aliasBalanceUsd();
    wallet.ready = work.aliasWalletReady();
    std::vector<client::Session::AliasDeposit> listed = work.aliasDeposits();
    std::reverse(listed.begin(), listed.end());
    std::optional<client::Session::AliasDeposit> newest;
    if (withNewest && !listed.empty()) {
        newest = work.aliasDepositState(listed.front().id);
    }
    for (const client::Session::AliasGift& gift : work.aliasGifts()) {
        wallet.gifts.push_back({gift.id, gift.usd, gift.at, gift.until});
    }
    const std::int64_t now = nowSeconds();
    const std::lock_guard<std::mutex> lock(stateMutex_);
    if (newest.has_value()) {
        AliasDeposit& seen = aliasDepositsSeen_[newest->id];
        takeDepositState(seen, *newest);
    }
    std::map<std::string, AliasDeposit> kept;
    for (const client::Session::AliasDeposit& plain : listed) {
        AliasDeposit row;
        takeDepositState(row, plain);
        row.known = false;
        const auto seen = aliasDepositsSeen_.find(plain.id);
        if (seen != aliasDepositsSeen_.end()) {
            if (seen->second.known) {
                row = seen->second;
            }
            row.failure = seen->second.failure;
            row.checks = seen->second.checks;
            if (seen->second.quoteUntil > now) {
                row.microUsdPerXmr = seen->second.microUsdPerXmr;
                row.quoteUntil = seen->second.quoteUntil;
            } else {
                row.microUsdPerXmr = 0;
                row.quoteUntil = 0;
            }
            kept.insert(*seen);
        }
        wallet.deposits.push_back(row);
    }
    aliasDepositsSeen_ = std::move(kept);
    aliases_.wallet = std::move(wallet);
    aliases_.renewalShort = renewalShort(aliases_.held, aliases_.wallet);
}

client::Session::AliasHold Account::aliasHold()
{
    return [this](const std::function<void(client::Session&)>& step) {
        if (stopping_) {
            throw std::runtime_error("the account is closing");
        }
        const std::lock_guard<std::mutex> lock(sessionMutex_);
        step(openSession());
    };
}

bool Account::serviceAliases(client::Session::AliasWork& work)
{
    try {
        if (work.aliasFinishOpen()) {
            log::info("account {}: alias wallet: unfinished operations settled", id_);
        }
    } catch (const std::exception& error) {
        log::info("account {}: alias wallet operations still unfinished: {}", id_, error.what());
    }
    try {
        if (work.rereadAliasCellIfDue()) {
            log::info("account {}: alias wallet: cell reread after another device wrote it", id_);
        }
    } catch (const std::exception& error) {
        log::info("account {}: alias wallet cell not reread: {}", id_, error.what());
    }
    try {
        (void)work.pushAliasDescriptor();
    } catch (const std::exception& error) {
        log::info("account {}: aliases not updated: {}", id_, error.what());
    }
    try {
        if (const std::size_t exchanged = work.refreshAliasTokens(); exchanged != 0) {
            log::info("account {}: alias wallet: {} tokens moved to the current keys", id_, exchanged);
        }
    } catch (const std::exception& error) {
        log::info("account {}: alias wallet tokens not refreshed: {}", id_, error.what());
    }
    try {
        if (work.writeAliasCellIfDue()) {
            log::info("account {}: alias wallet: cell written", id_);
        }
    } catch (const std::exception& error) {
        log::info("account {}: alias wallet cell not written: {}", id_, error.what());
    }
    try {
        noteAliasWallet(work, false);
    } catch (const std::exception& error) {
        log::info("account {}: alias wallet not read: {}", id_, error.what());
        return false;
    }
    return true;
}

void Account::checkAliases()
{
    client::Session::AliasErrandContext context;
    {
        const std::lock_guard<std::mutex> lock(sessionMutex_);
        context = openSession().aliasErrandContext();
    }
    startAliasErrand(std::move(context), true);
}

bool Account::startAliasAction(const AliasAction& request)
{
    checkAliasAction(request);
    {
        const std::lock_guard<std::mutex> lock(sessionMutex_);
        (void)openSession();
    }
    const std::lock_guard<std::mutex> lock(errandMutex_);
    if (stopping_) {
        throw std::runtime_error("the account is not open");
    }
    if (aliasActionRunning_) {
        return false;
    }
    if (aliasAction_.joinable()) {
        aliasAction_.join();
    }
    aliasActionRunning_ = true;
    {
        const std::lock_guard<std::mutex> held(stateMutex_);
        aliases_.busy = request.action;
        aliases_.done.reset();
    }
    aliasAction_ = std::thread([this, request]() { runAliasAction(request); });
    return true;
}

void Account::runAliasAction(const AliasAction& request)
{
    AliasOutcome outcome;
    outcome.action = request.action;
    outcome.subject = request.subject;
    try {
        const std::lock_guard<std::mutex> lock(aliasWorkMutex_);
        client::Session::AliasWork work(aliasHold());
        outcome = performAliasAction(work, request);
        outcome.ok = true;
    } catch (const std::exception& error) {
        outcome.ok = false;
        outcome.error = error.what();
        log::info("account {}: alias action {} failed: {}", id_, request.action, error.what());
    }
    const std::lock_guard<std::mutex> lock(errandMutex_);
    aliasActionRunning_ = false;
    const std::lock_guard<std::mutex> held(stateMutex_);
    aliases_.busy.clear();
    aliases_.done = std::move(outcome);
}

Account::AliasOutcome Account::performAliasAction(client::Session::AliasWork& work, const AliasAction& request)
{
    AliasOutcome outcome;
    outcome.action = request.action;
    outcome.subject = request.subject;
    bool withNewest = false;
    const std::string& action = request.action;
    if (action == kAliasRefresh) {
        if (work.primary()) {
            (void)work.aliasRereadNow();
            (void)work.settleOfferedAliases();
        }
        withNewest = true;
    } else if (action == kAliasPoint) {
        work.setAliasBinding(request.subject, request.on);
    } else if (action == kDepositOpen) {
        (void)work.aliasOpenDeposit();
        withNewest = true;
    } else if (action == kDepositQuote) {
        const client::Session::AliasQuote quoted = work.aliasDepositQuote(request.subject);
        const std::lock_guard<std::mutex> lock(stateMutex_);
        AliasDeposit& seen = aliasDepositsSeen_[request.subject];
        seen.microUsdPerXmr = quoted.microUsdPerXmr;
        seen.quoteUntil = nowSeconds() + static_cast<std::int64_t>(quoted.seconds);
    } else if (action == kDepositCheck) {
        try {
            const client::Session::AliasDeposit state = work.aliasDepositState(request.subject);
            const std::lock_guard<std::mutex> lock(stateMutex_);
            AliasDeposit& seen = aliasDepositsSeen_[request.subject];
            takeDepositState(seen, state);
            seen.failure.clear();
            ++seen.checks;
        } catch (const std::exception& error) {
            const std::lock_guard<std::mutex> lock(stateMutex_);
            AliasDeposit& seen = aliasDepositsSeen_[request.subject];
            seen.failure = error.what();
            ++seen.checks;
            throw;
        }
    } else if (action == kDepositRedeem) {
        outcome.usd = work.aliasRedeem(request.subject);
        const client::Session::AliasDeposit state = work.aliasDepositState(request.subject);
        const std::lock_guard<std::mutex> lock(stateMutex_);
        aliasDepositsSeen_.clear();
        takeDepositState(aliasDepositsSeen_[request.subject], state);
    } else if (action == kDepositRemove) {
        work.aliasRemoveDeposit(request.subject);
        const std::lock_guard<std::mutex> lock(stateMutex_);
        aliasDepositsSeen_.erase(request.subject);
    } else if (action == kAliasBuy) {
        work.aliasBuy(request.subject, kAliasTermYears);
    } else if (action == kAliasRenew) {
        work.aliasRenew(request.subject, kAliasTermYears);
    } else if (action == kAliasReceive) {
        outcome.code = work.aliasReceivingCode(request.subject);
    } else if (action == kAliasOffer) {
        outcome.code = work.aliasOffer(request.subject, request.code);
    } else if (action == kAliasAccept) {
        work.aliasAccept(request.subject, request.code);
    } else if (action == kTokensGive) {
        outcome.code = work.aliasGiveTokens(request.usd);
        outcome.usd = request.usd;
    } else if (action == kTokensTake) {
        const client::Session::AliasTaken taken = work.aliasTakeTokens(request.code);
        outcome.usd = taken.usd;
        outcome.storageUsd = taken.cellFeeUsd;
    } else if (action == kCellMake) {
        outcome.storageUsd = work.aliasMakeCell();
    } else if (action == kGiftCode) {
        outcome.code = work.aliasGiftCode(request.subject);
    } else if (action == kGiftReturn) {
        outcome.usd = work.aliasTakeBack(request.subject);
    } else {
        throw std::logic_error("an alias action that was not checked");
    }
    aliasHold()([this](const client::Session& session) { noteAliases(session); });
    noteAliasWallet(work, withNewest);
    return outcome;
}

std::string Account::aliasDepositXmr(const std::string& depositId, const std::uint64_t usd) const
{
    if (usd == 0) {
        throw std::invalid_argument("\"usd\" is a whole number of dollars above zero");
    }
    const std::lock_guard<std::mutex> lock(stateMutex_);
    if (!aliases_.wallet.has_value()) {
        throw std::invalid_argument("the alias wallet has not been read yet");
    }
    const auto& deposits = aliases_.wallet->deposits;
    const auto deposit = std::find_if(deposits.begin(), deposits.end(),
        [&depositId](const AliasDeposit& row) { return row.id == depositId; });
    if (deposit == deposits.end()) {
        throw std::invalid_argument("no deposit by that id");
    }
    if (deposit->microUsdPerXmr == 0 || deposit->quoteUntil <= nowSeconds()) {
        throw std::invalid_argument("the deposit has no fixed rate; ask for one first");
    }
    const std::uint64_t piconero = registry::piconeroToPay(usd, deposit->cellFeeDueUsd,
        deposit->creditedMicroUsd - deposit->redeemedMicroUsd, deposit->microUsdPerXmr);
    return piconero == 0 ? std::string() : registry::xmrText(piconero);
}

void Account::startAliasErrand(client::Session::AliasErrandContext context, const bool byHand)
{
    const std::lock_guard<std::mutex> lock(errandMutex_);
    if (stopping_) {
        return;
    }
    if (byHand) {
        aliasErrandByHand_ = true;
        const std::lock_guard<std::mutex> held(stateMutex_);
        aliases_.checked.reset();
    }
    if (aliasErrandRunning_) {
        return;
    }
    if (aliasErrand_.joinable()) {
        aliasErrand_.join();
    }
    aliasErrandRunning_ = true;
    lastAliasErrandMs_ = nowMillis();
    {
        const std::lock_guard<std::mutex> held(stateMutex_);
        aliases_.checking = true;
    }
    aliasErrand_ = std::thread(
        [this, context = std::move(context)]() { runAliasErrand(context); });
}

void Account::runAliasErrand(const client::Session::AliasErrandContext& context)
{
    const client::Session::AliasErrandResult result = client::Session::runAliasErrand(context);
    bool ok = result.ok;
    std::string note = result.error;
    if (result.ok) {
        try {
            const std::lock_guard<std::mutex> lock(aliasWorkMutex_);
            const client::Session::AliasHold hold = aliasHold();
            std::size_t liveBefore = 0;
            hold([&result, &liveBefore](client::Session& session) {
                liveBefore = liveAliases(session);
                session.applyAliasErrand(result);
            });
            client::Session::AliasWork work(hold);
            aliasesAnswered_ = serviceAliases(work);
            hold([this, liveBefore, &ok, &note](const client::Session& session) {
                noteAliases(session);
                if (session.aliasNames().empty()) {
                    note = "No alias is registered to this account";
                } else if (liveAliases(session) > liveBefore) {
                    note = "The aliases now point here";
                } else if (session.aliasUpdatePending()) {
                    ok = false;
                    note = "The registry did not take the update. It will be tried again.";
                } else {
                    note = "The aliases are up to date";
                }
            });
        } catch (const client::StorageError& error) {
            ok = false;
            note = error.what();
            storageFailed(note);
        } catch (const std::exception& error) {
            ok = false;
            note = error.what();
        }
    }
    bool byHand = false;
    {
        const std::lock_guard<std::mutex> lock(errandMutex_);
        byHand = aliasErrandByHand_;
        aliasErrandByHand_ = false;
        aliasErrandRunning_ = false;
        const std::lock_guard<std::mutex> held(stateMutex_);
        aliases_.checking = false;
        if (byHand) {
            aliases_.checked = AliasCheck{ok, note};
        }
    }
    if (!ok && !byHand) {
        log::info("account {}: alias servicing will try again: {}", id_, note);
    }
}

void Account::editMessage(const std::string& peer, const std::string& messageId,
    const std::string& text, const std::optional<client::InlineKeyboard>& keyboard)
{
    {
        const std::lock_guard<std::mutex> lock(sessionMutex_);
        client::Session& session = openSession();
        const std::optional<Line> held = transcript_->find(peer, messageId);
        const client::InlineKeyboard edited
            = editedKeyboard(keyboard, held.has_value() ? held->keyboard : std::string());
        if (!transcript_->applyEdit(peer, messageId, text, storedKeyboard(edited), true)) {
            throw std::runtime_error("no message of ours by that id in this conversation");
        }
        session.sendEdit(peer, messageId, text, edited);
    }
    wakeup_->wake();
}

void Account::deleteMessage(const std::string& peer, const std::string& messageId)
{
    {
        const std::lock_guard<std::mutex> lock(sessionMutex_);
        client::Session& session = openSession();
        if (!transcript_->applyDelete(peer, messageId, true)) {
            throw std::runtime_error("no message of ours by that id in this conversation");
        }
        session.sendDelete(peer, messageId);
    }
    wakeup_->wake();
}

void Account::react(
    const std::string& peer, const std::string& messageId, const std::string& emoji)
{
    {
        const std::lock_guard<std::mutex> lock(sessionMutex_);
        client::Session& session = openSession();
        session.sendReaction(peer, messageId, emoji);
        transcript_->applyReaction(peer, messageId, "me", emoji);
    }
    wakeup_->wake();
}

void Account::confirmReceipt(const std::string& peer, const std::string& messageId)
{
    const std::lock_guard<std::mutex> lock(sessionMutex_);
    openSession().sendReceipt(peer, messageId);
    transcript_->markRead(peer, messageId);
}

std::int64_t Account::lastEventId() const
{
    const std::lock_guard<std::mutex> lock(sessionMutex_);
    return transcript_ == nullptr ? 0 : transcript_->lastEventId();
}

std::vector<Event> Account::await(const std::int64_t sinceId, const int seconds) const
{
    const auto ready = [this, sinceId]() {
        const std::lock_guard<std::mutex> lock(sessionMutex_);
        return transcript_ != nullptr && transcript_->lastEventId() > sinceId;
    };
    const int wait = seconds > kMaxWaitSeconds ? kMaxWaitSeconds : seconds;
    const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(wait < 0 ? 0 : wait);
    while (true) {
        std::uint64_t seen = 0;
        {
            const std::lock_guard<std::mutex> lock(wakeup_->mutex);
            seen = wakeup_->events;
        }
        if (stopping_.load() || ready()) {
            break;
        }
        std::unique_lock<std::mutex> lock(wakeup_->mutex);
        if (!wakeup_->changed.wait_until(lock, until,
                [this, seen]() { return stopping_.load() || wakeup_->events != seen; })) {
            break;
        }
    }
    const std::lock_guard<std::mutex> lock(sessionMutex_);
    if (transcript_ == nullptr) {
        return {};
    }
    return transcript_->since(sinceId);
}

void Wakeup::wake()
{
    {
        const std::lock_guard<std::mutex> lock(mutex);
        ++events;
    }
    changed.notify_all();
}

}  // namespace bazarish::bot
