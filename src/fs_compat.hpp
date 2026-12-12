#pragma once

// File-type checks for save files and folders.
//
// The DSi build's libstdc++ was configured without the S_ISREG/S_ISDIR checks, so its
// std::filesystem::status() reports every existing path as file_type::unknown:
// is_regular_file() and is_directory() are always false and create_directories() and
// copy_file() fail. On the DSi these helpers ask stat() and mkdir() directly; everywhere
// else they are std::filesystem.

#include <filesystem>
#include <system_error>

#if REGML_DSI
#include <cerrno>
#include <fstream>
#include <string>
#include <sys/stat.h>
#endif

namespace regml::fs {

#if REGML_DSI
namespace detail {
inline bool stat_mode(const std::filesystem::path &path, unsigned &mode, std::error_code &error) noexcept {
    struct stat info {};
    if (::stat(path.string().c_str(), &info) != 0) {
        error.assign(errno, std::generic_category());
        return false;
    }
    error.clear();
    mode = static_cast<unsigned>(info.st_mode);
    return true;
}
} // namespace detail

inline bool is_regular_file(const std::filesystem::path &path, std::error_code &error) noexcept {
    unsigned mode = 0;
    if (!detail::stat_mode(path, mode, error)) {
        // A missing file is an answer, not an error, as in std::filesystem.
        if (error.value() == ENOENT || error.value() == ENOTDIR)
            error.clear();
        return false;
    }
    return S_ISREG(mode);
}

inline bool is_directory(const std::filesystem::path &path, std::error_code &error) noexcept {
    unsigned mode = 0;
    if (!detail::stat_mode(path, mode, error)) {
        if (error.value() == ENOENT || error.value() == ENOTDIR)
            error.clear();
        return false;
    }
    return S_ISDIR(mode);
}

// Creates the folder and any missing parents. error is set only if the folder is still
// missing afterwards.
inline void create_directories(const std::filesystem::path &path, std::error_code &error) noexcept {
    error.clear();
    if (path.empty() || fs::is_directory(path, error))
        return;
    std::filesystem::path partial;
    for (const auto &part : path) {
        partial /= part;
        const auto text = partial.string();
        // Roots such as "sd:/" or "/" already exist.
        if (text.empty() || text.back() == '/' || text.back() == ':')
            continue;
        ::mkdir(text.c_str(), 0777);
    }
    if (!fs::is_directory(path, error) && !error)
        error = std::make_error_code(std::errc::no_such_file_or_directory);
}

// Copies a regular file over destination, replacing it.
inline bool copy_file_overwrite(const std::filesystem::path &source, const std::filesystem::path &destination,
                                std::error_code &error) noexcept {
    try {
        std::ifstream input(source, std::ios::binary);
        if (!input) {
            error = std::make_error_code(std::errc::no_such_file_or_directory);
            return false;
        }
        std::ofstream output(destination, std::ios::binary | std::ios::trunc);
        if (!output) {
            error = std::make_error_code(std::errc::io_error);
            return false;
        }
        char buffer[512];
        while (input) {
            input.read(buffer, sizeof buffer);
            const auto count = input.gcount();
            if (count > 0 && !output.write(buffer, count)) {
                error = std::make_error_code(std::errc::io_error);
                return false;
            }
        }
        output.flush();
        if (!output) {
            error = std::make_error_code(std::errc::io_error);
            return false;
        }
    } catch (...) {
        error = std::make_error_code(std::errc::not_enough_memory);
        return false;
    }
    error.clear();
    return true;
}
#else
inline bool is_regular_file(const std::filesystem::path &path, std::error_code &error) noexcept {
    return std::filesystem::is_regular_file(path, error);
}
inline bool is_directory(const std::filesystem::path &path, std::error_code &error) noexcept {
    return std::filesystem::is_directory(path, error);
}
inline void create_directories(const std::filesystem::path &path, std::error_code &error) noexcept {
    std::filesystem::create_directories(path, error);
}
inline bool copy_file_overwrite(const std::filesystem::path &source, const std::filesystem::path &destination,
                                std::error_code &error) noexcept {
    return std::filesystem::copy_file(source, destination, std::filesystem::copy_options::overwrite_existing,
                                      error);
}
#endif

} // namespace regml::fs
