// Bazarish project (c) 2026
#pragma once

#include <bazarish/AccountKind.hpp>
#include <bazarish/I2p.hpp>

#include <cstdint>
#include <filesystem>
#include <map>
#include <set>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

namespace bazarish::bot {

// The SAM port i2pd serves by default.
inline constexpr int kDefaultSamPort = 7656;
inline constexpr const char* kDefaultSamHost = "127.0.0.1";

struct ApiToken {
    std::string account;
    std::string name;
    std::string digest;
    std::int64_t createdAt = 0;
};

struct IssuedToken {
    ApiToken token;
    std::string secret;
};

class Settings {
public:
    explicit Settings(std::filesystem::path file);

    enum class Transport { eEmbedded, eSam };
    enum class AccountKind { eBot, eGroup, eSeeder };

    Transport transport() const;
    std::string samHost() const;
    int samPort() const;
    i2p::Privacy privacy() const;
    void setTransport(Transport transport, std::string samHost, int samPort);
    void setPrivacy(i2p::Privacy privacy);

    std::vector<ApiToken> tokens(const std::string& account) const;
    IssuedToken issueToken(const std::string& account, const std::string& name);
    bool revokeToken(const std::string& account, const std::string& name);
    std::optional<ApiToken> tokenFor(const std::string& secret) const;

    void rememberAccount(const std::string& account, const std::string& fingerprint, AccountKind kind);
    std::string claimFingerprint(
        const std::string& account, const std::string& fingerprint, AccountKind kind);
    std::string fingerprintOf(const std::string& account) const;
    AccountKind kind(const std::string& account) const;
    bool acceptsContacts(const std::string& account) const;
    void setAcceptsContacts(const std::string& account, bool accepts);
    bool enabled(const std::string& account) const;
    void setEnabled(const std::string& account, bool enabled);
    bool keepsHistory(const std::string& account) const;
    void setKeepsHistory(const std::string& account, bool keeps);
    bool listed(const std::string& account) const;
    void setListed(const std::string& account, bool listed);
    std::set<std::string> hiddenAliases(const std::string& account) const;
    void setAliasShown(const std::string& account, const std::string& alias, bool shown);
    std::string apiKeys(const std::string& account) const;
    void setApiKeys(const std::string& account, const std::string& keys);
    void forgetAccount(const std::string& account);

private:
    void load();
    void save() const;

    std::filesystem::path file_;
    mutable std::mutex mutex_;

    Transport transport_ = Transport::eEmbedded;
    std::string samHost_;
    int samPort_ = 0;
    i2p::Privacy privacy_ = i2p::Privacy::eMiddle;
    std::vector<ApiToken> tokens_;
    struct AccountEntry {
        std::string fingerprint;
        AccountKind kind = AccountKind::eBot;
        bool acceptsContacts = false;
        bool enabled = true;
        bool keepsHistory = true;
        std::string apiKeys;
        bool listed = false;
        std::set<std::string> hiddenAliases;
    };
    std::map<std::string, AccountEntry> accounts_;
};

std::string accountKindName(Settings::AccountKind kind);
std::optional<Settings::AccountKind> accountKindFromName(const std::string& name);
bazarish::AccountKind storedAccountKind(Settings::AccountKind kind);
Settings::AccountKind hostedAccountKind(bazarish::AccountKind stored);

}  // namespace bazarish::bot
