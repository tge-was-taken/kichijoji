#include "crash.h"
#include "log.h"
#include "thread.h"
#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <pthread.h>
#include <sys/mman.h>
#include <unistd.h>

namespace smt {
namespace {
[[noreturn]] void fail(const char *call, s32 error) {
    logError("%s: %s", call, std::strerror(error));
    std::abort();
}

void *runThread(void *self) {
    registerCrashThread();
    static_cast<GameThread *>(self)->runBody();
    return nullptr;
}
}

GameThread::GameThread(std::function<void()> body) : body(std::move(body)) {
    stack = mmap(nullptr, gameStackSize, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_32BIT | MAP_STACK, -1, 0);
    if (stack == MAP_FAILED)
        fail("mmap", errno);
    if (reinterpret_cast<std::uintptr_t>(stack) + gameStackSize > UINT32_MAX) {
        logError("%s: stack at %p is not below 4 GiB", __func__, stack);
        std::abort();
    }
    // The lowest page is the guard: an overflow faults instead of reaching other memory.
    if (mprotect(stack, static_cast<std::size_t>(sysconf(_SC_PAGESIZE)), PROT_NONE))
        fail("mprotect", errno);
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    if (const s32 error = pthread_attr_setstack(&attr, stack, gameStackSize))
        fail("pthread_attr_setstack", error);
    pthread_t thread;
    if (const s32 error = pthread_create(&thread, &attr, runThread, this))
        fail("pthread_create", error);
    handle = static_cast<std::uintptr_t>(thread);
    pthread_attr_destroy(&attr);
    joinable = true;
}

GameThread::~GameThread() {
    join();
    munmap(stack, gameStackSize);
}

void GameThread::join() {
    if (!joinable)
        return;
    joinable = false;
    if (const s32 error = pthread_join(static_cast<pthread_t>(handle), nullptr))
        fail("pthread_join", error);
}

void setThreadName(const char *name) { pthread_setname_np(pthread_self(), name); }
}
