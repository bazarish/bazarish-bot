// Bazarish project (c) 2026
#include "Backup.hpp"
#include "Config.hpp"
#include "HttpFace.hpp"
#include "Runtime.hpp"
#include "Admins.hpp"
#include <QrText.hpp>
#include "HostFiles.hpp"

#include <ServiceReady.hpp>

#include <BuildVersion.hpp>
#include <bazarish/Log.hpp>
#include <bazarish/HttpClient.hpp>
#include <bazarish/PrivateFile.hpp>

#include <nlohmann/json.hpp>

#include <Restart.hpp>

#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>

namespace {

constexpr const char* kConfigFlag = "--config";
constexpr const char* kInviteFlag = "--invite";
constexpr int kHttpOk = 200;
constexpr int kSecondsPerMinute = 60;
constexpr const char* kWebDirectory = "web";

std::mutex g_stopMutex;
std::condition_variable g_stop;
bool g_stopping = false;
bool g_restoring = false;
bool g_restarting = false;

void stopWhenAsked()
{
    const std::lock_guard<std::mutex> lock(g_stopMutex);
    g_stopping = true;
    g_stop.notify_all();
}

void usage()
{
    std::printf("bazarish-bot %s\n\n"
                "Bazarish accounts that run as a service: bots and groups on one I2P\n"
                "router, a REST API for automation and a web interface for the operator.\n"
                "Everything else is set in that interface.\n\n"
                "Usage:\n"
                "  bazarish-bot --config <path>             run the host\n"
                "  bazarish-bot --config <path> --invite    print a one-time link that makes\n"
                "                                           an account an admin of the running host\n",
        bazarish::kBuildVersion);
}

std::filesystem::path webDirectory(const char* const argv0)
{
    std::error_code failure;
    const std::filesystem::path self = std::filesystem::weakly_canonical(argv0, failure);
    if (!failure && self.has_parent_path()) {
        const std::filesystem::path beside = self.parent_path() / kWebDirectory;
        if (std::filesystem::is_directory(beside, failure)) {
            return beside;
        }
    }
    return std::filesystem::current_path() / kWebDirectory;
}

int printInvite(const bazarish::bot::Config& config)
{
    const std::filesystem::path tokenFile = config.stateDir / bazarish::bot::kLocalTokenFile;
    const bazarish::Bytes token = bazarish::readFileBytes(tokenFile);
    bazarish::http::ClientRequest request;
    request.method = "POST";
    request.target = "/ui/admins/invites";
    request.headers[bazarish::bot::kLocalHeader] = std::string(token.begin(), token.end());
    request.contentType = "application/json";
    request.body = "{}";
    const bazarish::http::ClientResponse answer
        = bazarish::http::request(config.listenHost, config.listenPort, request, {});
    if (answer.status == 0) {
        std::fprintf(stderr,
            "no bot host answers at %s:%d (%s): --invite asks the running host for a link and does not start one;\n"
            "start the bazarish-bot service with this config first, then run --invite again\n",
            config.listenHost.c_str(), config.listenPort, answer.error.c_str());
        return 1;
    }
    if (answer.status != kHttpOk) {
        std::fprintf(stderr, "the host did not make an invite: %d %s\n", answer.status, answer.body.c_str());
        return 1;
    }
    const nlohmann::json made = nlohmann::json::parse(answer.body);
    const std::string link = made.at("link").get<std::string>();
    std::printf("%s\n%s\n", bazarish::server::qrText(link).c_str(), link.c_str());
    std::printf("\nOpen it in the Bazarish app (account settings, My servers) within %d minutes:\n"
                "the account that opens it becomes an admin of this host. It works once.\n",
        static_cast<int>(bazarish::bot::kAdminInviteSeconds / kSecondsPerMinute));
    return 0;
}

}  // namespace

int main(int argc, char** argv)
{
    std::string configPath;
    bool invite = false;
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], kConfigFlag) == 0 && i + 1 < argc) {
            configPath = argv[++i];
        } else if (std::strcmp(argv[i], kInviteFlag) == 0) {
            invite = true;
        } else {
            usage();
            return 1;
        }
    }
    if (configPath.empty()) {
        usage();
        return 1;
    }

    const bazarish::bot::Config config = bazarish::bot::readConfig(configPath);
    if (invite) {
        return printInvite(config);
    }
    bazarish::log::setComponent("bot");
    const auto level = bazarish::log::levelFromString(config.logLevel);
    if (!level) {
        throw std::runtime_error("config: \"logLevel\" is not a level: " + config.logLevel);
    }
    bazarish::log::setLevel(*level);

    const bazarish::SignalWaiter signalWaiter(stopWhenAsked);
    {
        bazarish::bot::Runtime runtime(config);
        runtime.openAll();

        bazarish::bot::HttpFace face(runtime, webDirectory(argv[0]));
        face.onRestoreReady([]() {
            {
                const std::lock_guard<std::mutex> lock(g_stopMutex);
                g_restoring = true;
            }
            stopWhenAsked();
        });
        face.onRestartAsked([]() {
            {
                const std::lock_guard<std::mutex> lock(g_stopMutex);
                g_restarting = true;
            }
            stopWhenAsked();
        });
        const int port = face.start();
        bazarish::log::info(
            "bazarish-bot {} on http://{}:{}", bazarish::kBuildVersion, config.listenHost, port);
        if (config.admins.empty()) {
            bazarish::log::info("no admin yet: run with --invite, or sign in at that address first");
        }
        bazarish::announceReady();

        {
            std::unique_lock<std::mutex> lock(g_stopMutex);
            g_stop.wait(lock, []() { return g_stopping; });
        }
        bazarish::log::info("stopping");
        face.stop();
        runtime.stop();
    }

    if (g_restarting) {
        bazarish::log::info("exiting to be started again");
        return bazarish::kRestartExitCode;
    }
    if (!g_restoring) {
        return 0;
    }
    const std::filesystem::path upload = config.stateDir / bazarish::bot::kRestoreUpload;
    const bazarish::Bytes archive = bazarish::readFileBytes(upload);
    bazarish::bot::restoreBackup(archive, config.stateDir);
    std::filesystem::remove(upload);
    bazarish::log::info("the backup is restored; exiting to be started again");
    return bazarish::kRestartExitCode;
}
