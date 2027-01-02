#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <optional>
#include <vector>

#include "tileforge/events.hpp"
#include "tileforge/types.hpp"

namespace tileforge {

enum class TileState { Queued, Running, Published, Recovered, Failed };
enum class RunPhase { Ready, Running, Finished, Stopped };

struct WorkerState {
  std::optional<std::int32_t> pid;
  std::optional<std::uint32_t> tile_id;
  std::uint32_t attempt = 0;
};

// A snapshot of one run. Only the engine's events advance it, including its clock.
class DashboardState {
 public:
  DashboardState(const RunConfig& config, const std::vector<Tile>& tiles);
  void on_event(const Event& event);

  const RunConfig& config() const { return config_; }
  RunPhase phase() const { return phase_; }
  std::uint64_t elapsed_us() const { return elapsed_us_; }
  std::uint32_t retries() const { return retries_; }
  const std::vector<TileState>& tiles() const { return tiles_; }  // indexed by tile id
  const std::vector<WorkerState>& workers() const { return workers_; }  // indexed by slot
  const std::deque<Event>& recent() const { return recent_; }
  const std::optional<Event>& last_exit() const { return last_exit_; }
  std::size_t count(TileState state) const;

 private:
  RunConfig config_;
  RunPhase phase_ = RunPhase::Ready;
  std::uint64_t started_us_ = 0;
  std::uint64_t elapsed_us_ = 0;
  std::uint32_t retries_ = 0;
  std::vector<TileState> tiles_;
  std::array<std::size_t, 5> counts_{};  // indexed by TileState
  std::vector<WorkerState> workers_;
  std::deque<Event> recent_;
  std::optional<Event> last_exit_;
};

}  // namespace tileforge
