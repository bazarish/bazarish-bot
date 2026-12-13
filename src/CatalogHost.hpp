// Bazarish project (c) 2026
#pragma once

#include "Account.hpp"
#include "Settings.hpp"

#include <bazarish/CatalogNode.hpp>
#include <bazarish/CatalogStore.hpp>
#include <bazarish/I2p.hpp>

#include <condition_variable>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

namespace bazarish::bot {

class CatalogHost {
public:
    using AccountList = std::function<std::vector<std::shared_ptr<Account>>()>;

    struct Published {
        std::uint64_t seq = 0;
        std::uint64_t issuedAt = 0;
        std::uint64_t nonce = 0;
        std::uint64_t republishAt = 0;
        std::uint64_t retryAt = 0;
        std::string content;
        bool removed = false;
        std::size_t takenBy = 0;
        std::string note;
    };

    CatalogHost(i2p::Router& router, const std::filesystem::path& stateDir, Settings& settings, AccountList accounts);
    ~CatalogHost();
    CatalogHost(const CatalogHost&) = delete;
    CatalogHost& operator=(const CatalogHost&) = delete;

    void wake();
    void stop();
    std::optional<Published> published(const std::string& fingerprint) const;
    std::optional<std::string> nodeAddress() const;

private:
    void run(const std::stop_token& stop);
    void keepNode(bool wanted);
    void serve(Account& account, bool listed, std::uint64_t now, const std::stop_token& stop);
    catalog::ListingBody bodyOf(Account& account, const Published& held, std::uint64_t now) const;
    std::vector<Bytes> proveAliases(catalog::ListingBody& body, std::uint64_t now);
    std::vector<catalog::PublishAnswer> send(const Bytes& wire, std::uint64_t now);
    void mineStronger(Account& account, const Bytes& wire, const catalog::Floor& floor, Published& held,
        std::uint64_t now, const std::stop_token& stop);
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
    std::unique_ptr<catalog::CatalogNode> node_;
    std::jthread worker_;
};

}  // namespace bazarish::bot
