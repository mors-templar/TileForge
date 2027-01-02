#include "dashboard/terminal.hpp"

#include <poll.h>
#include <signal.h>
#include <sys/ioctl.h>
#include <termios.h>
#include <unistd.h>

#include <cerrno>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>

#include "dashboard/view.hpp"

namespace tileforge {
namespace {

volatile sig_atomic_t interrupted = 0;

void interrupt(int) { interrupted = 1; }

[[noreturn]] void fail(const char* operation) {
  throw std::system_error(errno, std::generic_category(), operation);
}

class StopSignal {
 public:
  explicit StopSignal(int number) : number_(number) {
    struct sigaction action {};
    action.sa_handler = interrupt;
    sigemptyset(&action.sa_mask);
    if (sigaction(number_, &action, &saved_) < 0) fail("sigaction");
  }

  ~StopSignal() { sigaction(number_, &saved_, nullptr); }

 private:
  int number_;
  struct sigaction saved_ {};
};

bool write_all(int fd, std::string_view text) {
  while (!text.empty()) {
    const ssize_t n = write(fd, text.data(), text.size());
    if (n < 0 && errno == EINTR) continue;
    if (n <= 0) return false;
    text.remove_prefix(static_cast<std::size_t>(n));
  }
  return true;
}

class Terminal {
 public:
  Terminal(int input, int output) : input_(input), output_(output) {
    if (!isatty(output_) || tcgetattr(input_, &saved_) < 0) fail("dashboard requires a terminal");
    termios mode = saved_;
    mode.c_lflag &= ~(ICANON | ECHO);
    mode.c_lflag |= ISIG;  // Ctrl-C still generates SIGINT.
    mode.c_cc[VMIN] = 0;
    mode.c_cc[VTIME] = 0;
    if (tcsetattr(input_, TCSANOW, &mode) < 0) fail("tcsetattr");
  }

  ~Terminal() {
    while (tcsetattr(input_, TCSANOW, &saved_) < 0 && errno == EINTR) {}
    write_all(output_, "\033[0m\033[?25h\033[?1049l");
  }

  void enter() const {
    if (!write_all(output_, "\033[?1049h\033[?25l")) fail("enter dashboard");
  }

  void draw(const DashboardState& state) {
    winsize size{};
    TerminalSize screen;
    if (ioctl(output_, TIOCGWINSZ, &size) == 0 && size.ws_col && size.ws_row) {
      screen = {size.ws_col, size.ws_row};
    }
    const std::string frame = render_frame(state, screen);
    const bool resized = screen.columns != screen_.columns || screen.rows != screen_.rows;
    if (!resized && frame == shown_) return;

    // Replace one row at a time. Blanking the whole screen for every frame
    // flickers when the terminal paints before the rest of the frame arrives.
    std::string out = resized ? "\033[2J\033[H" : "\033[H";
    std::size_t rows = 1;
    out += "\033[2K";
    for (const char ch : frame) {
      out += ch;
      if (ch == '\n') {
        out += "\033[2K";
        ++rows;
      }
    }
    if (rows < screen.rows) out += "\n\033[J";  // Rows left over from a taller frame.
    if (!write_all(output_, out)) fail("draw dashboard");
    shown_ = frame;
    screen_ = screen;
  }

  char key(int timeout_ms) const {
    pollfd fd{input_, POLLIN, 0};
    const int ready = poll(&fd, 1, timeout_ms);
    if (ready < 0 && errno != EINTR) fail("poll keyboard");
    if (ready <= 0) return 0;
    if (fd.revents & (POLLHUP | POLLERR | POLLNVAL)) return 'q';
    char ch = 0;
    if (read(input_, &ch, 1) < 0 && errno != EINTR && errno != EAGAIN) fail("read keyboard");
    return ch;
  }

 private:
  int input_;
  int output_;
  termios saved_{};
  std::string shown_;
  TerminalSize screen_{0, 0};
};

}  // namespace

std::optional<std::int32_t> busy_worker_pid(const DashboardState& state) {
  if (state.phase() != RunPhase::Running) return std::nullopt;
  for (const WorkerState& worker : state.workers()) {
    if (worker.pid && *worker.pid > 1 && *worker.pid != getpid() && worker.tile_id &&
        worker.attempt && state.tiles().at(*worker.tile_id) == TileState::Running) {
      return worker.pid;
    }
  }
  return std::nullopt;
}

DashboardState run_dashboard(RunConfig config, const std::vector<Tile>& tiles,
                             const DashboardEngineFactory& create_engine,
                             int input_fd, int output_fd) {
  interrupted = 0;
  StopSignal on_interrupt(SIGINT), on_terminate(SIGTERM), on_hangup(SIGHUP), on_quit(SIGQUIT);
  Terminal terminal(input_fd, output_fd);
  terminal.enter();

  DashboardState state(config, tiles);
  terminal.draw(state);
  while (!interrupted) {
    const char ch = terminal.key(100);
    if (ch == 'q') return state;
    if (ch == 's') break;
    if (ch == '1' || ch == '2' || ch == '3') {
      config.policy = ch == '1' ? Policy::Fcfs : ch == '2' ? Policy::Sjf : Policy::Priority;
      state = DashboardState(config, tiles);
      terminal.draw(state);
    }
  }
  if (interrupted) return state;

  auto engine = create_engine(config, [&](const Event& event) { state.on_event(event); });
  if (!engine) throw std::runtime_error("dashboard engine was not created");
  bool stopping = false;
  for (;;) {
    const bool active = engine->step(40);
    if (active && !stopping) {
      const char ch = terminal.key(0);
      if (interrupted || ch == 'q') {
        engine->request_stop();
        stopping = true;  // Keep stepping until the in-flight attempts have drained.
      } else if (ch == 'k') {
        const auto pid = busy_worker_pid(state);
        if (pid && kill(*pid, SIGKILL) < 0 && errno != ESRCH) fail("kill busy worker");
      }
    }
    terminal.draw(state);
    if (!active) return state;
  }
}

}  // namespace tileforge
