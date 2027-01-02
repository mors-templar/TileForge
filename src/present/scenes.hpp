#pragma once

// The pieces shared by the scenes in show.cpp, kept apart so they can be tested
// without a terminal.

#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "present/live_run.hpp"
#include "present/screen.hpp"
#include "present/show.hpp"

namespace tileforge::present {

// Each run gets its own directory, and all of them go when the show ends.
class Workspace {
 public:
  Workspace();
  ~Workspace();
  Workspace(const Workspace&) = delete;
  Workspace& operator=(const Workspace&) = delete;
  std::filesystem::path fresh(const std::string& name);

 private:
  std::filesystem::path root_;
  int next_ = 0;
};

struct ShowState {
  ShowOptions options;
  Workspace workspace;
  // The run that was stopped and resumed, once it is complete.
  std::optional<RunConfig> resumed;
};

struct KeyHint {
  std::string key;
  std::string label;
};

class Scene {
 public:
  virtual ~Scene() = default;
  virtual std::string title() const = 0;
  // Moves the scene on, waiting for up to about timeout_ms. False when it is at rest.
  virtual bool tick(int timeout_ms) = 0;
  virtual void draw(Canvas& canvas) = 0;
  virtual void key(char) {}
  virtual std::vector<KeyHint> hints() const { return {}; }
};

using SceneFactory = std::function<std::unique_ptr<Scene>(ShowState&)>;
const std::vector<SceneFactory>& scenes();

// One line of summary.csv.
struct ResultRow {
  std::string policy;
  int workers = 0;
  int runs = 0;
  double render_ms = 0;
  double tiles_per_sec = 0;
  double wait_ms = 0;
  double high_wait_ms = 0;
  double speedup = 0;
};

// Empty when the file is missing or is not a benchmark summary.
std::vector<ResultRow> load_results(const std::filesystem::path& csv);

// What happened after the latest kill, read from the engine's events.
struct Recovery {
  std::uint32_t worker = 0;
  std::int32_t old_pid = 0;
  std::string reason;
  std::optional<std::uint32_t> tile;
  bool requeued = false;
  std::optional<std::int32_t> new_pid;
  std::optional<std::uint32_t> retried_by;
  std::uint32_t attempt = 0;
  bool published = false;
};
std::optional<Recovery> latest_recovery(const std::vector<Event>& events);

struct Comparison {
  std::uintmax_t bytes = 0;
  std::uintmax_t different = 0;
};
// Compares two files byte by byte. Throws std::runtime_error if one cannot be read.
Comparison compare_files(const std::filesystem::path& a, const std::filesystem::path& b);

// Draws the header, the scene and the footer.
Canvas compose(Canvas canvas, Scene& scene, std::size_t index);

}  // namespace tileforge::present
