// Replays an extracted record file through the engine and cross-checks it
// against the feed.
// Usage: replay_check records.bin [compare_every] [mismatch_dump.txt]
#include <chrono>
#include <cstdio>
#include <exception>
#include <iostream>
#include <string>

#include "check.hpp"

static int run(int argc, char** argv) {
  if (argc < 2) {
    std::cerr << "usage: replay_check records.bin [compare_every]\n";
    return 2;
  }
  const auto file = replay::read_records(argv[1]);
  replay::CheckOptions opt;
  if (argc >= 3) opt.compare_every = std::stoull(argv[2]);
  if (argc >= 4) opt.dump_path = argv[3];
  const auto t0 = std::chrono::steady_clock::now();
  const auto rep = replay::Checker(file, opt).run();
  const double secs = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
  std::cout << "input: " << argv[1] << "\ncompare_every: " << opt.compare_every << '\n'
            << replay::format_report(file, rep) << "check_seconds: " << secs << '\n';
  return rep.unexplained_mismatches() == 0 ? 0 : 1;
}

int main(int argc, char** argv) {
  try {
    return run(argc, argv);
  } catch (const std::exception& e) {
    std::fprintf(stderr, "error: %s\n", e.what());
  } catch (...) {
    std::fprintf(stderr, "error: unknown exception\n");
  }
  return 1;
}
