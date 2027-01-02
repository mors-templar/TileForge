#include <cerrno>
#include <cstdlib>
#include <exception>
#include <iostream>
#include <string>

#include "present/show.hpp"

namespace {

constexpr const char* kUsage =
    "usage: tileforge_present [--seed N] [--results FILE] [--pace X]\n"
    "  --seed N        map to draw (default 42)\n"
    "  --results FILE  benchmark summary to show (default docs/results/summary.csv)\n"
    "  --pace X        0 to 5: how much to slow the live scenes down (default 1, 0 is full speed)\n";

}  // namespace

int main(int argc, char** argv) {
  tileforge::present::ShowOptions options;
  for (int i = 1; i < argc; ++i) {
    const std::string option = argv[i];
    if (option == "--help") {
      std::cout << kUsage;
      return 0;
    }
    const std::string value = i + 1 < argc ? argv[++i] : "";
    char* end = nullptr;
    errno = 0;
    if (option == "--seed") {
      options.seed = std::strtoull(value.c_str(), &end, 10);
    } else if (option == "--pace") {
      options.pace = std::strtod(value.c_str(), &end);
      if (!(options.pace >= 0 && options.pace <= 5)) errno = ERANGE;
    } else if (option == "--results") {
      options.results = value;
    } else {
      std::cerr << "tileforge_present: unknown option '" << option << "'\n" << kUsage;
      return 2;
    }
    const bool bad_number = end != nullptr && (*end != '\0' || errno != 0 || value[0] == '-');
    if (value.empty() || bad_number) {
      std::cerr << "tileforge_present: bad value '" << value << "' for " << option << '\n';
      return 2;
    }
  }
  try {
    tileforge::present::run_show(options);
  } catch (const std::exception& error) {
    std::cerr << "tileforge_present: " << error.what() << '\n';
    return 1;
  }
  return 0;
}
