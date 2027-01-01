#include <filesystem>
#include <fstream>
#include <vector>

#include "check.hpp"
#include "temp_dir.hpp"
#include "tileforge/tile_store.hpp"

namespace {

namespace fs = std::filesystem;
using namespace tileforge;

void check_recovery() {
  const TempDir dir;
  RunConfig config;
  config.run_dir = dir.path;
  config.tiles_x = 4;
  config.tiles_y = 1;
  config.tile_size = 2;
  const Rgb rgb(config.tile_size * config.tile_size * 3, 31);
  const std::vector<Tile> tiles{{0, 0, 0, 2, 1, 0, TilePriority::Normal},
                                {1, 1, 0, 2, 1, 1, TilePriority::High},
                                {2, 2, 0, 2, 1, 2, TilePriority::High},
                                {3, 3, 0, 2, 1, 3, TilePriority::Normal}};
  {
    const auto store = make_tile_store(config);
    for (const auto id : {2, 0, 1}) {
      store->write_temp(tiles[id], 1, rgb);
      CHECK(store->publish(tiles[id], 1) == PublishResult::Published);
    }
    store->write_temp(tiles[3], 3, rgb);
    fs::resize_file(dir.path / "tiles/1.tile", sizeof(TileFileHeader));
  }

  const auto stray_part = dir.path / "tmp/27.1.part";
  const auto stale_tile = dir.path / "tiles/27.tile";
  const auto tmp_note = dir.path / "tmp/notes.part";
  const auto tiles_note = dir.path / "tiles/notes.tile";
  for (const auto& path : {stray_part, stale_tile, tmp_note, tiles_note}) {
    std::ofstream(path) << "keep only files outside the tile naming scheme";
  }
  const auto unrelated_directory = dir.path / "tmp/6.1.part";
  fs::create_directory(unrelated_directory);
  std::ofstream(unrelated_directory / "note") << "keep this directory";

  const auto store = make_tile_store(config);
  const std::vector<std::uint32_t> expected{0, 2};
  CHECK(store->recover(tiles) == expected);
  CHECK(!fs::exists(dir.path / "tiles/1.tile"));
  CHECK(!fs::exists(dir.path / "tmp/3.3.part"));
  CHECK(!fs::exists(stray_part));
  CHECK(!fs::exists(stale_tile));
  CHECK(fs::exists(tmp_note));
  CHECK(fs::exists(tiles_note));
  CHECK(fs::exists(unrelated_directory / "note"));

  ++config.seed;
  const auto changed_store = make_tile_store(config);
  CHECK(changed_store->recover(tiles).empty());
  CHECK(!fs::exists(dir.path / "tiles/0.tile"));
  CHECK(!fs::exists(dir.path / "tiles/2.tile"));
  CHECK(fs::exists(tmp_note));
  CHECK(fs::exists(tiles_note));
}

}  // namespace

int main() {
  check_recovery();
}
