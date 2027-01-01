// Worker deaths other than T02: a tile that kills its worker every time, a
// worker that dies right after sending Done, two workers killed together, an
// idle worker dying, and a death after request_stop().

#include <signal.h>
#include <unistd.h>

#include <chrono>
#include <fstream>
#include <optional>
#include <string>

#include "engine_harness.hpp"

using namespace tileforge;
using namespace tileforge::testing;

namespace {

constexpr int kTimeoutMs = 20'000;

// The first attempt of each listed tile sleeps for a long time, so the test
// can be sure it is still running when it kills the worker.
RenderFn slow_first_attempt(const fs::path& dir, std::vector<std::uint32_t> slow) {
  return [dir, slow](const RunConfig& config, const Tile& tile) {
    const fs::path marker = dir / ("started-" + std::to_string(tile.id));
    if (std::find(slow.begin(), slow.end(), tile.id) != slow.end() && !fs::exists(marker)) {
      std::ofstream(marker).put('x');
      usleep(10'000'000);
    }
    usleep(5'000);
    return fake_render(config, tile);
  };
}

// Steps until the condition holds.
void step_until(Harness& h, Engine& engine, const std::function<bool()>& condition) {
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(kTimeoutMs);
  while (!condition()) {
    CHECK(h.step(engine, 20));
    CHECK(std::chrono::steady_clock::now() < deadline);
  }
}

std::optional<Event> dispatch_of(const Harness& h, std::uint32_t tile_id) {
  for (const Event& event : h.of(EventType::TileDispatched)) {
    if (event.tile_id == tile_id) return event;
  }
  return std::nullopt;
}

// True once pid has exited (a zombie waiting to be reaped counts) or is gone.
bool dead(pid_t pid) {
  std::ifstream stat("/proc/" + std::to_string(pid) + "/stat");
  std::string line;
  if (!std::getline(stat, line)) return true;
  const auto close_paren = line.rfind(')');
  return close_paren == std::string::npos || close_paren + 2 >= line.size() || line[close_paren + 2] == 'Z';
}

// The render of tile 2 kills its own worker. Each death requeues the tile
// until max_attempts is used up; then it fails and the run still finishes.
void test_tile_kills_worker_every_time() {
  const std::vector<Tile> tiles = make_tiles(6);
  Harness h(2);
  h.config.max_attempts = 3;
  auto engine = h.make(tiles, [](const RunConfig& config, const Tile& tile) {
    if (tile.id == 2) raise(SIGKILL);
    return fake_render(config, tile);
  });
  CHECK(h.run(*engine));
  check_event_rules(h.events);
  check_metrics_accept(tiles, h.events);
  CHECK(h.events.back().type == EventType::RunFinished);

  const auto exited = h.of(EventType::WorkerExited);
  CHECK(exited.size() == 3);
  for (const Event& event : exited) {
    CHECK(event.detail == "signal 9");
    CHECK(event.tile_id == 2u);
  }
  const auto requeued = h.of(EventType::TileRequeued);
  CHECK(requeued.size() == 2);
  CHECK(requeued[0].attempt == 1 && requeued[1].attempt == 2);
  const auto failed = h.of(EventType::TileFailed);
  CHECK(failed.size() == 1);
  CHECK(failed[0].tile_id == 2u && failed[0].attempt == 3);
  CHECK(failed[0].detail == "worker died (signal 9); 3 attempts used");
  for (const Tile& tile : tiles) CHECK(h.published_count(tile.id) == (tile.id == 2 ? 0u : 1u));
  // Every death while work remained got a replacement.
  CHECK(h.count(EventType::WorkerSpawned) >= 4);
  engine.reset();
  CHECK(no_children());
}

// The worker sends Done for tile 0 and is killed before the supervisor looks.
// The result is read before the end-of-file, so the tile counts and is not
// rendered again.
void test_worker_dies_right_after_done() {
  const std::vector<Tile> tiles = make_tiles(2);
  Harness h(1);
  auto engine = h.make(tiles, [](const RunConfig& config, const Tile& tile) {
    if (tile.id == 0) {
      // A helper process kills this worker shortly after the render returns,
      // while it waits for its next command.
      const pid_t killer = fork();
      if (killer == 0) {
        // Drop the copies of the worker's pipe ends, or the supervisor would
        // see end-of-file only when this helper exits, not when the worker dies.
        close_range(3, ~0U, 0);
        usleep(300'000);
        kill(getppid(), SIGKILL);
        _exit(0);
      }
    }
    return fake_render(config, tile);
  });
  CHECK(h.step(*engine, 0));  // start and dispatch tile 0
  const std::optional<Event> first = dispatch_of(h, 0);
  CHECK(first.has_value());
  CHECK(wait_until([&] { return dead(*first->pid); }, kTimeoutMs));  // dead before the next step
  CHECK(h.count(EventType::TilePublished) == 0);

  CHECK(h.run(*engine));
  check_event_rules(h.events);
  check_metrics_accept(tiles, h.events);
  CHECK(h.events.back().type == EventType::RunFinished);

  CHECK(h.count(EventType::TileRequeued) == 0);
  CHECK(h.published_count(0) == 1 && h.published_count(1) == 1);
  CHECK(h.of(EventType::TilePublished)[0].tile_id == 0u);
  CHECK(h.of(EventType::TilePublished)[0].attempt == 1);
  const auto exited = h.of(EventType::WorkerExited);
  CHECK(exited.size() == 1);
  CHECK(exited[0].pid == first->pid && exited[0].detail == "signal 9");
  CHECK(!exited[0].tile_id.has_value());  // it was idle when it died
  // Published first, then reported dead, then replaced in slot 0.
  std::size_t published_at = 0, exited_at = 0, respawned_at = 0;
  for (std::size_t i = 0; i < h.events.size(); ++i) {
    const Event& event = h.events[i];
    if (event.type == EventType::TilePublished && event.tile_id == 0u) published_at = i;
    if (event.type == EventType::WorkerExited) exited_at = i;
    if (event.type == EventType::WorkerSpawned && exited_at != 0 && respawned_at == 0) respawned_at = i;
  }
  CHECK(published_at < exited_at && exited_at < respawned_at);
  CHECK(h.events[respawned_at].worker == 0u);
  engine.reset();
  CHECK(no_children());
}

void test_two_workers_killed_together() {
  const std::vector<Tile> tiles = make_tiles(12);
  Harness h(4);
  auto engine = h.make(tiles, slow_first_attempt(h.dir.path(), {0, 1}));
  step_until(h, *engine, [&] { return dispatch_of(h, 0) && dispatch_of(h, 1); });
  CHECK(wait_until([&] {
    return fs::exists(h.dir.path() / "started-0") && fs::exists(h.dir.path() / "started-1");
  }, kTimeoutMs));
  const Event a = *dispatch_of(h, 0);
  const Event b = *dispatch_of(h, 1);
  CHECK(a.worker != b.worker);
  CHECK(kill(*a.pid, SIGKILL) == 0);
  CHECK(kill(*b.pid, SIGKILL) == 0);

  CHECK(h.run(*engine));
  check_event_rules(h.events);
  check_metrics_accept(tiles, h.events);
  CHECK(h.events.back().type == EventType::RunFinished);

  const auto exited = h.of(EventType::WorkerExited);
  CHECK(exited.size() == 2);
  for (const Event& event : exited) CHECK(event.detail == "signal 9");
  const auto requeued = h.of(EventType::TileRequeued);
  CHECK(requeued.size() == 2);
  for (const Event& event : requeued) CHECK((event.tile_id == 0u || event.tile_id == 1u) && event.attempt == 1);
  // Both slots got a replacement.
  std::set<std::uint32_t> replaced;
  const auto spawned = h.of(EventType::WorkerSpawned);
  CHECK(spawned.size() == 6);
  for (std::size_t i = 4; i < spawned.size(); ++i) replaced.insert(*spawned[i].worker);
  CHECK((replaced == std::set<std::uint32_t>{*a.worker, *b.worker}));
  for (const Tile& tile : tiles) CHECK(h.published_count(tile.id) == 1);

  MetricsCollector metrics(tiles);
  for (const Event& event : h.events) metrics.on_event(event);
  CHECK(metrics.result().retries == 2);
  engine.reset();
  CHECK(no_children());
}

// An idle worker dies: nothing is requeued, and it is replaced because work remains.
void test_idle_worker_dies() {
  const std::vector<Tile> tiles = make_tiles(2);
  Harness h(2);
  auto engine = h.make(tiles, [](const RunConfig& config, const Tile& tile) {
    if (tile.id == 1) usleep(800'000);  // keeps work in progress while tile 0's worker sits idle
    return fake_render(config, tile);
  });
  step_until(h, *engine, [&] { return h.published_count(0) == 1; });
  const Event idle = h.of(EventType::TilePublished)[0];
  CHECK(kill(*idle.pid, SIGKILL) == 0);

  CHECK(h.run(*engine));
  check_event_rules(h.events);
  check_metrics_accept(tiles, h.events);
  CHECK(h.events.back().type == EventType::RunFinished);
  const auto exited = h.of(EventType::WorkerExited);
  CHECK(exited.size() == 1);
  CHECK(exited[0].pid == idle.pid && !exited[0].tile_id.has_value());
  CHECK(h.count(EventType::TileRequeued) == 0);
  CHECK(h.count(EventType::WorkerSpawned) == 3);
  CHECK(h.of(EventType::WorkerSpawned)[2].worker == idle.worker);
  CHECK(h.published_count(1) == 1);
  engine.reset();
  CHECK(no_children());
}

// After request_stop() a dead worker's tile is requeued but nothing replaces it.
void test_death_after_stop() {
  const std::vector<Tile> tiles = make_tiles(4);
  Harness h(2);
  auto engine = h.make(tiles, slow_first_attempt(h.dir.path(), {0}));
  step_until(h, *engine, [&] { return dispatch_of(h, 0).has_value(); });
  CHECK(wait_until([&] { return fs::exists(h.dir.path() / "started-0"); }, kTimeoutMs));
  engine->request_stop();
  CHECK(kill(*dispatch_of(h, 0)->pid, SIGKILL) == 0);

  CHECK(h.run(*engine));
  check_event_rules(h.events);
  check_metrics_accept(tiles, h.events);
  CHECK(h.events.back().type == EventType::RunStopped);
  CHECK(h.count(EventType::WorkerExited) == 1);
  CHECK(h.count(EventType::TileRequeued) == 1);
  CHECK(h.count(EventType::WorkerSpawned) == 2);  // no replacement
  engine.reset();
  CHECK(no_children());
}

}  // namespace

int main() {
  test_tile_kills_worker_every_time();
  test_worker_dies_right_after_done();
  test_two_workers_killed_together();
  test_idle_worker_dies();
  test_death_after_stop();
}
