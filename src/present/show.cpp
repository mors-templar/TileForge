#include "present/show.hpp"

#include <unistd.h>

#include <algorithm>
#include <chrono>
#include <exception>
#include <string>
#include <utility>

#include "present/scenes.hpp"

namespace tileforge::present {

namespace {

// Stands in for a scene that failed, so an error never ends the presentation.
class ErrorScene final : public Scene {
 public:
  explicit ErrorScene(std::string message) : message_(std::move(message)) {}
  std::string title() const override { return "This scene could not run"; }
  bool tick(int) override { return false; }
  void draw(Canvas& canvas) override {
    canvas.text(4, 5, message_, theme::kWarn);
    canvas.text(4, 7, "Press r to try again, or move on.", theme::kDim);
  }

 private:
  std::string message_;
};

}  // namespace

void run_show(const ShowOptions& options) {
  constexpr auto kFrame = std::chrono::milliseconds(33);
  ShowState state;
  state.options = options;
  Terminal terminal;
  std::size_t index = 0;
  std::unique_ptr<Scene> scene;

  const auto open = [&](std::size_t wanted) {
    scene.reset();  // ends the old scene's workers before new ones start
    index = wanted;
    try {
      scene = scenes()[index](state);
    } catch (const std::exception& error) {
      scene = std::make_unique<ErrorScene>(error.what());
    }
  };

  open(0);
  auto next_frame = Clock::now();
  while (true) {
    bool busy = false;
    try {
      busy = scene->tick(10);
    } catch (const std::exception& error) {
      scene = std::make_unique<ErrorScene>(error.what());
    }
    if (Clock::now() >= next_frame) {
      terminal.show(compose(terminal.blank(), *scene, index));
      next_frame = Clock::now() + kFrame;
    }

    const KeyPress press = terminal.read_key(busy ? 0 : 33);
    if (press.key == Key::Quit) break;
    if (press.key == Key::Next && index + 1 < scenes().size()) open(index + 1);
    if (press.key == Key::Back && index > 0) open(index - 1);
    if (press.key == Key::Char) {
      const int number = press.character - '1';
      if (press.character == 'r') {
        open(index);
      } else if (number >= 0 && number < static_cast<int>(scenes().size())) {
        open(static_cast<std::size_t>(number));
      } else {
        try {
          scene->key(press.character);
        } catch (const std::exception& error) {
          scene = std::make_unique<ErrorScene>(error.what());
        }
      }
    }
    if (press.key != Key::None) next_frame = Clock::now();
  }
}

}  // namespace tileforge::present
