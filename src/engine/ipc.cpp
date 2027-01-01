#include "engine/ipc.hpp"

#include <unistd.h>

#include <cerrno>
#include <system_error>

namespace tileforge::ipc {

bool write_all(int fd, const void* data, std::size_t size) {
  const auto* bytes = static_cast<const unsigned char*>(data);
  std::size_t done = 0;
  while (done < size) {
    const ssize_t written = ::write(fd, bytes + done, size - done);
    if (written < 0) {
      if (errno == EINTR) continue;
      if (errno == EPIPE) return false;
      throw std::system_error(errno, std::generic_category(), "write to pipe");
    }
    done += static_cast<std::size_t>(written);  // a short write just goes round again
  }
  return true;
}

ReadStatus read_all(int fd, void* data, std::size_t size) {
  auto* bytes = static_cast<unsigned char*>(data);
  std::size_t done = 0;
  while (done < size) {
    const ssize_t got = ::read(fd, bytes + done, size - done);
    if (got < 0) {
      if (errno == EINTR) continue;
      throw std::system_error(errno, std::generic_category(), "read from pipe");
    }
    if (got == 0) return done == 0 ? ReadStatus::Eof : ReadStatus::Truncated;
    done += static_cast<std::size_t>(got);
  }
  return ReadStatus::Ok;
}

Pipe make_pipe() {
  int fds[2];
  if (::pipe(fds) != 0) throw std::system_error(errno, std::generic_category(), "pipe");
  return Pipe{fds[0], fds[1]};
}

void close_fd(int& fd) noexcept {
  if (fd >= 0) {
    ::close(fd);
    fd = -1;
  }
}

}  // namespace tileforge::ipc
