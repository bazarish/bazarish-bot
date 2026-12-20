// Bazarish project (c) 2026
#pragma once

#include <bazarish/LoginChallenge.hpp>
#include <bazarish/Portal.hpp>

#include <cstdint>
#include <filesystem>
#include <map>
#include <mutex>
#include <string>
#include <vector>

namespace bazarish::bot {

inline constexpr std::int64_t kAdminInviteSeconds = 10 * 60;

class Admins {
public:
    Admins(std::filesystem::path configPath, std::vector<std::string> admins, service::LoginConsumer consumer);

    bool claimed() const;
    bool contains(const std::string& fingerprint) const;
    std::vector<std::string> list() const;

    std::string issueChallenge(std::int64_t now);
    std::string signIn(const std::string& challenge, const std::string& blob, bool local, std::int64_t now);

    void remove(const std::string& fingerprint, const std::string& asker);

    struct Invite {
        std::string secret;
        std::int64_t expiresAt = 0;
    };
    Invite invite(std::int64_t now);
    void join(const std::string& secret, const std::string& fingerprint, std::int64_t now);

private:
    void writeLocked();

    const std::filesystem::path configPath_;
    service::LoginChallenge challenges_;
    mutable std::mutex mutex_;
    std::vector<std::string> admins_;
    std::map<std::string, std::int64_t> invites_;
};

}  // namespace bazarish::bot
