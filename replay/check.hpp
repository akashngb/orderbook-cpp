// Cross-checks the engine against the ITCH feed (DESIGN.md §3).
//
// Every record is converted to an engine command and applied. Checks:
//  1. per-command event check: adds never trade, every E execution trades
//     exactly once against the named order for the named size, cancels and
//     reductions report the feed's quantities;
//  2. FeedBook comparison: periodically (and at the end) every level of the
//     engine book must equal the feed's book: price, order ids in FIFO
//     order, and quantities;
//  3. the engine book is never crossed.
// After a mismatch the engine book is rebuilt from the feed so one error does
// not cascade; rebuilds are counted.
#pragma once

#include <algorithm>
#include <array>
#include <cstdio>
#include <memory>
#include <optional>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

#include "lob/listener.hpp"
#include "lob/order_book.hpp"
#include "replay.hpp"

namespace replay {

struct CheckOptions {
  std::uint64_t compare_every = 1000;  // full-book compare of the touched book
  Price tick = 1;  // ITCH price units ($0.0001); sub-penny prices occur in the feed
  std::size_t max_examples = 10;
  std::string dump_path;  // if set, write one line per execute mismatch
};

struct CheckReport {
  std::uint64_t records = 0, commands = 0, book_compares = 0;
  std::array<std::uint64_t, kKinds> by_kind{};
  std::array<std::uint64_t, kKinds> event_mismatch{};
  std::uint64_t book_mismatch = 0, crossed = 0, rebuilds = 0;
  std::uint64_t c_records = 0;  // executions with price (crosses), applied as reductions
  std::uint64_t crosses = 0;    // Q messages (opening/closing/halt crosses)
  // E executions whose engine fill differed from the feed, split by whether the
  // order Nasdaq executed was the lowest order reference (earliest receipt) at
  // that price level in the engine. Nasdaq ranks by receipt, and some orders'
  // Add messages are published after orders received later; the engine ranks
  // by arrival of the Add, as a matching engine must.
  std::uint64_t exec_mismatch_receipt_priority = 0, exec_mismatch_other = 0;
  Converter::Stats conv{};
  std::vector<std::string> examples;

  std::uint64_t total_mismatches() const {
    std::uint64_t n = book_mismatch + crossed + conv.unknown_ref + conv.bad_qty;
    for (auto v : event_mismatch) n += v;
    return n;
  }
  // Mismatches not explained by receipt-order priority.
  std::uint64_t unexplained_mismatches() const {
    return total_mismatches() - exec_mismatch_receipt_priority;
  }
};

class Checker {
 public:
  using Book = lob::OrderBook<lob::RecordingListener>;

  Checker(const RecordFile& f, CheckOptions opt)
      : f_(f), opt_(std::move(opt)), conv_(f.symbols.size()), since_compare_(f.symbols.size()) {
    if (!opt_.dump_path.empty()) dump_ = std::fopen(opt_.dump_path.c_str(), "w");
    for (std::size_t i = 0; i < f.symbols.size(); ++i)
      books_.push_back(std::make_unique<Book>(rec_, lob::BookConfig{opt_.tick}));
  }

  ~Checker() {
    if (dump_) std::fclose(dump_);
  }
  Checker(const Checker&) = delete;
  Checker& operator=(const Checker&) = delete;

  CheckReport run() {
    Command c{};
    for (const Record& r : f_.records) {
      ++rep_.records;
      if (r.type == 'C') ++rep_.c_records;
      if (r.type == 'Q') {
        ++rep_.crosses;
        continue;
      }
      // Quantity in the feed before this record (for cancel checks).
      Qty before = 0;
      if (const auto* e = conv_.feed(r.book).find(r.ref)) before = e->qty;
      if (!conv_.convert(r, c)) continue;
      ++rep_.commands;
      ++rep_.by_kind.at(std::size_t(c.kind));
      Book& book = *books_[c.book];
      OrderId lowest_ref_at_level = 0;
      if (c.kind == Kind::Execute) {
        const Side resting = lob::opposite(c.side);
        const auto best = resting == Side::Buy ? book.best_bid() : book.best_ask();
        const auto q = book.orders_at(resting, c.price);
        // Only a level that is the best price can be explained by queue order.
        if (!q.empty() && best == c.price)
          lowest_ref_at_level = std::min_element(q.begin(), q.end(), [](auto& a, auto& b) {
                                  return a.id < b.id;
                                })->id;
      }
      rec_.clear();
      apply(book, c);
      bool bad = !events_ok(c, before);
      if (bad) {
        ++rep_.event_mismatch.at(std::size_t(c.kind));
        if (c.kind == Kind::Execute) {
          if (lowest_ref_at_level == c.id)
            ++rep_.exec_mismatch_receipt_priority;
          else
            ++rep_.exec_mismatch_other;
          if (dump_) dump_mismatch(r, c);
        }
        example(r, c, "unexpected events");
      }
      const auto bb = book.best_bid();
      const auto ba = book.best_ask();
      if (bb && ba && *bb >= *ba) {
        ++rep_.crossed;
        bad = true;
        example(r, c, "engine book crossed");
      }
      // A command that already mismatched is followed by a rebuild, not a compare.
      if (!bad && ++since_compare_[c.book] >= opt_.compare_every) {
        since_compare_[c.book] = 0;
        if (!compare(c.book)) {
          bad = true;
          example(r, c, "book differs from feed");
        }
      }
      if (bad) rebuild(c.book);
    }
    for (std::size_t b = 0; b < books_.size(); ++b)
      if (!compare(static_cast<std::uint16_t>(b))) {
        rep_.examples.push_back("final book differs from feed for " + f_.symbols[b]);
      }
    rep_.conv = conv_.stats;
    return rep_;
  }

 private:
  bool events_ok(const Command& c, Qty before) const {
    using T = lob::Event::Type;
    const auto& ev = rec_.events;
    auto is = [&](std::size_t i, T t, OrderId id) {
      return i < ev.size() && ev[i].type == t && ev[i].id == id;
    };
    switch (c.kind) {
      case Kind::Add:
        return ev.size() == 1 && is(0, T::Accept, c.id);
      case Kind::Cancel:
        return ev.size() == 1 && is(0, T::Cancel, c.id) && ev[0].qty == before;
      case Kind::Reduce:
        if (c.qty == 0) return ev.size() == 1 && is(0, T::Cancel, c.id) && ev[0].qty == before;
        return ev.size() == 1 && is(0, T::Modify, c.id) && ev[0].qty == c.qty &&
               ev[0].price == c.price;
      case Kind::Execute:
        return ev.size() == 2 && is(0, T::Accept, c.id2) && is(1, T::Trade, c.id2) &&
               ev[1].other == c.id && ev[1].qty == c.qty && ev[1].price == c.price;
      case Kind::Replace:
        return ev.size() == 2 && is(0, T::Cancel, c.id) && ev[0].qty == before &&
               is(1, T::Accept, c.id2);
    }
    return false;
  }

  bool compare(std::uint16_t b) {
    ++rep_.book_compares;
    const FeedBook& fb = conv_.feed(b);
    const Book& book = *books_[b];
    std::ostringstream why;
    if (book.order_count() != fb.order_count())
      why << "order_count engine=" << book.order_count() << " feed=" << fb.order_count() << "; ";
    for (Side s : {Side::Buy, Side::Sell}) {
      const char* sn = s == Side::Buy ? "bid" : "ask";
      const auto feed_levels = fb.levels(s);
      const auto eng_levels = book.depth(s, SIZE_MAX);
      if (feed_levels.size() != eng_levels.size())
        why << sn << " levels engine=" << eng_levels.size() << " feed=" << feed_levels.size()
            << "; ";
      const std::size_t n = std::min(feed_levels.size(), eng_levels.size());
      for (std::size_t i = 0; i < n && why.tellp() == 0; ++i) {
        const Price px = feed_levels[i].first;
        if (px != eng_levels[i].price) {
          why << sn << " level " << i << " price engine=" << eng_levels[i].price << " feed=" << px
              << "; ";
          break;
        }
        const auto orders = book.orders_at(s, px);
        const auto& ids = feed_levels[i].second;
        if (orders.size() != ids.size()) {
          why << sn << " px=" << px << " count engine=" << orders.size() << " feed=" << ids.size()
              << "; ";
          break;
        }
        for (std::size_t k = 0; k < ids.size(); ++k)
          if (orders[k].id != ids[k].first || orders[k].displayed != ids[k].second) {
            why << sn << " px=" << px << " pos " << k << " engine=" << orders[k].id << "/"
                << orders[k].displayed << " feed=" << ids[k].first << "/" << ids[k].second << "; ";
            break;
          }
      }
    }
    const bool ok = why.tellp() == 0;
    if (!ok) {
      ++rep_.book_mismatch;
      if (rep_.examples.size() < opt_.max_examples)
        rep_.examples.push_back(f_.symbols[b] + " diff: " + why.str());
    }
    return ok;
  }

  void rebuild(std::uint16_t b) {
    ++rep_.rebuilds;
    books_[b] = std::make_unique<Book>(rec_, lob::BookConfig{opt_.tick});
    for (Side s : {Side::Buy, Side::Sell})
      for (const auto& lvl : conv_.feed(b).levels(s))
        for (const auto& [id, qty] : lvl.second)
          books_[b]->add({id, s, lob::OrderType::Limit, lvl.first, qty, 0, 0, lob::StpMode::None});
  }

  void dump_mismatch(const Record& r, const Command& c) {
    // symbol ts feed_ref feed_qty engine_fills(resting:qty,...) feed_fifo_position
    std::fprintf(dump_, "%s %llu %llu %u ", f_.symbols[r.book].c_str(),
                 static_cast<unsigned long long>(r.ts), static_cast<unsigned long long>(c.id),
                 c.qty);
    for (const auto& e : rec_.events)
      if (e.type == lob::Event::Type::Trade)
        std::fprintf(dump_, "%llu:%u,", static_cast<unsigned long long>(e.other), e.qty);
    std::fprintf(dump_, "\n");
  }

  void example(const Record& r, const Command& c, const char* what) {
    if (rep_.examples.size() >= opt_.max_examples) return;
    std::ostringstream os;
    os << what << ": " << f_.symbols[r.book] << " ts=" << r.ts << " itch=" << r.type
       << " ref=" << r.ref << " cmd=" << kind_name(c.kind) << " px=" << c.price << " qty=" << c.qty
       << " events=[";
    for (const auto& e : rec_.events) os << e << ' ';
    os << ']';
    rep_.examples.push_back(os.str());
  }

  const RecordFile& f_;
  CheckOptions opt_;
  Converter conv_;
  lob::RecordingListener rec_;
  std::vector<std::unique_ptr<Book>> books_;
  std::vector<std::uint64_t> since_compare_;
  std::FILE* dump_ = nullptr;
  CheckReport rep_;
};

inline std::string format_report(const RecordFile& f, const CheckReport& r) {
  std::ostringstream os;
  os << "symbols:";
  for (const auto& s : f.symbols) os << ' ' << s;
  os << "\nrecords: " << r.records << "\ncommands: " << r.commands << '\n';
  for (int k = 0; k < kKinds; ++k)
    os << "  " << kind_name(Kind(k)) << ": " << r.by_kind[k]
       << "  event_mismatches: " << r.event_mismatch[k] << '\n';
  os << "C (execution with price) records applied as reductions: " << r.c_records << '\n'
     << "unknown order refs: " << r.conv.unknown_ref << '\n'
     << "reductions larger than remaining: " << r.conv.bad_qty << '\n'
     << "full-book comparisons: " << r.book_compares << "  mismatches: " << r.book_mismatch << '\n'
     << "crossed engine book: " << r.crossed << '\n'
     << "rebuilds after mismatch: " << r.rebuilds << '\n'
     << "cross (Q) messages: " << r.crosses << '\n'
     << "execute mismatches explained by receipt-order priority (Nasdaq executed the\n"
     << "  lowest-reference order at the level): " << r.exec_mismatch_receipt_priority << '\n'
     << "execute mismatches not explained: " << r.exec_mismatch_other << '\n'
     << "TOTAL MISMATCHES: " << r.total_mismatches() << '\n'
     << "UNEXPLAINED MISMATCHES: " << r.unexplained_mismatches() << '\n';
  for (const auto& e : r.examples) os << "  example: " << e << '\n';
  return os.str();
}

}  // namespace replay
