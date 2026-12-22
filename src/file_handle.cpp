#include "assetd/file_handle.hpp"

#include <cerrno>
#include <stdexcept>
#include <string>
#include <system_error>
#include <utility>

namespace assetd {

namespace {

[[noreturn]] void throw_io_error(int err, const std::string& what) {
    throw std::system_error(err != 0 ? err : EIO, std::generic_category(), what);
}

}  // namespace

FileHandle::FileHandle(const std::filesystem::path& path, const char* mode) {
    errno = 0;
    file_ = std::fopen(path.string().c_str(), mode);
    if (file_ == nullptr) {
        throw_io_error(errno, "cannot open '" + path.string() + "'");
    }
}

FileHandle::~FileHandle() {
    if (file_ != nullptr) {
        std::fclose(file_);
    }
}

FileHandle::FileHandle(FileHandle&& other) noexcept : file_(std::exchange(other.file_, nullptr)) {}

FileHandle& FileHandle::operator=(FileHandle&& other) noexcept {
    if (this != &other) {
        if (file_ != nullptr) {
            std::fclose(file_);
        }
        file_ = std::exchange(other.file_, nullptr);
    }
    return *this;
}

void FileHandle::write(std::string_view data) {
    if (file_ == nullptr) {
        throw std::logic_error("write to a closed FileHandle");
    }
    if (data.empty()) {
        return;
    }
    errno = 0;
    if (std::fwrite(data.data(), 1, data.size(), file_) != data.size()) {
        throw_io_error(errno, "write failed");
    }
}

void FileHandle::flush() {
    if (file_ == nullptr) {
        throw std::logic_error("flush of a closed FileHandle");
    }
    errno = 0;
    if (std::fflush(file_) != 0) {
        throw_io_error(errno, "flush failed");
    }
}

void FileHandle::close() {
    std::FILE* file = std::exchange(file_, nullptr);
    errno = 0;
    if (file != nullptr && std::fclose(file) != 0) {
        throw_io_error(errno, "close failed");
    }
}

}  // namespace assetd
