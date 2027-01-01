// A failed fork() leaves its slot empty: the run goes on with the workers it
// has and tries the slot again on a later step. Only when no worker can be
// started at all does the run stop, with the reason. Uses the test seam
// ipc::set_fork_function() to make chosen forks fail.

#include <signal.h>
#include <unistd.h>

#include <cerrno>
#include <fstream>
#include <set>
#include <string>

#include "engine/worker.hpp"
#include "engine_harness.hpp"

using namespace tileforge;
using namespace tileforge::testing;

namespace {

int fork_calls = 0;
std::set<int> failing_calls;   // 1-based numbers of the fork() calls that fail
int fail_from_call = 1 << 30;  // this call and every later one fail

pid_t flaky_fork() {
  ++fork_calls;
  if (failing_calls.count(fork_calls) != 0 || fork_calls >= fail_from_call) {
    errno = EAGAIN;
    return -1;
  }
  return fork();
}

void use_flaky_fork(std::set<int> failing, int fail_from = 1 << 30) {
  fork_calls = 0;
  failing_calls = std::move(failing);
  fail_from_call = fail_from;
  ipc::set_fork_function(flaky_fork);
}

bool contains(const std::string& text, const std::string& part) { return text.find(part) != std::string::npos; }

// Tile `id` kills its worker on the first attempt only.
RenderFn kills_worker_once(const fs::path& dir, std::uint32_t id) {
  return [dir, id](const RunConfig& config, const Tile& tile) {
    const fs::path marker = dir / "killed-once";
    if (tile.id == id && !fs::exists(marker)) {
      std::ofstream(marker).put('x');
      raise(SIGKILL);
    }
    return fake_render(config, tile);
  };
}

void test_no_worker_can_start() {
  const std::size_t fds_before = open_fd_count();
  use_flaky_fork({}, 1);
  {
    Harness h(3);
    auto engine = h.make(make_tiles(4));
    CHECK(!h.step(*engine, 100));
    check_event_rules(h.events);
    CHECK(h.count(EventType::TileQueued) == 4);
    CHECK(h.count(EventType::WorkerSpawned) == 0);
    CHECK(h.events.back().type == EventType::RunStopped);
    CHECK(contains(h.events.back().detail, "cannot start a worker: fork"));
    CHECK(fork_calls == 3);
  }
  ipc::set_fork_function(nullptr);
  CHECK(no_children());
  CHECK(open_fd_count() == fds_before);  // the pipes of each failed spawn were closed
}

// The second worker fails to start; the first gets going, and the empty slot
// is filled on the next step.
void test_slot_filled_later() {
  use_flaky_fork({2});
  const std::vector<Tile> tiles = make_tiles(8);
  Harness h(2);
  auto engine = h.make(tiles, [](const RunConfig& config, const Tile& tile) {
    usleep(5'000);
    return fake_render(config, tile);
  });
  CHECK(h.run(*engine));
  ipc::set_fork_function(nullptr);
  check_event_rules(h.events);
  check_metrics_accept(tiles, h.events);
  CHECK(h.events.back().type == EventType::RunFinished);

  const auto spawned = h.of(EventType::WorkerSpawned);
  CHECK(spawned.size() == 2);
  CHECK(spawned[0].worker == 0u && spawned[1].worker == 1u);
  // Slot 0 was already dispatched to before slot 1 existed.
  std::size_t first_dispatch = 0, second_spawn = 0;
  for (std::size_t i = 0; i < h.events.size(); ++i) {
    if (h.events[i].type == EventType::TileDispatched && first_dispatch == 0) first_dispatch = i;
    if (h.events[i].type == EventType::WorkerSpawned && h.events[i].worker == 1u) second_spawn = i;
  }
  CHECK(first_dispatch < second_spawn);
  for (const Tile& tile : tiles) CHECK(h.published_count(tile.id) == 1);
  engine.reset();
  CHECK(no_children());
}

// A worker dies and its replacement fails to start once. The other worker
// carries on, and the slot is refilled on a later step.
void test_replacement_fails_once() {
  use_flaky_fork({3});  // calls 1 and 2 start the workers, 3 is the replacement
  const std::vector<Tile> tiles = make_tiles(8);
  Harness h(2);
  auto engine = h.make(tiles, kills_worker_once(h.dir.path(), 3));
  CHECK(h.run(*engine));
  ipc::set_fork_function(nullptr);
  check_event_rules(h.events);
  check_metrics_accept(tiles, h.events);
  CHECK(h.events.back().type == EventType::RunFinished);

  const auto exited = h.of(EventType::WorkerExited);
  CHECK(exited.size() == 1);
  const auto spawned = h.of(EventType::WorkerSpawned);
  CHECK(spawned.size() == 3);
  CHECK(spawned[2].worker == exited[0].worker);  // same slot, once fork() worked again
  CHECK(fork_calls == 4);
  CHECK(h.count(EventType::TileRequeued) == 1);
  for (const Tile& tile : tiles) CHECK(h.published_count(tile.id) == 1);
  engine.reset();
  CHECK(no_children());
}

// The only worker dies and no replacement can be started: the run stops
// with the reason instead of waiting forever.
void test_last_worker_cannot_be_replaced() {
  use_flaky_fork({}, 2);
  const std::vector<Tile> tiles = make_tiles(3);
  Harness h(1);
  auto engine = h.make(tiles, kills_worker_once(h.dir.path(), 1));
  CHECK(h.run(*engine));
  ipc::set_fork_function(nullptr);
  check_event_rules(h.events);
  check_metrics_accept(tiles, h.events);
  CHECK(h.events.back().type == EventType::RunStopped);
  CHECK(contains(h.events.back().detail, "cannot start a worker"));
  CHECK(h.count(EventType::WorkerExited) == 1);
  CHECK(h.count(EventType::TileRequeued) == 1);
  CHECK(h.published_count(0) == 1 && h.published_count(1) == 0);
  engine.reset();
  CHECK(no_children());
}

}  // namespace

int main() {
  test_no_worker_can_start();
  test_slot_filled_later();
  test_replacement_fails_once();
  test_last_worker_cannot_be_replaced();
}
