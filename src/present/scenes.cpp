#include "present/scenes.hpp"

#include <unistd.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <map>
#include <sstream>
#include <stdexcept>
#include <system_error>
#include <utility>

#include "tileforge/metrics.hpp"

namespace tileforge::present {

namespace {

constexpr int kTop = 3;  // first row below the header
constexpr int kMargin = 3;

std::string fixed(double value, int digits = 1) {
  char text[32];
  std::snprintf(text, sizeof text, "%.*f", digits, value);
  return text;
}

std::string grouped(std::uintmax_t value) {
  std::string digits = std::to_string(value);
  for (int at = static_cast<int>(digits.size()) - 3; at > 0; at -= 3) digits.insert(static_cast<std::size_t>(at), ",");
  return digits;
}

std::string repeat(std::string_view glyph, int count) {
  std::string text;
  for (int i = 0; i < count; ++i) text += glyph;
  return text;
}

// The map used by every rendering scene: 12 x 8 tiles.
RunConfig map_config(ShowState& state, const std::string& name, std::uint32_t workers = kMaxWorkers,
                     Policy policy = Policy::Fcfs) {
  RunConfig config;
  config.seed = state.options.seed;
  config.tiles_x = 12;
  config.tiles_y = 8;
  config.tile_size = state.options.tile_size;
  config.workers = workers;
  config.policy = policy;
  config.run_dir = state.workspace.fresh(name);
  return config;
}

// The real renderer, after an optional pause that lets people follow the run.
RenderFn paced_render(int delay_ms) {
  return [delay_ms](const RunConfig& config, const Tile& tile) {
    if (delay_ms > 0) usleep(static_cast<useconds_t>(delay_ms) * 1000);
    return render_tile(config, tile);
  };
}

int paced(const ShowState& state, int delay_ms) { return static_cast<int>(delay_ms * state.options.pace); }

std::string pace_note(int delay_ms) {
  return delay_ms > 0 ? "Slowed down: +" + std::to_string(delay_ms) + " ms per tile" : "Full speed";
}

std::string policy_name(Policy policy) {
  return policy == Policy::Fcfs ? "FCFS" : policy == Policy::Sjf ? "SJF" : "Priority";
}

std::string order_note(Policy policy) {
  return policy == Policy::Fcfs  ? "FCFS: row by row"
         : policy == Policy::Sjf ? "SJF: cheapest tiles first"
                                 : "Priority: centre first";
}

// Where the map and the column beside it go for this window size.
struct Layout {
  int scale;
  int map_x = kMargin;
  int map_y = kTop + 1;
  int side_x;
  int side_width;
};

Layout layout(const Canvas& canvas, const LiveRun& run) {
  constexpr int kSideWidth = 30;
  Layout place{};
  place.scale = run.fit(canvas.width() - kSideWidth - 3 * kMargin + 2, canvas.height() - kTop - 5);
  place.map_x = kMargin;
  place.map_y = kTop + 1;
  place.side_x = kMargin + place.scale * static_cast<int>(run.config().tiles_x) + 3;
  place.side_width = canvas.width() - place.side_x - 2;
  return place;
}

int draw_progress(Canvas& canvas, const Layout& place, int y, const LiveRun& run) {
  const int width = std::clamp(place.side_width, 10, 40);
  const auto total = static_cast<int>(run.tiles().size());
  const auto part = [&](std::size_t tiles) { return static_cast<int>(tiles) * width / total; };
  const int recovered = part(run.count(TileState::Recovered));
  const int saved = part(run.saved());
  int x = canvas.text(place.side_x, y, repeat("█", recovered), theme::kWorkers[2]);
  x = canvas.text(x, y, repeat("█", saved - recovered), theme::kAccent);
  canvas.text(x, y, repeat("░", width - saved), theme::kDim);
  canvas.text(place.side_x, y + 1, std::to_string(run.saved()) + " of " + std::to_string(total) + " tiles saved", theme::kText,
              true);
  return y + 3;
}

int draw_workers(Canvas& canvas, const Layout& place, int y, const LiveRun& run) {
  for (std::uint32_t slot = 0; slot < run.workers().size(); ++slot) {
    const WorkerView& worker = run.workers()[slot];
    const Color color = theme::kWorkers[slot];
    int x = canvas.text(place.side_x, y, "W" + std::to_string(slot), color, true);
    if (run.ended() || !worker.pid) {
      canvas.text(x + 2, y, run.ended() ? "done, " + std::to_string(worker.finished) + " tiles" : "starting", theme::kDim);
    } else {
      x = canvas.text(x + 2, y, "PID " + std::to_string(*worker.pid), worker.started > 1 ? theme::kGood : theme::kText);
      if (worker.tile) {
        canvas.text(std::max(x + 2, place.side_x + 16), y, "tile " + std::to_string(*worker.tile), color);
      } else {
        canvas.text(std::max(x + 2, place.side_x + 16), y, "idle", theme::kDim);
      }
    }
    ++y;
  }
  return y + 1;
}

// ---------------------------------------------------------------- 1. Title

// 5 x 7 letters, one string per row.
const std::map<char, std::array<const char*, 7>>& letters() {
  static const std::map<char, std::array<const char*, 7>> kLetters = {
      {'T', {"#####", "  #  ", "  #  ", "  #  ", "  #  ", "  #  ", "  #  "}},
      {'I', {"#####", "  #  ", "  #  ", "  #  ", "  #  ", "  #  ", "#####"}},
      {'L', {"#    ", "#    ", "#    ", "#    ", "#    ", "#    ", "#####"}},
      {'E', {"#####", "#    ", "#    ", "#### ", "#    ", "#    ", "#####"}},
      {'F', {"#####", "#    ", "#    ", "#### ", "#    ", "#    ", "#    "}},
      {'O', {" ### ", "#   #", "#   #", "#   #", "#   #", "#   #", " ### "}},
      {'R', {"#### ", "#   #", "#   #", "#### ", "# #  ", "#  # ", "#   #"}},
      {'G', {" ### ", "#   #", "#    ", "# ###", "#   #", "#   #", " ### "}},
  };
  return kLetters;
}

class TitleScene final : public Scene {
 public:
  explicit TitleScene(ShowState& state) {
    config_.seed = state.options.seed;
    config_.tiles_x = 12;
    config_.tiles_y = 8;
    config_.tile_size = 16;
    for (const Tile& tile : plan_tiles(config_)) tiles_.push_back(render_tile(config_, tile));
  }

  std::string title() const override { return ""; }
  bool tick(int) override { return false; }

  void draw(Canvas& canvas) override {
    const int width = canvas.width();
    const int height = 2 * canvas.height();
    const int map_width = static_cast<int>(config_.tiles_x * config_.tile_size);
    const int map_height = static_cast<int>(config_.tiles_y * config_.tile_size);
    const int band_top = height / 2 - 15;
    const int band_bottom = height / 2 + 13;
    for (int y = 0; y < height; ++y) {
      for (int x = 0; x < width; ++x) {
        const bool band = y >= band_top && y < band_bottom;
        const Color map = at(x * map_width / width, y * map_height / height);
        canvas.pixel(x, y, mix(theme::kBack, map, band ? 0.12 : 0.70));
      }
    }

    const std::string name = "TILEFORGE";
    const int pixel = width >= 118 ? 2 : 1;
    const int start = (width - (static_cast<int>(name.size()) * 6 - 1) * pixel) / 2;
    const int top = band_top + 4;
    for (std::size_t i = 0; i < name.size(); ++i) {
      const auto& rows = letters().at(name[i]);
      for (int row = 0; row < 7 * pixel; ++row) {
        for (int column = 0; column < 5 * pixel; ++column) {
          if (rows[static_cast<std::size_t>(row / pixel)][column / pixel] != '#') continue;
          canvas.pixel(start + static_cast<int>(i) * 6 * pixel + column, top + row, i < 4 ? theme::kText : theme::kAccent);
        }
      }
    }
    const int below = (top + 7 * pixel) / 2 + 1;
    words(canvas, below, "One terrain map. Four processes. No lost work.", theme::kText, true);
    words(canvas, below + 2, "Raybaal  ·  Saad  ·  Qossain  ·  Haisam", theme::kDim, false);
  }

 private:
  Color at(int x, int y) const {
    const auto size = static_cast<int>(config_.tile_size);
    const auto& rgb = tiles_[static_cast<std::size_t>(y / size * static_cast<int>(config_.tiles_x) + x / size)];
    const auto offset = static_cast<std::size_t>((y % size * size + x % size) * 3);
    return Color{rgb[offset], rgb[offset + 1], rgb[offset + 2]};
  }

  static void words(Canvas& canvas, int y, const std::string& line, Color color, bool bold) {
    const int width = text_width(line);
    canvas.fill((canvas.width() - width) / 2 - 2, y, width + 4, 1, theme::kBack);
    canvas.centered(y, line, color, bold);
  }

  RunConfig config_;
  std::vector<Rgb> tiles_;
};

// ---------------------------------------------------------------- 2. Design

class DesignScene final : public Scene {
 public:
  std::string title() const override { return "One supervisor, up to four workers"; }
  bool tick(int) override { return false; }

  void draw(Canvas& canvas) override {
    const int width = std::min(canvas.width() - 8, 96);
    const int left = (canvas.width() - width) / 2;
    const int top = std::max(kTop + 1, (canvas.height() - 17) / 2);
    box(canvas, left, top, 20, 5, theme::kText);
    canvas.text(left + 2, top + 1, "Scheduler", theme::kText, true);
    canvas.text(left + 2, top + 2, "picks the next", theme::kDim);
    canvas.text(left + 2, top + 3, "tile to render", theme::kDim);

    const int middle = left + 24;
    box(canvas, middle, top, 20, 5, theme::kAccent);
    canvas.text(middle + 2, top + 1, "Supervisor", theme::kAccent, true);
    canvas.text(middle + 2, top + 2, "sends tiles,", theme::kDim);
    canvas.text(middle + 2, top + 3, "checks, publishes", theme::kDim);
    canvas.text(left + 20, top + 2, "━━━►", theme::kDim);

    const int workers = left + width - 22;
    for (int slot = 0; slot < 4; ++slot) {
      const Color color = theme::kWorkers[slot];
      canvas.fill(workers, top + slot, 22, 1, mix(theme::kBack, color, 0.18));
      canvas.text(workers + 2, top + slot, "Worker " + std::to_string(slot), color, true);
      canvas.text(workers + 12, top + slot, "own PID", theme::kDim);
      const int gap = workers - middle - 20;
      canvas.text(middle + 20, top + slot, repeat("━", gap / 2 - 1) + "►" + "◄" + repeat("━", gap - gap / 2 - 1), color);
    }
    canvas.text(middle + 21, top + 4, "two pipes each", theme::kDim);

    const int y = top + 8;
    const bool wide = canvas.width() >= 92;
    fact(canvas, left, y, "fork()", wide ? "each worker is a separate process, so a crash stays contained"
                                         : "a crash stays inside one process");
    fact(canvas, left, y + 2, "pipe() + poll()", wide ? "tiles go out, results come back, and nobody busy-waits"
                                                      : "tiles out, results back, no busy waiting");
    fact(canvas, left, y + 4, "waitpid()", "a dead worker is noticed, reaped and replaced");
    fact(canvas, left, y + 6, "rename()", "a tile is either saved whole or not there at all");
  }

 private:
  static void box(Canvas& canvas, int x, int y, int width, int height, Color color) {
    canvas.text(x, y, "┏" + repeat("━", width - 2) + "┓", color);
    for (int row = 1; row < height - 1; ++row) {
      canvas.text(x, y + row, "┃", color);
      canvas.text(x + width - 1, y + row, "┃", color);
    }
    canvas.text(x, y + height - 1, "┗" + repeat("━", width - 2) + "┛", color);
  }

  static void fact(Canvas& canvas, int x, int y, const std::string& call, const std::string& meaning) {
    canvas.text(x, y, call, theme::kAccent, true);
    canvas.text(x + 18, y, meaning, theme::kText);
  }
};

// ---------------------------------------------------------------- 3. Scheduling

// T01 on the real engine: one worker and three jobs of 6, 2 and 4 time units,
// of which only C is urgent.
class SchedulingScene final : public Scene {
 public:
  explicit SchedulingScene(ShowState& state)
      : state_(state), unit_ms_(state.options.pace > 0 ? std::max(20, paced(state, 250)) : 5) {
    start_next();
  }

  std::string title() const override { return "Same three jobs, three scheduling policies"; }

  bool tick(int timeout_ms) override {
    if (!run_) return false;
    const std::size_t before = run_->events().size();
    const bool running = run_->step(timeout_ms);
    for (std::size_t i = before; i < run_->events().size(); ++i) {
      if (run_->events()[i].type == EventType::TileDispatched) job_started_ = Clock::now();
    }
    if (running) return true;
    MetricsCollector metrics(run_->tiles());
    for (const Event& event : run_->events()) metrics.on_event(event);
    lanes_.back().events = run_->events();
    lanes_.back().metrics = metrics.result();
    run_.reset();
    if (lanes_.size() < 3) start_next();
    return run_ != nullptr;
  }

  void draw(Canvas& canvas) override {
    const int unit = std::clamp((canvas.width() - 42) / 12, 3, 7);
    const int width = 12 + 12 * unit + 24;
    const int left = std::max(2, (canvas.width() - width) / 2);
    int y = kTop + std::max(1, (canvas.height() - 24) / 3);

    int x = canvas.text(left, y, "Queue: ", theme::kDim);
    for (std::uint32_t job = 0; job < 3; ++job) {
      const std::string label = std::string(1, name(job)) + " " + std::to_string(kUnits[job]) + " units" + (job == 2 ? ", urgent" : "");
      x = canvas.text(x, y, label, theme::kWorkers[job], true);
      x = canvas.text(x, y, "    ", theme::kDim);
    }
    canvas.text(x, y, "One worker", theme::kDim);
    y += 2;

    static constexpr const char* kNames[] = {"FCFS", "SJF", "Priority"};
    static constexpr const char* kRules[] = {"first come", "shortest", "urgent first"};
    const int space = canvas.height() >= 28 ? 5 : 4;
    for (std::size_t lane = 0; lane < 3; ++lane) {
      const bool begun = lane < lanes_.size();
      canvas.text(left, y, kNames[lane], begun ? theme::kText : theme::kDim, true);
      canvas.text(left, y + 1, kRules[lane], theme::kDim);
      canvas.fill(left + 13, y, 12 * unit, 2, theme::kPanel);
      if (begun) draw_lane(canvas, left + 13, y, unit, lanes_[lane]);
      y += space;
    }
    canvas.text(left, y, lanes_.size() == 3 && !run_ ? "Non-preemptive: a job that has started is never interrupted."
                                                     : "Each run is the real engine with one real worker process.",
                theme::kDim);
  }

 private:
  static constexpr std::uint32_t kUnits[3] = {6, 2, 4};
  static char name(std::uint32_t job) { return static_cast<char>('A' + job); }

  struct Lane {
    std::vector<Event> events;
    std::optional<RunMetrics> metrics;
  };

  void start_next() {
    static constexpr Policy kPolicies[] = {Policy::Fcfs, Policy::Sjf, Policy::Priority};
    RunConfig config;
    config.tiles_x = 3;
    config.tiles_y = 1;
    config.tile_size = 1;
    config.workers = 1;
    config.policy = kPolicies[lanes_.size()];
    config.run_dir = state_.workspace.fresh("jobs");
    std::vector<Tile> jobs;
    for (std::uint32_t job = 0; job < 3; ++job) {
      jobs.push_back(Tile{job, job, 0, 1, kUnits[job], job, job == 2 ? TilePriority::High : TilePriority::Normal});
    }
    const int unit_ms = unit_ms_;
    run_ = std::make_unique<LiveRun>(config, std::move(jobs), [unit_ms](const RunConfig&, const Tile& job) {
      usleep(static_cast<useconds_t>(job.est_cost) * static_cast<useconds_t>(unit_ms) * 1000);
      return Rgb(3);
    });
    lanes_.push_back(Lane{});
  }

  void draw_lane(Canvas& canvas, int x, int y, int unit, const Lane& lane) const {
    const bool live = !lane.metrics;
    const std::vector<Event>& events = live && run_ ? run_->events() : lane.events;
    std::string order;
    int at = x;
    for (std::size_t i = 0; i < events.size(); ++i) {
      if (events[i].type != EventType::TileDispatched) continue;
      const std::uint32_t job = *events[i].tile_id;
      const int full = static_cast<int>(kUnits[job]) * unit;
      int width = full;
      const bool done = std::any_of(events.begin() + static_cast<std::ptrdiff_t>(i), events.end(), [job](const Event& event) {
        return event.type == EventType::TilePublished && event.tile_id == job;
      });
      if (!done) {
        const std::chrono::duration<double, std::milli> so_far = Clock::now() - job_started_.value_or(Clock::now());
        width = std::min(full, static_cast<int>(so_far.count() / unit_ms_ * unit) + 1);
      }
      const Color color = theme::kWorkers[job];
      canvas.fill(at, y, width, 2, mix(theme::kBack, color, 0.55));
      canvas.text(at + 1, y, std::string(1, name(job)), theme::kText, true);
      at += full;
      order += (order.empty() ? "" : " → ") + std::string(1, name(job));
    }
    if (lane.metrics) {
      const int side = x + 12 * unit + 2;
      canvas.text(side, y, order, theme::kGood, true);
      canvas.text(side, y + 1, "avg wait " + fixed(lane.metrics->avg_wait_ms / unit_ms_) + " units", theme::kText);
      canvas.text(x, y + 2, "C waited " + fixed(lane.metrics->avg_high_wait_ms.value_or(0) / unit_ms_) + " units", theme::kDim);
    }
  }

  ShowState& state_;
  int unit_ms_;
  std::vector<Lane> lanes_;
  std::unique_ptr<LiveRun> run_;
  std::optional<Clock::time_point> job_started_;  // the job running now
};

// ---------------------------------------------------------------- 4. Parallel render

class RenderScene final : public Scene {
 public:
  explicit RenderScene(ShowState& state) : state_(state) { start(); }

  std::string title() const override {
    return std::to_string(workers_) + (workers_ == 1 ? " process draws one map" : " processes draw one map");
  }
  bool tick(int timeout_ms) override {
    if (run_->ended()) return false;
    if (run_->step(timeout_ms)) return true;
    finished_.push_back(Timing{workers_, delay_ms() > 0, run_->seconds()});
    return false;
  }

  void draw(Canvas& canvas) override {
    const Layout place = layout(canvas, *run_);
    run_->draw_map(canvas, place.map_x, place.map_y, place.scale);
    int y = draw_progress(canvas, place, place.map_y, *run_);
    y = draw_workers(canvas, place, y, *run_);
    canvas.text(place.side_x, y++, order_note(policy_), theme::kText);
    canvas.text(place.side_x, y, pace_note(delay_ms()), slow_ && delay_ms() > 0 ? theme::kWorkers[1] : theme::kGood);
    canvas.text(place.side_x, y + 1, fixed(run_->seconds(), 2) + " s", theme::kText, true);
    y += 3;
    for (auto timing = finished_.rbegin(); timing != finished_.rend() && y < canvas.height() - 2; ++timing, ++y) {
      canvas.text(place.side_x, y,
                  std::to_string(timing->workers) + (timing->workers == 1 ? " worker:  " : " workers: ") +
                      fixed(timing->seconds, 2) + " s" + (timing->slowed ? " slowed" : ""),
                  theme::kDim);
    }
  }

  void key(char character) override {
    if (character == 'f') slow_ = !slow_;
    if (character == 'w') workers_ = workers_ == 4 ? 1 : workers_ * 2;
    if (character == 'p') policy_ = policy_ == Policy::Fcfs ? Policy::Sjf : policy_ == Policy::Sjf ? Policy::Priority : Policy::Fcfs;
    if (character == 'f' || character == 'w' || character == 'p') start();
  }
  std::vector<KeyHint> hints() const override {
    return {{"f", slow_ ? "full speed" : "slow down"}, {"w", std::to_string(workers_) + (workers_ == 1 ? " worker" : " workers")}, {"p", policy_name(policy_)}};
  }

 private:
  struct Timing {
    std::uint32_t workers;
    bool slowed;
    double seconds;
  };

  int delay_ms() const { return slow_ ? paced(state_, 250) : 0; }
  void start() {
    run_.reset();
    const RunConfig config = map_config(state_, "render", workers_, policy_);
    run_ = std::make_unique<LiveRun>(config, plan_tiles(config), paced_render(delay_ms()));
  }

  ShowState& state_;
  bool slow_ = true;
  std::uint32_t workers_ = kMaxWorkers;
  Policy policy_ = Policy::Fcfs;
  std::unique_ptr<LiveRun> run_;
  std::vector<Timing> finished_;
};

// ---------------------------------------------------------------- 5. Crash

class CrashScene final : public Scene {
 public:
  explicit CrashScene(ShowState& state) : delay_ms_(paced(state, 500)) {
    const RunConfig config = map_config(state, "crash");
    run_ = std::make_unique<LiveRun>(config, plan_tiles(config), paced_render(delay_ms_));
  }

  std::string title() const override { return "Kill a worker while it is working"; }
  bool tick(int timeout_ms) override { return run_->step(timeout_ms); }

  void draw(Canvas& canvas) override {
    const Layout place = layout(canvas, *run_);
    run_->draw_map(canvas, place.map_x, place.map_y, place.scale);
    int y = draw_progress(canvas, place, place.map_y, *run_);
    y = draw_workers(canvas, place, y, *run_);

    const std::optional<Recovery> recovery = latest_recovery(run_->events());
    if (!recovery) {
      canvas.text(place.side_x, y, run_->ended() ? "Run over: r starts again" : "Press k to kill a worker", theme::kWarn, true);
      canvas.text(place.side_x, y + 1, pace_note(delay_ms_), theme::kDim);
      return;
    }
    line(canvas, place.side_x, y++, true, "PID " + std::to_string(recovery->old_pid) + " died: " + recovery->reason, theme::kWarn);
    if (recovery->tile) {
      const std::string tile = "tile " + std::to_string(*recovery->tile);
      line(canvas, place.side_x, y++, recovery->requeued, tile + " back in the queue", theme::kText);
      line(canvas, place.side_x, y++, recovery->new_pid.has_value(),
           recovery->new_pid ? "PID " + std::to_string(*recovery->new_pid) + " takes its place" : "a new process starts",
           theme::kText);
      line(canvas, place.side_x, y++, recovery->retried_by.has_value(),
           recovery->retried_by ? "W" + std::to_string(*recovery->retried_by) + " retries " + tile : tile + " is tried again",
           theme::kText);
      line(canvas, place.side_x, y++, recovery->published, tile + " saved once, try " + std::to_string(std::max(2U, recovery->attempt)),
           theme::kGood);
    } else {
      line(canvas, place.side_x, y++, recovery->new_pid.has_value(), "it was idle, so no tile was lost", theme::kText);
    }
  }

  void key(char character) override {
    if (character == 'k') run_->kill_busy_worker();
  }
  std::vector<KeyHint> hints() const override { return {{"k", "kill a worker"}, {"r", "again"}}; }

 private:
  static void line(Canvas& canvas, int x, int y, bool done, const std::string& text, Color color) {
    canvas.text(x, y, done ? "●" : "○", done ? theme::kGood : theme::kDim, true);
    canvas.text(x + 2, y, text, done ? color : theme::kDim);
  }

  int delay_ms_;
  std::unique_ptr<LiveRun> run_;
};

// ---------------------------------------------------------------- 6. Resume

class ResumeScene final : public Scene {
 public:
  explicit ResumeScene(ShowState& state) : state_(state), delay_ms_(paced(state, 250)), config_(map_config(state, "resume")) {
    state_.resumed.reset();
    start();
  }

  std::string title() const override { return "Stop half way, then pick up where it left off"; }

  bool tick(int timeout_ms) override {
    if (run_->ended()) return false;
    if (run_->step(timeout_ms)) return true;
    if (run_->finished() && runs_ > 1 && run_->count(TileState::Recovered) > 0) {
      state_.resumed = config_;
    }
    return false;
  }

  void draw(Canvas& canvas) override {
    const Layout place = layout(canvas, *run_);
    run_->draw_map(canvas, place.map_x, place.map_y, place.scale);
    int y = draw_progress(canvas, place, place.map_y, *run_);
    const std::size_t recovered = run_->count(TileState::Recovered);
    const std::size_t rendered = run_->count(TileState::Published);
    if (run_->finished()) {
      canvas.text(place.side_x, y++, "Map complete", theme::kGood, true);
    } else if (run_->ended()) {
      canvas.text(place.side_x, y++, "Stopped. All workers are gone.", theme::kWarn, true);
      canvas.text(place.side_x, y++, "Only the saved tiles remain.", theme::kText);
      canvas.text(place.side_x, y++, "Press s to start again", theme::kAccent, true);
    } else if (run_->stopping()) {
      canvas.text(place.side_x, y++, "Stopping: tiles in progress", theme::kWarn, true);
      canvas.text(place.side_x, y++, "are finished and saved first", theme::kWarn, true);
    } else {
      canvas.text(place.side_x, y++, runs_ == 1 ? "First run" : "New run, same folder", theme::kText, true);
      canvas.text(place.side_x, y++, pace_note(delay_ms_), theme::kDim);
      if (runs_ == 1) canvas.text(place.side_x, y++, "Press s to stop it", theme::kAccent, true);
    }
    ++y;
    if (runs_ > 1) {
      canvas.text(place.side_x, y++, std::to_string(recovered) + " reused from disk", theme::kWorkers[2], true);
      canvas.text(place.side_x, y++, std::to_string(rendered) + " rendered in this run", theme::kAccent, true);
      ++y;
    }
    if (!run_->ended()) draw_workers(canvas, place, y, *run_);
  }

  void key(char character) override {
    if (character != 's') return;
    if (!run_->ended()) {
      run_->request_stop();
    } else if (!run_->finished()) {
      start();
    }
  }
  std::vector<KeyHint> hints() const override {
    if (run_->finished()) return {{"r", "again"}};
    return {{"s", run_->ended() ? "start again" : "stop"}};
  }

 private:
  void start() {
    run_.reset();
    ++runs_;
    run_ = std::make_unique<LiveRun>(config_, plan_tiles(config_), paced_render(delay_ms_));
  }

  ShowState& state_;
  int delay_ms_;
  RunConfig config_;
  int runs_ = 0;
  std::unique_ptr<LiveRun> run_;
};

// ---------------------------------------------------------------- 7. Proof

class ProofScene final : public Scene {
 public:
  explicit ProofScene(ShowState& state) : state_(state) {
    if (state_.resumed) {
      resumed_config_ = *state_.resumed;
      // Nothing is left to render, so this only reads the saved tiles back.
      begin(left_, resumed_config_);
      phase_ = Phase::Resume;
    } else {
      resumed_config_ = map_config(state_, "resume");
      begin(left_, resumed_config_);
      phase_ = Phase::Interrupt;
    }
  }

  std::string title() const override { return "Is the resumed map really the same?"; }

  bool tick(int timeout_ms) override {
    switch (phase_) {
      case Phase::Interrupt:
        if (left_->saved() >= left_->tiles().size() / 2 && !left_->stopping()) left_->request_stop();
        if (!left_->step(timeout_ms)) {
          if (!left_->finished()) begin(left_, resumed_config_);
          phase_ = Phase::Resume;
        }
        return true;
      case Phase::Resume:
        if (!left_->step(timeout_ms)) {
          require_finished(*left_);
          begin(right_, map_config(state_, "clean"));
          phase_ = Phase::Clean;
        }
        return true;
      case Phase::Clean:
        if (!right_->step(timeout_ms)) {
          require_finished(*right_);
          phase_ = Phase::Compare;
        }
        return true;
      case Phase::Compare: {
        const std::filesystem::path out = state_.workspace.fresh("images");
        std::filesystem::create_directories(out);
        make_tile_store(left_->config())->assemble(left_->tiles(), out / "resumed.ppm");
        make_tile_store(right_->config())->assemble(right_->tiles(), out / "clean.ppm");
        result_ = compare_files(out / "resumed.ppm", out / "clean.ppm");
        phase_ = Phase::Done;
        return false;
      }
      case Phase::Done:
        return false;
    }
    return false;
  }

  void draw(Canvas& canvas) override {
    const int gap = 4;
    const int scale = left_->fit((canvas.width() - 2 * kMargin - gap) / 2, canvas.height() - kTop - 10);
    const int width = scale * static_cast<int>(left_->config().tiles_x);
    const int x = (canvas.width() - 2 * width - gap) / 2;
    const int y = kTop + 1;
    canvas.text(x, y, "Stopped and resumed", theme::kWorkers[2], true);
    canvas.text(x + width + gap, y, "Clean run, no stop", theme::kAccent, true);
    left_->draw_map(canvas, x, y + 1, scale);
    if (right_) right_->draw_map(canvas, x + width + gap, y + 1, scale);

    const int below = y + 2 + scale * static_cast<int>(left_->config().tiles_y) / 2;
    if (phase_ != Phase::Done) {
      static constexpr const char* kSteps[] = {"Rendering, to be stopped half way", "Resuming from the saved tiles",
                                               "Rendering the whole map again from nothing", "Comparing every byte"};
      canvas.centered(below + 1, kSteps[static_cast<int>(phase_)], theme::kDim);
      return;
    }
    const bool same = result_.different == 0;
    canvas.centered(below, same ? "IDENTICAL" : "NOT IDENTICAL", same ? theme::kGood : theme::kWarn, true);
    canvas.centered(below + 2, grouped(result_.bytes) + " bytes compared, " + grouped(result_.different) + " different", theme::kText);
    canvas.centered(below + 3, "Same seed, same map, whichever worker drew each tile", theme::kDim);
  }

  std::vector<KeyHint> hints() const override { return {{"r", "again"}}; }

 private:
  enum class Phase { Interrupt, Resume, Clean, Compare, Done };

  static void begin(std::unique_ptr<LiveRun>& run, const RunConfig& config) {
    run.reset();
    run = std::make_unique<LiveRun>(config, plan_tiles(config), render_tile);
  }
  static void require_finished(const LiveRun& run) {
    if (!run.finished()) throw std::runtime_error("the run ended before every tile was saved");
  }

  ShowState& state_;
  RunConfig resumed_config_;
  std::unique_ptr<LiveRun> left_;
  std::unique_ptr<LiveRun> right_;
  Phase phase_ = Phase::Interrupt;
  Comparison result_;
};

// ---------------------------------------------------------------- 8. Results

class ResultsScene final : public Scene {
 public:
  explicit ResultsScene(const ShowState& state) : rows_(load_results(state.options.results)), file_(state.options.results) {}

  std::string title() const override { return "What we measured"; }
  bool tick(int) override { return false; }

  void draw(Canvas& canvas) override {
    const int width = std::min(canvas.width() - 8, 92);
    const int x = (canvas.width() - width) / 2;
    int y = kTop + std::max(1, (canvas.height() - 24) / 3);
    if (rows_.empty()) {
      canvas.text(x, y, "No benchmark results have been saved yet.", theme::kText, true);
      canvas.text(x, y + 2, "Expected file: " + file_.string(), theme::kDim);
      return;
    }

    canvas.text(x, y, "Speedup over one worker (FCFS, median of " + std::to_string(rows_.front().runs) + " runs)", theme::kDim);
    y += 2;
    const int bar = width - 34;
    for (const ResultRow& row : rows_) {
      if (row.policy != "fcfs") continue;
      canvas.text(x, y, std::to_string(row.workers) + (row.workers == 1 ? " worker" : " workers"), theme::kText, true);
      const int length = std::clamp(static_cast<int>(std::lround(row.speedup / kMaxWorkers * bar)), 1, bar);
      canvas.text(x + 11, y, repeat("█", length), theme::kAccent);
      canvas.text(x + 11 + length, y, repeat("░", bar - length), theme::kPanel);
      canvas.text(x + 12 + bar, y, fixed(row.speedup, 2) + "x", theme::kGood, true);
      canvas.text(x + 19 + bar, y, fixed(row.tiles_per_sec, 0) + " tiles/s", theme::kDim);
      y += 2;
    }

    int most = 0;
    for (const ResultRow& row : rows_) most = std::max(most, row.workers);
    ++y;
    canvas.text(x, y, "Waiting time by policy, " + std::to_string(most) + " workers", theme::kDim);
    y += 2;
    canvas.text(x + 16, y, "average", theme::kDim);
    canvas.text(x + 34, y, "urgent tiles", theme::kDim);
    ++y;
    for (const ResultRow& row : rows_) {
      if (row.workers != most) continue;
      canvas.text(x, y, policy_name(parse_policy(row.policy).value_or(Policy::Fcfs)), theme::kText, true);
      canvas.text(x + 16, y, fixed(row.wait_ms, 0) + " ms", best(row, most, &ResultRow::wait_ms) ? theme::kGood : theme::kText, true);
      canvas.text(x + 34, y, fixed(row.high_wait_ms, 0) + " ms",
                  best(row, most, &ResultRow::high_wait_ms) ? theme::kGood : theme::kText, true);
      ++y;
    }
  }

 private:
  bool best(const ResultRow& candidate, int workers, double ResultRow::* field) const {
    return std::all_of(rows_.begin(), rows_.end(), [&](const ResultRow& row) {
      return row.workers != workers || candidate.*field <= row.*field;
    });
  }

  std::vector<ResultRow> rows_;
  std::filesystem::path file_;
};

// ---------------------------------------------------------------- 9. Close

class CloseScene final : public Scene {
 public:
  std::string title() const override { return "Who built what"; }
  bool tick(int) override { return false; }

  void draw(Canvas& canvas) override {
    static constexpr const char* kPeople[4][2] = {{"Raybaal", "Scheduling, benchmarks and this show"},
                                                  {"Saad", "Worker processes, pipes and crash recovery"},
                                                  {"Qossain", "Terrain, tile files and resume"},
                                                  {"Haisam", "Dashboard and integration"}};
    const int x = std::max(4, (canvas.width() - 60) / 2);
    int y = std::max(kTop + 2, (canvas.height() - 12) / 2);
    for (std::size_t i = 0; i < 4; ++i) {
      canvas.text(x, y, kPeople[i][0], theme::kWorkers[i], true);
      canvas.text(x + 14, y, kPeople[i][1], theme::kText);
      y += 2;
    }
    canvas.text(x, y + 1, "Questions?", theme::kText, true);
    canvas.text(x, y + 2, "github.com/mors-templar/TileForge", theme::kDim);
  }
};

}  // namespace

Workspace::Workspace() {
  std::string pattern = (std::filesystem::temp_directory_path() / "tileforge-show-XXXXXX").string();
  if (::mkdtemp(pattern.data()) == nullptr) throw std::system_error(errno, std::generic_category(), "mkdtemp");
  root_ = pattern;
}

Workspace::~Workspace() {
  std::error_code ignored;
  std::filesystem::remove_all(root_, ignored);
}

std::filesystem::path Workspace::fresh(const std::string& name) { return root_ / (name + "-" + std::to_string(++next_)); }

const std::vector<SceneFactory>& scenes() {
  static const std::vector<SceneFactory> kScenes = {
      [](ShowState& state) { return std::make_unique<TitleScene>(state); },
      [](ShowState&) { return std::make_unique<DesignScene>(); },
      [](ShowState& state) { return std::make_unique<SchedulingScene>(state); },
      [](ShowState& state) { return std::make_unique<RenderScene>(state); },
      [](ShowState& state) { return std::make_unique<CrashScene>(state); },
      [](ShowState& state) { return std::make_unique<ResumeScene>(state); },
      [](ShowState& state) { return std::make_unique<ProofScene>(state); },
      [](ShowState& state) { return std::make_unique<ResultsScene>(state); },
      [](ShowState&) { return std::make_unique<CloseScene>(); },
  };
  return kScenes;
}

std::vector<ResultRow> load_results(const std::filesystem::path& csv) {
  std::ifstream file(csv);
  const auto split = [](const std::string& line) {
    std::vector<std::string> fields;
    std::istringstream stream(line);
    for (std::string field; std::getline(stream, field, ',');) fields.push_back(field);
    return fields;
  };
  std::string line;
  if (!std::getline(file, line)) return {};
  const std::vector<std::string> header = split(line);
  std::vector<ResultRow> rows;
  while (std::getline(file, line)) {
    const std::vector<std::string> fields = split(line);
    const auto field = [&](const std::string& name) -> std::string {
      const auto found = std::find(header.begin(), header.end(), name);
      const auto at = static_cast<std::size_t>(found - header.begin());
      return at < fields.size() ? fields[at] : "";
    };
    const auto value = [&](const std::string& name) { return std::strtod(field(name).c_str(), nullptr); };
    ResultRow row;
    row.policy = field("policy");
    row.workers = static_cast<int>(value("workers"));
    row.runs = static_cast<int>(value("runs"));
    row.render_ms = value("median_render_ms");
    row.tiles_per_sec = value("median_tiles_per_sec");
    row.wait_ms = value("median_avg_wait_ms");
    row.high_wait_ms = value("median_avg_high_wait_ms");
    row.speedup = value("speedup");
    if (!parse_policy(row.policy) || row.workers < 1 || row.render_ms <= 0) return {};
    rows.push_back(row);
  }
  return rows;
}

std::optional<Recovery> latest_recovery(const std::vector<Event>& events) {
  std::optional<Recovery> recovery;
  for (const Event& event : events) {
    if (event.type == EventType::WorkerExited) {
      recovery = Recovery{};
      recovery->worker = event.worker.value_or(0);
      recovery->old_pid = event.pid.value_or(0);
      recovery->reason = event.detail;
      recovery->tile = event.tile_id;
      continue;
    }
    if (!recovery) continue;
    if (event.type == EventType::WorkerSpawned && event.worker == recovery->worker && !recovery->new_pid) recovery->new_pid = event.pid;
    if (!recovery->tile || event.tile_id != recovery->tile) continue;
    if (event.type == EventType::TileRequeued) recovery->requeued = true;
    if (event.type == EventType::TileDispatched) {
      recovery->retried_by = event.worker;
      recovery->attempt = event.attempt;
    }
    if (event.type == EventType::TilePublished) recovery->published = true;
  }
  return recovery;
}

Comparison compare_files(const std::filesystem::path& a, const std::filesystem::path& b) {
  std::ifstream first(a, std::ios::binary);
  std::ifstream second(b, std::ios::binary);
  if (!first || !second) throw std::runtime_error("cannot open the images to compare");
  Comparison result;
  std::vector<char> left(1 << 16);
  std::vector<char> right(1 << 16);
  while (true) {
    first.read(left.data(), static_cast<std::streamsize>(left.size()));
    second.read(right.data(), static_cast<std::streamsize>(right.size()));
    const auto got_left = static_cast<std::size_t>(first.gcount());
    const auto got_right = static_cast<std::size_t>(second.gcount());
    const std::size_t both = std::min(got_left, got_right);
    for (std::size_t i = 0; i < both; ++i) result.different += left[i] != right[i] ? 1 : 0;
    result.different += std::max(got_left, got_right) - both;
    result.bytes += std::max(got_left, got_right);
    if (got_left < left.size() && got_right < right.size()) return result;
  }
}

Canvas compose(Canvas canvas, Scene& scene, std::size_t index) {
  const int width = canvas.width();
  const int height = canvas.height();
  canvas.fill(0, 0, width, height, theme::kBack);
  if (width < 80 || height < 24) {
    canvas.text(1, 1, "Please make the window at least 80 x 24.", theme::kText, true);
    canvas.text(1, 2, "It is " + std::to_string(width) + " x " + std::to_string(height) + " now.", theme::kDim);
    return canvas;
  }
  scene.draw(canvas);
  if (const std::string title = scene.title(); !title.empty()) {
    canvas.text(kMargin, 1, title, theme::kText, true);
    const std::string position = std::to_string(index + 1) + " / " + std::to_string(scenes().size());
    canvas.text(width - kMargin - text_width(position), 1, position, theme::kDim);
  }

  const int y = height - 1;
  canvas.fill(0, y, width, 1, theme::kPanel);
  int x = kMargin;
  for (const KeyHint& hint : scene.hints()) {
    x = canvas.text(x, y, hint.key, theme::kWorkers[1], true);
    x = canvas.text(x + 1, y, hint.label, theme::kText) + 3;
  }
  const std::string keys = width >= 92 ? "space next   ← back   1-9 jump   q quit" : "space next   ← back   q quit";
  canvas.text(width - kMargin - text_width(keys), y, keys, theme::kDim);
  return canvas;
}

}  // namespace tileforge::present
