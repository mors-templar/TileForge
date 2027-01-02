#include "check.hpp"
#include "dashboard/state.hpp"

#include <cstdint>
#include <initializer_list>
#include <stdexcept>
#include <vector>

using namespace tileforge;

namespace {

const std::vector<Tile> kTiles = {
    {0, 0, 0, 16, 4, 0, TilePriority::High},
    {1, 1, 0, 16, 2, 1, TilePriority::Normal},
};

RunConfig config(std::uint32_t workers = 1) {
  RunConfig run;
  run.tiles_x = 2;
  run.tiles_y = 1;
  run.tile_size = 16;
  run.policy = Policy::Priority;
  run.workers = workers;
  run.max_attempts = 2;
  return run;
}

void replay(DashboardState& state, std::initializer_list<Event> events) {
  for (const Event& event : events) state.on_event(event);
}

void normal_run() {
  DashboardState state(config(2), kTiles);
  CHECK(state.phase() == RunPhase::Ready);
  CHECK(state.config().policy == Policy::Priority);
  CHECK(state.count(TileState::Queued) == 2);
  CHECK(state.workers().size() == 2 && !state.workers()[0].pid);
  CHECK(state.elapsed_us() == 0 && state.recent().empty());

  replay(state, {{EventType::RunStarted, 10},
                 {EventType::TileQueued, 11, {}, {}, 0},
                 {EventType::TileQueued, 12, {}, {}, 1},
                 {EventType::WorkerSpawned, 13, 0, 101},
                 {EventType::WorkerSpawned, 14, 1, 102},
                 {EventType::TileDispatched, 15, 0, 101, 0, 1},
                 {EventType::TileDispatched, 16, 1, 102, 1, 1}});
  CHECK(state.phase() == RunPhase::Running && state.elapsed_us() == 6);
  CHECK(state.count(TileState::Queued) == 0 && state.count(TileState::Running) == 2);
  CHECK(state.workers()[0].tile_id == 0 && state.workers()[1].tile_id == 1);

  state.on_event({EventType::TilePublished, 20, {}, {}, 1, 1});
  CHECK(state.workers()[1].pid == 102 && !state.workers()[1].tile_id);
  CHECK(state.workers()[1].attempt == 0 && state.workers()[0].tile_id == 0);
  CHECK(state.tiles()[1] == TileState::Published && state.tiles()[0] == TileState::Running);
  replay(state, {{EventType::TilePublished, 24, 0, 101, 0, 1}, {EventType::RunFinished, 25}});
  CHECK(state.phase() == RunPhase::Finished && state.elapsed_us() == 15);
  CHECK(state.count(TileState::Published) == 2 && state.retries() == 0);
  CHECK(!state.workers()[0].pid && !state.workers()[1].pid);
  CHECK(state.recent().size() == 8 && state.recent().front().t_us == 12);
  CHECK(state.recent().back().type == EventType::RunFinished);
}

void worker_replaced_in_same_slot() {
  DashboardState state(config(2), kTiles);
  replay(state, {{EventType::RunStarted, 0},
                 {EventType::TileQueued, 1, {}, {}, 0},
                 {EventType::TileQueued, 2, {}, {}, 1},
                 {EventType::WorkerSpawned, 3, 0, 101},
                 {EventType::WorkerSpawned, 4, 1, 102},
                 {EventType::TileDispatched, 5, 0, 101, 0, 1},
                 {EventType::TileDispatched, 6, 1, 102, 1, 1},
                 {EventType::WorkerExited, 7, 0, 101, 0, 1, 0, "signal 9"}});
  CHECK(!state.workers()[0].pid && !state.workers()[0].tile_id && state.workers()[0].attempt == 0);
  CHECK(state.workers()[1].pid == 102 && state.workers()[1].tile_id == 1);
  CHECK(state.recent().back().detail == "signal 9" && state.retries() == 0);
  state.on_event({EventType::TileRequeued, 8, 0, 101, 0, 1});
  CHECK(state.tiles()[0] == TileState::Queued && state.count(TileState::Queued) == 1);
  CHECK(state.retries() == 1 && !state.workers()[0].pid);
  state.on_event({EventType::WorkerSpawned, 9, 0, 103});
  CHECK(state.workers()[0].pid == 103 && !state.workers()[0].tile_id);
  state.on_event({EventType::TileDispatched, 10, 0, 103, 0, 2});
  CHECK(state.workers()[0].tile_id == 0 && state.workers()[0].attempt == 2);
  replay(state, {{EventType::TilePublished, 11, 1, 102, 1, 1},
                 {EventType::TilePublished, 12, 0, 103, 0, 2},
                 {EventType::RunFinished, 13}});
  CHECK(state.count(TileState::Published) == 2 && state.retries() == 1);
}

void resume_reuses_saved_tile() {
  DashboardState state(config(), kTiles);
  replay(state, {{EventType::RunStarted, 0},
                 {EventType::TileRecovered, 1, {}, {}, 0},
                 {EventType::TileQueued, 2, {}, {}, 1},
                 {EventType::WorkerSpawned, 3, 0, 101},
                 {EventType::TileDispatched, 4, 0, 101, 1, 1},
                 {EventType::TilePublished, 5, 0, 101, 1, 1},
                 {EventType::RunFinished, 6}});
  CHECK(state.tiles()[0] == TileState::Recovered && state.tiles()[1] == TileState::Published);
  CHECK(state.count(TileState::Recovered) == 1 && state.count(TileState::Published) == 1);
  CHECK(state.count(TileState::Queued) == 0 && state.retries() == 0);
}

void invalid_results_exhaust_attempts_without_replacing_worker() {
  DashboardState state(config(), kTiles);
  replay(state, {{EventType::RunStarted, 0},
                 {EventType::TileRecovered, 1, {}, {}, 1},
                 {EventType::TileQueued, 2, {}, {}, 0},
                 {EventType::WorkerSpawned, 3, 0, 101},
                 {EventType::TileDispatched, 4, 0, 101, 0, 1},
                 {EventType::TileRequeued, 5, 0, 101, 0, 1}});
  CHECK(state.workers()[0].pid == 101 && !state.workers()[0].tile_id);
  replay(state, {{EventType::TileDispatched, 6, 0, 101, 0, 2},
                 {EventType::TileFailed, 7, 0, 101, 0, 2}});
  CHECK(state.workers()[0].pid == 101 && !state.workers()[0].tile_id);
  state.on_event({EventType::RunFinished, 8});
  CHECK(state.phase() == RunPhase::Finished && state.tiles()[0] == TileState::Failed);
  CHECK(state.count(TileState::Failed) == 1 && state.count(TileState::Published) == 0);
  CHECK(state.retries() == 1 && state.count(TileState::Running) == 0);
}

void stop_leaves_unstarted_work_queued() {
  DashboardState state(config(), kTiles);
  replay(state, {{EventType::RunStarted, 1},
                 {EventType::TileQueued, 2, {}, {}, 0},
                 {EventType::TileQueued, 3, {}, {}, 1},
                 {EventType::WorkerSpawned, 4, 0, 101},
                 {EventType::TileDispatched, 5, 0, 101, 0, 1},
                 {EventType::TilePublished, 6, 0, 101, 0, 1},
                 {EventType::RunStopped, 7}});
  CHECK(state.phase() == RunPhase::Stopped && state.elapsed_us() == 6);
  CHECK(state.tiles()[0] == TileState::Published && state.tiles()[1] == TileState::Queued);
  CHECK(state.count(TileState::Queued) == 1 && !state.workers()[0].pid);
}

void invalid_tile_plans() {
  CHECK_THROWS(DashboardState(config(), {kTiles[0]}), std::invalid_argument);
  CHECK_THROWS(DashboardState(config(), {kTiles[0], kTiles[0]}), std::invalid_argument);
}

}  // namespace

int main() {
  normal_run();
  worker_replaced_in_same_slot();
  resume_reuses_saved_tile();
  invalid_results_exhaust_attempts_without_replacing_worker();
  stop_leaves_unstarted_work_queued();
  invalid_tile_plans();
}
