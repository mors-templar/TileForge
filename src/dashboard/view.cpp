#include "dashboard/view.hpp"

#include <algorithm>
#include <cstdlib>
#include <sstream>
#include <vector>

namespace tileforge {
namespace {

using std::to_string;

const char* phase_name(RunPhase phase) {
  switch (phase) {
    case RunPhase::Ready: return "ready";
    case RunPhase::Running: return "running";
    case RunPhase::Finished: return "finished";
    case RunPhase::Stopped: return "stopped";
  }
  return "?";
}

const char* event_name(EventType type) {
  switch (type) {
    case EventType::RunStarted: return "Run started";
    case EventType::TileRecovered: return "Recovered";
    case EventType::TileQueued: return "Queued";
    case EventType::WorkerSpawned: return "Worker spawned";
    case EventType::TileDispatched: return "Dispatched";
    case EventType::TilePublished: return "Published";
    case EventType::TileRequeued: return "Requeued";
    case EventType::TileFailed: return "Failed";
    case EventType::WorkerExited: return "Worker exited";
    case EventType::RunFinished: return "Run finished";
    case EventType::RunStopped: return "Run stopped";
  }
  return "?";
}

std::string describe(const Event& event) {
  std::ostringstream line;
  line << event.t_us / 1000 << " ms  " << event_name(event.type);
  if (event.worker) line << " w" << *event.worker;
  if (event.pid) line << " PID " << *event.pid;
  if (event.tile_id) line << " tile " << *event.tile_id;
  if (event.attempt) line << " #" << event.attempt;
  if (!event.detail.empty()) {
    line << "  ";
    // Error text may contain newlines, terminal escapes or multibyte characters.
    for (unsigned char ch : event.detail) {
      line << (ch >= ' ' && ch <= '~' ? static_cast<char>(ch) : '?');
    }
  }
  return line.str();
}

struct Cell {
  char mark;
  const char* color;
};

Cell cell(TileState state) {
  switch (state) {
    case TileState::Queued: return {'.', "\033[37m"};
    case TileState::Running: return {'@', "\033[33m"};
    case TileState::Published: return {'#', "\033[32m"};
    case TileState::Recovered: return {'+', "\033[36m"};
    case TileState::Failed: return {'!', "\033[31m"};
  }
  return {'?', "\033[0m"};
}

// Follow the first busy worker, or the last tile mentioned while draining.
std::size_t focus_tile(const DashboardState& state) {
  for (const WorkerState& worker : state.workers()) {
    if (worker.tile_id) return *worker.tile_id;
  }
  for (auto it = state.recent().rbegin(); it != state.recent().rend(); ++it) {
    if (it->tile_id) return *it->tile_id;
  }
  return 0;
}

std::size_t offset(std::size_t focus, std::size_t visible, std::size_t total) {
  return focus > visible / 2 ? std::min(focus - visible / 2, total - visible) : 0;
}

}  // namespace

std::string render_frame(const DashboardState& state, TerminalSize size, bool color) {
  if (!size.columns || !size.rows) return {};
  color = color && !std::getenv("NO_COLOR");
  std::vector<std::string> lines;
  const auto add = [&](const std::string& line) {
    if (lines.size() < size.rows) lines.push_back(line.substr(0, size.columns));
  };

  const RunConfig& config = state.config();
  add("TileForge | " + std::string(tileforge::to_string(config.policy)) + " | " +
      phase_name(state.phase()) + " | " + to_string(state.elapsed_us() / 1000) +
      " ms | retries " + to_string(state.retries()));
  const auto published = state.count(TileState::Published);
  const auto recovered = state.count(TileState::Recovered);
  add("Saved " + to_string(published + recovered) + "/" + to_string(state.tiles().size()) +
      "  Published " + to_string(published) + " Recovered " + to_string(recovered) +
      " Failed " + to_string(state.count(TileState::Failed)) +
      " Running " + to_string(state.count(TileState::Running)) +
      " Queued " + to_string(state.count(TileState::Queued)));
  if (state.phase() == RunPhase::Ready) add("[1] FCFS   [2] SJF   [3] priority   [s] start   [q] quit");
  if (state.phase() == RunPhase::Running) add("[k] kill busy worker   [q] stop");

  for (std::size_t i = 0; i < state.workers().size(); ++i) {
    const WorkerState& worker = state.workers()[i];
    std::string line = "Worker " + to_string(i) + "  PID ";
    line += worker.pid ? to_string(*worker.pid) : "-";
    if (worker.tile_id) {
      line += "  tile " + to_string(*worker.tile_id) + "  attempt " + to_string(worker.attempt);
    } else {
      line += worker.pid ? "  idle" : "  offline";
    }
    add(line);
  }

  add(". queued   @ running   # published   + recovered   ! failed");
  // Reserve one grid row, its heading, and up to five recent events plus a heading.
  const std::size_t room = size.rows - lines.size();
  const std::size_t history = room > 3 ? std::min({room - 3, state.recent().size(), std::size_t{5}}) : 0;
  const std::size_t grid_room = room ? room - 1 - (history ? history + 1 : 0) : 0;
  const auto width = std::min<std::size_t>(size.columns, config.tiles_x);
  const auto height = std::min<std::size_t>(grid_room, config.tiles_y);
  const auto focus = focus_tile(state);
  const auto x = offset(focus % config.tiles_x, width, config.tiles_x);
  const auto y = offset(focus / config.tiles_x, height, config.tiles_y);
  std::string grid = "Grid " + to_string(config.tiles_x) + "x" + to_string(config.tiles_y);
  if (height && (width < config.tiles_x || height < config.tiles_y)) {
    grid += "  x=" + to_string(x) + ".." + to_string(x + width - 1) +
            " y=" + to_string(y) + ".." + to_string(y + height - 1);
  }
  add(grid);
  for (std::size_t row = y; row < y + height; ++row) {
    std::string line;
    char previous = 0;
    for (std::size_t col = x; col < x + width; ++col) {
      const Cell c = cell(state.tiles()[row * config.tiles_x + col]);
      if (color && c.mark != previous) line += c.color;
      line += c.mark;
      previous = c.mark;
    }
    if (color) line += "\033[0m";
    lines.push_back(line);  // Already clipped before adding the escape sequences.
  }

  const auto& recent = state.recent();
  if (!recent.empty() && size.rows - lines.size() >= 2) {
    const auto shown = std::min(size.rows - lines.size() - 1, recent.size());
    const auto first = recent.end() - shown;
    // A single step can produce more events than fit on the screen.
    const auto exited = [](const Event& event) { return event.type == EventType::WorkerExited; };
    if (state.last_exit() && std::none_of(first, recent.end(), exited)) {
      add("Recent events | " + describe(*state.last_exit()));
    } else {
      add("Recent events");
    }
    for (auto it = first; it != recent.end(); ++it) add(describe(*it));
  }

  std::string frame;
  for (const std::string& line : lines) {
    if (!frame.empty()) frame += '\n';
    frame += line;
  }
  return frame;
}

}  // namespace tileforge
