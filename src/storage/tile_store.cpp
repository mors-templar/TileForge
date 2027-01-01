#include "tileforge/tile_store.hpp"

#include <algorithm>
#include <cerrno>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

namespace tileforge {
namespace {

namespace fs = std::filesystem;

[[noreturn]] void fail(const char* operation, const fs::path& path) {
  const int error = errno;
  throw std::system_error(error, std::generic_category(), operation + (" " + path.string()));
}

class File {
 public:
  explicit File(int fd) : fd_(fd) {}
  File(const File&) = delete;
  File& operator=(const File&) = delete;
  ~File() {
    if (fd_ >= 0) ::close(fd_);
  }

  int get() const { return fd_; }

  void sync(const fs::path& path) const {
    while (::fsync(fd_) == -1) {
      if (errno != EINTR) fail("fsync", path);
    }
  }

  void close(const fs::path& path) {
    const int fd = fd_;
    fd_ = -1;
    if (::close(fd) == -1) fail("close", path);
  }

 private:
  int fd_;
};

std::uint64_t checksum(const Rgb& rgb) {
  std::uint64_t hash = 14695981039346656037ULL;
  for (const auto byte : rgb) hash = (hash ^ byte) * 1099511628211ULL;
  return hash;
}

void write_all(int fd, const void* data, std::size_t bytes, const fs::path& path) {
  auto next = static_cast<const unsigned char*>(data);
  while (bytes != 0) {
    const auto count = ::write(fd, next, bytes);
    if (count < 0 && errno == EINTR) continue;
    if (count < 0) fail("write", path);
    if (count == 0) {
      throw std::system_error(EIO, std::generic_category(), "short write " + path.string());
    }
    next += count;
    bytes -= count;
  }
}

bool read_all(int fd, void* data, std::size_t bytes, const fs::path& path) {
  auto next = static_cast<unsigned char*>(data);
  while (bytes != 0) {
    const auto count = ::read(fd, next, bytes);
    if (count < 0 && errno == EINTR) continue;
    if (count < 0) fail("read", path);
    if (count == 0) return false;
    next += count;
    bytes -= count;
  }
  return true;
}

void discard(const fs::path& path) {
  if (::unlink(path.c_str()) == -1 && errno != ENOENT) fail("unlink", path);
}

void sync_dir(const fs::path& path) {
  const File dir(::open(path.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC));
  if (dir.get() == -1) fail("open directory", path);
  dir.sync(path);
}

std::optional<std::uint32_t> number(std::string_view name) {
  if (name.empty() || (name.size() > 1 && name.front() == '0')) return std::nullopt;
  std::uint32_t value = 0;
  const auto end = name.data() + name.size();
  const auto result = std::from_chars(name.data(), end, value);
  if (result.ec != std::errc{} || result.ptr != end) return std::nullopt;
  return value;
}

bool temp_name(std::string_view stem) {
  const auto dot = stem.find('.');
  return dot != std::string_view::npos && number(stem.substr(0, dot)).has_value() &&
         number(stem.substr(dot + 1)).value_or(0) > 0;
}

class DiskTileStore final : public TileStore {
 public:
  explicit DiskTileStore(const RunConfig& config)
      : tmp_(config.run_dir / "tmp"),
        tiles_(config.run_dir / "tiles"),
        run_key_(run_key(config)),
        tile_size_(config.tile_size),
        tiles_x_(config.tiles_x),
        tiles_y_(config.tiles_y),
        tile_count_(tiles_x_ * tiles_y_) {
    fs::create_directories(tmp_);
    fs::create_directories(tiles_);
  }

  void write_temp(const Tile& tile, std::uint32_t attempt, const Rgb& rgb) override {
    if (!valid_tile(tile) || attempt == 0 || rgb.size() != payload_size()) {
      throw std::system_error(EINVAL, std::generic_category(), "invalid tile, attempt or RGB size");
    }
    const auto path = temp_path(tile.id, attempt);
    const TileFileHeader header{kTileFileMagic, tile.id, tile.size, payload_size(), run_key_,
                                checksum(rgb)};
    File file(::open(path.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC | O_NOFOLLOW, 0666));
    if (file.get() == -1) fail("open", path);
    try {
      write_all(file.get(), &header, sizeof(header), path);
      write_all(file.get(), rgb.data(), rgb.size(), path);
      file.sync(path);
      file.close(path);
    } catch (...) {
      // Nobody publishes a failed attempt, so do not leave half a tile behind. On a
      // full disk that space is what the retry needs.
      ::unlink(path.c_str());
      throw;
    }
  }

  PublishResult publish(const Tile& tile, std::uint32_t attempt) override {
    const auto temp = temp_path(tile.id, attempt);
    if (!valid_tile(tile) || attempt == 0) {
      discard(temp);
      return PublishResult::Invalid;
    }
    const auto target = tile_path(tile.id);
    if (read_tile(target, tile.id)) {
      discard(temp);
      return PublishResult::Duplicate;
    }
    if (!read_tile(temp, tile.id)) {
      discard(temp);
      return PublishResult::Invalid;
    }
    if (::rename(temp.c_str(), target.c_str()) == -1) fail("rename", target);
    sync_dir(tiles_);
    sync_dir(tmp_);
    return PublishResult::Published;
  }

  std::vector<std::uint32_t> recover(const std::vector<Tile>& tiles) override {
    std::vector<bool> expected(tile_count_, false);
    for (const auto& tile : tiles) {
      if (valid_tile(tile)) expected[tile.id] = true;
    }

    bool cleaned_tmp = false;
    for (const auto& entry : fs::directory_iterator(tmp_)) {
      const auto& path = entry.path();
      if (path.extension() == ".part" && temp_name(path.stem().string()) &&
          !fs::is_directory(entry.symlink_status())) {
        discard(path);
        cleaned_tmp = true;
      }
    }
    if (cleaned_tmp) sync_dir(tmp_);

    std::vector<std::uint32_t> recovered;
    bool cleaned_tiles = false;
    for (const auto& entry : fs::directory_iterator(tiles_)) {
      const auto& path = entry.path();
      if (path.extension() != ".tile" || fs::is_directory(entry.symlink_status())) continue;
      const auto id = number(path.stem().string());
      if (!id) continue;
      if (*id < expected.size() && expected[*id] && read_tile(path, *id)) {
        recovered.push_back(*id);
      } else {
        discard(path);
        cleaned_tiles = true;
      }
    }
    if (cleaned_tiles) sync_dir(tiles_);
    std::sort(recovered.begin(), recovered.end());
    return recovered;
  }

  void assemble(const std::vector<Tile>& tiles, const fs::path& ppm) override {
    if (tiles.size() != tile_count_) throw std::runtime_error("incomplete tile grid");
    std::vector<bool> seen(tile_count_, false);
    for (const auto& tile : tiles) {
      if (!valid_tile(tile) || tile.x >= tiles_x_ || tile.y >= tiles_y_ ||
          tile.id != tile.y * tiles_x_ + tile.x || seen[tile.id]) {
        throw std::runtime_error("invalid tile grid");
      }
      seen[tile.id] = true;
    }

    auto name = ppm.string() + ".tmp.XXXXXX";
    File output(::mkstemp(name.data()));
    if (output.get() == -1) fail("mkstemp", ppm);
    try {
      const fs::path temp(name);
      write_image(output.get(), temp);
      // mkstemp() creates the file as 0600. Give the image the permissions any other
      // new file would get. umask() can only be read by setting it, which is safe
      // here because the process is single-threaded.
      const mode_t mask = ::umask(0);
      ::umask(mask);
      if (::fchmod(output.get(), 0666 & ~mask) == -1) fail("fchmod", temp);
      output.sync(temp);
      output.close(temp);
      if (::rename(temp.c_str(), ppm.c_str()) == -1) fail("rename", ppm);
    } catch (...) {
      ::unlink(name.c_str());
      throw;
    }
    sync_dir(ppm.has_parent_path() ? ppm.parent_path() : fs::path("."));
  }

 private:
  std::uint32_t payload_size() const { return tile_size_ * tile_size_ * 3; }

  bool valid_tile(const Tile& tile) const {
    return tile.id < tile_count_ && tile.size == tile_size_;
  }

  fs::path temp_path(std::uint32_t id, std::uint32_t attempt) const {
    return tmp_ / (std::to_string(id) + "." + std::to_string(attempt) + ".part");
  }

  fs::path tile_path(std::uint32_t id) const {
    return tiles_ / (std::to_string(id) + ".tile");
  }

  std::optional<Rgb> read_tile(const fs::path& path, std::uint32_t id) const {
    // Opening nonblocking lets us reject non-regular files without waiting on a FIFO.
    const File file(::open(path.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK));
    if (file.get() == -1) {
      if (errno == ENOENT || errno == ELOOP) return std::nullopt;
      fail("open", path);
    }
    const auto expected = payload_size();
    struct stat info {};
    if (::fstat(file.get(), &info) == -1) fail("stat", path);
    if (!S_ISREG(info.st_mode) || info.st_size != static_cast<off_t>(sizeof(TileFileHeader) + expected)) {
      return std::nullopt;
    }
    TileFileHeader header;
    if (!read_all(file.get(), &header, sizeof(header), path) || header.magic != kTileFileMagic ||
        header.tile_id != id || header.size != tile_size_ || header.run_key != run_key_ ||
        header.payload_bytes != expected) {
      return std::nullopt;
    }
    Rgb rgb(expected);
    unsigned char extra;
    if (!read_all(file.get(), rgb.data(), rgb.size(), path) ||
        read_all(file.get(), &extra, 1, path) || checksum(rgb) != header.checksum) {
      return std::nullopt;
    }
    return rgb;
  }

  void write_image(int fd, const fs::path& path) const {
    const auto width = tiles_x_ * tile_size_;
    const auto height = tiles_y_ * tile_size_;
    const auto header = "P6\n" + std::to_string(width) + " " + std::to_string(height) + "\n255\n";
    write_all(fd, header.data(), header.size(), path);

    const auto tile_row_bytes = tile_size_ * 3;
    Rgb scanline(width * 3);
    std::vector<Rgb> row(tiles_x_);
    for (std::uint32_t y = 0; y < tiles_y_; ++y) {
      for (std::uint32_t x = 0; x < tiles_x_; ++x) {
        const auto id = y * tiles_x_ + x;
        auto rgb = read_tile(tile_path(id), id);
        if (!rgb) throw std::runtime_error("missing or invalid tile " + std::to_string(id));
        row[x] = std::move(*rgb);
      }
      for (std::uint32_t line = 0; line < tile_size_; ++line) {
        for (std::uint32_t x = 0; x < tiles_x_; ++x) {
          std::copy_n(row[x].begin() + line * tile_row_bytes, tile_row_bytes,
                      scanline.begin() + x * tile_row_bytes);
        }
        write_all(fd, scanline.data(), scanline.size(), path);
      }
    }
  }

  fs::path tmp_;
  fs::path tiles_;
  std::uint64_t run_key_;
  std::uint32_t tile_size_;
  std::uint32_t tiles_x_;
  std::uint32_t tiles_y_;
  std::uint32_t tile_count_;
};

}  // namespace

std::unique_ptr<TileStore> make_tile_store(const RunConfig& config) {
  validate(config);
  return std::make_unique<DiskTileStore>(config);
}

}  // namespace tileforge
