// Extracts the order-level messages of selected symbols from an ITCH 5.0 stream.
#pragma once

#include <algorithm>
#include <array>
#include <cstdio>
#include <string>
#include <vector>

#include "itch.hpp"
#include "replay.hpp"

namespace replay {

inline RecordFile extract(std::FILE* in, const std::vector<std::string>& symbols) {
  std::vector<int> book_of(65536, -1);
  RecordFile out;
  out.symbols = symbols;
  itch::Msg m;
  itch::for_each_message(in, [&](const unsigned char* p, std::size_t len) {
    if (!itch::decode(p, len, m)) return;
    if (m.type == 'R') {
      const std::string sym = itch::trim_symbol(m.stock);
      auto it = std::find(symbols.begin(), symbols.end(), sym);
      if (it != symbols.end()) book_of[m.locate] = int(it - symbols.begin());
      return;
    }
    const int b = book_of[m.locate];
    if (b < 0) return;
    Record r{};
    r.ts = m.ts;
    r.ref = m.ref;
    r.new_ref = m.new_ref;
    r.shares = m.shares;
    r.price = m.price;
    r.book = static_cast<std::uint16_t>(b);
    r.type = m.type;
    r.side = m.side;
    r.printable = m.printable;
    out.records.push_back(r);
  });
  return out;
}

}  // namespace replay
