// Per-message latency of the engine on the replayed ITCH command stream.
//
//   replay_latency <records.bin> [--cpu N] [--passes N] [--label NAME] [--json out.json]
//   replay_latency <records.bin> --profile N [--limit M]
//       N untimed passes over the first M commands (for perf / valgrind)
//
// Protocol (DESIGN.md §5):
//  * the ITCH records are converted to engine commands before timing starts;
//  * the process is pinned to one CPU;
//  * one untimed warm-up pass, then N timed passes, each on fresh books;
//  * every engine call is timed individually with fenced TSC reads
//    (lfence; rdtsc; lfence ... rdtscp; lfence), converted to ns using a TSC
//    frequency calibrated against steady_clock;
//  * the overhead of an empty timed region is measured and reported, not
//    subtracted.
#include <sched.h>
#include <sys/utsname.h>
#include <x86intrin.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <exception>
#include <fstream>
#include <iostream>
#include <memory>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#include "lob/listener.hpp"
#include "lob/order_book.hpp"
#include "replay.hpp"

#ifndef LOB_CXX_FLAGS
#define LOB_CXX_FLAGS "unknown"
#endif

namespace {

inline std::uint64_t tsc_begin() {
  _mm_lfence();
  const std::uint64_t t = __rdtsc();
  _mm_lfence();
  return t;
}
inline std::uint64_t tsc_end() {
  unsigned aux;
  const std::uint64_t t = __rdtscp(&aux);
  _mm_lfence();
  return t;
}

double calibrate_tsc_ghz() {
  using clk = std::chrono::steady_clock;
  double best = 0;
  for (int i = 0; i < 3; ++i) {
    const auto t0 = clk::now();
    const std::uint64_t c0 = tsc_begin();
    while (clk::now() - t0 < std::chrono::milliseconds(200)) {
    }
    const std::uint64_t c1 = tsc_end();
    const auto t1 = clk::now();
    const double ns = std::chrono::duration<double, std::nano>(t1 - t0).count();
    best = std::max(best, double(c1 - c0) / ns);  // take max: least disturbed
  }
  return best;
}

std::string cpu_model() {
  std::ifstream in("/proc/cpuinfo");
  for (std::string line; std::getline(in, line);)
    if (line.rfind("model name", 0) == 0) return line.substr(line.find(':') + 2);
  return "unknown";
}

struct Pct {
  double p50, p99, p999, max, mean;
  std::size_t n;
};

Pct percentiles(std::vector<std::uint32_t>& cyc, double ghz) {
  Pct p{};
  p.n = cyc.size();
  if (cyc.empty()) return p;
  std::sort(cyc.begin(), cyc.end());
  auto at = [&](double q) {
    const std::size_t i = std::min(cyc.size() - 1, std::size_t(q * double(cyc.size())));
    return double(cyc[i]) / ghz;
  };
  double sum = 0;
  for (auto c : cyc) sum += c;
  p.p50 = at(0.50);
  p.p99 = at(0.99);
  p.p999 = at(0.999);
  p.max = double(cyc.back()) / ghz;
  p.mean = sum / double(cyc.size()) / ghz;
  return p;
}

using Book = lob::OrderBook<lob::CountingListener>;

struct PassResult {
  std::array<Pct, replay::kKinds + 1> by_kind;  // last = all
  double wall_ns_per_msg;
  std::uint64_t trades;
};

}  // namespace

static int run(int argc, char** argv) {
  if (argc < 2) {
    std::cerr << "usage: replay_latency records.bin [--cpu N] [--passes N] [--label NAME] "
                 "[--json out.json]\n";
    return 2;
  }
  int cpu = 2, passes = 5, profile_passes = 0;
  std::size_t limit = SIZE_MAX;
  std::string label = "unlabelled", json_path;
  for (int i = 2; i + 1 < argc; i += 2) {
    const std::string k = argv[i];
    if (k == "--cpu") cpu = std::stoi(argv[i + 1]);
    if (k == "--passes") passes = std::stoi(argv[i + 1]);
    if (k == "--label") label = argv[i + 1];
    if (k == "--json") json_path = argv[i + 1];
    if (k == "--profile") profile_passes = std::stoi(argv[i + 1]);
    if (k == "--limit") limit = std::stoull(argv[i + 1]);
  }

  cpu_set_t set;
  CPU_ZERO(&set);
  CPU_SET(cpu, &set);
  const bool pinned = sched_setaffinity(0, sizeof set, &set) == 0;

  const auto file = replay::read_records(argv[1]);
  replay::Converter::Stats st;
  const std::vector<replay::Command> cmds = replay::convert_all(file, &st);
  const std::size_t n = cmds.size();

  if (profile_passes > 0) {
    std::uint64_t trades = 0;
    for (int p = 0; p < profile_passes; ++p) {
      lob::CountingListener listener;
      std::vector<std::unique_ptr<Book>> books;
      for (std::size_t b = 0; b < file.symbols.size(); ++b)
        books.push_back(std::make_unique<Book>(listener, lob::BookConfig{1}));
      const std::size_t m = std::min(limit, cmds.size());
      for (std::size_t i = 0; i < m; ++i) replay::apply(*books[cmds[i].book], cmds[i]);
      trades += listener.trades;
    }
    std::printf("profile passes: %d, trades: %llu\n", profile_passes,
                static_cast<unsigned long long>(trades));
    return 0;
  }

  const double ghz = calibrate_tsc_ghz();

  // Timer overhead: empty timed region.
  std::vector<std::uint32_t> overhead(1'000'000);
  for (auto& o : overhead) {
    const auto t0 = tsc_begin();
    const auto t1 = tsc_end();
    o = std::uint32_t(t1 - t0);
  }
  const Pct ovh = percentiles(overhead, ghz);

  std::vector<std::uint32_t> cycles(n);
  std::memset(cycles.data(), 0, n * sizeof(std::uint32_t));  // pre-fault

  auto run_pass = [&](bool record) {
    lob::CountingListener listener;
    std::vector<std::unique_ptr<Book>> books;
    for (std::size_t b = 0; b < file.symbols.size(); ++b)
      books.push_back(std::make_unique<Book>(listener, lob::BookConfig{1}));
    const auto w0 = std::chrono::steady_clock::now();
    for (std::size_t i = 0; i < n; ++i) {
      const replay::Command& c = cmds[i];
      Book& book = *books[c.book];
      const auto t0 = tsc_begin();
      replay::apply(book, c);
      const auto t1 = tsc_end();
      cycles[i] = std::uint32_t(t1 - t0);
    }
    const auto w1 = std::chrono::steady_clock::now();
    PassResult r{};
    r.wall_ns_per_msg = std::chrono::duration<double, std::nano>(w1 - w0).count() / double(n);
    r.trades = listener.trades;
    if (record) {
      std::array<std::vector<std::uint32_t>, replay::kKinds> per;
      for (std::size_t i = 0; i < n; ++i) per[std::size_t(cmds[i].kind)].push_back(cycles[i]);
      for (int k = 0; k < replay::kKinds; ++k) r.by_kind[k] = percentiles(per[k], ghz);
      std::vector<std::uint32_t> all(cycles.begin(), cycles.end());
      r.by_kind[replay::kKinds] = percentiles(all, ghz);
    }
    return r;
  };

  run_pass(false);  // warm-up
  std::vector<PassResult> results;
  results.reserve(std::size_t(passes));
  for (int p = 0; p < passes; ++p) results.push_back(run_pass(true));

  // Median across passes of each statistic.
  auto med = [&](int k, double Pct::*f) {
    std::vector<double> v;
    v.reserve(results.size());
    for (auto& r : results) v.push_back(r.by_kind[k].*f);
    std::sort(v.begin(), v.end());
    return v[v.size() / 2];
  };
  auto med_wall = [&] {
    std::vector<double> v;
    v.reserve(results.size());
    for (auto& r : results) v.push_back(r.wall_ns_per_msg);
    std::sort(v.begin(), v.end());
    return v[v.size() / 2];
  }();

  utsname u{};
  uname(&u);
  std::ostringstream info;
  info << "label: " << label << "\ncpu: " << cpu_model()
       << "\nhw threads: " << std::thread::hardware_concurrency() << "\nkernel: " << u.release
       << "\ncompiler: " << __VERSION__ << "\nflags: " << LOB_CXX_FLAGS << "\npinned to cpu " << cpu
       << ": " << (pinned ? "yes" : "NO") << "\ntsc GHz (calibrated): " << ghz
       << "\ninput: " << argv[1] << " (" << n << " commands, " << file.symbols.size()
       << " books)\npasses: 1 warm-up + " << passes
       << " timed, fresh books each pass\ntimer overhead ns: p50=" << ovh.p50 << " p99=" << ovh.p99
       << " (not subtracted)\n";
  std::cout << info.str();
  std::printf("\nper pass (all messages):\n");
  for (std::size_t p = 0; p < results.size(); ++p) {
    const Pct& a = results[p].by_kind[replay::kKinds];
    std::printf(
        "  pass %zu: p50=%.0f p99=%.0f p99.9=%.0f max=%.0f mean=%.1f ns  wall=%.1f ns/msg\n", p,
        a.p50, a.p99, a.p999, a.max, a.mean, results[p].wall_ns_per_msg);
  }
  std::printf("\nmedian across passes (ns):\n%-9s %10s %8s %8s %8s %10s %8s\n", "kind", "count",
              "p50", "p99", "p99.9", "max", "mean");
  for (int k = 0; k <= replay::kKinds; ++k) {
    const char* name = k == replay::kKinds ? "all" : replay::kind_name(replay::Kind(k));
    std::printf("%-9s %10zu %8.0f %8.0f %8.0f %10.0f %8.1f\n", name, results[0].by_kind[k].n,
                med(k, &Pct::p50), med(k, &Pct::p99), med(k, &Pct::p999), med(k, &Pct::max),
                med(k, &Pct::mean));
  }
  std::printf("throughput: %.1f ns/msg wall (includes timer), %.2f M msg/s\n", med_wall,
              1e3 / med_wall);

  if (!json_path.empty()) {
    std::ofstream js(json_path);
    js << "{\n  \"label\": \"" << label << "\",\n  \"cpu\": \"" << cpu_model()
       << "\",\n  \"compiler\": \"" << __VERSION__ << "\",\n  \"flags\": \"" << LOB_CXX_FLAGS
       << "\",\n  \"tsc_ghz\": " << ghz << ",\n  \"timer_overhead_p50_ns\": " << ovh.p50
       << ",\n  \"commands\": " << n << ",\n  \"passes\": " << passes
       << ",\n  \"wall_ns_per_msg\": " << med_wall << ",\n  \"kinds\": {\n";
    for (int k = 0; k <= replay::kKinds; ++k) {
      const char* name = k == replay::kKinds ? "all" : replay::kind_name(replay::Kind(k));
      js << "    \"" << name << "\": {\"count\": " << results[0].by_kind[k].n
         << ", \"p50\": " << med(k, &Pct::p50) << ", \"p99\": " << med(k, &Pct::p99)
         << ", \"p999\": " << med(k, &Pct::p999) << ", \"max\": " << med(k, &Pct::max)
         << ", \"mean\": " << med(k, &Pct::mean) << "}" << (k < replay::kKinds ? "," : "") << "\n";
    }
    js << "  }\n}\n";
  }
  return 0;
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
