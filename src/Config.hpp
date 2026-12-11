// Bazarish project (c) 2026
#pragma once

#include <bazarish/Portal.hpp>

#include <filesystem>
#include <string>
#include <vector>

namespace bazarish::bot {

struct Config {
    std::filesystem::path path;
    std::filesystem::path stateDir;
    std::string listenHost;
    int listenPort = 0;
    std::string logLevel;
    std::vector<std::string> admins;
    service::LoginConsumer consumer;
};

Config readConfig(const std::filesystem::path& path);

}  // namespace bazarish::bot
