#include "engine/worker.hpp"

#include <signal.h>
#include <sys/prctl.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cerrno>
#include <chrono>
#include <exception>
#include <system_error>

#include "engine/ipc.hpp"

namespace tileforge::ipc {

namespace {

ForkFunction fork_function = nullptr;  // see set_fork_function()

[[noreturn]] void run_child(Pipe& command, Pipe& result, pid_t supervisor, const RunConfig& config,
                            const RenderFn& render, TileStore& store,
                            const std::vector<int>& close_in_child) {
  // Keep only our own two ends. The supervisor's ends and the other workers'
  // pipes must go, so that end-of-file reaches whoever is waiting for it.
  close_fd(command.write_fd);
  close_fd(result.read_fd);
  for (int fd : close_in_child) close_fd(fd);

  // Ctrl-C reaches the whole foreground process group; only the supervisor
  // decides what to do about it.
  signal(SIGINT, SIG_IGN);

  // Die with the supervisor. The check after prctl() covers a supervisor that
  // was killed between fork() and prctl(), when no signal would be sent.
  if (prctl(PR_SET_PDEATHSIG, SIGKILL) != 0) _exit(kExitSetup);
  if (getppid() != supervisor) _exit(kExitOrphan);

  int code = kExitCrash;
  try {
    code = worker_loop(command.read_fd, result.write_fd, config, render, store);
  } catch (...) {
    code = kExitCrash;
  }
  // _exit() and not exit(): the child must not run the supervisor's atexit
  // handlers or flush stdio buffers it inherited from it.
  _exit(code);
}

}  // namespace

WorkerHandle spawn_worker(const RunConfig& config, const RenderFn& render, TileStore& store,
                          const std::vector<int>& close_in_child) {
  Pipe command = make_pipe();
  Pipe result;
  try {
    result = make_pipe();
  } catch (...) {
    close_fd(command.read_fd);
    close_fd(command.write_fd);
    throw;
  }

  const pid_t supervisor = getpid();
  const pid_t pid = fork_function != nullptr ? fork_function() : fork();
  if (pid < 0) {
    const int error = errno;
    close_fd(command.read_fd);
    close_fd(command.write_fd);
    close_fd(result.read_fd);
    close_fd(result.write_fd);
    throw std::system_error(error, std::generic_category(), "fork");
  }
  if (pid == 0) run_child(command, result, supervisor, config, render, store, close_in_child);

  // Supervisor: keep the write end of the command pipe and the read end of the
  // result pipe; the child owns the other two.
  close_fd(command.read_fd);
  close_fd(result.write_fd);
  return WorkerHandle{pid, command.write_fd, result.read_fd};
}

int worker_loop(int command_fd, int result_fd, const RunConfig& config, const RenderFn& render,
                TileStore& store) {
  while (true) {
    CommandMsg command;
    const ReadStatus status = read_message(command_fd, command);
    if (status == ReadStatus::Eof) return kExitOk;  // the supervisor closed our pipe
    if (status == ReadStatus::Truncated) return kExitProtocol;
    if (command.magic != kProtocolMagic) return kExitProtocol;
    if (command.type == CommandType::Shutdown) return kExitOk;
    if (command.type != CommandType::Assign) return kExitProtocol;

    ResultMsg result;
    result.tile_id = command.tile.id;
    result.attempt = command.attempt;
    result.pid = static_cast<std::int32_t>(getpid());

    const auto start = std::chrono::steady_clock::now();
    try {
      const Rgb rgb = render(config, command.tile);
      const auto rendered = std::chrono::steady_clock::now();
      result.render_us = static_cast<std::uint64_t>(
          std::chrono::duration_cast<std::chrono::microseconds>(rendered - start).count());
      store.write_temp(command.tile, command.attempt, rgb);
      result.type = ResultType::Done;
      result.error = 0;
    } catch (const std::system_error& error) {
      result.type = ResultType::Error;
      result.error = error.code().value() != 0 ? error.code().value() : EIO;
    } catch (...) {
      result.type = ResultType::Error;
      result.error = EIO;
    }

    // EPIPE means the supervisor is gone, so there is nobody to work for.
    if (!send_message(result_fd, result)) return kExitOk;
  }
}

int wait_for(pid_t pid) {
  int status = 0;
  while (waitpid(pid, &status, 0) < 0) {
    if (errno != EINTR) throw std::system_error(errno, std::generic_category(), "waitpid");
  }
  return status;
}

std::optional<int> try_wait(pid_t pid) {
  int status = 0;
  while (true) {
    const pid_t reaped = waitpid(pid, &status, WNOHANG);
    if (reaped == pid) return status;
    if (reaped == 0) return std::nullopt;
    if (errno != EINTR) throw std::system_error(errno, std::generic_category(), "waitpid");
  }
}

void set_fork_function(ForkFunction function) { fork_function = function; }

std::string describe_exit(int wait_status) {
  if (WIFEXITED(wait_status)) return "exit " + std::to_string(WEXITSTATUS(wait_status));
  if (WIFSIGNALED(wait_status)) return "signal " + std::to_string(WTERMSIG(wait_status));
  return "status " + std::to_string(wait_status);
}

}  // namespace tileforge::ipc
