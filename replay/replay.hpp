// Replay of extracted ITCH order events through the engine.
//
//  * Record        compact on-disk form of one order-level ITCH message
//  * FeedBook      applies the feed literally (no matching): the dataset's own book
//  * Converter     turns each Record into engine Commands, using FeedBook state
//  * apply()       sends one Command to an engine book
#pragma once

#include <cstdint>
#include <cstdio>
#include <list>
#include <map>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <vector>

#include "lob/types.hpp"

namespace replay {

using lob::OrderId;
using lob::Price;
using lob::Qty;
using lob::Side;

// ---- on-disk record format ---------------------------------------------------
struct Record {
  std::uint64_t ts;       // ns since midnight
  std::uint64_t ref;      // order reference (original ref for U)
  std::uint64_t new_ref;  // U only
  std::uint32_t shares;
  std::uint32_t price;  // 1e-4 dollars
  std::uint16_t book;   // index into the symbol table
  char type;            // A F E C X D U, or Q (cross trade marker)
  char side;            // 'B'/'S' for A/F
  char printable;       // C only
  std::uint8_t pad[3];
};
static_assert(sizeof(Record) == 40, "Record layout is part of the file format");

struct RecordFile {
  std::vector<std::string> symbols;
  std::vector<Record> records;
};

constexpr char kMagic[8] = {'L', 'O', 'B', 'R', 'E', 'C', '1', '\0'};

inline void write_records(const std::string& path, const RecordFile& f) {
  std::FILE* out = std::fopen(path.c_str(), "wb");
  if (!out) throw std::runtime_error("cannot open " + path);
  std::fwrite(kMagic, 1, 8, out);
  const auto nsym = static_cast<std::uint32_t>(f.symbols.size());
  std::fwrite(&nsym, sizeof nsym, 1, out);
  for (const auto& s : f.symbols) {
    char buf[8] = {' ', ' ', ' ', ' ', ' ', ' ', ' ', ' '};
    for (std::size_t i = 0; i < s.size() && i < 8; ++i) buf[i] = s[i];
    std::fwrite(buf, 1, 8, out);
  }
  const std::uint64_t n = f.records.size();
  std::fwrite(&n, sizeof n, 1, out);
  std::fwrite(f.records.data(), sizeof(Record), f.records.size(), out);
  std::fclose(out);
}

inline RecordFile read_records(const std::string& path) {
  std::FILE* in = std::fopen(path.c_str(), "rb");
  if (!in) throw std::runtime_error("cannot open " + path);
  RecordFile f;
  char magic[8];
  std::uint32_t nsym = 0;
  if (std::fread(magic, 1, 8, in) != 8 || std::string(magic, 8) != std::string(kMagic, 8) ||
      std::fread(&nsym, sizeof nsym, 1, in) != 1)
    throw std::runtime_error("bad record file " + path);
  for (std::uint32_t i = 0; i < nsym; ++i) {
    char buf[8];
    if (std::fread(buf, 1, 8, in) != 8) throw std::runtime_error("truncated " + path);
    std::string s(buf, 8);
    while (!s.empty() && s.back() == ' ') s.pop_back();
    f.symbols.push_back(s);
  }
  std::uint64_t n = 0;
  if (std::fread(&n, sizeof n, 1, in) != 1) throw std::runtime_error("truncated " + path);
  f.records.resize(n);
  if (std::fread(f.records.data(), sizeof(Record), n, in) != n)
    throw std::runtime_error("truncated " + path);
  std::fclose(in);
  return f;
}

// ---- the feed's own book ---------------------------------------------------------
class FeedBook {
 public:
  struct Entry {
    Side side;
    Price price;
    Qty qty;
    std::list<OrderId>::iterator pos;
  };

  bool add(OrderId id, Side s, Price p, Qty q) {
    if (orders_.count(id)) return false;
    auto& lvl = side(s)[p];
    lvl.push_back(id);
    orders_.emplace(id, Entry{s, p, q, std::prev(lvl.end())});
    return true;
  }
  // Reduce quantity in place (keeps priority); removes the order at zero.
  bool reduce(OrderId id, Qty by) {
    auto it = orders_.find(id);
    if (it == orders_.end() || it->second.qty < by) return false;
    it->second.qty -= by;
    if (it->second.qty == 0) remove(it);
    return true;
  }
  bool remove(OrderId id) {
    auto it = orders_.find(id);
    if (it == orders_.end()) return false;
    remove(it);
    return true;
  }
  const Entry* find(OrderId id) const {
    auto it = orders_.find(id);
    return it == orders_.end() ? nullptr : &it->second;
  }
  // Levels best-first, each with order ids in FIFO order.
  std::vector<std::pair<Price, std::vector<std::pair<OrderId, Qty>>>> levels(Side s) const {
    std::vector<std::pair<Price, std::vector<std::pair<OrderId, Qty>>>> out;
    auto emit = [&](const auto& kv) {
      std::vector<std::pair<OrderId, Qty>> ids;
      for (OrderId id : kv.second) ids.emplace_back(id, orders_.at(id).qty);
      out.emplace_back(kv.first, std::move(ids));
    };
    if (s == Side::Buy)
      for (auto it = bids_.rbegin(); it != bids_.rend(); ++it) emit(*it);
    else
      for (const auto& kv : asks_) emit(kv);
    return out;
  }
  std::size_t order_count() const { return orders_.size(); }

 private:
  using Levels = std::map<Price, std::list<OrderId>>;
  Levels& side(Side s) { return s == Side::Buy ? bids_ : asks_; }
  void remove(std::unordered_map<OrderId, Entry>::iterator it) {
    auto& levels = side(it->second.side);
    auto lvl = levels.find(it->second.price);
    lvl->second.erase(it->second.pos);
    if (lvl->second.empty()) levels.erase(lvl);
    orders_.erase(it);
  }
  Levels bids_, asks_;
  std::unordered_map<OrderId, Entry> orders_;
};

// ---- commands --------------------------------------------------------------------
enum class Kind : std::uint8_t {
  Add,      // A/F
  Cancel,   // D
  Reduce,   // X (partial cancel) and C (execution with price): modify down
  Execute,  // E: aggressive IOC that must hit `id`
  Replace,  // U: cancel `id` + add `id2`
};
constexpr int kKinds = 5;
inline const char* kind_name(Kind k) {
  static const char* names[] = {"add", "cancel", "reduce", "execute", "replace"};
  return names[static_cast<int>(k)];
}

struct Command {
  Kind kind;
  char src;  // original ITCH message type
  std::uint16_t book;
  Side side;  // Add/Replace: order side; Execute: aggressor side
  Price price;
  Qty qty;      // Add/Replace: size; Reduce: new remaining; Execute: shares
  OrderId id;   // order the command is about
  OrderId id2;  // Replace: new id; Execute: synthetic aggressor id
};

constexpr OrderId kSyntheticBit = OrderId(1) << 63;

// Converts records to commands. Keeps one FeedBook per symbol and applies each
// record to it after conversion, so it always reflects the feed's book.
class Converter {
 public:
  explicit Converter(std::size_t books) : feeds_(books) {}

  struct Stats {
    std::uint64_t unknown_ref = 0;  // E/C/X/D/U for a ref the feed never added
    std::uint64_t bad_qty = 0;      // reduce by more than remaining
  };

  // Appends 0 or 1 command for `r` and updates the feed book.
  bool convert(const Record& r, Command& out) {
    FeedBook& fb = feeds_.at(r.book);
    switch (r.type) {
      case 'A':
      case 'F': {
        const Side s = r.side == 'B' ? Side::Buy : Side::Sell;
        out = {Kind::Add, r.type, r.book, s, Price(r.price), r.shares, r.ref, 0};
        fb.add(r.ref, s, Price(r.price), r.shares);
        return true;
      }
      case 'D': {
        if (!fb.find(r.ref)) return miss();
        out = {Kind::Cancel, r.type, r.book, Side::Buy, 0, 0, r.ref, 0};
        fb.remove(r.ref);
        return true;
      }
      case 'X':
      case 'C': {
        const auto* e = fb.find(r.ref);
        if (!e) return miss();
        if (e->qty < r.shares) {
          ++stats.bad_qty;
          return false;
        }
        out = {Kind::Reduce, r.type, r.book, e->side, e->price, Qty(e->qty - r.shares), r.ref, 0};
        fb.reduce(r.ref, r.shares);
        return true;
      }
      case 'E': {
        const auto* e = fb.find(r.ref);
        if (!e) return miss();
        if (e->qty < r.shares) {
          ++stats.bad_qty;
          return false;
        }
        out = {Kind::Execute, r.type,   r.book, lob::opposite(e->side),
               e->price,      r.shares, r.ref,  kSyntheticBit | ++synthetic_};
        fb.reduce(r.ref, r.shares);
        return true;
      }
      case 'U': {
        const auto* e = fb.find(r.ref);
        if (!e) return miss();
        const Side s = e->side;
        out = {Kind::Replace, r.type, r.book, s, Price(r.price), r.shares, r.ref, r.new_ref};
        fb.remove(r.ref);
        fb.add(r.new_ref, s, Price(r.price), r.shares);
        return true;
      }
      default:
        return false;
    }
  }

  const FeedBook& feed(std::size_t book) const { return feeds_.at(book); }
  Stats stats;

 private:
  bool miss() {
    ++stats.unknown_ref;
    return false;
  }
  std::vector<FeedBook> feeds_;
  std::uint64_t synthetic_ = 0;
};

inline std::vector<Command> convert_all(const RecordFile& f, Converter::Stats* stats = nullptr) {
  Converter conv(f.symbols.size());
  std::vector<Command> cmds;
  cmds.reserve(f.records.size());
  Command c{};
  for (const Record& r : f.records)
    if (conv.convert(r, c)) cmds.push_back(c);
  if (stats) *stats = conv.stats;
  return cmds;
}

// Sends one command to an engine book.
template <class Book>
LOB_PROFILE_NOINLINE inline void apply(Book& book, const Command& c) {
  switch (c.kind) {
    case Kind::Add:
      book.add({c.id, c.side, lob::OrderType::Limit, c.price, c.qty, 0, 0, lob::StpMode::None});
      break;
    case Kind::Cancel:
      book.cancel(c.id);
      break;
    case Kind::Reduce:
      book.modify(c.id, c.price, c.qty);
      break;
    case Kind::Execute:
      book.add({c.id2, c.side, lob::OrderType::IOC, c.price, c.qty, 0, 0, lob::StpMode::None});
      break;
    case Kind::Replace:
      book.cancel(c.id);
      book.add({c.id2, c.side, lob::OrderType::Limit, c.price, c.qty, 0, 0, lob::StpMode::None});
      break;
  }
}

}  // namespace replay
