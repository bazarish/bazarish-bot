// Bazarish project (c) 2026
#include "Settings.hpp"
#include "TestUtil.hpp"

#include <cstdio>
#include <cstdlib>
#include <exception>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <set>
#include <string>

namespace fs = std::filesystem;
using bazarish::bot::Settings;

namespace {

std::string readText(const fs::path& file)
{
    std::ifstream in(file, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

}  // namespace

int main()
try {
    const testutil::ScratchDir scratch("bot-settings");
    const fs::path& dir = scratch.path();
    const fs::path file = dir / "settings.json";

    const std::string first = "0123456789abcdef";
    const std::string second = "fedcba9876543210";
    std::string secret;

    {
        Settings settings(file);
        CHECK(settings.transport() == Settings::Transport::eEmbedded);
        CHECK(settings.tokens(first).empty());
        CHECK(settings.kind(first) == Settings::AccountKind::eBot);
    }

    {
        Settings settings(file);
        settings.setTransport(Settings::Transport::eSam, "127.0.0.1", 7656);
        settings.setPrivacy(bazarish::i2p::Privacy::eMinimal);
        settings.rememberAccount(first, "fp-first", Settings::AccountKind::eBot);
        settings.rememberAccount(second, "fp-second", Settings::AccountKind::eGroup);
        CHECK(settings.acceptsContacts(first));
        CHECK(!settings.acceptsContacts(second));
        CHECK(settings.enabled(first) && settings.enabled(second));
        settings.setEnabled(second, false);
        settings.rememberAccount(second, "fp-second", Settings::AccountKind::eGroup);
        CHECK(!settings.enabled(second));
        CHECK_THROWS(settings.setEnabled("unknown", false));
        CHECK(settings.keepsHistory(first));
        settings.setKeepsHistory(first, false);
        CHECK_THROWS(settings.setKeepsHistory("unknown", false));
        settings.setAcceptsContacts(first, false);
        settings.rememberAccount(first, "fp-first", Settings::AccountKind::eBot);
        CHECK_THROWS(settings.setAcceptsContacts("unknown", true));
        const auto issued = settings.issueToken(first, "nightly-report");
        CHECK(issued.secret.size() == 64);
        CHECK(issued.token.createdAt > 0);
        CHECK(issued.token.account == first);
        secret = issued.secret;
        const std::string stored = readText(file);
        CHECK(stored.find(secret) == std::string::npos);
        CHECK(stored.find(issued.token.digest) != std::string::npos);
        CHECK(!settings.listed(first));
        CHECK(settings.hiddenAliases(first).empty());
        settings.setListed(first, true);
        settings.setAliasShown(first, "tea", false);
        settings.setAliasShown(first, "chess-club", false);
        settings.setAliasShown(first, "chess-club", true);
        CHECK_THROWS(settings.setAliasShown("unknown", "tea", false));
    }
    {
        Settings settings(file);
        CHECK(settings.listed(first) && !settings.listed(second));
        CHECK(settings.hiddenAliases(first) == std::set<std::string>{"tea"});
        CHECK(settings.hiddenAliases(second).empty());
    }
    {
        Settings settings(file);
        CHECK(settings.transport() == Settings::Transport::eSam);
        CHECK(settings.samHost() == "127.0.0.1");
        CHECK(settings.samPort() == 7656);
        CHECK(settings.privacy() == bazarish::i2p::Privacy::eMinimal);
        CHECK(settings.kind(first) == Settings::AccountKind::eBot);
        CHECK(settings.kind(second) == Settings::AccountKind::eGroup);
        CHECK(!settings.acceptsContacts(first));
        CHECK(!settings.acceptsContacts(second));
        CHECK(settings.enabled(first));
        CHECK(!settings.enabled(second));
        CHECK(!settings.keepsHistory(first) && settings.keepsHistory(second));
        CHECK(!settings.enabled("unknown"));
        CHECK(settings.fingerprintOf(second) == "fp-second");
        CHECK(settings.claimFingerprint("intruder", "fp-second", Settings::AccountKind::eBot)
            == second);
        CHECK(settings.fingerprintOf("intruder").empty());
        CHECK(settings.claimFingerprint(second, "fp-second", Settings::AccountKind::eGroup).empty());
        CHECK(settings.fingerprintOf(first) == "fp-first");
        CHECK(settings.fingerprintOf("unknown").empty());
        CHECK(settings.tokens(first).size() == 1);
        CHECK(settings.tokens(second).empty());

        CHECK(settings.tokens(first).front().digest != secret);
        CHECK(!settings.tokenFor(settings.tokens(first).front().digest));
        CHECK(settings.tokenFor(secret)->name == "nightly-report");
        CHECK(settings.tokenFor(secret)->account == first);
        CHECK(!settings.tokenFor(""));
        CHECK(!settings.tokenFor(secret.substr(0, secret.size() - 1)));
        CHECK(!settings.tokenFor(std::string(secret.size(), 'a')));

        CHECK_THROWS(settings.issueToken(first, "nightly-report"));
        const auto other = settings.issueToken(second, "nightly-report");
        CHECK(other.secret != secret);
        CHECK(settings.tokenFor(other.secret)->account == second);
        CHECK(settings.issueToken(first, "deploy-hook").secret != secret);
        CHECK(settings.tokens(first).size() == 2);

        CHECK(!settings.revokeToken(second, "deploy-hook"));
        CHECK(settings.revokeToken(first, "nightly-report"));
        CHECK(!settings.revokeToken(first, "nightly-report"));
        CHECK(!settings.tokenFor(secret));
        CHECK(settings.tokens(first).size() == 1);

        CHECK(settings.apiKeys(first).empty());
        CHECK_THROWS(settings.setApiKeys("unknown", "keys"));
        settings.setApiKeys(second, "second-keys");
        CHECK(settings.apiKeys(second) == "second-keys");
        CHECK(Settings(file).apiKeys(second) == "second-keys");
        settings.setApiKeys(second, std::string());
        CHECK(Settings(file).apiKeys(second).empty());
        settings.setApiKeys(second, "second-keys");

        settings.forgetAccount(second);
        CHECK(settings.apiKeys(second).empty());
        CHECK(Settings(file).apiKeys(second).empty());
        CHECK(!settings.tokenFor(other.secret));
        CHECK(settings.kind(second) == Settings::AccountKind::eBot);
        CHECK(settings.fingerprintOf(second).empty());
        CHECK(settings.tokens(first).size() == 1);
    }

    std::fprintf(stderr, "TestSettings passed\n");
    return 0;
} catch (...) {
    return testutil::failed();
}
