// Canvas clipping and pixels, what encode() sends to the terminal, and how raw
// input becomes keys.

#include <string>

#include "check.hpp"
#include "present/screen.hpp"

using namespace tileforge::present;

namespace {

bool contains(const std::string& text, const std::string& part) { return text.find(part) != std::string::npos; }

void test_canvas() {
  CHECK(text_width("avg → 4.7") == 9);
  Canvas canvas(10, 3);
  CHECK(canvas.text(8, 1, "abc") == 11);  // clipped, without writing past the edge
  CHECK(canvas.at(8, 1).glyph == "a" && canvas.at(9, 1).glyph == "b");
  canvas.text(-1, 0, "→x");
  CHECK(canvas.at(0, 0).glyph == "x");
  canvas.text(0, 7, "off screen");
  canvas.fill(-5, -5, 100, 100, theme::kPanel);
  CHECK(canvas.at(9, 2).bg == theme::kPanel && canvas.at(9, 2).glyph == " ");

  const Color red{200, 0, 0};
  const Color blue{0, 0, 200};
  canvas.pixel(2, 2, red);
  canvas.pixel(2, 3, blue);
  canvas.pixel(3, 3, blue);
  canvas.pixel(2, -1, red);
  canvas.pixel(50, 50, red);
  CHECK(canvas.at(2, 1).fg == red && canvas.at(2, 1).bg == blue);
  CHECK(canvas.at(3, 1).fg == theme::kPanel && canvas.at(3, 1).bg == blue);
}

void test_encode() {
  Canvas first(20, 4);
  first.text(0, 0, "hello");
  const std::string whole = encode(nullptr, first, ColorMode::True);
  CHECK(contains(whole, "\x1b[2J") && contains(whole, "hello") && contains(whole, "38;2;"));

  Canvas second = first;
  CHECK(encode(&first, second, ColorMode::True).empty());
  second.text(4, 0, "p");
  const std::string change = encode(&first, second, ColorMode::True);
  CHECK(contains(change, "\x1b[1;5H") && !contains(change, "hell") && !contains(change, "\x1b[2J"));
  CHECK(contains(encode(&first, Canvas(21, 4), ColorMode::True), "\x1b[2J"));  // resized

  CHECK(contains(encode(nullptr, first, ColorMode::Palette256), "38;5;"));
  Canvas map(2, 1);
  for (int y = 0; y < 2; ++y) map.pixel(0, y, Color{255, 255, 255});
  for (int y = 0; y < 2; ++y) map.pixel(1, y, Color{0, 0, 0});
  const std::string plain = encode(nullptr, map, ColorMode::None);
  CHECK(!contains(plain, "38;") && !contains(plain, "▀"));
  CHECK(contains(plain, "@ "));  // bright and dark still differ
}

void test_keys() {
  KeyParser keys;
  keys.feed(" \r\x1b[C\x1b[D\x1bOC\x1b[6~\x1b[5~K7q");
  const Key expected[] = {Key::Next, Key::Next, Key::Next, Key::Back, Key::Next, Key::Next, Key::Back};
  for (const Key key : expected) CHECK(keys.next().key == key);
  CHECK(keys.next().character == 'k');
  CHECK(keys.next().character == '7');
  CHECK(keys.next().key == Key::Quit);
  CHECK(keys.next().key == Key::None);

  keys.feed("\x1b");  // an arrow key that arrives in pieces
  CHECK(keys.next().key == Key::None);
  keys.feed("[");
  CHECK(keys.next().key == Key::None);
  keys.feed("D");
  CHECK(keys.next().key == Key::Back);

  keys.feed("\x1b[1;5P%\x03");  // unknown sequences and symbols are skipped
  CHECK(keys.next().key == Key::Quit);
}

}  // namespace

int main() {
  test_canvas();
  test_encode();
  test_keys();
}
