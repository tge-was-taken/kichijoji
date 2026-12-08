#include "card_file.h"
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>

namespace smt {
namespace {
bool fail(const char *call, std::string &error) {
    error = std::string(call) + ": " + std::strerror(errno);
    return false;
}
}

bool writeFile(const std::filesystem::path &file, std::span<const u8> bytes, std::string &error) {
    const int fd = open(file.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (fd < 0)
        return fail("open", error);
    for (std::size_t done = 0; done < bytes.size();) {
        const ssize_t count = write(fd, bytes.data() + done, bytes.size() - done);
        if (count < 0 && errno == EINTR)
            continue;
        if (count <= 0) {
            fail("write", error);
            close(fd);
            return false;
        }
        done += static_cast<std::size_t>(count);
    }
    if (close(fd) != 0)
        return fail("close", error);
    return true;
}

bool syncFile(const std::filesystem::path &file, std::string &error) {
    const int fd = open(file.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return fail("open", error);
    const bool synced = fsync(fd) == 0;
    if (!synced)
        fail("fsync", error);
    close(fd);
    return synced;
}

bool replaceFile(const std::filesystem::path &from, const std::filesystem::path &to, std::string &error) {
    if (rename(from.c_str(), to.c_str()) != 0)
        return fail("rename", error);
    const std::filesystem::path folder = to.has_parent_path() ? to.parent_path() : std::filesystem::path(".");
    const int fd = open(folder.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (fd < 0)
        return fail("open folder", error);
    const bool synced = fsync(fd) == 0;
    if (!synced)
        fail("fsync folder", error);
    close(fd);
    return synced;
}

FileLock::~FileLock() {
    if (handle >= 0)
        close(static_cast<int>(handle));
}

LockResult FileLock::acquire(const std::filesystem::path &file, std::string &error) {
    const int fd = open(file.c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0644);
    if (fd < 0) {
        fail("open", error);
        return LockResult::failed;
    }
    if (flock(fd, LOCK_EX | LOCK_NB) != 0) {
        const bool busy = errno == EWOULDBLOCK;
        fail("flock", error);
        close(fd);
        return busy ? LockResult::busy : LockResult::failed;
    }
    handle = fd;
    return LockResult::acquired;
}
}
