#include <keel/base/file.hpp>

#include <keel/base/path.hpp>
#include <keel/base/rt_guard.hpp>

#include <atomic>
#include <cerrno>
#include <cstdio>
#include <filesystem>
#include <limits>
#include <string>
#include <system_error>

#if KEEL_OS_WINDOWS
#include <io.h>
#include <process.h>
#else
#include <unistd.h>
#endif

namespace keel::base {

File& File::operator=(File&& other) noexcept {
    if (this != &other) {
        close();
        file_ = other.file_;
        other.file_ = nullptr;
    }
    return *this;
}

Status File::open(const NonRealtime& /*nrt*/, const char* path, Mode mode) noexcept {
    guard::check(guard::Violation::FileIo);
    close();
    if (path == nullptr) {
        return baseError(BaseError::InvalidArgument, "null path");
    }
#if KEEL_OS_WINDOWS
    // The path is UTF-8 (keel/base/path.hpp); narrow fopen would read it in the host's code page.
    const wchar_t* flags = mode == Mode::Write ? L"wb" : mode == Mode::Append ? L"ab" : L"rb";
    file_ = _wfopen(pathFromUtf8(path).c_str(), flags);
#else
    const char* flags = mode == Mode::Write ? "wb" : mode == Mode::Append ? "ab" : "rb";
    file_ = std::fopen(path, flags);
#endif
    if (file_ == nullptr) {
        return baseError(errno == ENOENT ? BaseError::NotFound : BaseError::Io, "fopen failed");
    }
    return Status::success();
}

void File::close() noexcept {
    if (file_ != nullptr) {
        guard::check(guard::Violation::FileIo);
        std::fclose(file_);
        file_ = nullptr;
    }
}

Result<std::size_t> File::read(std::span<std::byte> buffer) noexcept {
    guard::check(guard::Violation::FileIo);
    if (file_ == nullptr) {
        return baseError(BaseError::InvalidArgument, "file not open");
    }
    if (buffer.empty()) {
        return std::size_t{0};
    }
    const std::size_t count = std::fread(buffer.data(), 1, buffer.size(), file_);
    if (count < buffer.size() && std::ferror(file_) != 0) {
        return baseError(BaseError::Io, "fread failed");
    }
    return count;
}

Result<std::size_t> File::write(std::span<const std::byte> data) noexcept {
    guard::check(guard::Violation::FileIo);
    if (file_ == nullptr) {
        return baseError(BaseError::InvalidArgument, "file not open");
    }
    if (data.empty()) {
        return std::size_t{0};
    }
    const std::size_t count = std::fwrite(data.data(), 1, data.size(), file_);
    if (count < data.size()) {
        return baseError(BaseError::Io, "fwrite failed");
    }
    return count;
}

Status File::seek(uint64_t offset) noexcept {
    guard::check(guard::Violation::FileIo);
    if (file_ == nullptr) {
        return baseError(BaseError::InvalidArgument, "file not open");
    }
#if KEEL_OS_WINDOWS
    using Offset = long long;
#else
    using Offset = off_t;
#endif
    if (offset > static_cast<uint64_t>(std::numeric_limits<Offset>::max())) {
        return baseError(BaseError::Capacity, "file offset is not representable");
    }
#if KEEL_OS_WINDOWS
    const int result = _fseeki64(file_, static_cast<Offset>(offset), SEEK_SET);
#else
    const int result = fseeko(file_, static_cast<Offset>(offset), SEEK_SET);
#endif
    return result == 0 ? Status{} : Status{baseError(BaseError::Io, "seek failed")};
}

Result<uint64_t> File::size() noexcept {
    guard::check(guard::Violation::FileIo);
    if (file_ == nullptr) {
        return baseError(BaseError::InvalidArgument, "file not open");
    }
#if KEEL_OS_WINDOWS
    const long long current = _ftelli64(file_);
    if (current < 0 || _fseeki64(file_, 0, SEEK_END) != 0) {
        return baseError(BaseError::Io, "seek failed");
    }
    const long long end = _ftelli64(file_);
    _fseeki64(file_, current, SEEK_SET);
#else
    const off_t current = ftello(file_);
    if (current < 0 || fseeko(file_, 0, SEEK_END) != 0) {
        return baseError(BaseError::Io, "seek failed");
    }
    const off_t end = ftello(file_);
    fseeko(file_, current, SEEK_SET);
#endif
    if (end < 0) {
        return baseError(BaseError::Io, "tell failed");
    }
    return static_cast<uint64_t>(end);
}

Status File::flush() noexcept {
    guard::check(guard::Violation::FileIo);
    if (file_ == nullptr) {
        return baseError(BaseError::InvalidArgument, "file not open");
    }
    return std::fflush(file_) == 0 ? Status::success() : Status{baseError(BaseError::Io, "fflush failed")};
}

Status File::sync() noexcept {
    KEEL_TRY(flush());
#if KEEL_OS_WINDOWS
    const int synced = _commit(_fileno(file_));
#else
    const int synced = ::fsync(fileno(file_));
#endif
    return synced == 0 ? Status::success() : Status{baseError(BaseError::Io, "sync failed")};
}

Status removeFile(const NonRealtime& /*nrt*/, const char* path) noexcept {
    guard::check(guard::Violation::FileIo);
    if (path == nullptr) {
        return baseError(BaseError::InvalidArgument, "null path");
    }
#if KEEL_OS_WINDOWS
    const int removed = _wremove(pathFromUtf8(path).c_str());
#else
    const int removed = std::remove(path);
#endif
    if (removed == 0 || errno == ENOENT) {
        return Status::success();
    }
    return baseError(BaseError::Io, "remove failed");
}

bool fileExists(const NonRealtime& nrt, const char* path) noexcept {
    File file;
    return file.open(nrt, path, File::Mode::Read).ok();
}

Result<std::vector<std::byte>> readFile(const NonRealtime& nrt, const char* path) {
    File file;
    KEEL_TRY(file.open(nrt, path, File::Mode::Read));
    Result<uint64_t> size = file.size();
    if (!size.ok()) {
        return size.error();
    }
    std::vector<std::byte> bytes(static_cast<std::size_t>(size.value()));
    std::size_t total = 0;
    while (total < bytes.size()) {
        Result<std::size_t> got = file.read(std::span<std::byte>(bytes.data() + total, bytes.size() - total));
        if (!got.ok()) {
            return got.error();
        }
        if (got.value() == 0) {
            break;
        }
        total += got.value();
    }
    bytes.resize(total);
    return bytes;
}

Status writeFile(const NonRealtime& nrt, const char* path, std::span<const std::byte> data) noexcept {
    File file;
    KEEL_TRY(file.open(nrt, path, File::Mode::Write));
    std::size_t total = 0;
    while (total < data.size()) {
        Result<std::size_t> wrote = file.write(data.subspan(total));
        if (!wrote.ok()) {
            return wrote.error();
        }
        if (wrote.value() == 0) {
            return baseError(BaseError::Io, "short write");
        }
        total += wrote.value();
    }
    return file.flush();
}

Status writeFileAtomic(const NonRealtime& nrt, const char* path, std::span<const std::byte> data) {
    guard::check(guard::Violation::FileIo);
    if (path == nullptr) {
        return baseError(BaseError::InvalidArgument, "null path");
    }
    // A name beside the target that nothing else is using: this process, and a count within it.
    static std::atomic<std::uint32_t> sequence{0};
#if KEEL_OS_WINDOWS
    const int process = _getpid();
#else
    const int process = static_cast<int>(::getpid());
#endif
    std::string unfinished(path);
    unfinished += ".keel-new-";
    unfinished += std::to_string(process);
    unfinished += '-';
    unfinished += std::to_string(sequence.fetch_add(1, std::memory_order_relaxed));

    Status written = Status::success();
    {
        File file;
        written = file.open(nrt, unfinished.c_str(), File::Mode::Write);
        std::size_t total = 0;
        while (written.ok() && total < data.size()) {
            const Result<std::size_t> wrote = file.write(data.subspan(total));
            if (!wrote.ok()) {
                written = wrote.error();
            } else if (wrote.value() == 0) {
                written = baseError(BaseError::Io, "short write");
            } else {
                total += wrote.value();
            }
        }
        if (written.ok()) {
            written = file.sync(); // on the device before it takes the name, or a power loss could leave the name on nothing
        }
    } // closed here: Windows does not rename an open file
    if (written.ok()) {
        // One step on both platforms: rename() on POSIX, MoveFileEx with replacement on Windows. `path`
        // itself is never opened for writing, which is the whole of the guarantee.
        std::error_code failed;
        std::filesystem::rename(pathFromUtf8(unfinished), pathFromUtf8(path), failed);
        if (failed) {
            written = baseError(BaseError::Io, "the new file could not take the old one's place");
        }
    }
    if (!written.ok()) {
        static_cast<void>(removeFile(nrt, unfinished.c_str()));
    }
    return written;
}

} // namespace keel::base
