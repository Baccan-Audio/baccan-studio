#pragma once

#include <cerrno>
#include <cstring>
#include <filesystem>
#include <string>
#include <string_view>
#include <system_error>

#include <fcntl.h>
#include <unistd.h>

namespace baccan::core {

/// Replaces `file` with `data` so that a crash or a full disk never leaves it truncated: the data
/// goes to `<file>.tmp`, is flushed to disk, and only then takes the final name.
inline bool write_file_atomically(const std::filesystem::path& file, std::string_view data,
                                  std::string* error_out = nullptr) {
    std::filesystem::path tmp = file;
    tmp += ".tmp";
    const auto fail = [&](const std::string& what, int code) {
        if (error_out != nullptr) {
            *error_out = what + ": " + std::strerror(code);
        }
        (void)::unlink(tmp.c_str());
        return false;
    };
    const int fd = ::open(tmp.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0666);
    if (fd < 0) {
        return fail("Cannot open file for writing: " + file.string(), errno);
    }
    std::size_t done = 0;
    while (done < data.size()) {
        const ssize_t n = ::write(fd, data.data() + done, data.size() - done);
        if (n < 0 && errno == EINTR) {
            continue;
        }
        if (n <= 0) {
            const int code = n < 0 ? errno : ENOSPC;
            (void)::close(fd);
            return fail("Write error: " + file.string(), code);
        }
        done += static_cast<std::size_t>(n);
    }
    // Some file systems do not implement fsync; that alone is not a failed write.
    if (::fsync(fd) != 0 && errno != EINVAL && errno != ENOTSUP) {
        const int code = errno;
        (void)::close(fd);
        return fail("Write error: " + file.string(), code);
    }
    if (::close(fd) != 0) {
        return fail("Write error: " + file.string(), errno);
    }
    std::error_code ec;
    std::filesystem::rename(tmp, file, ec);
    if (ec) {
        return fail("Cannot replace " + file.string(), ec.value());
    }
    return true;
}

} // namespace baccan::core
