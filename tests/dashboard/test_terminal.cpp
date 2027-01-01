#include "check.hpp"
#include "dashboard/terminal.hpp"
#include "tileforge/engine.hpp"

#include <fcntl.h>
#include <signal.h>
#include <termios.h>
#include <unistd.h>

#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

using namespace tileforge;

namespace {

enum class Scenario { Cancel, Complete, Quit, Interrupt, Error };
struct EngineError {};

class FakeEngine final : public Engine {
 public:
  FakeEngine(Scenario scenario, EventSink sink) : scenario_(scenario), emit_(std::move(sink)) {}

  bool step(int) override {
    if (started_) {
      // The in-flight tile still has to finish after the stop request.
      CHECK(stopping_);
      emit_({EventType::TilePublished, 6, 0, 101, 0, 1});
      emit_({EventType::RunStopped, 7});
      return false;
    }
    started_ = true;
    emit_({EventType::RunStarted, 0});
    if (scenario_ == Scenario::Error) throw EngineError{};
    if (scenario_ == Scenario::Complete) {
      emit_({EventType::TileRecovered, 1, {}, {}, 0});
      emit_({EventType::TileRecovered, 2, {}, {}, 1});
      emit_({EventType::RunFinished, 3});
      return false;
    }
    emit_({EventType::TileQueued, 1, {}, {}, 0});
    emit_({EventType::TileQueued, 2, {}, {}, 1});
    emit_({EventType::WorkerSpawned, 3, 0, 101});
    emit_({EventType::TileDispatched, 4, 0, 101, 0, 1});
    if (scenario_ == Scenario::Interrupt) CHECK(raise(SIGINT) == 0);
    return true;
  }

  void request_stop() override {
    CHECK(started_ && !stopping_);
    stopping_ = true;
  }

 private:
  Scenario scenario_;
  EventSink emit_;
  bool started_ = false;
  bool stopping_ = false;
};

void previous_handler(int) {}

void exercise(Scenario scenario, std::string_view keys, Policy expected) {
  const int master = posix_openpt(O_RDWR | O_NOCTTY);
  CHECK(master >= 0);
  CHECK(grantpt(master) == 0 && unlockpt(master) == 0);
  const char* name = ptsname(master);
  CHECK(name != nullptr);
  const int terminal = open(name, O_RDWR | O_NOCTTY);
  CHECK(terminal >= 0);
  termios before{};
  CHECK(tcgetattr(terminal, &before) == 0);

  RunConfig config;
  config.policy = Policy::Priority;
  config.tiles_x = 2;
  config.tiles_y = config.workers = 1;
  const std::vector<Tile> tiles = {
      {0, 0, 0, config.tile_size, 1, 0, TilePriority::Normal},
      {1, 1, 0, config.tile_size, 1, 1, TilePriority::Normal},
  };
  bool created = false;
  const auto create = [&](const RunConfig& selected, EventSink sink) {
    CHECK(!created && selected.policy == expected);
    created = true;
    termios active{};
    CHECK(tcgetattr(terminal, &active) == 0);
    CHECK((active.c_lflag & (ICANON | ECHO)) == 0);
    CHECK((active.c_lflag & ISIG) != 0);
    return std::make_unique<FakeEngine>(scenario, std::move(sink));
  };

  // Queue the entire interaction on a fresh PTY, without a helper thread or a newline.
  CHECK(write(master, keys.data(), keys.size()) == static_cast<ssize_t>(keys.size()));
  if (scenario == Scenario::Error) {
    CHECK_THROWS(run_dashboard(config, tiles, create, terminal, terminal), EngineError);
  } else {
    const DashboardState state = run_dashboard(config, tiles, create, terminal, terminal);
    CHECK(state.config().policy == expected);
    if (scenario == Scenario::Cancel) {
      CHECK(state.phase() == RunPhase::Ready);
    } else if (scenario == Scenario::Complete) {
      CHECK(state.phase() == RunPhase::Finished && state.count(TileState::Recovered) == 2);
    } else {
      CHECK(state.phase() == RunPhase::Stopped);
      CHECK(state.tiles()[0] == TileState::Published && state.tiles()[1] == TileState::Queued);
    }
  }
  CHECK(created == (scenario != Scenario::Cancel));
  // The screen is blanked once; later frames replace rows in place.
  std::string output;
  char buffer[4096];
  CHECK(fcntl(master, F_SETFL, O_NONBLOCK) == 0);
  for (ssize_t n; (n = read(master, buffer, sizeof(buffer))) > 0;) {
    output.append(buffer, static_cast<std::size_t>(n));
  }
  const auto blank = output.find("\033[2J");
  CHECK(blank != std::string::npos && output.find("\033[2J", blank + 1) == std::string::npos);
  termios after{};
  CHECK(tcgetattr(terminal, &after) == 0);
  CHECK(after.c_lflag == before.c_lflag && after.c_iflag == before.c_iflag);
  CHECK(after.c_oflag == before.c_oflag && after.c_cflag == before.c_cflag);
  CHECK(std::memcmp(after.c_cc, before.c_cc, sizeof(before.c_cc)) == 0);
  struct sigaction restored {};
  CHECK(sigaction(SIGINT, nullptr, &restored) == 0 && restored.sa_handler == previous_handler);
  close(terminal);
  close(master);
}

}  // namespace

int main() {
  struct sigaction handler {}, original {};
  handler.sa_handler = previous_handler;
  sigemptyset(&handler.sa_mask);
  CHECK(sigaction(SIGINT, &handler, &original) == 0);
  exercise(Scenario::Cancel, "q", Policy::Priority);
  exercise(Scenario::Complete, "1s", Policy::Fcfs);
  exercise(Scenario::Quit, "2sq", Policy::Sjf);
  exercise(Scenario::Interrupt, "13s", Policy::Priority);
  exercise(Scenario::Error, "s", Policy::Priority);
  CHECK(sigaction(SIGINT, &original, nullptr) == 0);
}
