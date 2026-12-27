// Bazarish project (c) 2026
#include "Settings.hpp"

#include <bazarish/Bytes.hpp>
#include <bazarish/Clock.hpp>
#include <bazarish/Crypto.hpp>
#include <bazarish/JsonRead.hpp>
#include <bazarish/PrivateFile.hpp>

#include <nlohmann/json.hpp>
#include <openssl/crypto.h>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <stdexcept>

namespace bazarish::bot {

namespace fs = std::filesystem;

namespace {

constexpr std::size_t kTokenBytes = 32;

std::string tokenDigest(const std::string& secret)
{
    return toHex(sha256(Bytes(secret.begin(), secret.end())));
}

std::string transportName(const Settings::Transport transport)
{
    return transport == Settings::Transport::eSam ? "sam" : "embedded";
}

}  // namespace

std::string accountKindName(const Settings::AccountKind kind)
{
    switch (kind) {
    case Settings::AccountKind::eGroup:
        return "group";
    case Settings::AccountKind::eSeeder:
        return "seeder";
    case Settings::AccountKind::eBot:
        break;
    }
    return "bot";
}

bazarish::AccountKind storedAccountKind(const Settings::AccountKind kind)
{
    switch (kind) {
    case Settings::AccountKind::eGroup:
        return bazarish::AccountKind::eChat;
    case Settings::AccountKind::eSeeder:
        return bazarish::AccountKind::eSeeder;
    case Settings::AccountKind::eBot:
        break;
    }
    return bazarish::AccountKind::eBot;
}

Settings::AccountKind hostedAccountKind(const bazarish::AccountKind stored)
{
    switch (stored) {
    case bazarish::AccountKind::eBot:
        return Settings::AccountKind::eBot;
    case bazarish::AccountKind::eChat:
        return Settings::AccountKind::eGroup;
    case bazarish::AccountKind::eSeeder:
        return Settings::AccountKind::eSeeder;
    case bazarish::AccountKind::eUser:
        break;
    }
    throw std::runtime_error("this backup is a person's account, not a bot or a group");
}

std::optional<Settings::AccountKind> accountKindFromName(const std::string& name)
{
    if (name == "bot") {
        return Settings::AccountKind::eBot;
    }
    if (name == "group") {
        return Settings::AccountKind::eGroup;
    }
    if (name == "seeder") {
        return Settings::AccountKind::eSeeder;
    }
    return std::nullopt;
}

Settings::Settings(fs::path file)
    : file_(std::move(file))
{
    load();
}

void Settings::load()
{
    std::ifstream in(file_, std::ios::binary);
    if (!in) {
        return;
    }
    const std::string text((std::istreambuf_iterator<char>(in)),
        std::istreambuf_iterator<char>());
    if (text.empty()) {
        return;
    }
    const nlohmann::json document = bazarish::parseJson(text);
    if (document.value("transport", std::string("embedded")) == "sam") {
        transport_ = Transport::eSam;
    }
    samHost_ = document.value("samHost", std::string(kDefaultSamHost));
    samPort_ = document.value("samPort", kDefaultSamPort);
    if (const auto parsed = i2p::privacyFromString(document.value("privacy", "middle"))) {
        privacy_ = *parsed;
    }
    for (const nlohmann::json& entry : document.value("tokens", nlohmann::json::array())) {
        ApiToken token;
        token.account = entry.value("account", std::string());
        token.name = entry.value("name", std::string());
        token.digest = entry.value("digest", std::string());
        token.createdAt = entry.value("createdAt", std::int64_t{0});
        if (!token.account.empty() && !token.name.empty() && !token.digest.empty()) {
            tokens_.push_back(std::move(token));
        }
    }
    const nlohmann::json accounts = document.value("accounts", nlohmann::json::object());
    for (const auto& [account, entry] : accounts.items()) {
        const auto kind = accountKindFromName(entry.value("kind", std::string()));
        if (!kind) {
            throw std::runtime_error("settings: account " + account + " has no kind");
        }
        accounts_[account] = {entry.value("fingerprint", std::string()), *kind,
            entry.at("acceptsContacts").get<bool>(), entry.at("enabled").get<bool>(),
            entry.at("history").get<bool>(), entry.value("apiKeys", std::string()), entry.value("catalog", false),
            entry.value("catalogHidden", std::set<std::string>())};
    }
}

void Settings::save() const
{
    nlohmann::json tokens = nlohmann::json::array();
    for (const ApiToken& token : tokens_) {
        tokens.push_back({{"account", token.account}, {"name", token.name},
            {"digest", token.digest}, {"createdAt", token.createdAt}});
    }
    nlohmann::json accounts = nlohmann::json::object();
    for (const auto& [account, entry] : accounts_) {
        accounts[account]
            = {{"fingerprint", entry.fingerprint}, {"kind", accountKindName(entry.kind)},
                {"acceptsContacts", entry.acceptsContacts}, {"enabled", entry.enabled},
                {"history", entry.keepsHistory}, {"catalog", entry.listed}, {"catalogHidden", entry.hiddenAliases}};
        if (!entry.apiKeys.empty()) {
            accounts[account]["apiKeys"] = entry.apiKeys;
        }
    }
    const nlohmann::json document = {
        {"transport", transportName(transport_)},
        {"samHost", samHost_},
        {"samPort", samPort_},
        {"privacy", privacyName(privacy_)},
        {"tokens", tokens},
        {"accounts", accounts},
    };
    const std::string text = document.dump(2);
    fs::create_directories(file_.parent_path());
    writePrivateFile(file_, text);
}

Settings::Transport Settings::transport() const
{
    const std::lock_guard<std::mutex> lock(mutex_);
    return transport_;
}

std::string Settings::samHost() const
{
    const std::lock_guard<std::mutex> lock(mutex_);
    return samHost_.empty() ? kDefaultSamHost : samHost_;
}

int Settings::samPort() const
{
    const std::lock_guard<std::mutex> lock(mutex_);
    return samPort_ == 0 ? kDefaultSamPort : samPort_;
}

i2p::Privacy Settings::privacy() const
{
    const std::lock_guard<std::mutex> lock(mutex_);
    return privacy_;
}

void Settings::setTransport(const Transport transport, std::string samHost, const int samPort)
{
    const std::lock_guard<std::mutex> lock(mutex_);
    transport_ = transport;
    samHost_ = std::move(samHost);
    samPort_ = samPort;
    save();
}

void Settings::setPrivacy(const i2p::Privacy privacy)
{
    const std::lock_guard<std::mutex> lock(mutex_);
    privacy_ = privacy;
    save();
}


std::vector<ApiToken> Settings::tokens(const std::string& account) const
{
    const std::lock_guard<std::mutex> lock(mutex_);
    std::vector<ApiToken> held;
    for (const ApiToken& token : tokens_) {
        if (token.account == account) {
            held.push_back(token);
        }
    }
    return held;
}

IssuedToken Settings::issueToken(const std::string& account, const std::string& name)
{
    IssuedToken issued;
    issued.secret = toHex(randomBytes(kTokenBytes));
    ApiToken& token = issued.token;
    token.account = account;
    token.name = name;
    token.digest = tokenDigest(issued.secret);
    token.createdAt = nowSeconds();

    const std::lock_guard<std::mutex> lock(mutex_);
    const auto same = std::find_if(tokens_.begin(), tokens_.end(),
        [&account, &name](const ApiToken& held) {
            return held.account == account && held.name == name;
        });
    if (same != tokens_.end()) {
        throw std::runtime_error("a token named \"" + name + "\" is already issued");
    }
    tokens_.push_back(token);
    save();
    return issued;
}

bool Settings::revokeToken(const std::string& account, const std::string& name)
{
    const std::lock_guard<std::mutex> lock(mutex_);
    const auto found = std::find_if(tokens_.begin(), tokens_.end(),
        [&account, &name](const ApiToken& held) {
            return held.account == account && held.name == name;
        });
    if (found == tokens_.end()) {
        return false;
    }
    tokens_.erase(found);
    save();
    return true;
}

std::optional<ApiToken> Settings::tokenFor(const std::string& secret) const
{
    if (secret.empty()) {
        return std::nullopt;
    }
    const std::string digest = tokenDigest(secret);
    const std::lock_guard<std::mutex> lock(mutex_);
    for (const ApiToken& token : tokens_) {
        if (token.digest.size() == digest.size()
            && CRYPTO_memcmp(token.digest.data(), digest.data(), digest.size()) == 0) {
            return token;
        }
    }
    return std::nullopt;
}

void Settings::rememberAccount(
    const std::string& account, const std::string& fingerprint, const AccountKind kind)
{
    const std::lock_guard<std::mutex> lock(mutex_);
    const bool known = accounts_.count(account) > 0;
    AccountEntry& entry = accounts_[account];
    if (known && entry.fingerprint == fingerprint && entry.kind == kind) {
        return;
    }
    if (!known) {
        entry.acceptsContacts = kind == AccountKind::eBot;
    }
    entry.fingerprint = fingerprint;
    entry.kind = kind;
    save();
}

std::string Settings::claimFingerprint(
    const std::string& account, const std::string& fingerprint, const AccountKind kind)
{
    const std::lock_guard<std::mutex> lock(mutex_);
    for (const auto& [held, entry] : accounts_) {
        if (entry.fingerprint == fingerprint && held != account) {
            return held;
        }
    }
    const bool known = accounts_.count(account) > 0;
    AccountEntry& entry = accounts_[account];
    if (!known) {
        entry.acceptsContacts = kind == AccountKind::eBot;
    }
    entry.fingerprint = fingerprint;
    entry.kind = kind;
    save();
    return {};
}

std::string Settings::fingerprintOf(const std::string& account) const
{
    const std::lock_guard<std::mutex> lock(mutex_);
    const auto found = accounts_.find(account);
    return found == accounts_.end() ? std::string() : found->second.fingerprint;
}

Settings::AccountKind Settings::kind(const std::string& account) const
{
    const std::lock_guard<std::mutex> lock(mutex_);
    const auto found = accounts_.find(account);
    return found == accounts_.end() ? AccountKind::eBot : found->second.kind;
}

bool Settings::acceptsContacts(const std::string& account) const
{
    const std::lock_guard<std::mutex> lock(mutex_);
    const auto found = accounts_.find(account);
    return found != accounts_.end() && found->second.acceptsContacts;
}

void Settings::setAcceptsContacts(const std::string& account, const bool accepts)
{
    const std::lock_guard<std::mutex> lock(mutex_);
    const auto found = accounts_.find(account);
    if (found == accounts_.end()) {
        throw std::runtime_error("settings: no account " + account);
    }
    found->second.acceptsContacts = accepts;
    save();
}

bool Settings::enabled(const std::string& account) const
{
    const std::lock_guard<std::mutex> lock(mutex_);
    const auto found = accounts_.find(account);
    return found != accounts_.end() && found->second.enabled;
}

void Settings::setEnabled(const std::string& account, const bool enabled)
{
    const std::lock_guard<std::mutex> lock(mutex_);
    const auto found = accounts_.find(account);
    if (found == accounts_.end()) {
        throw std::runtime_error("settings: no account " + account);
    }
    found->second.enabled = enabled;
    save();
}

bool Settings::keepsHistory(const std::string& account) const
{
    const std::lock_guard<std::mutex> lock(mutex_);
    const auto found = accounts_.find(account);
    return found == accounts_.end() || found->second.keepsHistory;
}

void Settings::setKeepsHistory(const std::string& account, const bool keeps)
{
    const std::lock_guard<std::mutex> lock(mutex_);
    const auto found = accounts_.find(account);
    if (found == accounts_.end()) {
        throw std::runtime_error("settings: no account " + account);
    }
    found->second.keepsHistory = keeps;
    save();
}

bool Settings::listed(const std::string& account) const
{
    const std::lock_guard<std::mutex> lock(mutex_);
    const auto found = accounts_.find(account);
    return found != accounts_.end() && found->second.listed;
}

void Settings::setListed(const std::string& account, const bool listed)
{
    const std::lock_guard<std::mutex> lock(mutex_);
    const auto found = accounts_.find(account);
    if (found == accounts_.end()) {
        throw std::runtime_error("settings: no account " + account);
    }
    found->second.listed = listed;
    save();
}

std::set<std::string> Settings::hiddenAliases(const std::string& account) const
{
    const std::lock_guard<std::mutex> lock(mutex_);
    const auto found = accounts_.find(account);
    return found == accounts_.end() ? std::set<std::string>() : found->second.hiddenAliases;
}

void Settings::setAliasShown(const std::string& account, const std::string& alias, const bool shown)
{
    const std::lock_guard<std::mutex> lock(mutex_);
    const auto found = accounts_.find(account);
    if (found == accounts_.end()) {
        throw std::runtime_error("settings: no account " + account);
    }
    if (shown) {
        found->second.hiddenAliases.erase(alias);
    } else {
        found->second.hiddenAliases.insert(alias);
    }
    save();
}

std::string Settings::apiKeys(const std::string& account) const
{
    const std::lock_guard<std::mutex> lock(mutex_);
    const auto found = accounts_.find(account);
    return found == accounts_.end() ? std::string() : found->second.apiKeys;
}

void Settings::setApiKeys(const std::string& account, const std::string& keys)
{
    const std::lock_guard<std::mutex> lock(mutex_);
    const auto found = accounts_.find(account);
    if (found == accounts_.end()) {
        throw std::runtime_error("settings: no account " + account);
    }
    found->second.apiKeys = keys;
    save();
}

void Settings::forgetAccount(const std::string& account)
{
    const std::lock_guard<std::mutex> lock(mutex_);
    accounts_.erase(account);
    tokens_.erase(std::remove_if(tokens_.begin(), tokens_.end(),
                      [&account](const ApiToken& held) { return held.account == account; }),
        tokens_.end());
    save();
}

}  // namespace bazarish::bot
