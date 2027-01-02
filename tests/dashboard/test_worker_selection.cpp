#include "check.hpp"
#include "dashboard/terminal.hpp"
#include "tileforge/terrain.hpp"

#include <unistd.h>

using namespace tileforge;

int main() {
  RunConfig run;
  run.tiles_x = run.workers = 2;
  run.tiles_y = 1;
  DashboardState state(run, plan_tiles(run));
  const auto first = getpid() + 1;
  const auto second = getpid() + 2;
  const auto replacement = getpid() + 3;

  CHECK(!busy_worker_pid(state));
  state.on_event({EventType::RunStarted, 0});
  state.on_event({EventType::TileQueued, 1, {}, {}, 0});
  state.on_event({EventType::TileQueued, 2, {}, {}, 1});
  state.on_event({EventType::WorkerSpawned, 3, 0, first});
  state.on_event({EventType::WorkerSpawned, 4, 1, second});
  CHECK(!busy_worker_pid(state));
  state.on_event({EventType::TileDispatched, 5, 1, second, 1, 1});
  CHECK(busy_worker_pid(state) == second);
  state.on_event({EventType::TileDispatched, 6, 0, first, 0, 1});
  CHECK(busy_worker_pid(state) == first);
  state.on_event({EventType::WorkerExited, 7, 0, first, 0, 1});
  CHECK(busy_worker_pid(state) == second);
  state.on_event({EventType::TileRequeued, 8, 0, first, 0, 1});
  state.on_event({EventType::WorkerSpawned, 9, 0, replacement});
  CHECK(busy_worker_pid(state) == second);
  state.on_event({EventType::TilePublished, 10, 1, second, 1, 1});
  CHECK(!busy_worker_pid(state));
  state.on_event({EventType::TileDispatched, 11, 0, replacement, 0, 2});
  CHECK(busy_worker_pid(state) == replacement);
  state.on_event({EventType::TilePublished, 12, 0, replacement, 0, 2});
  state.on_event({EventType::RunFinished, 13});
  CHECK(!busy_worker_pid(state));

  // Even malformed input must never target a process group, init or this process.
  for (auto pid : {-1, 0, 1, getpid()}) {
    DashboardState invalid(run, plan_tiles(run));
    invalid.on_event({EventType::RunStarted, 0});
    invalid.on_event({EventType::TileQueued, 1, {}, {}, 0});
    invalid.on_event({EventType::WorkerSpawned, 2, 0, pid});
    invalid.on_event({EventType::TileDispatched, 3, 0, pid, 0, 1});
    CHECK(!busy_worker_pid(invalid));
  }
}
