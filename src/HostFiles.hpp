// Bazarish project (c) 2026
#pragma once

#include <array>
#include <string_view>

namespace bazarish::bot {

inline constexpr char kManageKeysFile[] = "manage.keys";
inline constexpr char kManageNodeKeyFile[] = "manage-node.pem";
inline constexpr char kLocalTokenFile[] = "manage.token";
inline constexpr char kLocalHeader[] = "x-bazarish-local";

inline constexpr std::array<std::string_view, 2> kHostOwnFiles{kManageKeysFile, kLocalTokenFile};

}  // namespace bazarish::bot
