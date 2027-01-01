// Whole runs through the engine with real worker processes, a fake store and
// the real scheduler: one worker and four, every policy, saved tiles reused,
// and nothing left behind afterwards.

#include <signal.h>
#include <unistd.h>

#include <chrono>
#include <set>
#include <stdexcept>

#include "engine_harness.hpp"

using namespace tileforge;
using namespace tileforge::testing;

namespace {

std::vector<std::uint32_t> dispatch_order(const Harness& h) {
  std::vector<std::uint32_t> ids;
  for (const Event& event : h.of(EventType::TileDispatched)) ids.push_back(*event.tile_id);
  return ids;
}

void test_one_worker() {
  const std::vector<Tile> tiles = make_tiles(6);
  Harness h(1);
  auto engine = h.make(tiles);
  CHECK(h.run(*engine));
  check_event_rules(h.events);
  check_metrics_accept(tiles, h.events);

  CHECK(h.events.back().type == EventType::RunFinished);
  CHECK(h.count(EventType::WorkerSpawned) == 1);
  CHECK(h.of(EventType::WorkerSpawned)[0].worker == 0u);
  CHECK(h.count(EventType::TileQueued) == 6);
  CHECK(h.count(EventType::WorkerExited) == 0);  // a clean shutdown is not reported
  for (const Tile& tile : tiles) CHECK(h.published_count(tile.id) == 1);
  // FCFS with one worker runs the tiles in arrival order.
  CHECK((dispatch_order(h) == std::vector<std::uint32_t>{0, 1, 2, 3, 4, 5}));
  for (const Event& event : h.of(EventType::TilePublished)) {
    CHECK(event.attempt == 1);
    CHECK(event.pid == h.of(EventType::WorkerSpawned)[0].pid);
  }
  CHECK(h.store->published.size() == 6);
  CHECK(!h.step(*engine, 0));  // stays finished
  CHECK(!h.event_outside_step);
}

void test_four_workers(Policy policy) {
  const std::vector<Tile> tiles = make_tiles(24);
  Harness h(4, policy);
  // Slow enough that every worker gets something to do.
  auto engine = h.make(tiles, [](const RunConfig& config, const Tile& tile) {
    usleep(5'000);
    return fake_render(config, tile);
  });
  CHECK(h.run(*engine));
  check_event_rules(h.events);
  check_metrics_accept(tiles, h.events);

  CHECK(h.events.back().type == EventType::RunFinished);
  const auto spawned = h.of(EventType::WorkerSpawned);
  CHECK(spawned.size() == 4);
  std::set<std::int32_t> pids;
  for (std::uint32_t slot = 0; slot < 4; ++slot) {
    CHECK(spawned[slot].worker == slot);
    pids.insert(*spawned[slot].pid);
  }
  CHECK(pids.size() == 4);
  std::set<std::int32_t> used;
  for (const Event& event : h.of(EventType::TilePublished)) used.insert(*event.pid);
  CHECK(used.size() > 1);  // the work was shared
  for (const Tile& tile : tiles) CHECK(h.published_count(tile.id) == 1);

  MetricsCollector metrics(tiles);
  for (const Event& event : h.events) metrics.on_event(event);
  const RunMetrics result = metrics.result();
  CHECK(result.tiles == 24 && result.retries == 0);
}

// Fewer tiles than workers: only as many workers as there are tiles start.
void test_more_workers_than_tiles() {
  const std::vector<Tile> tiles = make_tiles(2);
  Harness h(4);
  auto engine = h.make(tiles);
  CHECK(h.run(*engine));
  check_event_rules(h.events);
  CHECK(h.count(EventType::WorkerSpawned) == 2);
  CHECK(h.count(EventType::TilePublished) == 2);
}

void test_some_tiles_saved() {
  const std::vector<Tile> tiles = make_tiles(8);
  Harness h(2);
  FakeStore& store = h.prepare_store();
  store.save(tiles[1]);
  store.save(tiles[6]);
  auto engine = h.make(tiles);
  CHECK(h.run(*engine));
  check_event_rules(h.events);
  check_metrics_accept(tiles, h.events);

  CHECK(h.store->recover_calls == 1);
  const auto recovered = h.of(EventType::TileRecovered);
  CHECK(recovered.size() == 2);
  CHECK(recovered[0].tile_id == 1u && recovered[1].tile_id == 6u);
  CHECK(h.count(EventType::TileQueued) == 6);
  // Saved tiles are never queued, dispatched or published again.
  for (const Event& event : h.events) {
    if (event.type == EventType::TileRecovered) continue;
    CHECK(event.tile_id != 1u && event.tile_id != 6u);
  }
  CHECK(h.count(EventType::TilePublished) == 6);
  CHECK(h.events.back().type == EventType::RunFinished);
}

void test_all_tiles_saved() {
  const std::vector<Tile> tiles = make_tiles(5);
  Harness h(4);
  FakeStore& store = h.prepare_store();
  for (const Tile& tile : tiles) store.save(tile);
  auto engine = h.make(tiles);
  CHECK(!h.step(*engine, 1000));  // done on the first step
  CHECK(h.events.size() == 7);
  CHECK(h.events.front().type == EventType::RunStarted);
  for (std::size_t i = 1; i <= 5; ++i) CHECK(h.events[i].type == EventType::TileRecovered);
  CHECK(h.events.back().type == EventType::RunFinished);
  CHECK(h.count(EventType::WorkerSpawned) == 0);
  CHECK(no_children());
}

// step() returns within its timeout even while a worker is busy.
void test_step_respects_timeout() {
  const std::vector<Tile> tiles = make_tiles(1);
  Harness h(1);
  auto engine = h.make(tiles, [](const RunConfig& config, const Tile& tile) {
    usleep(600'000);
    return fake_render(config, tile);
  });
  CHECK(h.step(*engine, 100));  // starts the worker and dispatches
  const auto before = std::chrono::steady_clock::now();
  CHECK(h.step(*engine, 100));
  const auto took = std::chrono::steady_clock::now() - before;
  CHECK(took >= std::chrono::milliseconds(90));
  CHECK(took < std::chrono::milliseconds(400));
  CHECK(h.run(*engine));
  CHECK(h.count(EventType::TilePublished) == 1);
}

// No worker process, zombie or descriptor outlives the engine.
void test_nothing_left_behind() {
  const std::size_t fds_before = open_fd_count();
  {
    const std::vector<Tile> tiles = make_tiles(12);
    Harness h(4);
    auto engine = h.make(tiles);
    CHECK(h.run(*engine));
    CHECK(no_children());  // reaped as soon as the run finished
  }
  CHECK(no_children());
  CHECK(open_fd_count() == fds_before);
}

void test_bad_arguments() {
  Harness h(1);
  h.config.workers = 0;
  CHECK_THROWS(h.make(make_tiles(1)), std::invalid_argument);
  h.config.workers = 5;
  CHECK_THROWS(h.make(make_tiles(1)), std::invalid_argument);
  h.config.workers = 2;
  EngineDeps missing;
  missing.scheduler = make_scheduler(Policy::Fcfs);
  missing.render = fake_render;
  CHECK_THROWS(make_engine(h.config, make_tiles(1), std::move(missing)), std::invalid_argument);
}

}  // namespace

int main() {
  test_one_worker();
  test_four_workers(Policy::Fcfs);
  test_four_workers(Policy::Sjf);
  test_four_workers(Policy::Priority);
  test_more_workers_than_tiles();
  test_some_tiles_saved();
  test_all_tiles_saved();
  test_step_respects_timeout();
  test_nothing_left_behind();
  test_bad_arguments();
}
