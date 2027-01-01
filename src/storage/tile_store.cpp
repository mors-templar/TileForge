#include "tileforge/tile_store.hpp"

#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <optional>
#include <stdexcept>
#include <string>
#include <system_error>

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

class DiskTileStore final : public TileStore {
 public:
  explicit DiskTileStore(const RunConfig& config)
      : tmp_(config.run_dir / "tmp"),
        tiles_(config.run_dir / "tiles"),
        run_key_(run_key(config)),
        tile_size_(config.tile_size),
        tile_count_(config.tiles_x * config.tiles_y) {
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

  std::vector<std::uint32_t> recover(const std::vector<Tile>&) override {
    throw std::logic_error("not implemented");
  }

  void assemble(const std::vector<Tile>&, const fs::path&) override {
    throw std::logic_error("not implemented");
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

  fs::path tmp_;
  fs::path tiles_;
  std::uint64_t run_key_;
  std::uint32_t tile_size_;
  std::uint32_t tile_count_;
};

}  // namespace

std::unique_ptr<TileStore> make_tile_store(const RunConfig& config) {
  validate(config);
  return std::make_unique<DiskTileStore>(config);
}

}  // namespace tileforge
