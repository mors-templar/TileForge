#include "present/live_run.hpp"

#include <signal.h>

#include <algorithm>
#include <fstream>
#include <string>
#include <utility>

namespace tileforge::present {

namespace {

constexpr int kThumbnail = 8;  // pixels per side kept for each finished tile

}  // namespace

LiveRun::LiveRun(const RunConfig& config, std::vector<Tile> tiles, RenderFn render)
    : config_(config), tiles_(std::move(tiles)), views_(tiles_.size()), workers_(config.workers),
      thumbnails_(tiles_.size()) {
  EngineDeps deps;
  deps.scheduler = make_scheduler(config_.policy);
  deps.store = make_tile_store(config_);
  deps.render = std::move(render);
  deps.on_event = [this](const Event& event) { on_event(event); };
  engine_ = make_engine(config_, tiles_, std::move(deps));
}

bool LiveRun::step(int timeout_ms) {
  if (ended_) return false;
  if (!engine_->step(timeout_ms)) {
    ended_ = true;
    ended_at_ = Clock::now();
    finished_ = saved() == tiles_.size();
  }
  return !ended_;
}

void LiveRun::request_stop() {
  stopping_ = true;
  engine_->request_stop();
}

std::optional<std::uint32_t> LiveRun::kill_busy_worker() {
  if (ended_) return std::nullopt;
  for (auto event = events_.rbegin(); event != events_.rend(); ++event) {
    if (event->type != EventType::TileDispatched) continue;
    const WorkerView& worker = workers_[*event->worker];
    if (!worker.tile || worker.pid != event->pid) continue;
    // The engine reaps workers only inside step(), so this pid cannot have been
    // handed to another process.
    if (::kill(*worker.pid, SIGKILL) != 0) return std::nullopt;
    return event->worker;
  }
  return std::nullopt;
}

double LiveRun::seconds() const {
  return std::chrono::duration<double>(ended_at_.value_or(Clock::now()) - started_).count();
}

std::size_t LiveRun::count(TileState state) const {
  return static_cast<std::size_t>(
      std::count_if(views_.begin(), views_.end(), [state](const TileView& view) { return view.state == state; }));
}

std::size_t LiveRun::saved() const { return count(TileState::Published) + count(TileState::Recovered); }

void LiveRun::on_event(const Event& event) {
  events_.push_back(event);
  TileView* tile = event.tile_id ? &views_.at(*event.tile_id) : nullptr;
  WorkerView* worker = event.worker ? &workers_.at(*event.worker) : nullptr;
  switch (event.type) {
    case EventType::TileRecovered:
      tile->state = TileState::Recovered;
      load_thumbnail(*event.tile_id);
      break;
    case EventType::WorkerSpawned:
      worker->pid = event.pid;
      ++worker->started;
      break;
    case EventType::WorkerExited:
      worker->pid.reset();
      break;
    case EventType::TileDispatched:
      *tile = TileView{TileState::Running, *event.worker, event.attempt};
      worker->tile = event.tile_id;
      worker->attempt = event.attempt;
      break;
    case EventType::TilePublished:
      tile->state = TileState::Published;
      load_thumbnail(*event.tile_id);
      if (worker != nullptr) {
        worker->tile.reset();
        ++worker->finished;
      }
      break;
    case EventType::TileRequeued:
    case EventType::TileFailed:
      tile->state = event.type == EventType::TileFailed ? TileState::Failed : TileState::Waiting;
      if (worker != nullptr) worker->tile.reset();
      break;
    case EventType::RunStarted:
    case EventType::TileQueued:
    case EventType::RunFinished:
    case EventType::RunStopped:
      break;
  }
}

// The store has just validated this file, so it only needs reading.
void LiveRun::load_thumbnail(std::uint32_t id) {
  std::ifstream file(config_.run_dir / "tiles" / (std::to_string(id) + ".tile"), std::ios::binary);
  const std::uint32_t size = config_.tile_size;
  Rgb rgb(static_cast<std::size_t>(size) * size * 3);
  file.seekg(sizeof(TileFileHeader));
  if (!file.read(reinterpret_cast<char*>(rgb.data()), static_cast<std::streamsize>(rgb.size()))) return;

  std::vector<Color>& thumbnail = thumbnails_[id];
  for (std::uint32_t row = 0; row < kThumbnail; ++row) {
    for (std::uint32_t column = 0; column < kThumbnail; ++column) {
      const std::uint32_t top = row * size / kThumbnail;
      const std::uint32_t left = column * size / kThumbnail;
      const std::uint32_t bottom = std::max(top + 1, (row + 1) * size / kThumbnail);
      const std::uint32_t right = std::max(left + 1, (column + 1) * size / kThumbnail);
      std::uint32_t sum[3] = {0, 0, 0};
      for (std::uint32_t y = top; y < bottom; ++y) {
        for (std::uint32_t x = left; x < right; ++x) {
          for (std::uint32_t channel = 0; channel < 3; ++channel) sum[channel] += rgb[(y * size + x) * 3 + channel];
        }
      }
      const std::uint32_t pixels = (bottom - top) * (right - left);
      thumbnail.push_back(Color{static_cast<std::uint8_t>(sum[0] / pixels), static_cast<std::uint8_t>(sum[1] / pixels),
                                static_cast<std::uint8_t>(sum[2] / pixels)});
    }
  }
}

int LiveRun::fit(int columns, int rows) const {
  return std::max(2, std::min(columns / static_cast<int>(config_.tiles_x), 2 * rows / static_cast<int>(config_.tiles_y)));
}

void LiveRun::draw_map(Canvas& canvas, int x, int y, int scale) const {
  for (const Tile& tile : tiles_) {
    const TileView& view = views_[tile.id];
    const std::vector<Color>& thumbnail = thumbnails_[tile.id];
    const int left = x + static_cast<int>(tile.x) * scale;
    const int top = 2 * y + static_cast<int>(tile.y) * scale;
    const Color owner = theme::kWorkers[view.worker % kMaxWorkers];
    Color flat = mix(theme::kPanel, theme::kDim, (tile.x + tile.y) % 2 == 0 ? 0.10 : 0.02);
    if (view.state == TileState::Running) flat = mix(theme::kBack, owner, 0.45);
    if (view.state == TileState::Failed) flat = theme::kWarn;

    for (int row = 0; row < scale; ++row) {
      for (int column = 0; column < scale; ++column) {
        const auto index = static_cast<std::size_t>(row * kThumbnail / scale * kThumbnail + column * kThumbnail / scale);
        canvas.pixel(left + column, top + row, thumbnail.empty() ? flat : thumbnail[index]);
      }
    }
    if (view.state == TileState::Running && scale >= 4) {
      const int cell_x = left + scale / 2 - 1;
      const int cell_y = (top + scale / 2 - 1) / 2;
      canvas.fill(cell_x, cell_y, 2, 1, flat);
      canvas.text(cell_x, cell_y, "W" + std::to_string(view.worker), theme::kText, true);
    }
  }
}

}  // namespace tileforge::present
