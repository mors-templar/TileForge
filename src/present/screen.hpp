#pragma once

// A grid of coloured cells, and the terminal it is drawn on. Each frame is drawn
// into a fresh Canvas and only the cells that changed are written out, so the
// picture does not flicker.

#include <termios.h>

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace tileforge::present {

struct Color {
  std::uint8_t r = 0;
  std::uint8_t g = 0;
  std::uint8_t b = 0;
};

inline bool operator==(Color a, Color b) { return a.r == b.r && a.g == b.g && a.b == b.b; }
inline bool operator!=(Color a, Color b) { return !(a == b); }

// amount 0 gives a, 1 gives b.
Color mix(Color a, Color b, double amount);

namespace theme {
inline constexpr Color kBack{13, 17, 23};
inline constexpr Color kPanel{24, 30, 39};
inline constexpr Color kText{226, 231, 236};
inline constexpr Color kDim{132, 143, 156};
inline constexpr Color kAccent{94, 200, 184};
inline constexpr Color kGood{126, 204, 128};
inline constexpr Color kWarn{240, 112, 92};
inline constexpr Color kWorkers[] = {{94, 200, 184}, {229, 186, 92}, {170, 148, 240}, {96, 168, 240}};
}  // namespace theme

struct Cell {
  std::string glyph = " ";  // one character, one column wide
  Color fg = theme::kText;
  Color bg = theme::kBack;
  bool bold = false;
};

inline bool operator==(const Cell& a, const Cell& b) {
  return a.glyph == b.glyph && a.fg == b.fg && a.bg == b.bg && a.bold == b.bold;
}

// Columns a UTF-8 string takes up, given that only one-column characters are used.
int text_width(std::string_view text);

// Everything drawn outside the canvas is clipped.
class Canvas {
 public:
  Canvas(int width, int height);

  int width() const { return width_; }
  int height() const { return height_; }
  const Cell& at(int x, int y) const { return cells_[static_cast<std::size_t>(y * width_ + x)]; }

  // Keeps the background that is already there. Returns the column after the text.
  int text(int x, int y, std::string_view text, Color color = theme::kText, bool bold = false);
  void centered(int y, std::string_view text, Color color = theme::kText, bool bold = false);
  void fill(int x, int y, int width, int height, Color color);
  // Half a cell: y counts pixels, two per row, which makes pixels roughly square.
  void pixel(int x, int y, Color color);

 private:
  Cell* cell(int x, int y);

  int width_;
  int height_;
  std::vector<Cell> cells_;
};

enum class ColorMode { None, Palette256, True };

// Follows NO_COLOR, COLORTERM and TERM.
ColorMode detect_color_mode();

// The bytes that turn `before` into `after`. A null or differently sized `before`
// means the whole screen. Without colour, pixels become characters by brightness.
std::string encode(const Canvas* before, const Canvas& after, ColorMode mode);

enum class Key { None, Next, Back, Quit, Char };

struct KeyPress {
  Key key = Key::None;
  char character = 0;  // lower case, for Key::Char
};

// Turns raw terminal input into keys, including arrow keys split across reads.
class KeyParser {
 public:
  void feed(std::string_view bytes) { pending_.append(bytes); }
  KeyPress next();

 private:
  std::string pending_;
};

// Owns the terminal: full-screen mode and raw keys while it exists, and the
// original settings back when it is destroyed.
class Terminal {
 public:
  Terminal();  // throws std::runtime_error when stdin or stdout is not a terminal
  ~Terminal();
  Terminal(const Terminal&) = delete;
  Terminal& operator=(const Terminal&) = delete;

  Canvas blank() const;  // a canvas of the current window size
  void show(Canvas canvas);
  KeyPress read_key(int timeout_ms);  // Quit too after SIGINT, SIGTERM or SIGHUP, or end of input

 private:
  termios saved_{};
  ColorMode mode_;
  std::optional<Canvas> shown_;
  KeyParser keys_;
};

}  // namespace tileforge::present
