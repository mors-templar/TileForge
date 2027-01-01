// Every scene drawn at several sizes, the crash and resume scenes driven through
// their keys with the real engine, and the helpers behind them.

#include <sys/wait.h>

#include <cerrno>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <functional>
#include <string>

#include "check.hpp"
#include "present/scenes.hpp"

using namespace tileforge;
using namespace tileforge::present;
namespace fs = std::filesystem;

namespace {

ShowOptions fast() {
  ShowOptions options;
  options.pace = 0;
  options.tile_size = 32;
  options.results = "no-such-file.csv";
  return options;
}

std::string drawn(Scene& scene, std::size_t index, int width = 100, int height = 30) {
  const Canvas canvas = compose(Canvas(width, height), scene, index);
  CHECK(canvas.width() == width && canvas.height() == height);
  std::string text;
  for (int y = 0; y < height; ++y) {
    for (int x = 0; x < width; ++x) text += canvas.at(x, y).glyph;
    text += '\n';
  }
  return text;
}

bool contains(const std::string& text, const std::string& part) { return text.find(part) != std::string::npos; }

void tick_until(Scene& scene, const std::function<bool()>& done) {
  const auto deadline = Clock::now() + std::chrono::seconds(50);
  while (!done()) {
    scene.tick(10);
    CHECK(Clock::now() < deadline);
  }
}

bool no_children() {
  errno = 0;
  return waitpid(-1, nullptr, WNOHANG) == -1 && errno == ECHILD;
}

void test_every_scene_draws() {
  ShowState state;
  state.options = fast();
  for (std::size_t i = 0; i < scenes().size(); ++i) {
    const auto scene = scenes()[i](state);
    for (int step = 0; step < 3; ++step) scene->tick(5);
    drawn(*scene, i, 80, 24);
    drawn(*scene, i, 200, 60);
    CHECK(contains(drawn(*scene, i, 60, 20), "at least 80 x 24"));
  }
  CHECK(no_children());  // leaving a scene half way reaps its workers
}

void test_scheduling_orders() {
  ShowState state;
  state.options = fast();
  const auto scene = scenes()[2](state);
  while (scene->tick(50)) {
  }
  const std::string text = drawn(*scene, 2);
  CHECK(contains(text, "A → B → C") && contains(text, "B → C → A") && contains(text, "C → A → B"));
}

void test_crash_scene() {
  ShowState state;
  state.options = fast();
  const auto scene = scenes()[4](state);
  CHECK(scene->tick(0));
  scene->key('k');
  tick_until(*scene, [&] { return contains(drawn(*scene, 4), "saved once, try 2"); });
  CHECK(contains(drawn(*scene, 4), "died: signal 9"));
  CHECK(contains(drawn(*scene, 4), "takes its place"));
}

void test_render_title_tracks_workers() {
  ShowState state;
  state.options = fast();
  const auto scene = scenes()[3](state);
  CHECK(contains(drawn(*scene, 3), "4 processes draw one map"));
  scene->key('w');
  CHECK(contains(drawn(*scene, 3), "1 process draws one map"));
  scene->key('w');
  CHECK(contains(drawn(*scene, 3), "2 processes draw one map"));
}

void test_uninterrupted_run_is_not_resume_evidence() {
  ShowState state;
  state.options = fast();
  const auto scene = scenes()[5](state);
  tick_until(*scene, [&] { return contains(drawn(*scene, 5), "Map complete"); });
  CHECK(!state.resumed);

  const auto proof = scenes()[6](state);
  CHECK(contains(drawn(*proof, 6), "Rendering, to be stopped half way"));
}

void test_resume_and_proof() {
  ShowState state;
  state.options = fast();
  auto scene = scenes()[5](state);
  tick_until(*scene, [&] { return !contains(drawn(*scene, 5), " 0 of 96"); });
  scene->key('s');
  tick_until(*scene, [&] { return contains(drawn(*scene, 5), "Stopped."); });
  CHECK(!state.resumed);
  scene->key('s');
  tick_until(*scene, [&] { return contains(drawn(*scene, 5), "Map complete"); });
  CHECK(contains(drawn(*scene, 5), "reused from disk") && !contains(drawn(*scene, 5), " 0 reused"));
  CHECK(state.resumed.has_value());

  scene = scenes()[6](state);
  tick_until(*scene, [&] { return contains(drawn(*scene, 6), "IDENTICAL"); });
  CHECK(contains(drawn(*scene, 6), " 0 different"));
}

void test_recovery_from_events() {
  const auto event = [](EventType type, std::optional<std::uint32_t> worker, std::optional<std::int32_t> pid,
                        std::optional<std::uint32_t> tile, std::uint32_t attempt) {
    Event made;
    made.type = type;
    made.worker = worker;
    made.pid = pid;
    made.tile_id = tile;
    made.attempt = attempt;
    return made;
  };
  std::vector<Event> events = {event(EventType::TileDispatched, 1, 50, 7, 1), event(EventType::WorkerExited, 1, 50, 7, 1)};
  CHECK(!latest_recovery({}).has_value());
  auto recovery = latest_recovery(events);
  CHECK(recovery && recovery->old_pid == 50 && recovery->tile == 7u && !recovery->requeued && !recovery->published);
  events.push_back(event(EventType::TileRequeued, 1, 50, 7, 1));
  events.push_back(event(EventType::WorkerSpawned, 1, 60, std::nullopt, 0));
  events.push_back(event(EventType::TilePublished, 0, 51, 6, 1));  // another tile
  recovery = latest_recovery(events);
  CHECK(recovery->requeued && recovery->new_pid == 60 && !recovery->published);
  events.push_back(event(EventType::TileDispatched, 0, 51, 7, 2));
  events.push_back(event(EventType::TilePublished, 0, 51, 7, 2));
  recovery = latest_recovery(events);
  CHECK(recovery->retried_by == 0u && recovery->attempt == 2 && recovery->published);
}

void test_files() {
  Workspace workspace;
  const fs::path dir = workspace.fresh("files");
  fs::create_directories(dir);
  const auto write = [&](const std::string& name, const std::string& text) {
    std::ofstream(dir / name, std::ios::binary) << text;
    return dir / name;
  };
  const std::string big(200'000, 'x');
  std::string changed = big;
  changed[150'000] = 'y';
  CHECK(compare_files(write("a", big), write("b", big)).different == 0);
  CHECK(compare_files(dir / "a", write("c", changed)).different == 1);
  const Comparison shorter = compare_files(dir / "a", write("d", big.substr(0, 199'990)));
  CHECK(shorter.bytes == 200'000 && shorter.different == 10);
  CHECK_THROWS(compare_files(dir / "a", dir / "missing"), std::runtime_error);

  const std::string header =
      "policy,workers,runs,tiles,total_retries,median_render_ms,median_tiles_per_sec,"
      "median_avg_wait_ms,median_avg_turnaround_ms,median_avg_high_wait_ms,speedup\n";
  ShowState state;
  state.options = fast();
  state.options.results =
      write("summary.csv", header + "fcfs,1,5,64,0,1000,64,500,520,480,1\nfcfs,4,5,64,0,270.5,236.6,140,160,133,3.697\n");
  const auto rows = load_results(state.options.results);
  CHECK(rows.size() == 2);
  CHECK(rows[1].workers == 4 && rows[1].runs == 5 && rows[1].speedup == 3.697 && rows[1].high_wait_ms == 133);
  const auto scene = scenes()[7](state);
  CHECK(contains(drawn(*scene, 7), "3.70x"));
  CHECK(load_results(write("other.csv", "name,value\nx,1\n")).empty());
  CHECK(load_results(dir / "missing.csv").empty());
}

}  // namespace

int main() {
  test_every_scene_draws();
  test_scheduling_orders();
  test_crash_scene();
  test_render_title_tracks_workers();
  test_uninterrupted_run_is_not_resume_evidence();
  test_resume_and_proof();
  test_recovery_from_events();
  test_files();
}
