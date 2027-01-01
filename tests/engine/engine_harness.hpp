#pragma once

// Builds an engine on top of FakeStore and the real scheduler, records its
// events, and checks the rules every run must follow.

#include <sys/wait.h>

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <map>
#include <memory>
#include <set>
#include <utility>
#include <vector>

#include "check.hpp"
#include "engine_fakes.hpp"
#include "tileforge/engine.hpp"
#include "tileforge/events.hpp"
#include "tileforge/metrics.hpp"
#include "tileforge/scheduler.hpp"

namespace tileforge::testing {

struct Harness {
  TempDir dir;
  RunConfig config;
  FakeStore* store = nullptr;  // owned by the engine; valid while it exists
  std::vector<Event> events;
  bool inside_step = false;
  bool event_outside_step = false;

  explicit Harness(std::uint32_t workers, Policy policy = Policy::Fcfs) {
    config.workers = workers;
    config.policy = policy;
    config.run_dir = dir.path();
  }

  // The store exists before the engine so a test can save tiles or mark
  // attempts invalid first. Call at most once per engine.
  FakeStore& prepare_store() {
    pending_store_ = std::make_unique<FakeStore>(dir.path());
    store = pending_store_.get();
    return *store;
  }

  std::unique_ptr<Engine> make(std::vector<Tile> tiles, RenderFn render = fake_render) {
    if (!pending_store_) prepare_store();
    EngineDeps deps;
    deps.scheduler = make_scheduler(config.policy);
    deps.store = std::move(pending_store_);
    deps.render = std::move(render);
    deps.on_event = [this](const Event& event) {
      if (!inside_step) event_outside_step = true;
      events.push_back(event);
    };
    return make_engine(config, std::move(tiles), std::move(deps));
  }

  bool step(Engine& engine, int timeout_ms) {
    inside_step = true;
    const bool more = engine.step(timeout_ms);
    inside_step = false;
    return more;
  }

  // Steps until the run ends. False if it is still going at the deadline.
  bool run(Engine& engine, int deadline_ms = 20'000) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(deadline_ms);
    while (step(engine, 50)) {
      if (std::chrono::steady_clock::now() > deadline) return false;
    }
    return true;
  }

  std::vector<Event> of(EventType type) const {
    std::vector<Event> found;
    for (const Event& event : events) {
      if (event.type == type) found.push_back(event);
    }
    return found;
  }

  std::size_t count(EventType type) const { return of(type).size(); }

 private:
  std::unique_ptr<FakeStore> pending_store_;

 public:

  std::size_t published_count(std::uint32_t id) const {
    const auto published = of(EventType::TilePublished);
    return static_cast<std::size_t>(std::count_if(published.begin(), published.end(),
                                                  [&](const Event& e) { return e.tile_id == id; }));
  }
};

// Checks the rules from docs/architecture.md on a finished event stream:
// the start order, at most one tile per worker, attempts counted from 1,
// steady timestamps, and exactly one final event.
inline void check_event_rules(const std::vector<Event>& events) {
  CHECK(!events.empty());
  CHECK(events.front().type == EventType::RunStarted);
  const EventType last = events.back().type;
  CHECK(last == EventType::RunFinished || last == EventType::RunStopped);

  // Start: RunStarted, TileRecovered*, TileQueued*, WorkerSpawned*, in that order.
  std::size_t i = 1;
  auto skip = [&](EventType type) {
    while (i < events.size() && events[i].type == type) ++i;
  };
  skip(EventType::TileRecovered);
  skip(EventType::TileQueued);
  skip(EventType::WorkerSpawned);
  for (std::size_t j = i; j < events.size(); ++j) {
    CHECK(events[j].type != EventType::RunStarted);
    CHECK(events[j].type != EventType::TileRecovered);
    CHECK(events[j].type != EventType::TileQueued);
  }

  std::map<std::uint32_t, std::uint32_t> running;      // slot -> tile id
  std::map<std::uint32_t, std::uint32_t> last_attempt;  // tile id -> attempt
  std::map<std::uint32_t, std::int32_t> pid_of;         // slot -> pid
  for (std::size_t j = 0; j < events.size(); ++j) {
    const Event& event = events[j];
    if (j > 0) CHECK(event.t_us >= events[j - 1].t_us);
    if (j + 1 < events.size()) CHECK(event.type != EventType::RunFinished && event.type != EventType::RunStopped);
    switch (event.type) {
      case EventType::WorkerSpawned:
        CHECK(event.worker && event.pid && *event.pid > 0);
        pid_of[*event.worker] = *event.pid;
        break;
      case EventType::TileDispatched:
        CHECK(event.worker && event.tile_id && event.pid);
        CHECK(running.count(*event.worker) == 0);  // at most one tile per worker
        CHECK(pid_of[*event.worker] == *event.pid);
        CHECK(event.attempt == last_attempt[*event.tile_id] + 1);  // 1, 2, 3, ...
        last_attempt[*event.tile_id] = event.attempt;
        running[*event.worker] = *event.tile_id;
        break;
      case EventType::TilePublished:
      case EventType::TileRequeued:
      case EventType::TileFailed:
        CHECK(event.worker && event.tile_id);
        CHECK(running.count(*event.worker) == 1 && running[*event.worker] == *event.tile_id);
        CHECK(event.attempt == last_attempt[*event.tile_id]);
        running.erase(*event.worker);
        break;
      default:
        break;
    }
  }
  CHECK(running.empty());  // nothing is left in flight at the end
}

// Feeds a whole run into the benchmark's collector, which rejects any event
// that cannot follow the tile's earlier ones.
inline void check_metrics_accept(const std::vector<Tile>& tiles, const std::vector<Event>& events) {
  MetricsCollector metrics(tiles);
  for (const Event& event : events) metrics.on_event(event);
}

// True when this process has no children left, reaped or not.
inline bool no_children() {
  errno = 0;
  return waitpid(-1, nullptr, WNOHANG) == -1 && errno == ECHILD;
}

}  // namespace tileforge::testing
