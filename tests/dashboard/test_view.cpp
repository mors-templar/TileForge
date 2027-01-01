#include "check.hpp"
#include "dashboard/view.hpp"
#include "tileforge/terrain.hpp"

#include <cstdlib>
#include <sstream>
#include <string>

using namespace tileforge;

namespace {

// Only SGR sequences are permitted inside a frame. Cursor control belongs to the loop.
std::string plain(const std::string& frame) {
  std::string text;
  for (std::size_t i = 0; i < frame.size(); ++i) {
    if (frame[i] == '\033') {
      CHECK(frame.at(++i) == '[');
      while (frame.at(++i) >= '0' && frame.at(i) <= '9') {}
      CHECK(frame.at(i) == 'm');
    } else {
      CHECK(frame[i] == '\n' || (frame[i] >= ' ' && frame[i] <= '~'));
      text += frame[i];
    }
  }
  return text;
}

void fits(const DashboardState& state, TerminalSize size) {
  const auto frame = render_frame(state, size);
  const auto text = plain(frame);
  CHECK(text == render_frame(state, size, false));
  if (!size.columns || !size.rows) CHECK(frame.empty());
  std::istringstream input(text);
  std::string line;
  std::size_t rows = 0;
  while (std::getline(input, line)) {
    CHECK(line.size() <= size.columns);
    ++rows;
  }
  CHECK(rows <= size.rows);
}

void all_states_with_and_without_color() {
  RunConfig run;
  run.tiles_x = 5;
  run.tiles_y = run.workers = run.max_attempts = 1;
  run.policy = Policy::Sjf;
  DashboardState state(run, plan_tiles(run));
  const auto ready = render_frame(state, {});
  CHECK(ready.find("sjf") != std::string::npos && ready.find("[s] start") != std::string::npos);

  state.on_event({EventType::RunStarted, 0});
  state.on_event({EventType::TileRecovered, 1, {}, {}, 0});
  for (std::uint32_t i = 1; i < 5; ++i) state.on_event({EventType::TileQueued, i + 1, {}, {}, i});
  state.on_event({EventType::WorkerSpawned, 6, 0, 100});
  state.on_event({EventType::TileDispatched, 7, 0, 100, 1, 1});
  state.on_event({EventType::TilePublished, 8, 0, 100, 1, 1});
  state.on_event({EventType::TileDispatched, 9, 0, 100, 2, 1});
  state.on_event({EventType::WorkerExited, 10, 0, 100, 2, 1, 0, "signal 9\n\033[2J"});
  state.on_event({EventType::TileFailed, 11, 0, 100, 2, 1});
  state.on_event({EventType::WorkerSpawned, 12, 0, 101});
  state.on_event({EventType::TileDispatched, 125000, 0, 101, 3, 1});

  const auto color = render_frame(state, {});
  for (const char* hue : {"31", "32", "33", "36", "37"}) {
    CHECK(color.find(std::string("\033[") + hue + "m") != std::string::npos);
  }
  const auto text = plain(color);
  CHECK(text.find("\n+#!@.\n") != std::string::npos);
  CHECK(text.find("Saved 2/5") != std::string::npos && text.find("Failed 1") != std::string::npos);
  CHECK(text.find("Worker 0  PID 101  tile 3  attempt 1") != std::string::npos);
  CHECK(text.find("Worker exited w0 PID 100") != std::string::npos);
  CHECK(text.find("signal 9??[2J") != std::string::npos);
  CHECK(text.find("125 ms") != std::string::npos);
  fits(state, {80, 24});
  CHECK(setenv("NO_COLOR", "1", 1) == 0);
  CHECK(render_frame(state, {}) == text);
  state.on_event({EventType::TilePublished, 130000, 0, 101, 3, 1});
  state.on_event({EventType::RunStopped, 131000});
  CHECK(render_frame(state, {}).find("stopped") != std::string::npos);
}

void large_grid_follows_busy_worker() {
  RunConfig run;
  run.tiles_x = run.tiles_y = 64;
  DashboardState state(run, plan_tiles(run));
  state.on_event({EventType::RunStarted, 0});
  for (std::uint32_t i = 0; i < 4096; ++i) state.on_event({EventType::TileQueued, i, {}, {}, i});
  state.on_event({EventType::WorkerSpawned, 4100, 3, 2345});
  state.on_event({EventType::TileDispatched, 4200, 3, 2345, 4095, 1});
  const auto text = plain(render_frame(state, {80, 24}));
  CHECK(text.find("Grid 64x64  x=0..63 y=") != std::string::npos);
  CHECK(text.find(std::string(63, '.') + "@\n") != std::string::npos);
  CHECK(text.find("Worker 3  PID 2345  tile 4095") != std::string::npos);
  CHECK(text.find("Dispatched w3") != std::string::npos);
  for (unsigned width : {0, 1, 15, 32, 64, 80, 120}) {
    for (unsigned height = 0; height <= 27; ++height) fits(state, {width, height});
  }
  fits(state, {120, 90});

  // A replacement and subsequent dispatches can evict the exit before a redraw.
  state.on_event({EventType::WorkerExited, 4300, 3, 2345, 4095, 1, 0, "signal 9"});
  state.on_event({EventType::TileRequeued, 4400, 3, 2345, 4095, 1});
  state.on_event({EventType::WorkerSpawned, 4500, 3, 2346});
  state.on_event({EventType::TileDispatched, 4600, 3, 2346, 4095, 2});
  state.on_event({EventType::TilePublished, 4700, 3, 2346, 4095, 2});
  for (std::uint32_t i = 0; i < 3; ++i) {
    state.on_event({EventType::TileDispatched, 4800 + 2 * i, 3, 2346, i, 1});
    state.on_event({EventType::TilePublished, 4801 + 2 * i, 3, 2346, i, 1});
  }
  const auto burst = plain(render_frame(state, {80, 24}));
  CHECK(burst.find("Worker exited w3 PID 2345") != std::string::npos);
  CHECK(burst.find("signal 9") != std::string::npos && burst.find("retries 1") != std::string::npos);
  CHECK(burst.find("Worker 3  PID 2346  idle") != std::string::npos);
  CHECK(burst.find("Saved 4/4096") != std::string::npos);
  CHECK(state.count(TileState::Queued) == 4092 && state.count(TileState::Running) == 0);
  fits(state, {80, 24});
}

}  // namespace

int main() {
  CHECK(unsetenv("NO_COLOR") == 0);
  large_grid_follows_busy_worker();
  all_states_with_and_without_color();
}
