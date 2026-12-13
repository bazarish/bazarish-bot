// Bazarish project (c) 2026
#pragma once

#include "Account.hpp"
#include "CatalogHost.hpp"
#include "Config.hpp"
#include "ServerSide.hpp"
#include "Settings.hpp"

#include <AccountManager.hpp>

#include <bazarish/Bytes.hpp>
#include <bazarish/I2p.hpp>

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace bazarish::bot {

// Picks only what a new i2pd.conf holds; the file decides from then on.
inline constexpr i2p::Role kRouterRole = i2p::Role::eServer;

class Runtime {
public:
    explicit Runtime(Config config);
    ~Runtime();

    Runtime(const Runtime&) = delete;
    Runtime& operator=(const Runtime&) = delete;

    const Config& config() const { return config_; }
    Settings& settings() { return settings_; }
    std::filesystem::path i2pDirectory() const;

    struct Summary {
        std::string id;
        std::string name;
        std::string fingerprint;
        Settings::AccountKind kind = Settings::AccountKind::eBot;
        bool running = false;
        std::string status;
    };
    std::vector<Summary> accounts() const;

    std::shared_ptr<Account> account(const std::string& id);
    std::shared_ptr<Account> accountForToken(const std::string& secret);

    std::string createAccount(const std::string& name, Settings::AccountKind kind);
    std::string importAccount(const Bytes& bundle, const std::string& bundlePassphrase);
    void removeAccount(const std::string& id);

    void openAll();
    void stop();

    std::int64_t uptimeSeconds() const;
    struct RouterReport {
        Settings::Transport transport = Settings::Transport::eEmbedded;
        bool running = false;
        bool online = false;
        bool counted = false;
        int inboundTunnels = 0;
        int outboundTunnels = 0;
        int transitTunnels = 0;
        int knownRouters = 0;
        int floodfills = 0;
        std::map<std::string, int> connections;
        int destinations = 0;
        int readyDestinations = 0;
    };
    RouterReport routerReport();
    void setEnabled(const std::string& id, bool enabled);
    void setListed(const std::string& id, bool listed);
    std::optional<CatalogHost::Published> catalogState(const std::string& fingerprint);
    std::optional<std::uint64_t> refreshListing(const std::string& id);
    Bytes exportEverything();
    i2p::Router& sharedRouter() { return router(); }

private:
    ServerSide& serverSide();
    i2p::Router& router();
    std::string adopt(const client::AccountInfo& info, Settings::AccountKind kind);
    void quiesced(const std::function<void()>& work);
    void closeAll(const std::vector<std::shared_ptr<Account>>& accounts);

    const std::chrono::steady_clock::time_point startedAt_ = std::chrono::steady_clock::now();
    std::mutex maintenanceMutex_;

    Config config_;
    Settings settings_;
    client::AccountManager manager_;

    std::mutex hostMutex_;
    std::unique_ptr<ServerSide> mailbox_;

    mutable std::mutex accountsMutex_;
    std::map<std::string, std::shared_ptr<Account>> accounts_;

    std::mutex catalogMutex_;
    std::unique_ptr<CatalogHost> catalog_;

};

}  // namespace bazarish::bot
