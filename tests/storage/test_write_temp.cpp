#include <csignal>
#include <cstdint>
#include <fstream>
#include <system_error>

#include <sys/resource.h>

#include "check.hpp"
#include "temp_dir.hpp"
#include "tileforge/tile_store.hpp"

int main() {
  using namespace tileforge;
  const TempDir dir;
  RunConfig config;
  config.run_dir = dir.path;
  config.tile_size = 1;
  const auto store = make_tile_store(config);
  const Tile tile{3, 3, 0, 1, 1, 3, TilePriority::Normal};
  const Rgb rgb{'a', 'b', 'c'};
  store->write_temp(tile, 2, rgb);
  CHECK(std::filesystem::is_directory(config.run_dir / "tiles"));

  std::ifstream file(config.run_dir / "tmp/3.2.part", std::ios::binary);
  TileFileHeader header;
  CHECK(file.read(reinterpret_cast<char*>(&header), sizeof(header)));
  CHECK(header.magic == kTileFileMagic);
  CHECK(header.tile_id == tile.id);
  CHECK(header.size == tile.size);
  CHECK(header.run_key == run_key(config));
  CHECK(header.payload_bytes == rgb.size());
  CHECK(header.checksum == 0xe71fa2190541574bULL); // FNV-1a 64 of "abc"
  Rgb saved(header.payload_bytes);
  CHECK(file.read(reinterpret_cast<char*>(saved.data()), saved.size()));
  CHECK(saved == rgb);
  CHECK(file.peek() == std::char_traits<char>::eof());
  CHECK_THROWS(store->write_temp(tile, 3, Rgb{0}), std::system_error);
  CHECK(!std::filesystem::exists(config.run_dir / "tmp/3.3.part"));

  // A write that fails partway, here at a file size limit, leaves nothing behind.
  std::signal(SIGXFSZ, SIG_IGN);
  const rlimit limit{sizeof(TileFileHeader) + 1, RLIM_INFINITY};
  CHECK(::setrlimit(RLIMIT_FSIZE, &limit) == 0);
  CHECK_THROWS(store->write_temp(tile, 4, rgb), std::system_error);
  CHECK(!std::filesystem::exists(config.run_dir / "tmp/3.4.part"));
}
