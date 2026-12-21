// Bazarish project (c) 2026
#pragma once

#include "Admins.hpp"
#include <I2pFront.hpp>
#include "Runtime.hpp"

#include <bazarish/HttpServer.hpp>
#include <bazarish/PortalSession.hpp>
#include <bazarish/SealedPeer.hpp>
#include <bazarish/WebAssets.hpp>

#include <nlohmann/json.hpp>

#include <atomic>
#include <functional>
#include <list>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

namespace bazarish::bot {

inline constexpr std::size_t kMaxHeldPolls = 64;
inline constexpr std::size_t kMaxHeldPollsPerAccount = 4;

std::optional<std::string> pollRefusal(std::size_t heldByAccount, std::size_t heldByHost);
std::vector<std::string> cookieValues(const std::string& header, const std::string& name);

class HttpFace {
public:
    HttpFace(Runtime& runtime, std::filesystem::path assets);
    ~HttpFace();

    int start();
    int managePort() const { return managePort_; }
    std::string manageAddress() const;
    std::string manageKeyFingerprint() const;
    void stop();
    void onRestoreReady(std::function<void()> restore) { restoreReady_ = std::move(restore); }
    void onRestartAsked(std::function<void()> restart) { restartAsked_ = std::move(restart); }

private:
    enum class Face { eBrowser, eI2p };

    struct ApiFront {
        std::unique_ptr<http::Server> server;
        std::unique_ptr<server::I2pFront> front;
    };

    void apiRoutes(http::Server& server, const std::string& onlyAccount);
    void openApiFront(const std::string& account, const i2p::Keys& keys);
    void closeApiFront(const std::string& account);
    std::string apiAddressOf(const std::string& account);
    nlohmann::json catalogJson(Account& account);
    void operatorRoutes(http::Server& server, Face face);
    void accountRoutes(http::Server& server, Face face);
    std::shared_ptr<Account> accountForToken(const http::Request& request) const;
    std::optional<std::string> admitted(Face face, const http::Request& request);
    bool localTokenGiven(const http::Request& request) const;
    std::optional<http::Response> answerEvents(const std::shared_ptr<Account>& account,
        const http::Request& request, http::Responder respond);
    void reapPolls(bool all);

    struct Poll {
        std::thread thread;
        std::shared_ptr<std::atomic<bool>> done;
        std::string account;
    };

    Runtime& runtime_;
    Admins admins_;
    WebAssets assets_;
    service::PortalSession sessions_;
    std::unique_ptr<http::Server> server_;
    std::shared_ptr<const peer::NodeKey> manageKey_;
    std::unique_ptr<http::Server> manageRoutes_;
    std::unique_ptr<http::Server> manageServer_;
    std::unique_ptr<server::I2pFront> front_;
    std::mutex apiAddressMutex_;
    std::mutex apiFrontsMutex_;
    std::map<std::string, ApiFront> apiFronts_;
    auth::ReplayCache replay_;
    std::string localToken_;
    int managePort_ = 0;
    std::function<void()> restoreReady_;
    std::function<void()> restartAsked_;
    std::mutex pollsMutex_;
    std::list<Poll> polls_;
};

}  // namespace bazarish::bot
