#pragma once
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <fcntl.h>
#include <string>
#include <sys/types.h>
#include <unistd.h>
namespace regml {
// Reads bytes at offset of the file at path, open as fd. The SD fails a read now and then, and a
// descriptor that failed may keep failing: it is opened again, up to three times, and the read
// goes on from where it was. False leaves fd open or, if the file cannot be opened, at -1, and
// the next read tries again.
inline bool dsi_read_at(int &fd, const char *path, std::uint64_t offset, void *dst, std::size_t bytes) noexcept {
    auto *p = static_cast<std::uint8_t *>(dst);
    for (int attempt = 0; attempt < 4; ++attempt) {
        if (attempt > 0 && fd >= 0) {
            ::close(fd);
            fd = -1;
        }
        if (fd < 0 && (fd = ::open(path, O_RDONLY)) < 0)
            continue;
        if (::lseek(fd, static_cast<off_t>(offset), SEEK_SET) < 0)
            continue;
        while (bytes > 0) {
            const auto got = ::read(fd, p, bytes);
            if (got <= 0)
                break;
            p += got;
            offset += static_cast<std::uint64_t>(got);
            bytes -= static_cast<std::size_t>(got);
        }
        if (bytes == 0)
            return true;
    }
    return false;
}
// Reads a whole small file (the save, an .ini). A stream gives what it had read when a read fails,
// as if the file ended there; this opens it again and goes on from that byte, and gives up after
// eight failures in a row. missing is not failed: a file that failed must not be written over.
enum class DsiFileRead { ok, missing, failed };
inline DsiFileRead dsi_read_file(const char *path, std::string &out) {
    out.clear();
    for (int failures = 0; failures < 8; ++failures) {
        const int fd = ::open(path, O_RDONLY);
        if (fd < 0) {
            if (errno == ENOENT || errno == ENOTDIR)
                return DsiFileRead::missing;
            continue;
        }
        struct Close {
            int fd;
            ~Close() { ::close(fd); }
        } close_it{fd};
        if (::lseek(fd, static_cast<off_t>(out.size()), SEEK_SET) < 0)
            continue;
        char buffer[512];
        ssize_t got = 0;
        while ((got = ::read(fd, buffer, sizeof buffer)) > 0) {
            out.append(buffer, static_cast<std::size_t>(got));
            failures = -1;
        }
        if (got == 0)
            return DsiFileRead::ok;
    }
    out.clear();
    return DsiFileRead::failed;
}
} // namespace regml
