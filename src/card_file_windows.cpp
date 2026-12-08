#include "card_file.h"
#include <windows.h>

namespace smt {
namespace {
bool fail(const char *call, std::string &error) {
    error = std::string(call) + ": error " + std::to_string(GetLastError());
    return false;
}

HANDLE openFile(const std::filesystem::path &file, DWORD access, DWORD share, DWORD disposition) {
    return CreateFileW(file.c_str(), access, share, nullptr, disposition, FILE_ATTRIBUTE_NORMAL, nullptr);
}
}

bool writeFile(const std::filesystem::path &file, std::span<const u8> bytes, std::string &error) {
    const HANDLE handle = openFile(file, GENERIC_WRITE, 0, CREATE_ALWAYS);
    if (handle == INVALID_HANDLE_VALUE)
        return fail("CreateFileW", error);
    bool ok = true;
    for (std::size_t done = 0; done < bytes.size() && ok;) {
        DWORD count = 0;
        ok = WriteFile(handle, bytes.data() + done, static_cast<DWORD>(bytes.size() - done), &count, nullptr) && count;
        done += count;
    }
    if (!ok)
        fail("WriteFile", error);
    CloseHandle(handle);
    return ok;
}

bool syncFile(const std::filesystem::path &file, std::string &error) {
    const HANDLE handle = openFile(file, GENERIC_WRITE, FILE_SHARE_READ, OPEN_EXISTING);
    if (handle == INVALID_HANDLE_VALUE)
        return fail("CreateFileW", error);
    const bool synced = FlushFileBuffers(handle);
    if (!synced)
        fail("FlushFileBuffers", error);
    CloseHandle(handle);
    return synced;
}

bool replaceFile(const std::filesystem::path &from, const std::filesystem::path &to, std::string &error) {
    if (!MoveFileExW(from.c_str(), to.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
        return fail("MoveFileExW", error);
    return true;
}

FileLock::~FileLock() {
    if (handle != -1)
        CloseHandle(reinterpret_cast<HANDLE>(handle));
}

LockResult FileLock::acquire(const std::filesystem::path &file, std::string &error) {
    const HANDLE opened = openFile(file, GENERIC_READ | GENERIC_WRITE, 0, OPEN_ALWAYS);
    if (opened == INVALID_HANDLE_VALUE) {
        const bool busy = GetLastError() == ERROR_SHARING_VIOLATION;
        fail("CreateFileW", error);
        return busy ? LockResult::busy : LockResult::failed;
    }
    handle = reinterpret_cast<std::intptr_t>(opened);
    return LockResult::acquired;
}
}
