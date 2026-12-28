#pragma once
#include <unistd.h>
namespace android { namespace base {
class unique_fd {
public:
    unique_fd() : fd_(-1) {}
    explicit unique_fd(int fd) : fd_(fd) {}
    ~unique_fd() { reset(); }
    unique_fd(unique_fd&& o) noexcept : fd_(o.fd_) { o.fd_ = -1; }
    unique_fd& operator=(unique_fd&& o) noexcept { if (this != &o) { reset(o.fd_); o.fd_ = -1; } return *this; }
    unique_fd(const unique_fd&) = delete;
    unique_fd& operator=(const unique_fd&) = delete;
    int get() const { return fd_; }
    void reset(int nfd = -1) { if (fd_ >= 0) ::close(fd_); fd_ = nfd; }
private:
    int fd_;
};
}}
