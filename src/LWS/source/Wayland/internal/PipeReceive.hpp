#pragma once
#include <cerrno>
#include <cstddef>
#include <pthread.h>
#include <signal.h>
#include <string>
#include <vector>
#include <time.h>
#include <utility>
#include <unistd.h>
namespace LWS::internal
{
    class FileDescriptor
    {
      public:
        explicit FileDescriptor(int value = -1) noexcept : value_(value) {}
        ~FileDescriptor() { reset(); }
        FileDescriptor(const FileDescriptor&) = delete;
        FileDescriptor& operator=(const FileDescriptor&) = delete;
        FileDescriptor(FileDescriptor&& other) noexcept : value_(std::exchange(other.value_, -1)) {}
        FileDescriptor& operator=(FileDescriptor&& other) noexcept
        {
            if (this != &other)
            {
                reset();
                value_ = std::exchange(other.value_, -1);
            }
            return *this;
        }
        [[nodiscard]] int get() const noexcept { return value_; }
        void reset() noexcept
        {
            if (value_ >= 0)
                close(std::exchange(value_, -1));
        }

      private:
        int value_;
    };

    // A closed drag target must not terminate the client with SIGPIPE.
    inline ssize_t writePipe(int descriptor, const char* bytes, size_t count)
    {
        sigset_t blocked, previous, pending;
        sigemptyset(&blocked);
        sigaddset(&blocked, SIGPIPE);
        pthread_sigmask(SIG_BLOCK, &blocked, &previous);
        sigpending(&pending);
        const bool wasPending = sigismember(&pending, SIGPIPE);
        const auto written = write(descriptor, bytes, count);
        const int error = errno;
        if (written < 0 && error == EPIPE && !wasPending)
        {
            const timespec timeout{};
            sigtimedwait(&blocked, nullptr, &timeout);
        }
        pthread_sigmask(SIG_SETMASK, &previous, nullptr);
        errno = error;
        return written;
    }

    inline void appendPipeBytes(std::string& text, const char* bytes, size_t count)
    {
        text.append(bytes, count);
    }

    inline void appendPipeBytes(std::vector<std::byte>& bytes, const char* data, size_t count)
    {
        const auto* first = reinterpret_cast<const std::byte*>(data);
        bytes.insert(bytes.end(), first, first + count);
    }

    // Read only the current dispatch budget. Retain the final read result and errno so each caller
    // keeps its existing EOF, hangup, timeout, cancellation, and size-limit policy.
    template <typename Buffer>
    inline ssize_t receivePipe(int descriptor, Buffer& bytes, size_t limit, size_t budget)
    {
        char buffer[4096];
        ssize_t count = 0;
        size_t received = 0;
        do
        {
            do
            {
                count = read(descriptor, buffer, sizeof(buffer));
            } while (count < 0 && errno == EINTR);
            if (count > 0)
            {
                appendPipeBytes(bytes, buffer, static_cast<size_t>(count));
                received += static_cast<size_t>(count);
            }
        } while (count > 0 && received < budget && bytes.size() <= limit);
        return count;
    }
}  // namespace LWS::internal
