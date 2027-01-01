// Whole-message reads and writes on a pipe: round trip, short reads and writes,
// EINTR, clean end-of-file, end-of-file partway through, and EPIPE.

#include "check.hpp"
#include "engine/ipc.hpp"

#include <signal.h>
#include <sys/time.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include <algorithm>
#include <cstring>
#include <system_error>
#include <vector>

using namespace tileforge;
using namespace tileforge::ipc;

namespace {

void pause_ms(long ms) {
  timespec delay{ms / 1000, (ms % 1000) * 1'000'000L};
  while (nanosleep(&delay, &delay) != 0) {
  }
}

int wait_child(pid_t pid) {
  int status = 0;
  while (waitpid(pid, &status, 0) < 0) {
  }
  return status;
}

ResultMsg sample_result(std::uint32_t tile_id) {
  ResultMsg message;
  message.type = ResultType::Done;
  message.tile_id = tile_id;
  message.attempt = 3;
  message.pid = 4242;
  message.error = 0;
  message.render_us = 123456789;
  return message;
}

bool same(const ResultMsg& a, const ResultMsg& b) { return std::memcmp(&a, &b, sizeof a) == 0; }

void test_round_trip() {
  Pipe pipe = make_pipe();

  CommandMsg command;
  command.type = CommandType::Assign;
  command.attempt = 2;
  command.tile = Tile{17, 1, 2, 64, 9, 17, TilePriority::High};
  CHECK(send_message(pipe.write_fd, command));
  for (std::uint32_t id = 0; id < 3; ++id) CHECK(send_message(pipe.write_fd, sample_result(id)));

  CommandMsg command_in;
  CHECK(read_message(pipe.read_fd, command_in) == ReadStatus::Ok);
  CHECK(std::memcmp(&command, &command_in, sizeof command) == 0);
  for (std::uint32_t id = 0; id < 3; ++id) {
    ResultMsg result_in;
    CHECK(read_message(pipe.read_fd, result_in) == ReadStatus::Ok);
    CHECK(same(result_in, sample_result(id)));
  }
  close_fd(pipe.read_fd);
  close_fd(pipe.write_fd);
  CHECK(pipe.read_fd == -1 && pipe.write_fd == -1);
}

// A child writes the message one byte at a time, so the reader sees many
// short reads and has to keep going.
void test_short_reads() {
  Pipe pipe = make_pipe();
  const ResultMsg expected = sample_result(7);
  const pid_t pid = fork();
  CHECK(pid >= 0);
  if (pid == 0) {
    close_fd(pipe.read_fd);
    const auto* bytes = reinterpret_cast<const unsigned char*>(&expected);
    for (std::size_t i = 0; i < sizeof expected; ++i) {
      if (!write_all(pipe.write_fd, bytes + i, 1)) _exit(1);
      pause_ms(1);
    }
    _exit(0);
  }
  close_fd(pipe.write_fd);
  ResultMsg got;
  CHECK(read_message(pipe.read_fd, got) == ReadStatus::Ok);
  CHECK(same(got, expected));
  CHECK(read_message(pipe.read_fd, got) == ReadStatus::Eof);
  close_fd(pipe.read_fd);
  const int status = wait_child(pid);
  CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 0);
}

// 256 KiB is more than a pipe holds, so write() returns short counts while a
// slow child drains the other end.
void test_short_writes() {
  Pipe pipe = make_pipe();
  std::vector<unsigned char> data(256 * 1024);
  for (std::size_t i = 0; i < data.size(); ++i) data[i] = static_cast<unsigned char>(i * 31 + 7);

  const pid_t pid = fork();
  CHECK(pid >= 0);
  if (pid == 0) {
    close_fd(pipe.write_fd);
    std::vector<unsigned char> in(data.size());
    std::size_t done = 0;
    while (done < in.size()) {
      const std::size_t chunk = std::min<std::size_t>(4096, in.size() - done);
      if (read_all(pipe.read_fd, in.data() + done, chunk) != ReadStatus::Ok) _exit(1);
      done += chunk;
    }
    _exit(in == data ? 0 : 2);
  }
  close_fd(pipe.read_fd);
  CHECK(write_all(pipe.write_fd, data.data(), data.size()));
  close_fd(pipe.write_fd);
  const int status = wait_child(pid);
  CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 0);
}

volatile sig_atomic_t alarms = 0;
void on_alarm(int) { alarms = alarms + 1; }

// SIGALRM without SA_RESTART makes the blocked read() fail with EINTR. The
// helper must go back to reading and still return the whole message.
void test_eintr() {
  struct sigaction action {};
  action.sa_handler = on_alarm;
  sigemptyset(&action.sa_mask);
  action.sa_flags = 0;
  CHECK(sigaction(SIGALRM, &action, nullptr) == 0);

  Pipe pipe = make_pipe();
  const ResultMsg expected = sample_result(11);
  const pid_t pid = fork();
  CHECK(pid >= 0);
  if (pid == 0) {
    close_fd(pipe.read_fd);
    pause_ms(300);
    _exit(write_all(pipe.write_fd, &expected, sizeof expected) ? 0 : 1);
  }
  close_fd(pipe.write_fd);

  itimerval timer{};
  timer.it_value.tv_usec = 20'000;
  timer.it_interval.tv_usec = 20'000;
  CHECK(setitimer(ITIMER_REAL, &timer, nullptr) == 0);
  ResultMsg got;
  const ReadStatus status = read_message(pipe.read_fd, got);
  itimerval off{};
  CHECK(setitimer(ITIMER_REAL, &off, nullptr) == 0);

  CHECK(status == ReadStatus::Ok);
  CHECK(same(got, expected));
  CHECK(alarms > 0);
  close_fd(pipe.read_fd);
  const int child = wait_child(pid);
  CHECK(WIFEXITED(child) && WEXITSTATUS(child) == 0);
  signal(SIGALRM, SIG_DFL);
}

void test_clean_eof() {
  Pipe pipe = make_pipe();
  close_fd(pipe.write_fd);
  CommandMsg message;
  CHECK(read_message(pipe.read_fd, message) == ReadStatus::Eof);
  close_fd(pipe.read_fd);
}

void test_eof_partway() {
  Pipe pipe = make_pipe();
  const ResultMsg message = sample_result(3);
  CHECK(write_all(pipe.write_fd, &message, sizeof message / 2));
  close_fd(pipe.write_fd);
  ResultMsg got;
  CHECK(read_message(pipe.read_fd, got) == ReadStatus::Truncated);
  close_fd(pipe.read_fd);
}

void test_epipe() {
  Pipe pipe = make_pipe();
  close_fd(pipe.read_fd);
  CHECK(!send_message(pipe.write_fd, sample_result(1)));
  close_fd(pipe.write_fd);
}

void test_bad_descriptor_throws() {
  ResultMsg message;
  CHECK_THROWS(read_message(-1, message), std::system_error);
  CHECK_THROWS(send_message(-1, message), std::system_error);
}

}  // namespace

int main() {
  signal(SIGPIPE, SIG_IGN);  // as in the supervisor: EPIPE instead of death
  test_round_trip();
  test_short_reads();
  test_short_writes();
  test_eintr();
  test_clean_eof();
  test_eof_partway();
  test_epipe();
  test_bad_descriptor_throws();
}
