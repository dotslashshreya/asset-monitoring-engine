#pragma once

#include <cstdio>
#include <filesystem>
#include <string_view>

namespace assetd {

/// RAII owner of a C stdio FILE*.
///
/// The constructor opens (and throws std::system_error on failure), the destructor closes.
/// So a file can't leak on any path out of a scope, early returns and exceptions included.
/// It is move-only: two handles closing the same FILE* would be a double free.
class FileHandle {
public:
    FileHandle() noexcept = default;
    FileHandle(const std::filesystem::path& path, const char* mode);

    /// Closes the file. Destructors must not throw, so a failure to close is ignored here;
    /// call close() first if you need to know about it.
    ~FileHandle();

    FileHandle(FileHandle&& other) noexcept;
    FileHandle& operator=(FileHandle&& other) noexcept;
    FileHandle(const FileHandle&) = delete;
    FileHandle& operator=(const FileHandle&) = delete;

    /// Writes all of `data` or throws std::system_error.
    void write(std::string_view data);

    /// Flushes stdio's buffer to the OS or throws std::system_error.
    void flush();

    /// Closes now and reports failure (fclose can fail while flushing buffered data,
    /// for example when the disk is full). Does nothing if already closed.
    void close();

    [[nodiscard]] bool is_open() const noexcept { return file_ != nullptr; }
    [[nodiscard]] std::FILE* get() const noexcept { return file_; }

private:
    std::FILE* file_ = nullptr;
};

}  // namespace assetd
