#include "present/screen.hpp"

#include <poll.h>
#include <signal.h>
#include <sys/ioctl.h>
#include <unistd.h>

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <cstdlib>
#include <stdexcept>
#include <utility>

namespace tileforge::present {

namespace {

volatile sig_atomic_t quit_signal = 0;
void on_quit_signal(int) { quit_signal = 1; }

// Length in bytes of the UTF-8 character starting with this byte.
std::size_t character_bytes(unsigned char lead) {
  if (lead >= 0xf0) return 4;
  if (lead >= 0xe0) return 3;
  if (lead >= 0xc0) return 2;
  return 1;
}

constexpr std::string_view kHalfBlock = "▀";

double brightness(Color c) { return (0.30 * c.r + 0.59 * c.g + 0.11 * c.b) / 255.0; }

// The closest entry of the 256-colour palette, from its colour cube or grey ramp.
int palette_index(Color c) {
  const auto level = [](std::uint8_t value) { return value < 48 ? 0 : value < 115 ? 1 : (value - 35) / 40; };
  const auto cube_value = [](int step) { return step == 0 ? 0 : 55 + 40 * step; };
  const auto distance = [c](int r, int g, int b) {
    return (c.r - r) * (c.r - r) + (c.g - g) * (c.g - g) + (c.b - b) * (c.b - b);
  };
  const int r = level(c.r);
  const int g = level(c.g);
  const int b = level(c.b);
  const int grey = std::clamp(((c.r + c.g + c.b) / 3 - 3) / 10, 0, 23);
  const int grey_value = 8 + 10 * grey;
  return distance(grey_value, grey_value, grey_value) < distance(cube_value(r), cube_value(g), cube_value(b))
             ? 232 + grey
             : 16 + 36 * r + 6 * g + b;
}

std::string color_code(bool foreground, Color c, ColorMode mode) {
  const std::string kind = foreground ? "38;" : "48;";
  if (mode == ColorMode::True) {
    return kind + "2;" + std::to_string(c.r) + ";" + std::to_string(c.g) + ";" + std::to_string(c.b);
  }
  return kind + "5;" + std::to_string(palette_index(c));
}

void write_out(std::string_view bytes) {
  while (!bytes.empty()) {
    const ssize_t written = ::write(STDOUT_FILENO, bytes.data(), bytes.size());
    if (written < 0) {
      if (errno == EINTR) continue;
      return;  // the terminal is gone; read_key() reports that as Quit
    }
    bytes.remove_prefix(static_cast<std::size_t>(written));
  }
}

}  // namespace

Color mix(Color a, Color b, double amount) {
  const double t = std::clamp(amount, 0.0, 1.0);
  const auto channel = [t](std::uint8_t from, std::uint8_t to) {
    return static_cast<std::uint8_t>(from + (to - from) * t + 0.5);
  };
  return Color{channel(a.r, b.r), channel(a.g, b.g), channel(a.b, b.b)};
}

int text_width(std::string_view text) {
  return static_cast<int>(std::count_if(text.begin(), text.end(), [](char c) {
    return (static_cast<unsigned char>(c) & 0xc0) != 0x80;
  }));
}

Canvas::Canvas(int width, int height)
    : width_(std::max(width, 1)), height_(std::max(height, 1)),
      cells_(static_cast<std::size_t>(width_) * static_cast<std::size_t>(height_)) {}

Cell* Canvas::cell(int x, int y) {
  if (x < 0 || y < 0 || x >= width_ || y >= height_) return nullptr;
  return &cells_[static_cast<std::size_t>(y * width_ + x)];
}

int Canvas::text(int x, int y, std::string_view text, Color color, bool bold) {
  while (!text.empty()) {
    const std::size_t bytes = std::min(character_bytes(static_cast<unsigned char>(text[0])), text.size());
    if (Cell* target = cell(x, y)) {
      target->glyph = std::string(text.substr(0, bytes));
      target->fg = color;
      target->bold = bold;
    }
    text.remove_prefix(bytes);
    ++x;
  }
  return x;
}

void Canvas::centered(int y, std::string_view line, Color color, bool bold) {
  text((width_ - text_width(line)) / 2, y, line, color, bold);
}

void Canvas::fill(int x, int y, int width, int height, Color color) {
  for (int row = y; row < y + height; ++row) {
    for (int column = x; column < x + width; ++column) {
      if (Cell* target = cell(column, row)) {
        *target = Cell{};
        target->bg = color;
      }
    }
  }
}

void Canvas::pixel(int x, int y, Color color) {
  if (y < 0) return;
  Cell* target = cell(x, y / 2);
  if (target == nullptr) return;
  if (target->glyph != kHalfBlock) {
    target->glyph = std::string(kHalfBlock);
    target->fg = target->bg;
    target->bold = false;
  }
  (y % 2 == 0 ? target->fg : target->bg) = color;
}

ColorMode detect_color_mode() {
  const auto variable = [](const char* name) {
    const char* value = std::getenv(name);
    return std::string(value == nullptr ? "" : value);
  };
  if (!variable("NO_COLOR").empty() || variable("TERM") == "dumb") return ColorMode::None;
  const std::string depth = variable("COLORTERM");
  return depth == "truecolor" || depth == "24bit" ? ColorMode::True : ColorMode::Palette256;
}

std::string encode(const Canvas* before, const Canvas& after, ColorMode mode) {
  const bool whole = before == nullptr || before->width() != after.width() || before->height() != after.height();
  std::string out;
  if (whole) out += "\x1b[0m\x1b[2J";
  std::string style;
  for (int y = 0; y < after.height(); ++y) {
    bool adjacent = false;  // the cursor is already at this cell
    for (int x = 0; x < after.width(); ++x) {
      const Cell& cell = after.at(x, y);
      if (!whole && before->at(x, y) == cell) {
        adjacent = false;
        continue;
      }
      if (!adjacent) out += "\x1b[" + std::to_string(y + 1) + ";" + std::to_string(x + 1) + "H";
      adjacent = true;

      std::string wanted = cell.bold ? "\x1b[0;1" : "\x1b[0";
      if (mode != ColorMode::None) {
        wanted += ";" + color_code(true, cell.fg, mode) + ";" + color_code(false, cell.bg, mode);
      }
      wanted += "m";
      if (wanted != style) {
        out += wanted;
        style = wanted;
      }
      if (mode == ColorMode::None && cell.glyph == kHalfBlock) {
        constexpr std::string_view kRamp = " .:-=+*#%@";
        const double light = (brightness(cell.fg) + brightness(cell.bg)) / 2;
        out += kRamp[static_cast<std::size_t>(std::clamp(light * 10, 0.0, 9.0))];
      } else {
        out += cell.glyph;
      }
    }
  }
  if (!out.empty()) out += "\x1b[0m";
  return out;
}

KeyPress KeyParser::next() {
  while (!pending_.empty()) {
    const char first = pending_[0];
    if (first == '\x1b') {
      if (pending_.size() == 1) return {};  // perhaps an arrow key that is still arriving
      if (pending_[1] != '[' && pending_[1] != 'O') {
        pending_.erase(0, 1);
        continue;
      }
      std::size_t end = 2;
      while (end < pending_.size() && (pending_[end] < '@' || pending_[end] > '~')) ++end;
      if (end == pending_.size()) return {};
      const char last = pending_[end];
      const std::string parameters = pending_.substr(2, end - 2);
      pending_.erase(0, end + 1);
      // Right, Down and Page Down go on, which also covers presentation remotes.
      if (last == 'C' || last == 'B' || (last == '~' && parameters == "6")) return {Key::Next, 0};
      if (last == 'D' || last == 'A' || (last == '~' && parameters == "5")) return {Key::Back, 0};
      continue;
    }
    pending_.erase(0, 1);
    if (first == '\x03' || first == '\x04' || first == 'q' || first == 'Q') return {Key::Quit, 0};
    if (first == ' ' || first == '\r' || first == '\n') return {Key::Next, 0};
    if (first == '\x7f' || first == '\b') return {Key::Back, 0};
    if (std::isalnum(static_cast<unsigned char>(first)) != 0) {
      return {Key::Char, static_cast<char>(std::tolower(static_cast<unsigned char>(first)))};
    }
  }
  return {};
}

Terminal::Terminal() : mode_(detect_color_mode()) {
  if (isatty(STDIN_FILENO) == 0 || isatty(STDOUT_FILENO) == 0 || tcgetattr(STDIN_FILENO, &saved_) != 0) {
    throw std::runtime_error("the presentation needs a terminal (with Docker, use: docker run -it)");
  }
  quit_signal = 0;
  struct sigaction action {};
  action.sa_handler = on_quit_signal;
  sigemptyset(&action.sa_mask);
  for (const int number : {SIGINT, SIGTERM, SIGHUP}) sigaction(number, &action, nullptr);

  termios raw = saved_;
  cfmakeraw(&raw);
  raw.c_cc[VMIN] = 0;
  raw.c_cc[VTIME] = 0;
  tcsetattr(STDIN_FILENO, TCSANOW, &raw);
  write_out("\x1b[?1049h\x1b[?25l");  // alternate screen, no cursor
}

Terminal::~Terminal() {
  write_out("\x1b[0m\x1b[?25h\x1b[?1049l");
  tcsetattr(STDIN_FILENO, TCSANOW, &saved_);
  for (const int number : {SIGINT, SIGTERM, SIGHUP}) signal(number, SIG_DFL);
}

Canvas Terminal::blank() const {
  winsize size{};
  if (ioctl(STDOUT_FILENO, TIOCGWINSZ, &size) != 0 || size.ws_col == 0 || size.ws_row == 0) return Canvas(80, 24);
  return Canvas(size.ws_col, size.ws_row);
}

void Terminal::show(Canvas canvas) {
  write_out(encode(shown_ ? &*shown_ : nullptr, canvas, mode_));
  shown_ = std::move(canvas);
}

KeyPress Terminal::read_key(int timeout_ms) {
  if (quit_signal != 0) return {Key::Quit, 0};
  const KeyPress waiting = keys_.next();
  if (waiting.key != Key::None) return waiting;

  pollfd input{STDIN_FILENO, POLLIN, 0};
  if (poll(&input, 1, timeout_ms) > 0) {
    char buffer[64];
    const ssize_t got = ::read(STDIN_FILENO, buffer, sizeof buffer);
    if (got == 0 || (got < 0 && errno != EINTR && errno != EAGAIN)) return {Key::Quit, 0};
    if (got > 0) keys_.feed(std::string_view(buffer, static_cast<std::size_t>(got)));
  }
  if (quit_signal != 0) return {Key::Quit, 0};
  return keys_.next();
}

}  // namespace tileforge::present
