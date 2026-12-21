// Bazarish project (c) 2026
#include "FileRules.hpp"
#include "TestUtil.hpp"

#include <sys/stat.h>

#include <array>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <string>
#include <vector>

namespace fs = std::filesystem;
using namespace bazarish::bot;

namespace {

constexpr mode_t kFifoMode = S_IRUSR | S_IWUSR;
constexpr std::size_t kReadChunk = 64;

std::string readAll(const std::string& path)
{
    const std::unique_ptr<bazarish::client::FileInput> input = noFollowFiles()->open(path);
    std::string text;
    std::array<unsigned char, kReadChunk> buffer{};
    for (std::size_t got = input->read(buffer); got > 0; got = input->read(buffer)) {
        text.append(buffer.begin(), buffer.begin() + static_cast<std::ptrdiff_t>(got));
    }
    return text;
}

std::string fileText(const fs::path& path)
{
    std::ifstream in(path, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

void checkOpening(const fs::path& root)
{
    CHECK(::mkfifo((root / "fifo").c_str(), kFifoMode) == 0);
    CHECK(readAll((root / "kept.txt").string()) == "the operator's data\n");
    CHECK_THROWS(readAll((root / "kept-link").string()));
    CHECK_THROWS(readAll((root / "dangling").string()));
    CHECK_THROWS(readAll((root / "dir").string()));
    CHECK_THROWS(readAll((root / "fifo").string()));
    CHECK_THROWS(readAll((root / "absent.txt").string()));

    const fs::path fresh = root / "dir" / "written.bin";
    {
        const std::unique_ptr<bazarish::client::FileOutput> out = openNewTarget(fresh);
        out->write(bazarish::viewOf("fetched"));
        out->finish();
    }
    CHECK(fileText(fresh) == "fetched");
    CHECK_THROWS(openNewTarget(fresh));
    CHECK(fileText(fresh) == "fetched");
    CHECK_THROWS(openNewTarget(root / "dangling"));
    CHECK(!fs::exists(root / "nowhere"));
    CHECK_THROWS(openNewTarget(root / "kept-link"));
    CHECK(fileText(root / "kept.txt") == "the operator's data\n");

    const fs::path broken = root / "dir" / "broken.bin";
    {
        const std::unique_ptr<bazarish::client::FileOutput> out = openNewTarget(broken);
        out->write(bazarish::viewOf("half"));
        out->discard();
    }
    CHECK(!fs::exists(broken));
}

}  // namespace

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

    checkOpening(root);

    std::printf("TestFileRules OK\n");
    return 0;
} catch (...) {
    return testutil::failed();
}
