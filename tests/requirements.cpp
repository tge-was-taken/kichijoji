#include "requirements.h"
#include <doctest.h>

using namespace smt;

TEST_CASE("an old system is refused") {
    CHECK(checkOsVersion({OsKind::windows, 10, 0, 19045}).empty());
    CHECK(checkOsVersion({OsKind::windows, 6, 3, 9600}).find("Windows 10") != std::string::npos);
    CHECK(checkOsVersion({OsKind::linux, 2, 35, 0}).empty());
    CHECK(checkOsVersion({OsKind::linux, 3, 0, 0}).empty());
    CHECK(checkOsVersion({OsKind::linux, 2, 31, 0}).find("glibc 2.31") != std::string::npos);
    CHECK(checkOsVersion({OsKind::other, 0, 0, 0}).empty());
    CHECK(checkOsVersion(getOsVersion()).empty());
}

TEST_CASE("a missing or unfit GPU is refused") {
    CHECK(checkGpuSupport({true, "vulkan", ""}).empty());
    CHECK(checkGpuSupport({true, "direct3d12", ""}).empty());
    CHECK(checkGpuSupport(getGpuSupport(nullptr)).starts_with("No graphics card"));
    CHECK(checkGpuSupport({true, "metal", ""}).starts_with("The graphics driver can't run the game."));
    CHECK(checkGpuSupport({true, "vulkan", "B5G5R5A1_UNORM"}).starts_with("The graphics card is missing a feature"));
}

TEST_CASE("a drive with too little space is refused") {
    constexpr u64 megabyte = 1 << 20;
    CHECK(checkFreeSpace("games", 100 * megabyte, 90 * megabyte).empty());
    const std::string problem = checkFreeSpace("games", 10 * megabyte, 90 * megabyte);
    CHECK(problem.find("need 90 MB and the drive has 10 MB free") != std::string::npos);
    CHECK(problem.find("games") != std::string::npos);
    CHECK(getFreeSpace(std::filesystem::temp_directory_path() / "missing" / "folder") > 0);
}
