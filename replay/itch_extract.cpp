// Reads a decompressed ITCH 5.0 stream on stdin.
//
//   itch_extract --count [N]                print the N most active symbols
//   itch_extract --symbols AAPL,MSFT out.bin  write their order events to out.bin
#include <algorithm>
#include <array>
#include <cstdio>
#include <cstring>
#include <exception>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

#include "extract.hpp"
#include "itch.hpp"
#include "replay.hpp"

namespace {

struct SymStats {
  std::string symbol;
  std::uint64_t msgs = 0, adds = 0;
  double price_sum = 0;
};

int count_mode(std::size_t top) {
  std::vector<SymStats> stats(65536);
  itch::Msg m;
  const auto total = itch::for_each_message(stdin, [&](const unsigned char* p, std::size_t len) {
    if (!itch::decode(p, len, m)) return;
    SymStats& s = stats[m.locate];
    if (m.type == 'R') {
      s.symbol = itch::trim_symbol(m.stock);
      return;
    }
    ++s.msgs;
    if (m.type == 'A' || m.type == 'F') {
      ++s.adds;
      s.price_sum += m.price / 1e4;
    }
  });
  std::sort(stats.begin(), stats.end(), [](auto& a, auto& b) { return a.msgs > b.msgs; });
  std::printf("total_messages %llu\n", static_cast<unsigned long long>(total));
  std::printf("%-8s %12s %12s %10s\n", "symbol", "order_msgs", "adds", "avg_px");
  for (std::size_t i = 0; i < top && i < stats.size() && stats[i].msgs; ++i)
    std::printf("%-8s %12llu %12llu %10.2f\n", stats[i].symbol.c_str(),
                static_cast<unsigned long long>(stats[i].msgs),
                static_cast<unsigned long long>(stats[i].adds),
                stats[i].adds ? stats[i].price_sum / double(stats[i].adds) : 0.0);
  return 0;
}

int extract_mode(const std::vector<std::string>& symbols, const std::string& out_path) {
  const replay::RecordFile out = replay::extract(stdin, symbols);
  std::vector<std::uint64_t> per_book(symbols.size());
  for (const auto& r : out.records) ++per_book[r.book];
  replay::write_records(out_path, out);
  for (std::size_t i = 0; i < symbols.size(); ++i)
    std::printf("%-8s %llu\n", symbols[i].c_str(), static_cast<unsigned long long>(per_book[i]));
  std::printf("wrote %zu records to %s\n", out.records.size(), out_path.c_str());
  return 0;
}

}  // namespace

static int run(int argc, char** argv) {
  if (argc >= 2 && std::strcmp(argv[1], "--count") == 0)
    return count_mode(argc >= 3 ? std::stoul(argv[2]) : 30);
  if (argc == 4 && std::strcmp(argv[1], "--symbols") == 0) {
    std::vector<std::string> syms;
    std::stringstream ss(argv[2]);
    for (std::string s; std::getline(ss, s, ',');) syms.push_back(s);
    return extract_mode(syms, argv[3]);
  }
  std::cerr << "usage: itch_extract --count [N] < itch\n"
               "       itch_extract --symbols SYM1,SYM2 out.bin < itch\n";
  return 2;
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
