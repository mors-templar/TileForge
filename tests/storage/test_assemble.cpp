#include <filesystem>
#include <fstream>
#include <iterator>
#include <stdexcept>
#include <string>
#include <vector>

#include <sys/stat.h>

#include "check.hpp"
#include "temp_dir.hpp"
#include "tileforge/tile_store.hpp"

namespace {

namespace fs = std::filesystem;
using namespace tileforge;

std::string read(const fs::path& path) {
  std::ifstream input(path, std::ios::binary);
  CHECK(input);
  return {std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
}

}  // namespace

int main() {
  const TempDir dir;
  RunConfig config;
  config.run_dir = dir.path;
  config.tiles_x = 2;
  config.tiles_y = 2;
  config.tile_size = 2;
  const auto store = make_tile_store(config);
  const std::vector<Tile> tiles{{3, 1, 1, 2, 1, 3, TilePriority::Normal},
                                {0, 0, 0, 2, 1, 0, TilePriority::Normal},
                                {2, 0, 1, 2, 1, 2, TilePriority::Normal},
                                {1, 1, 0, 2, 1, 1, TilePriority::Normal}};
  const auto ppm = dir.path / "map.ppm";
  for (const auto& tile : tiles) {
    if (tile.id == 3) continue;
    store->write_temp(tile, 1, Rgb(12, static_cast<std::uint8_t>(tile.id + 1)));
    CHECK(store->publish(tile, 1) == PublishResult::Published);
  }

  // A missing tile on the second row leaves no new image, or preserves the old one.
  CHECK_THROWS(store->assemble(tiles, ppm), std::runtime_error);
  CHECK(!fs::exists(ppm));
  std::ofstream(ppm, std::ios::binary) << "old image";
  CHECK_THROWS(store->assemble(tiles, ppm), std::runtime_error);
  CHECK(read(ppm) == "old image");
  for (const auto& entry : fs::directory_iterator(dir.path)) {
    CHECK(entry.path() == ppm || fs::is_directory(entry.path()));
  }

  store->write_temp(tiles.front(), 1, Rgb(12, 4));
  CHECK(store->publish(tiles.front(), 1) == PublishResult::Published);
  ::umask(022);
  store->assemble(tiles, ppm);
  CHECK(fs::status(ppm).permissions() == fs::perms{0644});  // others can open the image
  const auto top_row = std::string(6, '\x01') + std::string(6, '\x02');
  const auto bottom_row = std::string(6, '\x03') + std::string(6, '\x04');
  CHECK(read(ppm) == "P6\n4 4\n255\n" + top_row + top_row + bottom_row + bottom_row);
}
