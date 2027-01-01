#include "tileforge/engine.hpp"

#include <poll.h>
#include <signal.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstring>
#include <exception>
#include <map>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

#include "engine/ipc.hpp"
#include "engine/worker.hpp"

namespace tileforge {

namespace {

using Clock = std::chrono::steady_clock;
using ipc::ReadStatus;
using ipc::WorkerHandle;

// How long workers get to exit after Shutdown before they are killed.
constexpr auto kShutdownGrace = std::chrono::seconds(2);
// How long a worker whose pipe reached end-of-file gets to finish exiting.
constexpr auto kReapGrace = std::chrono::seconds(1);

// One worker slot. A slot keeps its number for the whole run.
struct Slot {
  WorkerHandle worker;       // pid -1 while the slot has no process
  std::optional<Tile> tile;  // the tile in flight; a worker holds at most one
  std::uint32_t attempt = 0;

  bool live() const { return worker.pid > 0; }
};

// Reaps a worker whose result pipe reached end-of-file. Closing the pipe is
// the last thing a process does on its way out, so this normally returns at
// once; a child that somehow lingers is killed.
int reap(pid_t pid) {
  const auto deadline = Clock::now() + kReapGrace;
  while (Clock::now() < deadline) {
    if (const std::optional<int> status = ipc::try_wait(pid)) return *status;
    usleep(200);
  }
  kill(pid, SIGKILL);
  return ipc::wait_for(pid);
}

class Supervisor final : public Engine {
 public:
  Supervisor(const RunConfig& config, std::vector<Tile> tiles, EngineDeps deps)
      : config_(config), tiles_(std::move(tiles)), deps_(std::move(deps)), slots_(config.workers),
        epoch_(Clock::now()) {
    // Writing to a dead worker must return EPIPE, not kill the supervisor.
    signal(SIGPIPE, SIG_IGN);
  }

  ~Supervisor() override {
    try {
      shutdown_workers();
    } catch (...) {
      // A destructor must not throw; shutdown_workers() kills before it waits.
    }
  }

  Supervisor(const Supervisor&) = delete;
  Supervisor& operator=(const Supervisor&) = delete;

  bool step(int timeout_ms) override {
    if (ended_) return false;
    if (!started_) {
      started_ = true;
      start();
    } else {
      staff();
      wait_for_activity(timeout_ms);
    }
    if (!ended_) {
      dispatch();
      end_if_done();
    }
    return !ended_;
  }

  void request_stop() override { stop_requested_ = true; }

 private:
  Event make_event(EventType type) const {
    Event event;
    event.type = type;
    event.t_us = static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::microseconds>(Clock::now() - epoch_).count());
    return event;
  }

  // An event about a slot and the tile it is running, if any.
  Event slot_event(EventType type, std::uint32_t index) const {
    const Slot& slot = slots_[index];
    Event event = make_event(type);
    event.worker = index;
    if (slot.live()) event.pid = static_cast<std::int32_t>(slot.worker.pid);
    if (slot.tile) {
      event.tile_id = slot.tile->id;
      event.attempt = slot.attempt;
    }
    return event;
  }

  void emit(const Event& event) {
    if (deps_.on_event) deps_.on_event(event);
  }

  // The event order at start: RunStarted, TileRecovered for each saved tile,
  // TileQueued for each remaining tile, then WorkerSpawned.
  void start() {
    emit(make_event(EventType::RunStarted));

    const std::vector<std::uint32_t> saved = deps_.store->recover(tiles_);
    const std::set<std::uint32_t> recovered(saved.begin(), saved.end());
    for (const Tile& tile : tiles_) {
      if (recovered.count(tile.id) == 0) continue;
      Event event = make_event(EventType::TileRecovered);
      event.tile_id = tile.id;
      emit(event);
    }
    for (const Tile& tile : tiles_) {
      if (recovered.count(tile.id) != 0) continue;
      deps_.scheduler->push(tile);
      ++unresolved_;
      Event event = make_event(EventType::TileQueued);
      event.tile_id = tile.id;
      emit(event);
    }

    // Every tile already saved, or stopped before it began: no workers at all.
    if (unresolved_ == 0 || stop_requested_) return;
    const std::size_t count = std::min<std::size_t>(slots_.size(), unresolved_);
    for (std::uint32_t index = 0; index < count; ++index) {
      wanted_[index] = true;
      try_spawn(index);
    }
  }

  // Starts a worker in the slot. If fork() fails the slot stays empty and
  // staff() tries again on the next step; the run goes on with the others.
  bool try_spawn(std::uint32_t index) {
    try {
      spawn(index);
      return true;
    } catch (const std::system_error& error) {
      spawn_error_ = error.what();
      return false;
    }
  }

  // Refills slots whose worker could not be started, while work remains.
  void staff() {
    if (unresolved_ == 0 || stop_requested_) return;
    for (std::uint32_t index = 0; index < slots_.size(); ++index) {
      if (wanted_[index] && !slots_[index].live()) try_spawn(index);
    }
  }

  void spawn(std::uint32_t index) {
    // The child must not keep any other worker's pipe ends open.
    std::vector<int> others;
    for (std::uint32_t other = 0; other < slots_.size(); ++other) {
      if (other == index || !slots_[other].live()) continue;
      others.push_back(slots_[other].worker.command_fd);
      others.push_back(slots_[other].worker.result_fd);
    }
    slots_[index].worker = ipc::spawn_worker(config_, deps_.render, *deps_.store, others);
    emit(slot_event(EventType::WorkerSpawned, index));
  }

  // Sleeps in poll() until a result pipe is readable or the timeout passes,
  // then handles one message from each readable pipe.
  void wait_for_activity(int timeout_ms) {
    std::vector<pollfd> fds;
    std::vector<std::uint32_t> owners;
    for (std::uint32_t index = 0; index < slots_.size(); ++index) {
      if (!slots_[index].live()) continue;
      fds.push_back(pollfd{slots_[index].worker.result_fd, POLLIN, 0});
      owners.push_back(index);
    }
    if (fds.empty()) return;

    const int ready = poll(fds.data(), fds.size(), timeout_ms);
    if (ready < 0) {
      if (errno == EINTR) return;  // a signal arrived; the caller steps again
      throw std::system_error(errno, std::generic_category(), "poll");
    }
    for (std::size_t i = 0; i < fds.size(); ++i) {
      if ((fds[i].revents & (POLLIN | POLLHUP | POLLERR | POLLNVAL)) != 0) on_readable(owners[i]);
    }
  }

  // Handles everything waiting in the slot's result pipe. Results always come
  // before end-of-file, so a tile finished just before the worker died still
  // counts, and only then is the worker treated as gone.
  void on_readable(std::uint32_t index) {
    const int fd = slots_[index].worker.result_fd;
    while (true) {
      // A result is far smaller than PIPE_BUF, so the worker's write is
      // atomic and a readable pipe holds a whole message or end-of-file.
      ResultMsg result;
      if (ipc::read_message(fd, result) != ReadStatus::Ok) {
        on_worker_gone(index);
        return;
      }
      on_result(index, result);
      pollfd entry{fd, POLLIN, 0};
      if (poll(&entry, 1, 0) <= 0) return;  // nothing more for now
    }
  }

  void on_result(std::uint32_t index, const ResultMsg& result) {
    Slot& slot = slots_[index];
    // Ignore anything that is not the answer to what this slot is running.
    if (result.magic != kProtocolMagic || !slot.tile || result.tile_id != slot.tile->id ||
        result.attempt != slot.attempt ||
        (result.type != ResultType::Done && result.type != ResultType::Error)) {
      return;
    }

    if (result.type == ResultType::Error) {
      attempt_lost(index, "error " + std::to_string(result.error) + " (" + std::strerror(result.error) + ")");
      return;
    }

    PublishResult published = PublishResult::Invalid;
    std::string why = "invalid tile file";
    try {
      published = deps_.store->publish(*slot.tile, slot.attempt);
    } catch (const std::exception& error) {
      why = std::string("publish failed: ") + error.what();
    }
    if (published == PublishResult::Invalid) {
      attempt_lost(index, why);
      return;
    }

    // Duplicate means a valid copy was already in place. Either way the tile
    // is saved now, and it is announced exactly once.
    Event event = slot_event(EventType::TilePublished, index);
    event.render_us = result.render_us;
    if (published == PublishResult::Duplicate) event.detail = "duplicate";
    emit(event);
    slot.tile.reset();
    --unresolved_;
  }

  // The slot's current attempt produced no usable tile. The tile goes back in
  // the queue unchanged, so it keeps its arrival_seq and its place, unless
  // max_attempts dispatches are used up. The slot is idle afterwards.
  void attempt_lost(std::uint32_t index, const std::string& why) {
    Slot& slot = slots_[index];
    if (slot.attempt >= config_.max_attempts) {
      fail_tile(index, why + "; " + std::to_string(slot.attempt) + " attempts used");
      return;
    }
    Event event = slot_event(EventType::TileRequeued, index);
    event.detail = why;
    deps_.scheduler->push(*slot.tile);
    emit(event);
    slot.tile.reset();
  }

  // Gives up on the slot's current tile. The run can still finish.
  void fail_tile(std::uint32_t index, const std::string& why) {
    Event event = slot_event(EventType::TileFailed, index);
    event.detail = why;
    emit(event);
    slots_[index].tile.reset();
    --unresolved_;
  }

  // "When a worker dies" in docs/architecture.md: its results were already
  // read, so reap it, report it, requeue its unfinished tile with the same
  // arrival_seq (or fail it once max_attempts is used up), and start a
  // replacement in the same slot if work remains.
  void on_worker_gone(std::uint32_t index) {
    Slot& slot = slots_[index];
    const pid_t pid = slot.worker.pid;
    ipc::close_fd(slot.worker.command_fd);
    ipc::close_fd(slot.worker.result_fd);
    const std::string reason = ipc::describe_exit(reap(pid));

    Event exited = slot_event(EventType::WorkerExited, index);
    exited.detail = reason;
    emit(exited);
    if (slot.tile) attempt_lost(index, "worker died (" + reason + ")");
    slot.worker = WorkerHandle{};

    if (unresolved_ > 0 && !stop_requested_) try_spawn(index);
  }

  void dispatch() {
    if (stop_requested_) return;
    for (std::uint32_t index = 0; index < slots_.size(); ++index) {
      Slot& slot = slots_[index];
      if (!slot.live() || slot.tile) continue;
      std::optional<Tile> next = deps_.scheduler->pop();
      if (!next) return;

      slot.tile = *next;
      slot.attempt = ++attempts_[next->id];
      emit(slot_event(EventType::TileDispatched, index));

      CommandMsg command;
      command.type = CommandType::Assign;
      command.attempt = slot.attempt;
      command.tile = *next;
      // If the worker is already dead the write fails with EPIPE. Its result
      // pipe then reaches end-of-file and on_worker_gone() handles the tile.
      (void)ipc::send_message(slot.worker.command_fd, command);
    }
  }

  void end_if_done() {
    const bool busy = std::any_of(slots_.begin(), slots_.end(), [](const Slot& s) { return s.tile.has_value(); });
    const bool staffed = std::any_of(slots_.begin(), slots_.end(), [](const Slot& s) { return s.live(); });
    if (unresolved_ == 0) {
      end(EventType::RunFinished, "");
    } else if (stop_requested_ && !busy) {
      end(EventType::RunStopped, "stop requested");
    } else if (!staffed) {
      // Only possible when fork() keeps failing: a dead worker is replaced.
      end(EventType::RunStopped, spawn_error_.empty() ? "no workers left" : "cannot start a worker: " + spawn_error_);
    }
  }

  void end(EventType type, const std::string& detail) {
    Event event = make_event(type);
    event.detail = detail;
    emit(event);
    ended_ = true;
    shutdown_workers();
  }

  // Sends Shutdown to every worker, waits for each to exit until a shared
  // deadline, kills any that are still running, and reaps them all. Emits
  // nothing: the run's last event has already been sent.
  void shutdown_workers() {
    for (Slot& slot : slots_) {
      if (!slot.live()) continue;
      (void)ipc::send_message(slot.worker.command_fd, CommandMsg{});
      ipc::close_fd(slot.worker.command_fd);  // end-of-file works as Shutdown too
    }
    const auto deadline = Clock::now() + kShutdownGrace;
    for (Slot& slot : slots_) {
      if (!slot.live()) continue;
      if (!drain_until_eof(slot.worker.result_fd, deadline)) kill(slot.worker.pid, SIGKILL);
      ipc::close_fd(slot.worker.result_fd);
      (void)ipc::wait_for(slot.worker.pid);
      slot = Slot{};
    }
  }

  // Discards results until end-of-file. False if the deadline passed first.
  static bool drain_until_eof(int fd, Clock::time_point deadline) {
    while (true) {
      const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - Clock::now()).count();
      if (left <= 0) return false;
      pollfd entry{fd, POLLIN, 0};
      const int ready = poll(&entry, 1, static_cast<int>(left));
      if (ready < 0 && errno != EINTR) return false;
      if (ready <= 0) continue;
      ResultMsg ignored;
      if (ipc::read_message(fd, ignored) != ReadStatus::Ok) return true;
    }
  }

  const RunConfig config_;
  const std::vector<Tile> tiles_;
  EngineDeps deps_;
  std::vector<Slot> slots_;
  const Clock::time_point epoch_;
  std::map<std::uint32_t, std::uint32_t> attempts_;  // dispatches so far, per tile id
  std::size_t unresolved_ = 0;                       // queued tiles not yet published or failed
  bool started_ = false;
  bool ended_ = false;
  bool stop_requested_ = false;
  std::vector<bool> wanted_ = std::vector<bool>(slots_.size(), false);  // slots that should have a worker
  std::string spawn_error_;                                              // why the last fork() failed
};

}  // namespace

std::unique_ptr<Engine> make_engine(const RunConfig& config, std::vector<Tile> tiles, EngineDeps deps) {
  validate(config);
  if (!deps.scheduler || !deps.store || !deps.render) {
    throw std::invalid_argument("make_engine needs a scheduler, a tile store and a render function");
  }
  return std::make_unique<Supervisor>(config, std::move(tiles), std::move(deps));
}

}  // namespace tileforge
