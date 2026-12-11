// Bazarish project (c) 2026
#include "SystemInfo.hpp"

#include <Health.hpp>

#include <stdexcept>

#include <unistd.h>

namespace bazarish::bot {

namespace fs = std::filesystem;

MemoryUse memoryUse()
{
    const health::MemoryUsage usage = health::processMemoryUsage();
    const long pages = ::sysconf(_SC_PHYS_PAGES);
    const long pageBytes = ::sysconf(_SC_PAGE_SIZE);
    if (pages <= 0 || pageBytes <= 0) {
        throw std::runtime_error("the host does not say how much memory it has");
    }
    return MemoryUse{usage.current, usage.peak, static_cast<std::uint64_t>(pages) * static_cast<std::uint64_t>(pageBytes)};
}

DiskUse diskUse(const fs::path& stateDir)
{
    const fs::space_info space = fs::space(stateDir);
    return DiskUse{health::treeBytes(stateDir), space.available, space.capacity};
}

}  // namespace bazarish::bot
