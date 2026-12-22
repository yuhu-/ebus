#!/usr/bin/env python3
# Copyright (C) 2026 Roland Jax
# SPDX-License-Identifier: GPL-3.0-or-later
"""Unit tests for the pure protocol core of tools/bridge_client.py."""

import pathlib
import sys
import unittest

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parents[1]))

import bridge_client as bc


def reference_crc8(wire_bytes):
    """Table-driven reference mirroring the library's calcCRC (protocol_math.hpp).

    The eBUS CRC xors each byte in *after* running the polynomial shifts,
    which differs from the textbook MSB-first formulation; a bit-loop with
    the wrong order would silently disagree with the wire.
    """
    table = []
    for index in range(256):
        crc = index
        for _ in range(8):
            crc = ((crc << 1) ^ 0x9B) & 0xFF if crc & 0x80 else (crc << 1) & 0xFF
        table.append(crc)
    crc = 0
    for byte in wire_bytes:
        crc = table[crc] ^ byte
    return crc


class CrcTests(unittest.TestCase):
    def test_known_vectors(self):
        # 31 08 07 04 00 is the device scan telegram; its CRC is d1, and
        # the EHP00 identification answer observed live carries ea over
        # its NN + payload — both anchor the implementation to the wire.
        self.assertEqual(bc.crc8(bytes.fromhex("3108070400")), 0xD1)
        self.assertEqual(bc.crc8(bytes.fromhex("0ab5454850303004167201")), 0xEA)

    def test_matches_reference_on_plain_data(self):
        for data in (
            b"",
            b"\x00",
            b"\xff",
            bytes(range(32)),
            bytes.fromhex("10b5090124"),
        ):
            self.assertEqual(bc.crc8(data), reference_crc8(data))

    def test_crc_folds_byte_stuffing(self):
        # Spec section 5: the CRC runs over the expanded wire sequence, so
        # SYN/ESC bytes inside the payload must contribute as stuffed pairs.
        for data in (b"\xaa", b"\xa9", b"\x31\xaa\x07", b"\xa9\xa9\xaa"):
            expanded = []
            for byte in data:
                expanded.extend(bc.stuff(byte))
            self.assertEqual(bc.crc8(data), reference_crc8(expanded))


class StuffingTests(unittest.TestCase):
    def test_plain_bytes_pass_through(self):
        for value in (0x00, 0x42, 0xA8, 0xAB, 0xFF):
            self.assertEqual(bc.stuff(value), (value,))

    def test_syn_and_esc_are_escaped(self):
        self.assertEqual(bc.stuff(bc.SYN), (0xA9, 0x01))
        self.assertEqual(bc.stuff(bc.ESC), (0xA9, 0x00))

    def test_unstuff_roundtrip(self):
        for value in (0x00, 0x42, 0xA9, 0xAA, 0xFF):
            wire = bc.stuff(value)
            escaped = wire[1] if len(wire) == 2 else None
            self.assertEqual(bc.unstuff(wire[0], escaped), value)

    def test_unstuff_rejects_syn(self):
        with self.assertRaises(RuntimeError):
            bc.unstuff(bc.SYN)

    def test_unstuff_rejects_invalid_escape(self):
        for bad in (None, 2, 0xFF):
            with self.assertRaises(RuntimeError):
                bc.unstuff(bc.ESC, bad)


class EnhancedFramingTests(unittest.TestCase):
    def test_known_pairs(self):
        # Decoded from a live enhanced session: c8b1 = start/31, c6aa = ack/SYN.
        self.assertEqual(bc.encode(2, 0x31), bytes.fromhex("c8b1"))
        self.assertEqual(bc.encode(1, 0xAA), bytes.fromhex("c6aa"))
        self.assertEqual(bc.decode_enhanced(0xC8, 0xB1), (2, 0x31))
        self.assertEqual(bc.decode_enhanced(0xC6, 0xAA), (1, 0xAA))

    def test_roundtrip(self):
        for command in range(13):
            for value in (0x00, 0x01, 0x31, 0x7F, 0xAA, 0xFF):
                pair = bc.encode(command, value)
                self.assertEqual(bc.decode_enhanced(pair[0], pair[1]), (command, value))

    def test_malformed_pairs_rejected(self):
        with self.assertRaises(ValueError):
            bc.decode_enhanced(0x00, 0xAA)  # prefix not 11xxxxxx
        with self.assertRaises(ValueError):
            bc.decode_enhanced(0xC6, 0x00)  # suffix not 10xxxxxx


class ArgumentParsingTests(unittest.TestCase):
    def test_telegram_body_accepts_valid(self):
        self.assertEqual(bc.telegram_body("08 07 04 00"), bytes.fromhex("08070400"))
        self.assertEqual(
            bc.telegram_body("b5 09 03 02 1a 2b"), bytes.fromhex("b50903021a2b")
        )

    def test_telegram_body_rejects_nn_mismatch(self):
        import argparse

        with self.assertRaises(argparse.ArgumentTypeError):
            bc.telegram_body("08 07 04 01")  # NN says 1 byte, none follow
        with self.assertRaises(argparse.ArgumentTypeError):
            bc.telegram_body("08 07")  # shorter than ZZ PB SB NN

    def test_hex_byte(self):
        self.assertEqual(bc.hex_byte("31"), 0x31)
        import argparse

        for bad in ("100", "zz", ""):
            with self.assertRaises(argparse.ArgumentTypeError):
                bc.hex_byte(bad)

    def test_hex_bytes(self):
        self.assertEqual(bc.hex_bytes("b5 45 48"), bytes.fromhex("b54548"))
        self.assertEqual(bc.hex_bytes("b54548"), bytes.fromhex("b54548"))
        import argparse

        for bad in ("xyz", ""):
            with self.assertRaises(argparse.ArgumentTypeError):
                bc.hex_bytes(bad)


if __name__ == "__main__":
    unittest.main()
