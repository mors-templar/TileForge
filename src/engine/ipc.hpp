#pragma once

// Whole-message I/O on pipes. Every message in protocol.hpp has a fixed size,
// so "a message" is simply that many bytes, and these helpers keep calling
// read() or write() until all of them have moved.

#include <cstddef>

#include "tileforge/protocol.hpp"

namespace tileforge::ipc {

enum class ReadStatus {
  Ok,         // the whole message arrived
  Eof,        // end-of-file before the first byte: the writer closed cleanly
  Truncated,  // end-of-file partway through: the writer died mid-message
};

// Writes all `size` bytes, retrying after EINTR and short writes. Returns false
// if the reader has closed its end (EPIPE). SIGPIPE must be ignored, otherwise
// that case kills the process instead. Throws std::system_error for any other
// error.
bool write_all(int fd, const void* data, std::size_t size);

// Reads exactly `size` bytes, retrying after EINTR and short reads. Throws
// std::system_error for an error other than end-of-file.
ReadStatus read_all(int fd, void* data, std::size_t size);

inline bool send_message(int fd, const CommandMsg& message) { return write_all(fd, &message, sizeof message); }
inline bool send_message(int fd, const ResultMsg& message) { return write_all(fd, &message, sizeof message); }
inline ReadStatus read_message(int fd, CommandMsg& message) { return read_all(fd, &message, sizeof message); }
inline ReadStatus read_message(int fd, ResultMsg& message) { return read_all(fd, &message, sizeof message); }

struct Pipe {
  int read_fd = -1;
  int write_fd = -1;
};

// Throws std::system_error if the pipe cannot be created.
Pipe make_pipe();

// Closes fd if it is open and sets it to -1. close() is not retried after
// EINTR, because Linux has already released the descriptor by then.
void close_fd(int& fd) noexcept;

}  // namespace tileforge::ipc
