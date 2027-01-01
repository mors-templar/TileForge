// One real worker child with a fake store and render function: a tile goes
// through and comes back as Done, a throwing render comes back as Error, and
// the child exits on Shutdown, end-of-file and a bad magic number. Also checks
// that it ignores SIGINT and dies with the supervisor.

#include "check.hpp"
#include "engine/ipc.hpp"
#include "engine/worker.hpp"
#include "engine_fakes.hpp"

#include <signal.h>
#include <sys/wait.h>
#include <unistd.h>

#include <fstream>
#include <stdexcept>
#include <string>

using namespace tileforge;
using namespace tileforge::ipc;
using namespace tileforge::testing;

namespace {

constexpr int kTimeoutMs = 10'000;

// Tile 99 fails to render, everything else renders normally.
Rgb render_or_throw(const RunConfig& config, const Tile& tile) {
  if (tile.id == 99) throw std::runtime_error("render failed on purpose");
  return fake_render(config, tile);
}

// True while pid names a process that is still running (not a zombie).
bool alive(pid_t pid) {
  std::ifstream stat("/proc/" + std::to_string(pid) + "/stat");
  std::string line;
  if (!std::getline(stat, line)) return false;
  const auto close_paren = line.rfind(')');
  return close_paren != std::string::npos && close_paren + 2 < line.size() && line[close_paren + 2] != 'Z';
}

CommandMsg assign(const Tile& tile, std::uint32_t attempt) {
  CommandMsg command;
  command.type = CommandType::Assign;
  command.attempt = attempt;
  command.tile = tile;
  return command;
}

ResultMsg next_result(const WorkerHandle& worker) {
  CHECK(wait_readable(worker.result_fd, kTimeoutMs));
  ResultMsg result;
  CHECK(read_message(worker.result_fd, result) == ReadStatus::Ok);
  CHECK(result.magic == kProtocolMagic);
  return result;
}

// Waits for end-of-file on the result pipe, then reaps the child.
std::string finish(WorkerHandle& worker) {
  CHECK(wait_readable(worker.result_fd, kTimeoutMs));
  ResultMsg ignored;
  CHECK(read_message(worker.result_fd, ignored) == ReadStatus::Eof);
  close_fd(worker.result_fd);
  close_fd(worker.command_fd);
  return describe_exit(wait_for(worker.pid));
}

void test_tile_round_trip() {
  TempDir dir;
  RunConfig config;
  config.run_dir = dir.path();
  FakeStore store(dir.path());
  const std::size_t fds_before = open_fd_count();

  WorkerHandle worker = spawn_worker(config, render_or_throw, store, {});
  CHECK(worker.pid > 0);
  CHECK(open_fd_count() == fds_before + 2);  // the supervisor keeps exactly two ends

  const Tile tile{5, 5, 0, 4, 1, 5, TilePriority::Normal};
  CHECK(send_message(worker.command_fd, assign(tile, 1)));
  const ResultMsg done = next_result(worker);
  CHECK(done.type == ResultType::Done);
  CHECK(done.tile_id == 5 && done.attempt == 1);
  CHECK(done.pid == worker.pid);
  CHECK(done.error == 0);
  CHECK(fs::file_size(store.temp_path(5, 1)) == 4 * 4 * 3);
  CHECK(store.publish(tile, 1) == PublishResult::Published);

  // A second attempt of another tile in the same worker, then an error.
  const Tile other{6, 6, 0, 4, 1, 6, TilePriority::High};
  CHECK(send_message(worker.command_fd, assign(other, 2)));
  const ResultMsg second = next_result(worker);
  CHECK(second.type == ResultType::Done && second.tile_id == 6 && second.attempt == 2);

  const Tile broken{99, 0, 1, 4, 1, 7, TilePriority::Normal};
  CHECK(send_message(worker.command_fd, assign(broken, 1)));
  const ResultMsg error = next_result(worker);
  CHECK(error.type == ResultType::Error);
  CHECK(error.tile_id == 99 && error.attempt == 1 && error.error != 0);

  CommandMsg shutdown;  // default type is Shutdown
  CHECK(send_message(worker.command_fd, shutdown));
  CHECK(finish(worker) == "exit 0");
  CHECK(open_fd_count() == fds_before);
}

void test_exit_on_command_eof() {
  TempDir dir;
  RunConfig config;
  FakeStore store(dir.path());
  WorkerHandle worker = spawn_worker(config, fake_render, store, {});
  close_fd(worker.command_fd);  // the supervisor has nothing more to say
  CHECK(finish(worker) == "exit 0");
}

void test_bad_magic() {
  TempDir dir;
  RunConfig config;
  FakeStore store(dir.path());
  WorkerHandle worker = spawn_worker(config, fake_render, store, {});
  CommandMsg bad = assign(Tile{1, 1, 0, 4, 1, 1, TilePriority::Normal}, 1);
  bad.magic = 0xdeadbeef;
  CHECK(send_message(worker.command_fd, bad));
  CHECK(finish(worker) == "exit " + std::to_string(kExitProtocol));
}

void test_ignores_sigint() {
  TempDir dir;
  RunConfig config;
  FakeStore store(dir.path());
  WorkerHandle worker = spawn_worker(config, fake_render, store, {});
  // Once it has answered one tile, it has finished its setup.
  CHECK(send_message(worker.command_fd, assign(Tile{1, 1, 0, 4, 1, 1, TilePriority::Normal}, 1)));
  CHECK(next_result(worker).type == ResultType::Done);

  CHECK(kill(worker.pid, SIGINT) == 0);
  CHECK(send_message(worker.command_fd, assign(Tile{2, 2, 0, 4, 1, 2, TilePriority::Normal}, 1)));
  CHECK(next_result(worker).type == ResultType::Done);
  CHECK(!try_wait(worker.pid).has_value());

  CommandMsg shutdown;
  CHECK(send_message(worker.command_fd, shutdown));
  CHECK(finish(worker) == "exit 0");
}

// A middle process starts a worker and is then killed. PR_SET_PDEATHSIG must
// take the worker down with it instead of leaving an orphan.
void test_dies_with_supervisor() {
  TempDir dir;
  Pipe report = make_pipe();
  const pid_t middle = fork();
  CHECK(middle >= 0);
  if (middle == 0) {
    close_fd(report.read_fd);
    RunConfig config;
    FakeStore store(dir.path());
    WorkerHandle worker = spawn_worker(config, fake_render, store, {report.write_fd});
    // Tell the test which pid to watch, once the worker has proved it is set up.
    CommandMsg command = assign(Tile{1, 1, 0, 4, 1, 1, TilePriority::Normal}, 1);
    ResultMsg result;
    if (!send_message(worker.command_fd, command) || read_message(worker.result_fd, result) != ReadStatus::Ok) _exit(1);
    const pid_t pid = worker.pid;
    if (!write_all(report.write_fd, &pid, sizeof pid)) _exit(1);
    pause();  // wait to be killed
    _exit(0);
  }
  close_fd(report.write_fd);
  pid_t worker_pid = -1;
  CHECK(wait_readable(report.read_fd, kTimeoutMs));
  CHECK(read_all(report.read_fd, &worker_pid, sizeof worker_pid) == ReadStatus::Ok);
  close_fd(report.read_fd);
  CHECK(worker_pid > 0);
  CHECK(kill(worker_pid, 0) == 0);

  CHECK(kill(middle, SIGKILL) == 0);
  CHECK(describe_exit(wait_for(middle)) == "signal 9");
  // The orphan is reparented to init (or a subreaper). It counts as dead once
  // the pid is gone or only a zombie is left waiting to be reaped.
  CHECK(wait_until([&] { return !alive(worker_pid); }, kTimeoutMs));
}

void test_describe_exit() {
  const pid_t exits = fork();
  CHECK(exits >= 0);
  if (exits == 0) _exit(1);
  CHECK(describe_exit(wait_for(exits)) == "exit 1");

  const pid_t killed = fork();
  CHECK(killed >= 0);
  if (killed == 0) {
    pause();
    _exit(0);
  }
  CHECK(kill(killed, SIGKILL) == 0);
  CHECK(describe_exit(wait_for(killed)) == "signal 9");
  CHECK_THROWS(wait_for(killed), std::system_error);  // already reaped
}

}  // namespace

int main() {
  signal(SIGPIPE, SIG_IGN);
  test_tile_round_trip();
  test_exit_on_command_eof();
  test_bad_magic();
  test_ignores_sigint();
  test_dies_with_supervisor();
  test_describe_exit();
}
