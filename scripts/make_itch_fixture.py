#!/usr/bin/env python3
"""Writes tests/data/fixture.itch: a tiny synthetic ITCH 5.0 stream that uses
every order-level message type the replay understands, for CI.

Scenario for symbol TST (an ignored symbol OTH is interleaved):
  * adds on both sides (A and F), including a sub-penny price
  * E executions at the head of the queue, X partial cancel, C execution
    with price, D delete, U replace
  * one "late" add whose reference number is lower than an order already
    resting at its price; Nasdaq ranks by reference (receipt), so its E
    execution is a mismatch explained by receipt-order priority
  * a Q cross message
"""
import struct
import sys

out = []
ts = [34_200_000_000_000]


def msg(body: bytes):
    out.append(struct.pack(">H", len(body)) + body)


def hdr(t, locate):
    ts[0] += 1000
    return t.encode() + struct.pack(">HH", locate, 0) + ts[0].to_bytes(6, "big")


def sym(s):
    return s.ljust(8).encode()


def R(locate, s):
    msg(hdr("R", locate) + sym(s) + b"Q" + b"N" + struct.pack(">I", 100) + b"N" + b"C" + b"  "
        + b"P" + b"N" + b"N" + b"1" + b"N" + struct.pack(">I", 0) + b"N")


def A(locate, ref, side, shares, s, price):
    msg(hdr("A", locate) + struct.pack(">Q", ref) + side.encode() + struct.pack(">I", shares)
        + sym(s) + struct.pack(">I", price))


def F(locate, ref, side, shares, s, price):
    msg(hdr("F", locate) + struct.pack(">Q", ref) + side.encode() + struct.pack(">I", shares)
        + sym(s) + struct.pack(">I", price) + b"MPID")


def E(locate, ref, shares, match):
    msg(hdr("E", locate) + struct.pack(">QIQ", ref, shares, match))


def C(locate, ref, shares, match, price):
    msg(hdr("C", locate) + struct.pack(">QIQ", ref, shares, match) + b"Y" + struct.pack(">I", price))


def X(locate, ref, shares):
    msg(hdr("X", locate) + struct.pack(">QI", ref, shares))


def D(locate, ref):
    msg(hdr("D", locate) + struct.pack(">Q", ref))


def U(locate, ref, new_ref, shares, price):
    msg(hdr("U", locate) + struct.pack(">QQII", ref, new_ref, shares, price))


def Q(locate, shares, s, price, match):
    msg(hdr("Q", locate) + struct.pack(">Q", shares) + sym(s) + struct.pack(">IQ", price, match) + b"O")


def S(code):  # system event, not decoded by the replay
    msg(hdr("S", 0) + code.encode())


S("O")
R(1, "TST")
R(2, "OTH")
A(1, 10, "B", 100, "TST", 1_000_000)
A(1, 11, "B", 50, "TST", 1_000_000)
A(2, 9000, "B", 100, "OTH", 2_000_000)
F(1, 12, "S", 200, "TST", 1_010_000)
A(1, 13, "S", 100, "TST", 1_010_500)  # sub-penny price
E(1, 10, 30, 1)
X(1, 10, 20)
C(1, 12, 50, 2, 1_010_000)
E(2, 9000, 100, 3)
U(1, 11, 20, 60, 1_000_100)
D(1, 13)
A(1, 30, "S", 10, "TST", 1_005_000)  # new best ask
A(1, 25, "S", 10, "TST", 1_005_000)  # published late: lower ref than order 30
Q(1, 500, "TST", 1_000_000, 4)
E(1, 25, 10, 5)  # Nasdaq executes 25 (earlier receipt) before 30
E(1, 20, 60, 6)
E(1, 10, 50, 7)
E(1, 30, 10, 8)
E(1, 12, 150, 9)
S("C")

path = sys.argv[1] if len(sys.argv) > 1 else "tests/data/fixture.itch"
with open(path, "wb") as f:
    f.write(b"".join(out))
print(f"wrote {len(out)} messages to {path}")
