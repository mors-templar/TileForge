#pragma once

// The guided presentation: a list of scenes the presenter steps through. Every
// run on screen is the real engine with real worker processes.

#include <cstdint>
#include <filesystem>
#include <memory>

namespace tileforge::present {

struct ShowOptions {
  std::uint64_t seed = 42;
  // Extra time per tile in the scenes the audience has to follow, as a multiple
  // of the normal delay. The screen always says when a delay is on. 0 turns it off.
  double pace = 1.0;
  std::uint32_t tile_size = 256;  // pixels per side; the tests use small tiles
  std::filesystem::path results = "docs/results/summary.csv";
};

// Runs until the presenter quits. Throws std::runtime_error without a terminal.
void run_show(const ShowOptions& options);

}  // namespace tileforge::present
