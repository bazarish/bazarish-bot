// Bazarish project (c) 2026
#pragma once

#include "FileRules.hpp"
#include "GroupEngine.hpp"
#include "SeederEngine.hpp"
#include "ServerSide.hpp"
#include "Settings.hpp"
#include "Transcript.hpp"
#include "Transfers.hpp"

#include <FileTransfer.hpp>
#include <LoginSigner.hpp>
#include <MailWaitGate.hpp>
#include <Session.hpp>

#include <bazarish/Bytes.hpp>

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <stop_token>
#include <string>
#include <thread>
#include <vector>

namespace bazarish::bot {

struct Wakeup {
    void wake();

    std::mutex mutex;
    std::condition_variable changed;
    std::uint64_t events = 0;
};

class Account {
public:
    using ServerSideFn = std::function<ServerSide&()>;

    Account(std::string id, std::filesystem::path accountFile, Settings& settings,
        ServerSideFn serverSide);
    ~Account();

    Account(const Account&) = delete;
    Account& operator=(const Account&) = delete;

    const std::string& id() const { return id_; }
    bool running() const;
    void awaitRunning(const std::stop_token& stop) const;
    bool live() const;
    std::string status() const;

    void open();
    void close();
    void closeOnServer();
    void storageFailed(const std::string& reason);
    const std::filesystem::path& file() const { return accountFile_; }

    Settings::AccountKind kind() const;
    std::shared_ptr<GroupEngine> group() const;
    std::shared_ptr<SeederEngine> seeder() const;
    std::string postToGroup(const std::string& text);

    Bytes exportBundle(const std::string& bundlePassphrase);
    void eraseEndedEpochKeys();


    void rename(const std::string& name);
    void newAddress();
    void setKeepsHistory(bool keeps);

    struct Avatar {
        Bytes data;
        std::string mime;
    };
    void setAvatar(const Bytes& data, const std::string& mime);
    void setStatusText(const std::string& text);
    std::string statusText() const;
    Avatar avatar() const;

    std::string destination() const;
    std::string fingerprint() const;
    std::string displayName() const;
    std::string inviteUri() const;
    Bytes issueCatalogListing(const catalog::ListingParts& parts) const;
    Bytes catalogKeyId() const;

    struct Peer {
        std::string fingerprint;
        std::string name;
        bool pending = false;
        bool accepting = false;
        bool writable = false;
    };
    std::vector<Peer> contacts() const;
    std::vector<Line> conversation(const std::string& peer, std::int64_t before, int limit) const;
    std::vector<Line> chats() const;

    std::string sendText(const std::string& peer, const std::string& text,
        const std::string& replyTo = {}, bool forwarded = false);
    std::string forward(const std::string& fromPeer, const std::string& messageId,
        const std::string& toPeer);
    std::string sendKeyboard(
        const std::string& peer, const std::string& text, const client::InlineKeyboard& keyboard);
    std::string sendPicture(const std::string& peer, const Bytes& bytes, const std::string& name,
        const std::string& mime, const std::string& replyTo = {});
    std::string sendFile(
        const std::string& peer, const std::string& path, const std::string& replyTo = {});
    FileCheck download(
        const std::string& peer, const std::string& messageId, const std::string& path);
    std::vector<Transfer> transfers() const;
    std::optional<Transfer> transfer(const std::string& peer, const std::string& messageId) const;
    bool cancelTransfer(const std::string& peer, const std::string& messageId);
    bool setMenu(const std::string& peer, std::vector<client::BotMenuItem> items);
    void editMessage(const std::string& peer, const std::string& messageId,
        const std::string& text, const std::optional<client::InlineKeyboard>& keyboard);
    void deleteMessage(const std::string& peer, const std::string& messageId);
    void react(
        const std::string& peer, const std::string& messageId, const std::string& emoji);
    void confirmReceipt(const std::string& peer, const std::string& messageId);

    void clearChat(const std::string& peer, bool forEveryone);
    void setChatTimer(const std::string& peer, std::int64_t seconds);
    std::int64_t chatTimer(const std::string& peer) const;
    client::DatabaseFootprint storage() const;
    client::DatabaseFootprint compact();
    std::int64_t trimChat(const std::string& peer, std::int64_t keep);
    std::int64_t trimEveryChat(std::int64_t keep);

    void acceptContact(const std::string& peer);
    void removeContact(const std::string& peer);
    std::string addContact(bool byAlias, const std::string& inviteOrAlias, const std::string& text);

    std::string signLogin(const std::string& challenge) const;

    struct Alias {
        std::string alias;
        std::string word;
        std::int64_t notAfter = 0;
        std::int64_t renewAfter = 0;
        bool resolving = false;
        bool live = false;
        std::uint64_t priceUsd = 0;
    };
    struct AliasCheck {
        bool ok = false;
        std::string note;
    };
    struct AliasDeposit {
        std::string id;
        std::string address;
        bool known = false;
        std::string failure;
        std::int64_t checks = 0;
        std::uint64_t creditedMicroUsd = 0;
        std::uint64_t redeemedMicroUsd = 0;
        std::uint64_t takeableUsd = 0;
        std::uint64_t cellFeeDueUsd = 0;
        std::uint64_t microUsdPerXmr = 0;
        std::int64_t quoteUntil = 0;
    };
    struct AliasGift {
        std::string id;
        std::uint64_t usd = 0;
        std::int64_t at = 0;
        std::int64_t until = 0;
    };
    struct AliasWallet {
        bool ready = false;
        std::uint64_t balanceUsd = 0;
        std::vector<AliasDeposit> deposits;
        std::vector<AliasGift> gifts;
    };
    struct AliasOutcome {
        std::string action;
        std::string subject;
        bool ok = false;
        std::string error;
        std::string code;
        std::uint64_t usd = 0;
        std::uint64_t storageUsd = 0;
    };
    struct Aliases {
        std::vector<Alias> held;
        bool checking = false;
        std::optional<AliasCheck> checked;
        std::optional<AliasWallet> wallet;
        bool renewalShort = false;
        std::string busy;
        std::optional<AliasOutcome> done;
    };
    struct AliasAction {
        std::string action;
        std::string subject;
        std::string code;
        std::uint64_t usd = 0;
        bool on = false;
    };
    Aliases aliases() const;
    void checkAliases();
    bool startAliasAction(const AliasAction& request);
    std::string aliasDepositXmr(const std::string& depositId, std::uint64_t usd) const;

    struct PendingRouting {
        std::vector<std::string> contacts;
        bool registry = false;
    };
    PendingRouting pendingRouting() const;
    void retryRouting(const std::string& peer);

    std::vector<Event> await(std::int64_t sinceId, int seconds) const;
    std::int64_t lastEventId() const;

private:
    void maintain();
    std::optional<std::int64_t> aliasAttemptAtMs() const;
    void waitForEvents(const client::Session::ContactFetchContext& context);
    void drainMailbox();
    void takeIncoming(const client::IncomingMessage& item);
    void registerAgain();
    bool storeIncoming(const client::IncomingMessage& item);
    void acknowledge(const client::IncomingMessage& item);
    void bringUp();
    void shutDown();
    bool attempt(std::string_view what, const std::function<void()>& work);
    client::TransferEventFn transferHandler(
        const std::shared_ptr<Transfers>& transfers, const std::shared_ptr<Transcript>& transcript);
    client::Session& openSession() const;
    void applyKind(client::Session& session) const;
    // Called under sessionMutex_; the watch itself never takes it.
    using SendFn = std::function<void(client::Session& session, const std::string& id,
        const client::DeliveryWatch& watch, const std::string& after)>;
    std::string sendLine(Line line, const SendFn& send);
    client::DeliveryWatch statusWatch(const std::string& peer, const std::string& messageId);
    GroupLink groupLink(client::RelayFitter fitting);
    SeederLink seederLink();
    void refuseOwnFingerprint(const std::string& peer) const;
    void noteAliases(const client::Session& session);
    client::Session::AliasHold aliasHold();
    void noteAliasWallet(client::Session::AliasWork& work, bool withNewest);
    bool serviceAliases(client::Session::AliasWork& work);
    void startAliasErrand(client::Session::AliasErrandContext context, bool byHand);
    void runAliasErrand(const client::Session::AliasErrandContext& context);
    void runAliasAction(const AliasAction& request);
    AliasOutcome performAliasAction(client::Session::AliasWork& work, const AliasAction& request);

    const std::string id_;
    const std::filesystem::path accountFile_;
    Settings& settings_;
    const ServerSideFn serverSide_;

    mutable std::mutex sessionMutex_;
    std::optional<std::reference_wrapper<ServerSide>> mailbox_;
    std::unique_ptr<client::Session> session_;
    std::shared_ptr<Transcript> transcript_;
    std::shared_ptr<Transfers> transfers_;
    const std::shared_ptr<const client::FileSource> files_ = noFollowFiles();
    std::shared_ptr<GroupEngine> group_;
    std::shared_ptr<SeederEngine> seeder_;

    std::mutex lifecycleMutex_;
    mutable std::mutex stateMutex_;
    mutable std::condition_variable_any statusChanged_;
    std::string fingerprint_;
    std::string name_;
    std::string status_;
    std::shared_ptr<client::LoginSigner> signer_;
    Aliases aliases_;
    std::map<std::string, AliasDeposit> aliasDepositsSeen_;


    std::thread starter_;
    std::thread maintainer_;
    std::thread eventWaiter_;
    client::MailWaitGate mailGate_;
    std::atomic<bool> stopping_{false};
    std::atomic<std::int64_t> lastAliasErrandMs_{0};
    std::int64_t lastRenewalMs_ = 0;
    std::mutex errandMutex_;
    std::mutex aliasWorkMutex_;
    std::thread aliasErrand_;
    std::thread aliasAction_;
    bool aliasActionRunning_ = false;
    bool aliasErrandRunning_ = false;
    bool aliasErrandByHand_ = false;
    std::atomic<bool> aliasesAnswered_{false};
    const std::shared_ptr<Wakeup> wakeup_ = std::make_shared<Wakeup>();
};

}  // namespace bazarish::bot
