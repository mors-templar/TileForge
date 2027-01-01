#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <vector>

#include "check.hpp"
#include "temp_dir.hpp"
#include "tileforge/terrain.hpp"
#include "tileforge/tile_store.hpp"

namespace {

using namespace tileforge;
namespace fs = std::filesystem;

void render_and_publish(TileStore& store, const RunConfig& config, const Tile& tile) {
  store.write_temp(tile, 1, render_tile(config, tile));
  CHECK(store.publish(tile, 1) == PublishResult::Published);
}

Rgb read_image(const fs::path& path) {
  std::ifstream input(path, std::ios::binary);
  CHECK(input);
  return {std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
}

}  // namespace

int main() {
  const TempDir dir;
  RunConfig config;
  config.seed = 42;
  config.tiles_x = 3;
  config.tiles_y = 2;
  config.tile_size = 32;
  config.run_dir = dir.path / "resumed";
  const auto tiles = plan_tiles(config);

  {
    const auto partial = make_tile_store(config);
    for (const auto id : {0, 2, 4}) render_and_publish(*partial, config, tiles.at(id));
    fs::resize_file(config.run_dir / "tiles/2.tile", sizeof(TileFileHeader) + 1);
    std::ofstream(config.run_dir / "tmp/3.1.part", std::ios::binary) << "partial worker output";
  }

  const auto resumed = make_tile_store(config);
  const auto recovered = resumed->recover(tiles);
  const std::vector<std::uint32_t> saved{0, 4};
  CHECK(recovered == saved);
  CHECK(!fs::exists(config.run_dir / "tiles/2.tile"));
  CHECK(!fs::exists(config.run_dir / "tmp/3.1.part"));
  for (const auto& tile : tiles) {
    if (std::find(recovered.begin(), recovered.end(), tile.id) == recovered.end()) {
      render_and_publish(*resumed, config, tile);
    }
  }
  const auto resumed_ppm = dir.path / "resumed.ppm";
  resumed->assemble(tiles, resumed_ppm);

  config.run_dir = dir.path / "clean";
  const auto clean = make_tile_store(config);
  for (const auto& tile : tiles) render_and_publish(*clean, config, tile);
  const auto clean_ppm = dir.path / "clean.ppm";
  clean->assemble(tiles, clean_ppm);
  CHECK(read_image(resumed_ppm) == read_image(clean_ppm));
}
