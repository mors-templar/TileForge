#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>

#include "check.hpp"
#include "temp_dir.hpp"
#include "tileforge/tile_store.hpp"

namespace {

namespace fs = std::filesystem;
using namespace tileforge;

struct Fixture {
  static RunConfig config_in(const fs::path& dir) {
    RunConfig config;
    config.run_dir = dir;
    config.tile_size = 4;
    return config;
  }

  TempDir dir;
  RunConfig config = config_in(dir.path);
  std::unique_ptr<TileStore> store = make_tile_store(config);
  Tile tile{0, 0, 0, 4, 1, 0, TilePriority::High};
  Rgb rgb = Rgb(tile.size * tile.size * 3, 0x7d);
  fs::path part = dir.path / "tmp/0.1.part";
  fs::path published = dir.path / "tiles/0.tile";
};

Rgb file_bytes(const fs::path& path) {
  std::ifstream in(path, std::ios::binary);
  CHECK(in);
  return Rgb(std::istreambuf_iterator<char>(in), {});
}

void change_byte(const fs::path& path, std::streamoff offset) {
  std::fstream stream(path, std::ios::in | std::ios::out | std::ios::binary);
  CHECK(stream.seekg(offset));
  char byte = 0;
  CHECK(stream.get(byte));
  CHECK(stream.seekp(offset));
  CHECK(stream.put(static_cast<char>(byte ^ 1)));
}

template <typename Damage>
void rejects_part(Damage damage) {
  Fixture f;
  f.store->write_temp(f.tile, 1, f.rgb);
  damage(f.part);
  CHECK(f.store->publish(f.tile, 1) == PublishResult::Invalid);
  CHECK(!fs::exists(f.part));
  CHECK(!fs::exists(f.published));
}

void check_publish_and_replace() {
  Fixture f;
  f.store->write_temp(f.tile, 1, f.rgb);
  const auto expected = file_bytes(f.part);
  CHECK(f.store->publish(f.tile, 1) == PublishResult::Published);
  CHECK(!fs::exists(f.part));
  CHECK(file_bytes(f.published) == expected);
  CHECK(f.store->publish(f.tile, 1) == PublishResult::Duplicate);

  const auto second_part = f.dir.path / "tmp/0.2.part";
  const Rgb replacement(f.rgb.size(), 0xbe);
  f.store->write_temp(f.tile, 2, replacement);
  const auto replacement_file = file_bytes(second_part);
  CHECK(f.store->publish(f.tile, 2) == PublishResult::Duplicate);
  CHECK(!fs::exists(second_part));
  CHECK(file_bytes(f.published) == expected);

  change_byte(f.published, sizeof(TileFileHeader));
  f.store->write_temp(f.tile, 2, replacement);
  CHECK(f.store->publish(f.tile, 2) == PublishResult::Published);
  CHECK(!fs::exists(second_part));
  CHECK(file_bytes(f.published) == replacement_file);
}

}  // namespace

int main() {
  check_publish_and_replace();
  rejects_part([](const fs::path& path) { fs::resize_file(path, sizeof(TileFileHeader) - 1); });
  rejects_part([](const fs::path& path) { fs::resize_file(path, sizeof(TileFileHeader) + 1); });
  rejects_part([](const fs::path& path) { change_byte(path, sizeof(TileFileHeader)); });
  rejects_part([](const fs::path& path) { fs::resize_file(path, fs::file_size(path) + 1); });
  rejects_part([](const fs::path& path) { change_byte(path, offsetof(TileFileHeader, magic)); });
  rejects_part([](const fs::path& path) { change_byte(path, offsetof(TileFileHeader, size)); });
  rejects_part([](const fs::path& path) { change_byte(path, offsetof(TileFileHeader, payload_bytes)); });
  rejects_part([](const fs::path& path) { change_byte(path, offsetof(TileFileHeader, run_key)); });
  rejects_part([](const fs::path& path) { change_byte(path, offsetof(TileFileHeader, tile_id)); });
  rejects_part([](const fs::path& path) { CHECK(fs::remove(path)); });
}
