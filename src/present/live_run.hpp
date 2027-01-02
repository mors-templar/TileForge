#pragma once

// One run of the real engine, with everything the show draws kept up to date from
// the engine's own events and the tile files it publishes.

#include <chrono>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "present/screen.hpp"
#include "tileforge/engine.hpp"

namespace tileforge::present {

using Clock = std::chrono::steady_clock;

enum class TileState { Waiting, Running, Published, Recovered, Failed };

struct TileView {
  TileState state = TileState::Waiting;
  std::uint32_t worker = 0;
  std::uint32_t attempt = 0;
};

struct WorkerView {
  std::optional<std::int32_t> pid;
  std::optional<std::uint32_t> tile;
  std::uint32_t attempt = 0;
  std::uint32_t finished = 0;  // tiles published from this slot
  std::uint32_t started = 0;   // processes this slot has had
};

class LiveRun {
 public:
  // The engine gets the usual scheduler and a store on config.run_dir.
  LiveRun(const RunConfig& config, std::vector<Tile> tiles, RenderFn render);
  LiveRun(const LiveRun&) = delete;
  LiveRun& operator=(const LiveRun&) = delete;

  // Lets the engine work for up to timeout_ms. False once the run has ended.
  bool step(int timeout_ms);
  void request_stop();

  // Sends SIGKILL to the worker that started its tile last, so the tile is almost
  // certainly unfinished. Returns the slot, or nullopt if no worker is busy.
  std::optional<std::uint32_t> kill_busy_worker();

  bool ended() const { return ended_; }
  bool finished() const { return finished_; }  // ended with every tile saved
  bool stopping() const { return stopping_ && !ended_; }
  double seconds() const;
  std::size_t saved() const;  // published or recovered
  std::size_t count(TileState state) const;
  const RunConfig& config() const { return config_; }
  const std::vector<Tile>& tiles() const { return tiles_; }
  const std::vector<TileView>& tile_views() const { return views_; }
  const std::vector<WorkerView>& workers() const { return workers_; }
  const std::vector<Event>& events() const { return events_; }

  // Draws the map with `scale` pixels per tile, its top left at cell (x, y).
  void draw_map(Canvas& canvas, int x, int y, int scale) const;
  // The biggest scale that fits, at least 2.
  int fit(int columns, int rows) const;

 private:
  void on_event(const Event& event);
  void load_thumbnail(std::uint32_t id);

  const RunConfig config_;
  const std::vector<Tile> tiles_;
  std::vector<TileView> views_;
  std::vector<WorkerView> workers_;
  std::vector<std::vector<Color>> thumbnails_;
  std::vector<Event> events_;
  Clock::time_point started_ = Clock::now();
  std::optional<Clock::time_point> ended_at_;
  bool ended_ = false;
  bool finished_ = false;
  bool stopping_ = false;
  std::unique_ptr<Engine> engine_;  // last, so it goes first and never calls into dead members
};

}  // namespace tileforge::present
