#include <cerrno>
#include <charconv>
#include <csignal>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include "dashboard/terminal.hpp"
#include "tileforge/bench.hpp"
#include "tileforge/engine.hpp"
#include "tileforge/terrain.hpp"
#include "tileforge/tile_store.hpp"

namespace {

using namespace tileforge;
namespace fs = std::filesystem;

constexpr std::string_view kUsage =
    "usage: tileforge [--help | --version]\n"
    "       tileforge render|dashboard [--seed N] [--grid WxH] [--tile-size N]\n"
    "              [--workers N] [--policy fcfs|sjf|priority] [--run-dir DIR] [--out FILE]\n"
    "       tileforge bench [--seed N] [--grid WxH] [--tile-size N] [--workers 1,2,4]\n"
    "              [--policies fcfs,sjf,priority] [--repeats N] [--out-dir DIR]\n";

volatile std::sig_atomic_t stop_signal = 0;

void note_stop(int signal) { stop_signal = signal; }

class StopHandler {
 public:
  explicit StopHandler(int signal) : signal_(signal) {
    struct sigaction action {};
    action.sa_handler = note_stop;
    sigemptyset(&action.sa_mask);
    if (sigaction(signal_, &action, &previous_) < 0) {
      throw std::system_error(errno, std::generic_category(), "sigaction");
    }
  }

  ~StopHandler() { sigaction(signal_, &previous_, nullptr); }

 private:
  const int signal_;
  struct sigaction previous_ {};
};

template <typename Number>
Number number(std::string_view value, std::string_view option) {
  Number result{};
  const auto parsed = std::from_chars(value.data(), value.data() + value.size(), result);
  if (parsed.ec != std::errc{} || parsed.ptr != value.data() + value.size()) {
    throw std::invalid_argument(std::string(option) + ": expected an unsigned integer");
  }
  return result;
}

Policy policy(std::string_view value) {
  if (const auto parsed = parse_policy(value)) return *parsed;
  throw std::invalid_argument("unknown policy: " + std::string(value));
}

template <typename Parse>
auto list(std::string_view value, Parse parse) {
  std::vector<decltype(parse(value))> results;
  for (;;) {
    const auto comma = value.find(',');
    results.push_back(parse(value.substr(0, comma)));
    if (comma == std::string_view::npos) return results;
    value.remove_prefix(comma + 1);
  }
}

struct Options {
  BenchPlan bench;
  fs::path output;
  fs::path results_dir = "runs/bench";
};

Options options(int argc, char** argv, bool benchmark) {
  Options parsed;
  parsed.bench.workers = {1, 2, 4};
  parsed.bench.policies = {Policy::Fcfs, Policy::Sjf, Policy::Priority};
  RunConfig& config = parsed.bench.base;
  for (int i = 2; i < argc; ++i) {
    const std::string_view option = argv[i];
    if (++i >= argc || std::string_view(argv[i]).empty() || std::string_view(argv[i]).substr(0, 2) == "--") {
      throw std::invalid_argument("missing value for " + std::string(option));
    }
    const std::string_view value = argv[i];
    if (option == "--seed") {
      config.seed = number<std::uint64_t>(value, option);
    } else if (option == "--grid") {
      const auto split = value.find('x');
      if (split == std::string_view::npos) throw std::invalid_argument("--grid: expected WxH");
      config.tiles_x = number<std::uint32_t>(value.substr(0, split), option);
      config.tiles_y = number<std::uint32_t>(value.substr(split + 1), option);
    } else if (option == "--tile-size") {
      config.tile_size = number<std::uint32_t>(value, option);
    } else if (option == "--workers") {
      const auto parse = [option](std::string_view count) { return number<std::uint32_t>(count, option); };
      if (benchmark) {
        parsed.bench.workers = list(value, parse);
      } else {
        config.workers = parse(value);
      }
    } else if (option == "--policies" && benchmark) {
      parsed.bench.policies = list(value, policy);
    } else if (option == "--repeats" && benchmark) {
      parsed.bench.repeats = number<std::uint32_t>(value, option);
    } else if (option == "--out-dir" && benchmark) {
      parsed.results_dir = fs::path(value);
    } else if (option == "--policy" && !benchmark) {
      config.policy = policy(value);
    } else if (option == "--run-dir" && !benchmark) {
      config.run_dir = fs::path(value);
    } else if (option == "--out" && !benchmark) {
      parsed.output = fs::path(value);
    } else {
      throw std::invalid_argument("unknown option: " + std::string(option));
    }
  }
  validate(config);
  return parsed;
}

std::unique_ptr<Engine> build_engine(const RunConfig& config, const std::vector<Tile>& tiles, EventSink sink) {
  EngineDeps deps;
  deps.scheduler = make_scheduler(config.policy);
  deps.store = make_tile_store(config);
  deps.render = render_tile;
  deps.on_event = std::move(sink);
  return make_engine(config, tiles, std::move(deps));
}

const char* event_name(EventType type) {
  switch (type) {
    case EventType::RunStarted: return "RunStarted";
    case EventType::TileRecovered: return "TileRecovered";
    case EventType::TileQueued: return "TileQueued";
    case EventType::WorkerSpawned: return "WorkerSpawned";
    case EventType::TileDispatched: return "TileDispatched";
    case EventType::TilePublished: return "TilePublished";
    case EventType::TileRequeued: return "TileRequeued";
    case EventType::TileFailed: return "TileFailed";
    case EventType::WorkerExited: return "WorkerExited";
    case EventType::RunFinished: return "RunFinished";
    case EventType::RunStopped: return "RunStopped";
  }
  return "Unknown";
}

void print_event(const Event& event) {
  std::cout << event.t_us << " us " << event_name(event.type);
  if (event.worker) std::cout << " worker=" << *event.worker;
  if (event.pid) std::cout << " pid=" << *event.pid;
  if (event.tile_id) std::cout << " tile=" << *event.tile_id;
  if (event.attempt) std::cout << " attempt=" << event.attempt;
  if (!event.detail.empty()) std::cout << " detail=" << std::quoted(event.detail);
  std::cout << '\n' << std::flush;
}

void step_until_finished(Engine& engine) {
  for (;;) {
    if (stop_signal) engine.request_stop();
    if (!engine.step(40)) return;
  }
}

int render(const Options& parsed, const std::vector<Tile>& tiles) {
  const auto& config = parsed.bench.base;
  Event final;
  bool failed = false;
  const auto engine = build_engine(config, tiles, [&](const Event& event) {
    final = event;
    if (event.type == EventType::TileFailed) failed = true;
    print_event(event);
  });
  step_until_finished(*engine);
  if (final.type == EventType::RunStopped && stop_signal) return 128 + stop_signal;
  if (final.type != EventType::RunFinished) throw std::runtime_error("render stopped: " + final.detail);
  if (failed) throw std::runtime_error("render has failed tiles; no image was written");
  const auto path = parsed.output.empty() ? config.run_dir / "map.ppm" : parsed.output;
  make_tile_store(config)->assemble(tiles, path);
  std::cout << "Saved " << path << '\n';
  return 0;
}

int dashboard(const Options& parsed, const std::vector<Tile>& tiles) {
  const auto state = run_dashboard(parsed.bench.base, tiles, [&](const RunConfig& config, EventSink sink) {
    return build_engine(config, tiles, std::move(sink));
  });
  if (state.phase() != RunPhase::Finished) {
    if (!state.recent().empty() && state.recent().back().detail != "stop requested") {
      throw std::runtime_error("dashboard stopped: " + state.recent().back().detail);
    }
    std::cout << "Dashboard closed. Saved tiles can be resumed with the same run directory.\n";
    return 0;
  }
  if (state.count(TileState::Failed)) throw std::runtime_error("render has failed tiles; no image was written");
  const auto path = parsed.output.empty() ? state.config().run_dir / "map.ppm" : parsed.output;
  make_tile_store(state.config())->assemble(tiles, path);
  std::cout << "Saved " << path << '\n';
  return 0;
}

int bench(Options& parsed, const std::vector<Tile>& tiles) {
  parsed.bench.work_dir = parsed.results_dir;
  const auto rows = run_benchmark(parsed.bench, tiles, [](const RunConfig& config,
                                       const std::vector<Tile>& planned, const EventSink& sink) {
    if (stop_signal) throw std::runtime_error("benchmark interrupted");
    const auto engine = build_engine(config, planned, sink);
    step_until_finished(*engine);
    if (stop_signal) throw std::runtime_error("benchmark interrupted");
  });
  const auto summaries = summarize(rows);
  const auto runs_path = parsed.results_dir / "runs.csv";
  const auto summary_path = parsed.results_dir / "summary.csv";
  std::ofstream runs(runs_path);
  std::ofstream summary(summary_path);
  write_runs_csv(runs, parsed.bench.base, rows);
  write_summary_csv(summary, summaries);
  runs.close();
  summary.close();
  if (!runs || !summary) throw std::runtime_error("could not write benchmark CSV files to " + parsed.results_dir.string());
  std::cout << "Wrote " << rows.size() << " runs to " << runs_path << " and " << summary_path << '\n';
  return 0;
}

}  // namespace

int main(int argc, char** argv) {
  const std::string_view command = argc > 1 ? argv[1] : "--help";
  if (command == "--version" && argc == 2) {
    std::cout << "tileforge " << TILEFORGE_VERSION << '\n';
    return 0;
  }
  if (command == "--help" && argc <= 2) {
    std::cout << kUsage;
    return 0;
  }
  if (command != "render" && command != "dashboard" && command != "bench") {
    std::cerr << "tileforge: unknown command '" << command << "'\n" << kUsage;
    return 2;
  }
  if (argc == 3 && std::string_view(argv[2]) == "--help") {
    std::cout << kUsage;
    return 0;
  }
  try {
    Options parsed = options(argc, argv, command == "bench");
    const auto tiles = plan_tiles(parsed.bench.base);
    if (command == "dashboard") return dashboard(parsed, tiles);
    const StopHandler interrupt(SIGINT);
    const StopHandler terminate(SIGTERM);
    return command == "bench" ? bench(parsed, tiles) : render(parsed, tiles);
  } catch (const std::invalid_argument& error) {
    std::cerr << "tileforge: " << error.what() << '\n';
    return 2;
  } catch (const std::exception& error) {
    std::cerr << "tileforge: " << error.what() << '\n';
    return stop_signal ? 128 + stop_signal : 1;
  }
}
