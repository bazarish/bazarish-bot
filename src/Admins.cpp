// Bazarish project (c) 2026
#include "Admins.hpp"

#include <bazarish/Bytes.hpp>
#include <bazarish/ConfigFile.hpp>
#include <bazarish/Log.hpp>

#include <algorithm>
#include <stdexcept>
#include <utility>

namespace bazarish::bot {

namespace {

constexpr std::size_t kChallengeSecretBytes = 16;
constexpr std::size_t kInviteSecretBytes = 16;
constexpr const char* kAdminsKey = "admins";

}  // namespace

Admins::Admins(std::filesystem::path configPath, std::vector<std::string> admins, service::LoginConsumer consumer)
    : configPath_(std::move(configPath))
    , challenges_(toHex(randomBytes(kChallengeSecretBytes)), std::move(consumer))
    , admins_(std::move(admins))
{
}

bool Admins::claimed() const
{
    const std::lock_guard<std::mutex> lock(mutex_);
    return !admins_.empty();
}

bool Admins::contains(const std::string& fingerprint) const
{
    const std::lock_guard<std::mutex> lock(mutex_);
    return std::find(admins_.begin(), admins_.end(), fingerprint) != admins_.end();
}

std::vector<std::string> Admins::list() const
{
    const std::lock_guard<std::mutex> lock(mutex_);
    return admins_;
}

std::string Admins::issueChallenge(const std::int64_t now)
{
    return challenges_.issue(now);
}

std::string Admins::signIn(
    const std::string& challenge, const std::string& blob, const bool local, const std::int64_t now)
{
    const std::string fingerprint = challenges_.verify(challenge, blob, now);
    const std::lock_guard<std::mutex> lock(mutex_);
    if (admins_.empty()) {
        if (!local) {
            throw std::runtime_error("the first sign-in needs this host's token");
        }
        admins_.push_back(fingerprint);
        writeLocked();
        log::info("this bot host is now administered by {}", log::redact(fingerprint));
        return fingerprint;
    }
    if (std::find(admins_.begin(), admins_.end(), fingerprint) == admins_.end()) {
        throw std::runtime_error("that key is not an admin of this host");
    }
    return fingerprint;
}

void Admins::remove(const std::string& fingerprint, const std::string& asker)
{
    if (fingerprint == asker) {
        throw std::runtime_error("an admin cannot remove themselves");
    }
    const std::lock_guard<std::mutex> lock(mutex_);
    const auto found = std::find(admins_.begin(), admins_.end(), fingerprint);
    if (found == admins_.end()) {
        throw std::runtime_error("that key is not an admin of this host");
    }
    admins_.erase(found);
    writeLocked();
    log::info("{} removed the admin {}", log::redact(asker), log::redact(fingerprint));
}

Admins::Invite Admins::invite(const std::int64_t now)
{
    const std::lock_guard<std::mutex> lock(mutex_);
    std::erase_if(invites_, [now](const auto& held) { return held.second <= now; });
    const Invite made{toHex(randomBytes(kInviteSecretBytes)), now + kAdminInviteSeconds};
    invites_.emplace(made.secret, made.expiresAt);
    return made;
}

void Admins::join(const std::string& secret, const std::string& fingerprint, const std::int64_t now)
{
    const std::lock_guard<std::mutex> lock(mutex_);
    const auto found = invites_.find(secret);
    if (found == invites_.end() || found->second <= now) {
        throw std::runtime_error("the invite is used or has expired");
    }
    invites_.erase(found);
    if (std::find(admins_.begin(), admins_.end(), fingerprint) == admins_.end()) {
        admins_.push_back(fingerprint);
        writeLocked();
    }
    log::info("{} joined the admins of this host by an invite", log::redact(fingerprint));
}

void Admins::writeLocked()
{
    ConfigFile(configPath_).set({kAdminsKey}, admins_);
}

}  // namespace bazarish::bot
