// Bazarish project (c) 2026
#pragma once

#include "Account.hpp"
#include "Settings.hpp"

#include <bazarish/CatalogNode.hpp>
#include <bazarish/CatalogStore.hpp>
#include <bazarish/I2p.hpp>
#include <bazarish/SealedPeer.hpp>

#include <atomic>
#include <condition_variable>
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

std::string catalogAliasKey(const std::string& alias, const std::string& word);

inline constexpr char kNoNodeAnswered[] = "no catalog node answered";
// One zero byte more is 256 times the work: five would keep a core busy for weeks.
inline constexpr std::size_t kMaxMinedZeroBytes = 4;

std::vector<catalog::PublishAnswer> publishAt(catalog::CatalogStore& store, const std::vector<std::string>& targets,
    const Bytes& wire, std::uint64_t now, const peer::RawAsk& raw, const std::stop_token& stop = {});

std::optional<std::size_t> zeroBytesToGetIn(
    const std::vector<catalog::PublishAnswer>& answers, std::uint64_t aliasWeight);

class CatalogHost {
public:
    using AccountList = std::function<std::vector<std::shared_ptr<Account>>()>;

    struct Published {
        std::uint64_t seq = 0;
        std::uint64_t issuedAt = 0;
        std::uint64_t nonce = 0;
        std::size_t powBytes = 0;
        std::uint64_t republishAt = 0;
        std::uint64_t retryAt = 0;
        std::string content;
        std::string name;
        std::string about;
        std::vector<std::string> aliases;
        bool removed = false;
        std::size_t takenBy = 0;
        std::string note;
        Bytes farewell;
        bool farewellSent = false;
        bool gone = false;
        std::size_t miningBytes = 0;
        std::uint64_t miningSince = 0;
    };

    CatalogHost(i2p::Router& router, const std::filesystem::path& stateDir, Settings& settings, AccountList accounts);
    ~CatalogHost();
    CatalogHost(const CatalogHost&) = delete;
    CatalogHost& operator=(const CatalogHost&) = delete;

    void wake();
    void stop();
    void withdraw(Account& account, bool gone);
    void relist(const std::string& fingerprint);
    std::optional<std::uint64_t> refresh(const std::string& fingerprint);
    std::optional<Published> published(const std::string& fingerprint) const;
    std::optional<std::string> nodeAddress() const;

private:
    void run(const std::stop_token& stop);
    void keepNode(bool wanted);
    struct Mining {
        std::size_t zeroBytes = 0;
        std::uint64_t since = 0;
        std::shared_ptr<std::atomic<bool>> done;
        std::jthread thread;
    };

    void serve(Account& account, bool listed, std::uint64_t now, const std::stop_token& stop);
    void sendFarewells(std::uint64_t now, const std::stop_token& stop);
    void startMining(const Account& account, std::size_t zeroBytes);
    void cancelMining(const std::string& fingerprint);
    void reapMiners();
    catalog::ListingBody bodyOf(Account& account, const Published& held, std::uint64_t now) const;
    std::vector<Bytes> proveAliases(catalog::ListingBody& body, std::uint64_t now, const std::stop_token& stop);
    std::vector<catalog::PublishAnswer> send(const Bytes& wire, std::uint64_t now, const std::stop_token& stop);
    void save() const;

    i2p::Router& router_;
    const std::filesystem::path dir_;
    Settings& settings_;
    const AccountList accounts_;
    catalog::CatalogStore store_;

    mutable std::mutex mutex_;
    std::condition_variable_any wake_;
    bool woken_ = false;
    std::map<std::string, Published> published_;
    std::map<std::string, Mining> miners_;
    std::unique_ptr<catalog::CatalogNode> node_;
    std::jthread worker_;
};

}  // namespace bazarish::bot
