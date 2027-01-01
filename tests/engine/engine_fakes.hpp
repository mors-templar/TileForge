#pragma once

// Shared helpers for the engine tests: a unique temporary directory, a tile
// store that keeps real files (so it works across fork), a small render
// function, and polling with a deadline.

#include <poll.h>
#include <stdlib.h>
#include <unistd.h>

#include <cerrno>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <set>
#include <stdexcept>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

#include "tileforge/terrain.hpp"
#include "tileforge/tile_store.hpp"
#include "tileforge/types.hpp"

namespace tileforge::testing {

namespace fs = std::filesystem;

// A fresh directory under the system temp directory, removed on destruction.
class TempDir {
 public:
  TempDir() {
    std::string pattern = (fs::temp_directory_path() / "tileforge-engine-XXXXXX").string();
    if (mkdtemp(pattern.data()) == nullptr) throw std::system_error(errno, std::generic_category(), "mkdtemp");
    path_ = pattern;
  }
  ~TempDir() {
    std::error_code ignored;
    fs::remove_all(path_, ignored);
  }
  TempDir(const TempDir&) = delete;
  TempDir& operator=(const TempDir&) = delete;
  const fs::path& path() const { return path_; }

 private:
  fs::path path_;
};

// Stores tiles as plain files in run_dir, laid out like the real store:
// tmp/<id>.<attempt>.part from the worker, tiles/<id>.tile after publish().
// A tile is valid when it holds size * size * 3 bytes.
class FakeStore final : public TileStore {
 public:
  explicit FakeStore(fs::path run_dir) : run_dir_(std::move(run_dir)) {
    fs::create_directories(run_dir_ / "tmp");
    fs::create_directories(run_dir_ / "tiles");
  }

  // Attempts whose publish() should report Invalid, as (tile id, attempt).
  std::set<std::pair<std::uint32_t, std::uint32_t>> invalid_attempts;
  std::vector<std::pair<std::uint32_t, std::uint32_t>> published;  // (tile id, attempt)

  void write_temp(const Tile& tile, std::uint32_t attempt, const Rgb& rgb) override {
    std::ofstream out(temp_path(tile.id, attempt), std::ios::binary | std::ios::trunc);
    out.write(reinterpret_cast<const char*>(rgb.data()), static_cast<std::streamsize>(rgb.size()));
    out.close();
    if (!out) throw std::system_error(EIO, std::generic_category(), "fake write_temp");
  }

  PublishResult publish(const Tile& tile, std::uint32_t attempt) override {
    const fs::path temp = temp_path(tile.id, attempt);
    std::error_code ignored;
    if (invalid_attempts.count({tile.id, attempt}) != 0 || !valid(temp, tile.size)) {
      fs::remove(temp, ignored);
      return PublishResult::Invalid;
    }
    if (valid(tile_path(tile.id), tile.size)) {
      fs::remove(temp, ignored);
      return PublishResult::Duplicate;
    }
    fs::rename(temp, tile_path(tile.id));
    published.emplace_back(tile.id, attempt);
    return PublishResult::Published;
  }

  std::vector<std::uint32_t> recover(const std::vector<Tile>& tiles) override {
    ++recover_calls;
    std::vector<std::uint32_t> ids;
    for (const Tile& tile : tiles) {
      if (valid(tile_path(tile.id), tile.size)) ids.push_back(tile.id);
    }
    return ids;
  }

  void assemble(const std::vector<Tile>&, const fs::path&) override {
    throw std::runtime_error("FakeStore does not assemble");
  }

  // Puts a valid published tile in place, as if an earlier run had saved it.
  void save(const Tile& tile) {
    std::ofstream out(tile_path(tile.id), std::ios::binary);
    const std::string bytes(static_cast<std::size_t>(tile.size) * tile.size * 3, 'x');
    out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
  }

  fs::path temp_path(std::uint32_t id, std::uint32_t attempt) const {
    return run_dir_ / "tmp" / (std::to_string(id) + "." + std::to_string(attempt) + ".part");
  }
  fs::path tile_path(std::uint32_t id) const { return run_dir_ / "tiles" / (std::to_string(id) + ".tile"); }

  int recover_calls = 0;

 private:
  static bool valid(const fs::path& path, std::uint32_t size) {
    std::error_code error;
    const auto bytes = fs::file_size(path, error);
    return !error && bytes == static_cast<std::uintmax_t>(size) * size * 3;
  }

  fs::path run_dir_;
};

// Fills the tile with its id. Cheap, deterministic, and the right size.
inline Rgb fake_render(const RunConfig&, const Tile& tile) {
  return Rgb(static_cast<std::size_t>(tile.size) * tile.size * 3, static_cast<std::uint8_t>(tile.id));
}

// `count` tiles on one row, 4x4 pixels, queued in id order.
inline std::vector<Tile> make_tiles(std::uint32_t count) {
  std::vector<Tile> tiles;
  for (std::uint32_t id = 0; id < count; ++id) {
    tiles.push_back(Tile{id, id, 0, 4, 1 + id % 3, id, id % 4 == 0 ? TilePriority::High : TilePriority::Normal});
  }
  return tiles;
}

// Waits until fd is readable or reports end-of-file. Returns false at the deadline.
inline bool wait_readable(int fd, int timeout_ms) {
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
  while (true) {
    const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - std::chrono::steady_clock::now());
    if (left.count() < 0) return false;
    pollfd entry{fd, POLLIN, 0};
    const int ready = poll(&entry, 1, static_cast<int>(left.count()));
    if (ready > 0) return true;
    if (ready < 0 && errno != EINTR) throw std::system_error(errno, std::generic_category(), "poll");
  }
}

// Polls a condition until it holds or the deadline passes.
inline bool wait_until(const std::function<bool()>& condition, int timeout_ms) {
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
  while (!condition()) {
    if (std::chrono::steady_clock::now() > deadline) return false;
    usleep(2000);
  }
  return true;
}

// Number of open descriptors in this process, to catch leaks.
inline std::size_t open_fd_count() {
  std::size_t count = 0;
  for (auto it = fs::directory_iterator("/proc/self/fd"); it != fs::directory_iterator(); ++it) ++count;
  return count;
}

}  // namespace tileforge::testing
