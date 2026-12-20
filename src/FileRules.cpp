// Bazarish project (c) 2026
#include "FileRules.hpp"

#include <bazarish/PathText.hpp>

#include <array>
#include <optional>
#include <stdexcept>
#include <system_error>
#include <utility>

namespace bazarish::bot {

namespace {

namespace fs = std::filesystem;

const std::array<const char*, 2> kServiceRoots = {"/var/lib/bazarish", "/etc/bazarish"};

FileCheck refused(const int refusal, std::string problem)
{
    return FileCheck{false, refusal, std::move(problem)};
}

bool inside(const fs::path& path, const fs::path& root)
{
    const fs::path relative = path.lexically_relative(root);
    return !relative.empty() && *relative.begin() != "..";
}

std::optional<FileCheck> refusedPlace(const fs::path& asked, const std::string& path, const std::vector<fs::path>& ownDirs)
{
    std::error_code error;
    const fs::path resolved = fs::weakly_canonical(asked, error);
    if (error || resolved != asked.lexically_normal()) {
        return refused(kFileMalformed, path + " leads through a link: name the file itself");
    }
    std::vector<fs::path> forbidden(kServiceRoots.begin(), kServiceRoots.end());
    forbidden.insert(forbidden.end(), ownDirs.begin(), ownDirs.end());
    for (const fs::path& root : forbidden) {
        const fs::path resolvedRoot = fs::weakly_canonical(root, error);
        if (error) {
            throw std::runtime_error("bot: the service directory " + utf8OfPath(root) + " does not resolve");
        }
        if (inside(resolved, resolvedRoot)) {
            return refused(kFileForbidden, path + " lies among the files of a service on this host");
        }
    }
    return std::nullopt;
}

}  // namespace

FileCheck checkSource(const std::string& path, const std::vector<fs::path>& ownDirs)
{
    const fs::path source = pathFromUtf8(path);
    if (!source.is_absolute()) {
        return refused(kFileMalformed, "\"path\" names a file on this host from the root");
    }
    std::error_code error;
    if (!fs::is_regular_file(source, error)) {
        return refused(kFileMissing, "there is no file at " + path);
    }
    if (std::optional<FileCheck> place = refusedPlace(source, path, ownDirs); place.has_value()) {
        return std::move(*place);
    }
    return FileCheck{true, 0, {}};
}

FileCheck checkTarget(const std::string& path, const std::vector<fs::path>& ownDirs)
{
    const fs::path target = pathFromUtf8(path);
    if (!target.is_absolute() || !target.has_filename()) {
        return refused(kFileMalformed, "\"path\" names a file on this host from the root");
    }
    std::error_code error;
    if (fs::exists(fs::symlink_status(target, error))) {
        return refused(kFileInTheWay, "something is already at " + path + ": it is not written over");
    }
    if (!fs::is_directory(target.parent_path(), error)) {
        return refused(kFileMissing, "there is no directory " + utf8OfPath(target.parent_path()));
    }
    if (std::optional<FileCheck> place = refusedPlace(target, path, ownDirs); place.has_value()) {
        return std::move(*place);
    }
    return FileCheck{true, 0, {}};
}

}  // namespace bazarish::bot
