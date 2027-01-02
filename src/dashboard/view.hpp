#pragma once

#include <cstddef>
#include <string>

#include "dashboard/state.hpp"

namespace tileforge {

struct TerminalSize {
  std::size_t columns = 80;
  std::size_t rows = 24;
};

// Lines use '\n' between rows. ANSI colour does not count towards their width.
// NO_COLOR disables colour even when requested by the caller.
std::string render_frame(const DashboardState& state, TerminalSize size, bool color = true);

}  // namespace tileforge
