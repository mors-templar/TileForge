// Two workers side by side. Killing the first must give end-of-file on its
// result pipe and nowhere else: the second worker closed its copies of the
// first worker's descriptors, so it does not keep that pipe open, and it keeps
// working.

#include "check.hpp"
#include "engine/ipc.hpp"
#include "engine/worker.hpp"
#include "engine_fakes.hpp"

#include <poll.h>
#include <signal.h>
#include <unistd.h>

using namespace tileforge;
using namespace tileforge::ipc;
using namespace tileforge::testing;

namespace {

constexpr int kTimeoutMs = 10'000;

bool readable_now(int fd) {
  pollfd entry{fd, POLLIN, 0};
  return poll(&entry, 1, 0) > 0;
}

}  // namespace

int main() {
  signal(SIGPIPE, SIG_IGN);
  TempDir dir;
  RunConfig config;
  FakeStore store(dir.path());

  WorkerHandle first = spawn_worker(config, fake_render, store, {});
  WorkerHandle second = spawn_worker(config, fake_render, store, {first.command_fd, first.result_fd});
  CHECK(first.pid > 0 && second.pid > 0 && first.pid != second.pid);

  CHECK(kill(first.pid, SIGKILL) == 0);
  CHECK(wait_readable(first.result_fd, kTimeoutMs));
  ResultMsg result;
  CHECK(read_message(first.result_fd, result) == ReadStatus::Eof);
  CHECK(describe_exit(wait_for(first.pid)) == "signal 9");
  CHECK(!send_message(first.command_fd, CommandMsg{}));  // EPIPE: nobody reads it any more
  close_fd(first.command_fd);
  close_fd(first.result_fd);

  // The second worker's pipe has no end-of-file and it still renders.
  CHECK(!readable_now(second.result_fd));
  CommandMsg command;
  command.type = CommandType::Assign;
  command.attempt = 1;
  command.tile = Tile{3, 3, 0, 4, 1, 3, TilePriority::Normal};
  CHECK(send_message(second.command_fd, command));
  CHECK(wait_readable(second.result_fd, kTimeoutMs));
  CHECK(read_message(second.result_fd, result) == ReadStatus::Ok);
  CHECK(result.type == ResultType::Done && result.pid == second.pid && result.tile_id == 3);

  CHECK(send_message(second.command_fd, CommandMsg{}));  // Shutdown
  CHECK(wait_readable(second.result_fd, kTimeoutMs));
  CHECK(read_message(second.result_fd, result) == ReadStatus::Eof);
  CHECK(describe_exit(wait_for(second.pid)) == "exit 0");
  close_fd(second.command_fd);
  close_fd(second.result_fd);
}
