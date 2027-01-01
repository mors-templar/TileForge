// request_stop() lets in-flight tiles finish and then ends the run with
// RunStopped; destroying the engine mid-run shuts down and reaps every worker.

#include <unistd.h>

#include <chrono>
#include <set>

#include "engine_harness.hpp"

using namespace tileforge;
using namespace tileforge::testing;

namespace {

Rgb slow_render(const RunConfig& config, const Tile& tile) {
  usleep(20'000);
  return fake_render(config, tile);
}

void test_stop_mid_run() {
  const std::vector<Tile> tiles = make_tiles(40);
  Harness h(4);
  auto engine = h.make(tiles, slow_render);

  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(20);
  while (h.count(EventType::TilePublished) < 3) {
    CHECK(h.step(*engine, 50));
    CHECK(std::chrono::steady_clock::now() < deadline);
  }
  engine->request_stop();
  const std::size_t stop_at = h.events.size();
  CHECK(h.run(*engine));
  check_event_rules(h.events);
  check_metrics_accept(tiles, h.events);

  CHECK(h.events.back().type == EventType::RunStopped);
  CHECK(h.count(EventType::RunFinished) == 0);
  // Nothing is dispatched after the request...
  for (std::size_t i = stop_at; i < h.events.size(); ++i) CHECK(h.events[i].type != EventType::TileDispatched);
  // ...and every tile that was already running still gets published.
  std::set<std::uint32_t> dispatched;
  std::set<std::uint32_t> published;
  for (const Event& event : h.of(EventType::TileDispatched)) dispatched.insert(*event.tile_id);
  for (const Event& event : h.of(EventType::TilePublished)) published.insert(*event.tile_id);
  CHECK(dispatched == published);
  CHECK(published.size() < tiles.size());
  CHECK(no_children());
}

void test_stop_before_start() {
  const std::vector<Tile> tiles = make_tiles(3);
  Harness h(2);
  auto engine = h.make(tiles);
  engine->request_stop();
  CHECK(!h.step(*engine, 100));
  CHECK(h.events.front().type == EventType::RunStarted);
  CHECK(h.count(EventType::TileQueued) == 3);
  CHECK(h.count(EventType::WorkerSpawned) == 0);
  CHECK(h.events.back().type == EventType::RunStopped);
  CHECK(no_children());
}

// Destroying the engine while tiles are in flight reaps every worker and
// closes every descriptor, without emitting anything.
void test_destroy_mid_run() {
  const std::size_t fds_before = open_fd_count();
  Harness h(4);
  {
    auto engine = h.make(make_tiles(16), [](const RunConfig& config, const Tile& tile) {
      usleep(200'000);
      return fake_render(config, tile);
    });
    CHECK(h.step(*engine, 50));
    CHECK(h.step(*engine, 50));
    CHECK(h.count(EventType::TileDispatched) == 4);
    const std::size_t seen = h.events.size();
    const auto before = std::chrono::steady_clock::now();
    engine.reset();
    CHECK(std::chrono::steady_clock::now() - before < std::chrono::seconds(3));
    CHECK(h.events.size() == seen);
  }
  CHECK(!h.event_outside_step);
  CHECK(no_children());
  CHECK(open_fd_count() == fds_before);
}

// A worker that never answers is killed when the engine goes away.
void test_destroy_with_stuck_worker() {
  Harness h(1);
  {
    auto engine = h.make(make_tiles(1), [](const RunConfig&, const Tile&) -> Rgb {
      while (true) pause();
    });
    CHECK(h.step(*engine, 50));
    CHECK(h.count(EventType::TileDispatched) == 1);
  }
  CHECK(no_children());
}

}  // namespace

int main() {
  test_stop_mid_run();
  test_stop_before_start();
  test_destroy_mid_run();
  test_destroy_with_stuck_worker();
}
