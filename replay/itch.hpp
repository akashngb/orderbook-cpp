// Minimal Nasdaq TotalView-ITCH 5.0 parser for the order-level messages.
//
// The file format is a sequence of messages, each prefixed by a 2-byte
// big-endian length. Field offsets follow the ITCH 5.0 specification.
#pragma once

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace itch {

inline std::uint16_t be16(const unsigned char* p) {
  return static_cast<std::uint16_t>((p[0] << 8) | p[1]);
}
inline std::uint32_t be32(const unsigned char* p) {
  return (std::uint32_t(p[0]) << 24) | (std::uint32_t(p[1]) << 16) | (std::uint32_t(p[2]) << 8) |
         std::uint32_t(p[3]);
}
inline std::uint64_t be48(const unsigned char* p) {
  std::uint64_t v = 0;
  for (int i = 0; i < 6; ++i) v = (v << 8) | p[i];
  return v;
}
inline std::uint64_t be64(const unsigned char* p) {
  std::uint64_t v = 0;
  for (int i = 0; i < 8; ++i) v = (v << 8) | p[i];
  return v;
}

// Expected length of each message type we decode (0 = not decoded).
inline std::size_t expected_length(char type) {
  switch (type) {
    case 'R':
      return 39;
    case 'A':
      return 36;
    case 'F':
      return 40;
    case 'E':
      return 31;
    case 'C':
      return 36;
    case 'X':
      return 23;
    case 'D':
      return 19;
    case 'U':
      return 35;
    case 'Q':
      return 40;
    default:
      return 0;
  }
}

// One decoded order-level message. Fields not used by a type are zero.
struct Msg {
  char type = 0;  // R A F E C X D U Q
  std::uint16_t locate = 0;
  std::uint64_t ts = 0;       // ns since midnight
  std::uint64_t ref = 0;      // order reference (orig ref for U)
  std::uint64_t new_ref = 0;  // U only
  std::uint32_t shares = 0;   // A/F/U: order shares, E/C: executed, X: cancelled
  std::uint32_t price = 0;    // A/F/U: limit price, C: execution price (1e-4 $)
  char side = 0;              // A/F: 'B' or 'S'
  char printable = 0;         // C only; Q: cross type (O open, C close, H halt/IPO, I)
  char stock[9] = {};         // R/A/F: space-padded symbol, NUL-terminated
};

// Decode one message body (without the length prefix). Returns false for
// message types we do not decode or bodies of unexpected length.
inline bool decode(const unsigned char* p, std::size_t len, Msg& m) {
  const char type = static_cast<char>(p[0]);
  const std::size_t want = expected_length(type);
  if (want == 0 || len != want) return false;
  m = Msg{};
  m.type = type;
  m.locate = be16(p + 1);
  m.ts = be48(p + 5);
  switch (type) {
    case 'R':
      std::memcpy(m.stock, p + 11, 8);
      break;
    case 'A':
    case 'F':
      m.ref = be64(p + 11);
      m.side = static_cast<char>(p[19]);
      m.shares = be32(p + 20);
      std::memcpy(m.stock, p + 24, 8);
      m.price = be32(p + 32);
      break;
    case 'E':
      m.ref = be64(p + 11);
      m.shares = be32(p + 19);
      break;
    case 'C':
      m.ref = be64(p + 11);
      m.shares = be32(p + 19);
      m.printable = static_cast<char>(p[31]);
      m.price = be32(p + 32);
      break;
    case 'X':
      m.ref = be64(p + 11);
      m.shares = be32(p + 19);
      break;
    case 'D':
      m.ref = be64(p + 11);
      break;
    case 'U':
      m.ref = be64(p + 11);
      m.new_ref = be64(p + 19);
      m.shares = be32(p + 27);
      m.price = be32(p + 31);
      break;
    case 'Q':  // cross trade: shares(8) stock(8) price(4) match(8) cross type(1)
      m.shares = static_cast<std::uint32_t>(be64(p + 11));
      std::memcpy(m.stock, p + 19, 8);
      m.price = be32(p + 27);
      m.printable = static_cast<char>(p[39]);
      break;
    default:
      return false;
  }
  return true;
}

inline std::string trim_symbol(const char* s8) {
  std::string s(s8, strnlen(s8, 8));
  while (!s.empty() && s.back() == ' ') s.pop_back();
  return s;
}

// Streams length-prefixed messages from a FILE*, calling f(body, len) for
// each. Returns the number of messages read.
template <class F>
std::uint64_t for_each_message(std::FILE* in, F&& f) {
  std::vector<unsigned char> buf(1 << 22);
  std::size_t have = 0;
  std::uint64_t n = 0;
  for (;;) {
    const std::size_t got = std::fread(buf.data() + have, 1, buf.size() - have, in);
    have += got;
    std::size_t pos = 0;
    while (have - pos >= 2) {
      const std::size_t len = be16(buf.data() + pos);
      if (have - pos < 2 + len) break;
      f(buf.data() + pos + 2, len);
      ++n;
      pos += 2 + len;
    }
    std::memmove(buf.data(), buf.data() + pos, have - pos);
    have -= pos;
    if (got == 0) break;
  }
  return n;
}

}  // namespace itch
