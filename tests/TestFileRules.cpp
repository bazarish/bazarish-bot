// Bazarish project (c) 2026
#include "FileRules.hpp"
#include "TestUtil.hpp"

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <vector>

namespace fs = std::filesystem;
using namespace bazarish::bot;

int main()
try {
    const testutil::ScratchDir scratch("bot-file-rules-test");
    const fs::path& root = scratch.path();
    fs::create_directories(root / "dir");
    fs::create_directories(root / "state" / "accounts");
    { std::ofstream(root / "kept.txt") << "the operator's data\n"; }
    { std::ofstream(root / "state" / "settings.json") << "{}\n"; }
    fs::create_symlink(root / "nowhere", root / "dangling");
    fs::create_symlink(root / "kept.txt", root / "kept-link");
    fs::create_symlink(root / "state", root / "state-link");
    fs::create_symlink(root / "dir", root / "dir-link");
    const std::vector<fs::path> own = {root / "state"};

    CHECK(checkSource((root / "kept.txt").string(), own).accepted);
    CHECK(checkSource("kept.txt", own).refusal == kFileMalformed);
    CHECK(checkSource((root / "absent.txt").string(), own).refusal == kFileMissing);
    CHECK(checkSource((root / "dir").string(), own).refusal == kFileMissing);
    CHECK(checkSource((root / "state" / "settings.json").string(), own).refusal == kFileForbidden);
    CHECK(checkSource((root / "dir" / ".." / "state" / "settings.json").string(), own).refusal == kFileForbidden);
    CHECK(checkSource((root / "kept-link").string(), own).refusal == kFileMalformed);
    CHECK(checkSource((root / "state-link" / "settings.json").string(), own).refusal == kFileMalformed);

    CHECK(checkTarget((root / "dir" / "fresh.bin").string(), own).accepted);
    CHECK(checkTarget("fresh.bin", own).refusal == kFileMalformed);
    CHECK(checkTarget((root / "dir").string() + "/", own).refusal == kFileMalformed);
    CHECK(checkTarget((root / "kept.txt").string(), own).refusal == kFileInTheWay);
    CHECK(checkTarget((root / "dir").string(), own).refusal == kFileInTheWay);
    CHECK(checkTarget((root / "dangling").string(), own).refusal == kFileInTheWay);
    CHECK(checkTarget((root / "no-such-dir" / "fresh.bin").string(), own).refusal == kFileMissing);
    CHECK(checkTarget((root / "state" / "accounts" / "planted.db").string(), own).refusal == kFileForbidden);
    CHECK(checkTarget((root / "state").string() + "-sibling", own).accepted);
    CHECK(checkTarget((root / "dir-link" / "fresh.bin").string(), own).refusal == kFileMalformed);

    std::printf("TestFileRules OK\n");
    return 0;
} catch (...) {
    return testutil::failed();
}
