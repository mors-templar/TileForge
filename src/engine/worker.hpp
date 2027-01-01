#pragma once

// Worker processes: fork without exec, one command pipe and one result pipe per
// worker, the loop that runs in the child, and reaping.

#include <sys/types.h>

#include <optional>
#include <string>
#include <vector>

#include "tileforge/terrain.hpp"
#include "tileforge/tile_store.hpp"
#include "tileforge/types.hpp"

namespace tileforge::ipc {

// Exit codes of a worker process.
inline constexpr int kExitOk = 0;        // Shutdown received, or the supervisor closed the pipe
inline constexpr int kExitProtocol = 2;  // bad magic, unknown command or a truncated message
inline constexpr int kExitSetup = 3;     // prctl(PR_SET_PDEATHSIG) failed
inline constexpr int kExitOrphan = 4;    // the supervisor was already gone at start
inline constexpr int kExitCrash = 5;     // an unexpected exception escaped the loop

// The supervisor's view of one worker. command_fd is the write end of the
// command pipe and result_fd the read end of the result pipe.
struct WorkerHandle {
  pid_t pid = -1;
  int command_fd = -1;
  int result_fd = -1;
};

// Forks a worker. The child closes its copies of the supervisor's pipe ends and
// every descriptor in close_in_child, which must list the pipe ends of all
// other workers. If the child kept one of those, the supervisor would never
// see end-of-file when that other worker dies. Throws std::system_error if a
// pipe or the fork fails; nothing is left open in that case.
WorkerHandle spawn_worker(const RunConfig& config, const RenderFn& render, TileStore& store,
                          const std::vector<int>& close_in_child);

// The loop that runs in the child: read a CommandMsg, check it, render, write
// the temporary file, and report Done or Error. Returns the exit code when it
// receives Shutdown, when the command pipe reaches end-of-file, or when the
// supervisor stops reading results.
int worker_loop(int command_fd, int result_fd, const RunConfig& config, const RenderFn& render,
                TileStore& store);

// waitpid() for one child, retrying after EINTR. Returns the wait status.
// Throws std::system_error if pid is not a child of this process.
int wait_for(pid_t pid);

// Like wait_for() without blocking. Returns nullopt while the child runs.
std::optional<int> try_wait(pid_t pid);

// "exit 1", "signal 9", ...
std::string describe_exit(int wait_status);

// Test seam: when set, spawn_worker() calls this instead of fork(), so tests
// can make a fork fail on demand. It must behave like fork(), setting errno
// when it returns -1. Pass nullptr to go back to fork().
using ForkFunction = pid_t (*)();
void set_fork_function(ForkFunction function);

}  // namespace tileforge::ipc
