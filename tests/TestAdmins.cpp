// Bazarish project (c) 2026
#include "Admins.hpp"
#include "TestUtil.hpp"

#include <LoginSigner.hpp>

#include <bazarish/ConfigFile.hpp>
#include <bazarish/Crypto.hpp>
#include <bazarish/Log.hpp>

#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <exception>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>
#include <vector>

namespace fs = std::filesystem;
using bazarish::Identity;
using bazarish::bot::Admins;
using bazarish::client::signLoginChallenge;

int main()
try {
    const testutil::ScratchDir scratch("bot-admins");
    const fs::path& dir = scratch.path();
    const fs::path config = dir / "admins.json";
    {
        std::ofstream out(config);
        out << R"({"state": "/tmp/bz"})";
    }
    const bazarish::service::LoginConsumer consumer{"Bazarish bot", {"http://127.0.0.1:8450"},
        "Operator"};
    const std::int64_t now = static_cast<std::int64_t>(std::time(nullptr));
    const Identity first = Identity::generate();
    const Identity second = Identity::generate();
    const Identity third = Identity::generate();
    std::vector<std::string> logged;
    bazarish::log::setLevel(bazarish::log::Level::eInfo);
    bazarish::log::setTap([&logged](bazarish::log::Level, std::string_view, const std::string_view message) {
        logged.emplace_back(message);
    });

    {
        Admins admins(config, {}, consumer);
        CHECK(!admins.claimed());
        const std::string challenge = admins.issueChallenge(now);
        const std::string remote = admins.issueChallenge(now);
        CHECK_THROWS(admins.signIn(remote, signLoginChallenge(first, remote), false, now));
        CHECK(!admins.claimed());
        CHECK(admins.signIn(challenge, signLoginChallenge(first, challenge), true, now) == first.fingerprint());
        CHECK(admins.list() == std::vector<std::string>{first.fingerprint()});
        CHECK_THROWS(admins.signIn(challenge, signLoginChallenge(first, challenge), true, now));
        const std::string other = admins.issueChallenge(now);
        CHECK_THROWS(admins.signIn(other, signLoginChallenge(second, other), true, now));

        const Admins::Invite invite = admins.invite(now);
        CHECK(invite.expiresAt == now + bazarish::bot::kAdminInviteSeconds);
        admins.join(invite.secret, second.fingerprint(), now + 1);
        CHECK(admins.contains(second.fingerprint()));
        CHECK_THROWS(admins.join(invite.secret, third.fingerprint(), now + 2));
        const Admins::Invite late = admins.invite(now);
        CHECK_THROWS(admins.join(late.secret, third.fingerprint(), late.expiresAt));
        CHECK(!admins.contains(third.fingerprint()));

        const std::string again = admins.issueChallenge(now);
        CHECK(admins.signIn(again, signLoginChallenge(second, again), false, now) == second.fingerprint());
        CHECK_THROWS(admins.remove(second.fingerprint(), second.fingerprint()));
        admins.remove(first.fingerprint(), second.fingerprint());
        CHECK(admins.list() == std::vector<std::string>{second.fingerprint()});
    }
    bazarish::log::setTap({});
    CHECK(!logged.empty());
    for (const std::string& line : logged) {
        CHECK(line.find(first.fingerprint()) == std::string::npos);
        CHECK(line.find(second.fingerprint()) == std::string::npos);
    }

    const std::vector<std::string> written
        = bazarish::ConfigView(bazarish::ConfigFile(config).read()).list("admins");
    CHECK(written == std::vector<std::string>{second.fingerprint()});
    {
        Admins admins(config, written, consumer);
        const std::string challenge = admins.issueChallenge(now);
        CHECK_THROWS(admins.signIn(challenge, signLoginChallenge(first, challenge), true, now));
    }

    std::fprintf(stderr, "TestAdmins passed\n");
    return 0;
} catch (...) {
    return testutil::failed();
}
