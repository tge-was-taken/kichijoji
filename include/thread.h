#pragma once
#include "memory.h"
#include "types.h"
#include <functional>

namespace smt {
/// Stack size of a thread that runs game code.
inline constexpr std::size_t gameStackSize = 1 << 20;

/// Names the calling thread for debuggers and profilers (at most 15 characters).
void setThreadName(const char *name);

/// A thread that runs game code. Its stack is mapped below 4 GiB, so a 32-bit game pointer can hold the address of a
/// translated function's frame. Joined on destruction. Implemented per platform (thread_posix.cpp, thread_windows.cpp).
class GameThread {
public:
    explicit GameThread(std::function<void()> body);
    GameThread(const GameThread &) = delete;
    GameThread &operator=(const GameThread &) = delete;
    ~GameThread();
    void join();
    /// Runs the body on the thread's own stack; the platform's thread entry calls it.
    void runBody() {
        setThreadStack({static_cast<u8 *>(stack), gameStackSize});
        body();
    }

private:
    std::function<void()> body;
    std::uintptr_t handle = 0;  ///< pthread_t or the Windows thread handle
    void *stack = nullptr;
    bool joinable = false;
};
}
