// T02: SIGKILL a busy worker, using the pid from the engine's events. The
// other workers keep publishing, a replacement starts in the same slot, the
// tile is requeued and rendered again, and every tile is published exactly
// once. Run it many times in a row with ctest --repeat until-fail:50.

#include <signal.h>
#include <unistd.h>

#include <chrono>
#include <fstream>
#include <optional>
#include <set>

#include "engine_harness.hpp"

using namespace tileforge;
using namespace tileforge::testing;

int main() {
  constexpr std::uint32_t kVictimTile = 5;
  const std::vector<Tile> tiles = make_tiles(32);
  Harness h(4);
  const fs::path marker = h.dir.path() / "victim-started";
  // The victim tile's first attempt takes far longer than it will be given,
  // so it is certainly still running when its worker is killed.
  auto engine = h.make(tiles, [marker](const RunConfig& config, const Tile& tile) {
    if (tile.id == kVictimTile && !fs::exists(marker)) {
      std::ofstream(marker).put('x');
      usleep(10'000'000);
    }
    usleep(10'000);
    return fake_render(config, tile);
  });

  // Run until the victim tile is dispatched, then take the worker from that event.
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(20);
  std::optional<Event> victim;
  while (!victim) {
    CHECK(h.step(*engine, 20));
    CHECK(std::chrono::steady_clock::now() < deadline);
    for (const Event& event : h.of(EventType::TileDispatched)) {
      if (event.tile_id == kVictimTile) victim = event;
    }
  }
  CHECK(victim->attempt == 1);
  CHECK(wait_until([&] { return fs::exists(marker); }, 10'000));  // it is rendering now
  const std::size_t killed_at = h.events.size();
  CHECK(kill(*victim->pid, SIGKILL) == 0);

  CHECK(h.run(*engine));
  check_event_rules(h.events);
  check_metrics_accept(tiles, h.events);
  CHECK(h.events.back().type == EventType::RunFinished);

  // The death is reported with the right worker, pid and reason.
  const auto exited = h.of(EventType::WorkerExited);
  CHECK(exited.size() == 1);
  CHECK(exited[0].worker == victim->worker && exited[0].pid == victim->pid);
  CHECK(exited[0].detail == "signal 9");

  // Its tile went back in the queue and was rendered again by someone.
  const auto requeued = h.of(EventType::TileRequeued);
  CHECK(requeued.size() == 1);
  CHECK(requeued[0].tile_id == kVictimTile && requeued[0].attempt == 1);
  CHECK(requeued[0].detail == "worker died (signal 9)");
  std::size_t victim_dispatches = 0;
  for (const Event& event : h.of(EventType::TileDispatched)) {
    if (event.tile_id == kVictimTile) {
      ++victim_dispatches;
      CHECK(event.attempt == victim_dispatches);
    }
  }
  CHECK(victim_dispatches == 2);

  // A replacement started in the same slot, with a new pid.
  std::optional<std::size_t> exit_index;
  std::optional<Event> replacement;
  for (std::size_t i = killed_at; i < h.events.size(); ++i) {
    const Event& event = h.events[i];
    if (event.type == EventType::WorkerExited) exit_index = i;
    if (exit_index && event.type == EventType::WorkerSpawned && !replacement) replacement = event;
  }
  CHECK(replacement.has_value());
  CHECK(replacement->worker == victim->worker);
  CHECK(replacement->pid != victim->pid);
  CHECK(h.count(EventType::WorkerSpawned) == 5);

  // The other workers kept publishing after the kill.
  std::set<std::int32_t> publishers_after_kill;
  for (std::size_t i = killed_at; i < h.events.size(); ++i) {
    const Event& event = h.events[i];
    if (event.type == EventType::TilePublished && event.pid != victim->pid && event.pid != replacement->pid) {
      publishers_after_kill.insert(*event.pid);
    }
  }
  CHECK(publishers_after_kill.size() >= 2);

  // Every tile exactly once, nothing failed, one retry in the metrics.
  for (const Tile& tile : tiles) CHECK(h.published_count(tile.id) == 1);
  CHECK(h.count(EventType::TileFailed) == 0);
  CHECK(h.store->published.size() == tiles.size());
  MetricsCollector metrics(tiles);
  for (const Event& event : h.events) metrics.on_event(event);
  const RunMetrics result = metrics.result();
  CHECK(result.tiles == tiles.size() && result.retries == 1);

  engine.reset();
  CHECK(no_children());
}
