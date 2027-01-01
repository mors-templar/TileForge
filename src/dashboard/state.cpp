#include "dashboard/state.hpp"

#include <algorithm>
#include <stdexcept>

namespace tileforge {

DashboardState::DashboardState(const RunConfig& config, const std::vector<Tile>& tiles)
    : config_(config) {
  validate(config);
  if (tiles.size() != config.tiles_x * config.tiles_y) {
    throw std::invalid_argument("tile list does not cover the dashboard grid");
  }
  std::vector<bool> seen(tiles.size());
  for (const Tile& tile : tiles) {
    if (tile.id >= tiles.size() || seen[tile.id]) {
      throw std::invalid_argument("invalid or duplicate dashboard tile id");
    }
    seen[tile.id] = true;
  }
  tiles_.assign(tiles.size(), TileState::Queued);
  counts_[static_cast<std::size_t>(TileState::Queued)] = tiles.size();
  workers_.resize(config.workers);
}

std::size_t DashboardState::count(TileState state) const {
  return counts_.at(static_cast<std::size_t>(state));
}

void DashboardState::on_event(const Event& event) {
  const auto slot = [&]() -> WorkerState& { return workers_.at(event.worker.value()); };
  // Update the totals with the cell so a redraw only needs the visible rows.
  const auto set_tile = [&](TileState next) {
    TileState& current = tiles_.at(event.tile_id.value());
    --counts_[static_cast<std::size_t>(current)];
    ++counts_[static_cast<std::size_t>(next)];
    current = next;
  };

  switch (event.type) {
    case EventType::RunStarted:
      phase_ = RunPhase::Running;
      started_us_ = event.t_us;
      break;
    case EventType::TileRecovered:
      set_tile(TileState::Recovered);
      break;
    case EventType::TileQueued:
      set_tile(TileState::Queued);
      break;
    case EventType::WorkerSpawned:
      slot() = WorkerState{event.pid, std::nullopt, 0};
      break;
    case EventType::TileDispatched: {
      WorkerState& worker = slot();
      set_tile(TileState::Running);
      worker.tile_id = event.tile_id;
      worker.attempt = event.attempt;
      break;
    }
    case EventType::WorkerExited:
      // The supervisor reports the fate of any unfinished tile separately.
      slot() = {};
      last_exit_ = event;
      break;
    case EventType::TilePublished:
    case EventType::TileFailed:
    case EventType::TileRequeued: {
      if (event.type == EventType::TileRequeued) {
        set_tile(TileState::Queued);
        ++retries_;
      } else {
        set_tile(event.type == EventType::TilePublished ? TileState::Published : TileState::Failed);
      }
      // A failed attempt need not kill its worker. The tile identifies the
      // assignment even when the event has no slot, or the worker already left.
      for (WorkerState& worker : workers_) {
        if (worker.tile_id == event.tile_id) {
          worker.tile_id.reset();
          worker.attempt = 0;
        }
      }
      break;
    }
    case EventType::RunFinished:
    case EventType::RunStopped:
      phase_ = event.type == EventType::RunFinished ? RunPhase::Finished : RunPhase::Stopped;
      std::fill(workers_.begin(), workers_.end(), WorkerState{});
      break;
  }

  elapsed_us_ = event.t_us - started_us_;
  constexpr std::size_t kHistory = 8;
  recent_.push_back(event);
  if (recent_.size() > kHistory) recent_.pop_front();
}

}  // namespace tileforge
