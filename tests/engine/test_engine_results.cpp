// What the engine does with each kind of result: an invalid tile file and an
// Error result put the tile back in the queue until max_attempts is used up,
// and a Duplicate publish is announced once.

#include <unistd.h>

#include <fstream>
#include <stdexcept>
#include <string>
#include <system_error>

#include "engine_harness.hpp"

using namespace tileforge;
using namespace tileforge::testing;

namespace {

std::vector<std::uint32_t> dispatch_order(const Harness& h) {
  std::vector<std::uint32_t> ids;
  for (const Event& event : h.of(EventType::TileDispatched)) ids.push_back(*event.tile_id);
  return ids;
}

bool contains(const std::string& text, const std::string& part) { return text.find(part) != std::string::npos; }

// The first attempt of tile 0 leaves a bad file. The tile goes back in with
// its arrival_seq, so under FCFS it runs again before tile 1.
void test_invalid_file_is_retried() {
  const std::vector<Tile> tiles = make_tiles(4);
  Harness h(1);
  h.prepare_store().invalid_attempts.insert({0, 1});
  auto engine = h.make(tiles);
  CHECK(h.run(*engine));
  check_event_rules(h.events);

  CHECK((dispatch_order(h) == std::vector<std::uint32_t>{0, 0, 1, 2, 3}));
  const auto requeued = h.of(EventType::TileRequeued);
  CHECK(requeued.size() == 1);
  CHECK(requeued[0].tile_id == 0u && requeued[0].attempt == 1);
  CHECK(requeued[0].detail == "invalid tile file");
  CHECK(h.published_count(0) == 1);
  CHECK(h.of(EventType::TilePublished)[0].attempt == 2);
  CHECK(h.events.back().type == EventType::RunFinished);

  MetricsCollector metrics(tiles);
  for (const Event& event : h.events) metrics.on_event(event);
  const RunMetrics result = metrics.result();
  CHECK(result.tiles == 4 && result.retries == 1);
}

// A render that fails once reports its errno and then succeeds.
void test_error_result_is_retried() {
  const std::vector<Tile> tiles = make_tiles(3);
  Harness h(2);
  const fs::path marker = h.dir.path() / "failed-once";
  auto engine = h.make(tiles, [marker](const RunConfig& config, const Tile& tile) {
    if (tile.id == 1 && !fs::exists(marker)) {
      std::ofstream(marker).put('x');
      throw std::system_error(ENOSPC, std::generic_category(), "disk full");
    }
    return fake_render(config, tile);
  });
  CHECK(h.run(*engine));
  check_event_rules(h.events);
  check_metrics_accept(tiles, h.events);

  const auto requeued = h.of(EventType::TileRequeued);
  CHECK(requeued.size() == 1);
  CHECK(requeued[0].tile_id == 1u);
  CHECK(contains(requeued[0].detail, "error " + std::to_string(ENOSPC)));
  for (const Tile& tile : tiles) CHECK(h.published_count(tile.id) == 1);
  CHECK(h.events.back().type == EventType::RunFinished);
}

// A tile that always fails is given up after max_attempts, and the rest of
// the run still finishes.
void test_tile_fails_after_max_attempts() {
  const std::vector<Tile> tiles = make_tiles(6);
  Harness h(2);
  h.config.max_attempts = 3;
  auto engine = h.make(tiles, [](const RunConfig& config, const Tile& tile) {
    if (tile.id == 2) throw std::runtime_error("cannot render this one");
    return fake_render(config, tile);
  });
  CHECK(h.run(*engine));
  check_event_rules(h.events);
  check_metrics_accept(tiles, h.events);

  std::size_t dispatches = 0;
  for (const Event& event : h.of(EventType::TileDispatched)) dispatches += event.tile_id == 2u ? 1 : 0;
  CHECK(dispatches == 3);
  CHECK(h.count(EventType::TileRequeued) == 2);
  const auto failed = h.of(EventType::TileFailed);
  CHECK(failed.size() == 1);
  CHECK(failed[0].tile_id == 2u && failed[0].attempt == 3);
  CHECK(contains(failed[0].detail, "3 attempts used"));
  CHECK(h.published_count(2) == 0);
  for (const Tile& tile : tiles) {
    if (tile.id != 2) CHECK(h.published_count(tile.id) == 1);
  }
  CHECK(h.events.back().type == EventType::RunFinished);

  // The benchmark refuses a run with a failed tile.
  MetricsCollector metrics(tiles);
  for (const Event& event : h.events) metrics.on_event(event);
  CHECK_THROWS(metrics.result(), std::runtime_error);
}

void test_single_attempt_fails_at_once() {
  const std::vector<Tile> tiles = make_tiles(2);
  Harness h(1);
  h.config.max_attempts = 1;
  h.prepare_store().invalid_attempts.insert({1, 1});
  auto engine = h.make(tiles);
  CHECK(h.run(*engine));
  check_event_rules(h.events);
  CHECK(h.count(EventType::TileRequeued) == 0);
  CHECK(h.count(EventType::TileFailed) == 1);
  CHECK(h.of(EventType::TileFailed)[0].tile_id == 1u);
  CHECK(h.events.back().type == EventType::RunFinished);
}

// A valid copy of tile 3 appears before it is published: the engine counts
// it as saved and announces it once.
void test_duplicate_is_published_once() {
  const std::vector<Tile> tiles = make_tiles(5);
  Harness h(2);
  auto engine = h.make(tiles, [](const RunConfig& config, const Tile& tile) {
    Rgb rgb = fake_render(config, tile);
    if (tile.id == 3) {
      std::ofstream out(config.run_dir / "tiles" / "3.tile", std::ios::binary);
      out.write(reinterpret_cast<const char*>(rgb.data()), static_cast<std::streamsize>(rgb.size()));
    }
    return rgb;
  });
  CHECK(h.run(*engine));
  check_event_rules(h.events);
  check_metrics_accept(tiles, h.events);

  CHECK(h.published_count(3) == 1);
  for (const Event& event : h.of(EventType::TilePublished)) {
    CHECK(event.detail == (event.tile_id == 3u ? "duplicate" : ""));
  }
  CHECK(h.count(EventType::TileRequeued) == 0);
  CHECK(h.events.back().type == EventType::RunFinished);
}

}  // namespace

int main() {
  test_invalid_file_is_retried();
  test_error_result_is_retried();
  test_tile_fails_after_max_attempts();
  test_single_attempt_fails_at_once();
  test_duplicate_is_published_once();
}
