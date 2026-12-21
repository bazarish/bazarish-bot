// Bazarish project (c) 2026
#include "FileRules.hpp"

#include <bazarish/Log.hpp>
#include <bazarish/PathText.hpp>

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <array>
#include <cerrno>
#include <optional>
#include <stdexcept>
#include <system_error>
#include <utility>

namespace bazarish::bot {

namespace {

namespace fs = std::filesystem;

const std::array<const char*, 2> kServiceRoots = {"/var/lib/bazarish", "/etc/bazarish"};
constexpr int kNoDescriptor = -1;
constexpr int kReadFlags = O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC;
constexpr int kCreateFlags = O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC;
constexpr mode_t kCreatedMode = S_IRUSR | S_IWUSR | S_IRGRP | S_IWGRP | S_IROTH | S_IWOTH;

[[noreturn]] void failed(const char* what, const fs::path& path)
{
    const int error = errno;
    throw std::system_error(error, std::generic_category(), std::string(what) + " " + utf8OfPath(path));
}

class Descriptor {
public:
    explicit Descriptor(const int fd)
        : fd_(fd)
    {
    }
    Descriptor(Descriptor&& other) noexcept
        : fd_(std::exchange(other.fd_, kNoDescriptor))
    {
    }
    Descriptor(const Descriptor&) = delete;
    Descriptor& operator=(const Descriptor&) = delete;
    Descriptor& operator=(Descriptor&&) = delete;
    ~Descriptor() { (void)close(); }

    int get() const { return fd_; }

    bool close()
    {
        const int fd = std::exchange(fd_, kNoDescriptor);
        return fd == kNoDescriptor || ::close(fd) == 0;
    }

private:
    int fd_;
};

Descriptor openRegular(const fs::path& path)
{
    Descriptor file(::open(path.c_str(), kReadFlags));
    if (file.get() < 0) {
        failed("cannot open", path);
    }
    struct stat status {};
    if (::fstat(file.get(), &status) != 0) {
        failed("cannot read the status of", path);
    }
    if (!S_ISREG(status.st_mode)) {
        throw std::runtime_error(utf8OfPath(path) + " is not a regular file");
    }
    const int flags = ::fcntl(file.get(), F_GETFL);
    if (flags < 0 || ::fcntl(file.get(), F_SETFL, flags & ~O_NONBLOCK) != 0) {
        failed("cannot read in order from", path);
    }
    return file;
}

Descriptor createExclusive(const fs::path& path)
{
    Descriptor file(::open(path.c_str(), kCreateFlags, kCreatedMode));
    if (file.get() < 0) {
        failed("cannot create", path);
    }
    return file;
}

class NoFollowInput : public client::FileInput {
public:
    explicit NoFollowInput(fs::path path)
        : path_(std::move(path))
        , file_(openRegular(path_))
    {
    }

    std::size_t read(const ByteBuffer buffer) override
    {
        std::size_t filled = 0;
        while (filled < buffer.size()) {
            const ssize_t got = ::read(file_.get(), buffer.data() + filled, buffer.size() - filled);
            if (got < 0 && errno == EINTR) {
                continue;
            }
            if (got < 0) {
                failed("cannot read", path_);
            }
            if (got == 0) {
                break;
            }
            filled += static_cast<std::size_t>(got);
        }
        return filled;
    }

private:
    const fs::path path_;
    Descriptor file_;
};

class NewFileOutput : public client::FileOutput {
public:
    explicit NewFileOutput(fs::path path)
        : path_(std::move(path))
        , file_(createExclusive(path_))
    {
    }

    void write(const ByteView data) override
    {
        std::size_t written = 0;
        while (written < data.size()) {
            const ssize_t put = ::write(file_.get(), data.data() + written, data.size() - written);
            if (put < 0 && errno == EINTR) {
                continue;
            }
            if (put < 0) {
                failed("cannot write", path_);
            }
            written += static_cast<std::size_t>(put);
        }
    }

    void finish() override
    {
        if (!file_.close()) {
            failed("cannot close", path_);
        }
    }

    void discard() noexcept override
    {
        if (!file_.close()) {
            log::warn("a broken download did not close at {}", utf8OfPath(path_));
        }
        std::error_code error;
        if (!fs::remove(path_, error) && error) {
            log::warn("a broken download stays at {}: {}", utf8OfPath(path_), error.message());
        }
    }

private:
    const fs::path path_;
    Descriptor file_;
};

class NoFollowFiles : public client::FileSource {
public:
    bool exists(const std::string& location) const override { return local_->exists(location); }

    std::string name(const std::string& location) const override { return local_->name(location); }

    std::unique_ptr<client::FileInput> open(const std::string& location) const override
    {
        return std::make_unique<NoFollowInput>(pathFromUtf8(location));
    }

    std::unique_ptr<std::istream> stream(const std::string& location) const override
    {
        return local_->stream(location);
    }

private:
    const std::shared_ptr<const client::FileSource> local_ = client::localFiles();
};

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

std::shared_ptr<const client::FileSource> noFollowFiles()
{
    return std::make_shared<const NoFollowFiles>();
}

std::unique_ptr<client::FileOutput> openNewTarget(const fs::path& path)
{
    return std::make_unique<NewFileOutput>(path);
}

}  // namespace bazarish::bot
