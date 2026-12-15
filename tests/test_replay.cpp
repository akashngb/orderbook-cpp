// Replay pipeline on a small synthetic ITCH fixture (scripts/make_itch_fixture.py).
#include <gtest/gtest.h>

#include <cstdio>
#include <string>

#include "check.hpp"
#include "extract.hpp"

#ifndef LOB_FIXTURE_DIR
#error "LOB_FIXTURE_DIR must be defined"
#endif

namespace {

replay::RecordFile load_fixture() {
  const std::string path = std::string(LOB_FIXTURE_DIR) + "/fixture.itch";
  std::FILE* in = std::fopen(path.c_str(), "rb");
  EXPECT_NE(in, nullptr) << path;
  if (!in) return {};
  auto f = replay::extract(in, {"TST"});
  std::fclose(in);
  return f;
}

TEST(Replay, ExtractsOnlySelectedSymbol) {
  const auto f = load_fixture();
  ASSERT_EQ(f.symbols.size(), 1u);
  EXPECT_EQ(f.records.size(), 17u);  // 16 order messages + 1 cross
  for (const auto& r : f.records) EXPECT_EQ(r.book, 0);
  EXPECT_EQ(f.records.front().type, 'A');
  EXPECT_EQ(f.records.front().ref, 10u);
  EXPECT_EQ(f.records.front().price, 1'000'000u);
}

TEST(Replay, RecordFileRoundTrips) {
  const auto f = load_fixture();
  const std::string path = ::testing::TempDir() + "/fixture.bin";
  replay::write_records(path, f);
  const auto g = replay::read_records(path);
  EXPECT_EQ(g.symbols, f.symbols);
  ASSERT_EQ(g.records.size(), f.records.size());
  for (std::size_t i = 0; i < f.records.size(); ++i) {
    EXPECT_EQ(g.records[i].ref, f.records[i].ref);
    EXPECT_EQ(g.records[i].type, f.records[i].type);
  }
}

TEST(Replay, CheckerMatchesFeedAndExplainsLateAdd) {
  const auto f = load_fixture();
  replay::CheckOptions opt;
  opt.compare_every = 1;  // compare the full book after every command
  const auto rep = replay::Checker(f, opt).run();
  using K = replay::Kind;
  EXPECT_EQ(rep.commands, 16u);
  EXPECT_EQ(rep.by_kind[std::size_t(K::Add)], 6u);
  EXPECT_EQ(rep.by_kind[std::size_t(K::Cancel)], 1u);
  EXPECT_EQ(rep.by_kind[std::size_t(K::Reduce)], 2u);
  EXPECT_EQ(rep.by_kind[std::size_t(K::Execute)], 6u);
  EXPECT_EQ(rep.by_kind[std::size_t(K::Replace)], 1u);
  EXPECT_EQ(rep.crosses, 1u);
  EXPECT_EQ(rep.c_records, 1u);
  EXPECT_EQ(rep.book_mismatch, 0u);
  EXPECT_EQ(rep.crossed, 0u);
  EXPECT_EQ(rep.conv.unknown_ref, 0u);
  // The late add (ref 25 behind ref 30) is the only mismatch, and it is
  // explained by receipt-order priority.
  EXPECT_EQ(rep.exec_mismatch_receipt_priority, 1u);
  EXPECT_EQ(rep.exec_mismatch_other, 0u);
  EXPECT_EQ(rep.rebuilds, 1u);
  EXPECT_EQ(rep.unexplained_mismatches(), 0u);
  EXPECT_GT(rep.book_compares, 10u);
}

TEST(Replay, ConverterProducesEngineCommands) {
  const auto f = load_fixture();
  replay::Converter::Stats st;
  const auto cmds = replay::convert_all(f, &st);
  ASSERT_EQ(cmds.size(), 16u);
  // E on ref 10 becomes a sell IOC at the bid price for 30 shares.
  const auto& e = cmds[4];
  EXPECT_EQ(e.kind, replay::Kind::Execute);
  EXPECT_EQ(e.side, lob::Side::Sell);
  EXPECT_EQ(e.price, 1'000'000);
  EXPECT_EQ(e.qty, 30u);
  EXPECT_EQ(e.id, 10u);
  EXPECT_NE(e.id2 & replay::kSyntheticBit, 0u);
  // X on ref 10 (cancel 20 of 70) becomes modify down to 50.
  EXPECT_EQ(cmds[5].kind, replay::Kind::Reduce);
  EXPECT_EQ(cmds[5].qty, 50u);
}

}  // namespace
