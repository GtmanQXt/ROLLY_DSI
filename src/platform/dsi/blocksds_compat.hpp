#pragma once
// Only used by Makefile.blocksds (forced include).
// Forced include for the BlocksDS build: libstdc++ is built single-threaded, so std::mutex does not exist.
#ifdef __cplusplus
#include <mutex>
#ifndef _GLIBCXX_HAS_GTHREADS
namespace std {
struct mutex {
    constexpr mutex() noexcept = default;
    mutex(const mutex &) = delete;
    mutex &operator=(const mutex &) = delete;
    void lock() noexcept {}
    void unlock() noexcept {}
    bool try_lock() noexcept { return true; }
};
using recursive_mutex = mutex;
} // namespace std
#endif
#endif
