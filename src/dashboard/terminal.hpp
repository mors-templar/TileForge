#pragma once

#include <functional>
#include <memory>

#include "dashboard/state.hpp"
#include "tileforge/engine.hpp"

namespace tileforge {

// The caller builds dependencies (including the scheduler) after policy selection.
using DashboardEngineFactory = std::function<std::unique_ptr<Engine>(const RunConfig&, EventSink)>;

std::optional<std::int32_t> busy_worker_pid(const DashboardState& state);

// Ready means the user cancelled before starting. Otherwise the final event
// distinguishes a stopped run from one that finished, possibly with failed tiles.
DashboardState run_dashboard(RunConfig config, const std::vector<Tile>& tiles,
                             const DashboardEngineFactory& create_engine,
                             int input_fd = 0, int output_fd = 1);

}  // namespace tileforge
