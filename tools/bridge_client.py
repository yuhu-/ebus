#!/usr/bin/env python3
# Copyright (C) 2026 Roland Jax
# SPDX-License-Identifier: GPL-3.0-or-later

"""Wire-level transaction client for the eBUS byte-bridge TCP ports.

Submits one ZZ PB SB NN [Data] telegram over a regular (3333) or enhanced
(3335) bridge connection and verifies arbitration, echo, byte stuffing,
slave ACK and response CRC. Any telegram works: the default is the device
scan 08 07 04 00, reads and writes are just other byte sequences.

Works against any endpoint speaking the byte protocol: a real adapter,
the esp32-c3-internal-simulation firmware, or ebusproxy built with
EBUS_SIMULATION=ON (the scan-smoke CI job).
"""

import argparse
import datetime
import json
import socket
import sys
import time
from dataclasses import dataclass

DEFAULT_BODY = bytes.fromhex("08070400")
SYN = 0xAA
ESC = 0xA9

# When set, human-readable progress logging is suppressed (--json emits
# machine-readable records instead).
_QUIET = False


def log(message):
    if _QUIET:
        return
    print(
        f"{datetime.datetime.now().strftime('%H:%M:%S.%f')[:-3]} {message}",
        flush=True,
    )


# --- Pure protocol core (unit-tested; no I/O) --------------------------------


def crc8(data):
    """CRC over the byte-stuffed wire form (spec section 5)."""
    crc = 0
    for byte in data:
        for wire_byte in stuff(byte):
            for _ in range(8):
                crc = ((crc << 1) ^ (0x9B if crc & 0x80 else 0)) & 0xFF
            crc ^= wire_byte
    return crc


def stuff(value):
    """Wire bytes for one bus value after byte stuffing."""
    if value in (ESC, SYN):
        return (ESC, value - ESC)
    return (value,)


def unstuff(value, escaped=None):
    """Map a stuffed wire pair back to the bus value."""
    if value == SYN:
        raise RuntimeError("unexpected SYN in slave response")
    if value == ESC:
        if not isinstance(escaped, int) or escaped not in (0, 1):
            raise RuntimeError(f"invalid eBUS escape {escaped!r}")
        return ESC + escaped
    return value


def encode(command, value):
    """Enhanced-protocol pair for one command/value."""
    return bytes((0xC0 | (command << 2) | (value >> 6), 0x80 | (value & 0x3F)))


def decode_enhanced(first, second):
    """Inverse of encode(); raises ValueError on a malformed pair."""
    if first & 0xC0 != 0xC0:
        raise ValueError(f"invalid enhanced response prefix {first:02x}")
    if second & 0xC0 != 0x80:
        raise ValueError(f"invalid enhanced response suffix {second:02x}")
    command = (first >> 2) & 0x0F
    value = ((first & 3) << 6) | (second & 0x3F)
    return command, value


# --- Connection (socket I/O only) --------------------------------------------

ENHANCED_NAMES = {
    0: "reset",
    1: "received",
    2: "started",
    3: "info",
    10: "arbitration lost",
    11: "bus error",
    12: "host error",
}


class Connection:
    def __init__(self, sock, enhanced, timeout):
        self.sock = sock
        self.enhanced = enhanced
        self.timeout = timeout

    def send(self, value, start=False):
        wire = encode(2 if start else 1, value) if self.enhanced else bytes([value])
        log(
            f"> {value:02x}"
            + (" (arbitration)" if start else "")
            + (f" [TCP {wire.hex()}]" if self.enhanced else "")
        )
        self.sock.sendall(wire)

    def read_byte(self, deadline):
        remaining = deadline - time.monotonic()
        if remaining <= 0:
            raise TimeoutError("timed out waiting for bus data")
        self.sock.settimeout(remaining)
        data = self.sock.recv(1)
        if not data:
            raise ConnectionError("adapter closed the connection")
        return data[0]

    def receive(self, deadline):
        first = self.read_byte(deadline)
        if not self.enhanced or first < 0x80:
            log(f"< {first:02x}")
            return 1, first
        second = self.read_byte(deadline)
        command, value = decode_enhanced(first, second)
        log(
            f"< {value:02x} ({ENHANCED_NAMES.get(command, f'response {command:x}')}) "
            f"[TCP {first:02x}{second:02x}]"
        )
        if command in (11, 12):
            raise RuntimeError(
                f"adapter reported {ENHANCED_NAMES[command]}: {value:02x}"
            )
        return command, value

    def wait_syn(self, deadline):
        log("Waiting for SYN")
        while True:
            command, value = self.receive(deadline)
            if command == 10:
                raise RuntimeError(f"unexpected arbitration failure: {value:02x}")
            if command == 1 and value == SYN:
                return

    def wait_start(self, address, deadline):
        at_frame_start = True
        while True:
            command, value = self.receive(deadline)
            if self.enhanced:
                if command == 10:
                    return False
                if command == 2:
                    if value != address:
                        raise RuntimeError(
                            f"unexpected arbitration address {value:02x}"
                        )
                    return True
            elif value == SYN:
                at_frame_start = True
            elif at_frame_start:
                at_frame_start = False
                if value == address:
                    return True
                log("Bus busy; waiting for arbitration on a later SYN")

    def receive_data(self):
        deadline = time.monotonic() + self.timeout
        while True:
            command, value = self.receive(deadline)
            if command == 10:
                raise RuntimeError(f"unexpected arbitration failure: {value:02x}")
            if command == 1:
                return value

    def send_echoed(self, value):
        self.send(value)
        received = self.receive_data()
        if received != value:
            raise RuntimeError(f"echo mismatch: sent {value:02x}, got {received:02x}")

    def send_stuffed(self, value):
        for wire_byte in stuff(value):
            self.send_echoed(wire_byte)

    def receive_stuffed(self):
        value = self.receive_data()
        if value == ESC:
            return unstuff(value, self.receive_data())
        return unstuff(value)


# --- Transaction --------------------------------------------------------------


@dataclass
class TransactionResult:
    telegram: bytes
    response: bytes
    response_crc: int


def transaction(connection, source, body):
    telegram = bytes([source]) + body
    checksum = crc8(telegram)
    log(f"Telegram {telegram.hex()} CRC {checksum:02x}")
    deadline = time.monotonic() + connection.timeout
    connection.wait_syn(deadline)
    connection.send(telegram[0], start=True)
    while True:
        if connection.wait_start(telegram[0], deadline):
            break
        log("Arbitration lost; retrying after next SYN")
        connection.wait_syn(deadline)
        connection.send(telegram[0], start=True)
    log("Arbitration won; sending command")
    for value in telegram[1:] + bytes([checksum]):
        connection.send_stuffed(value)

    ack = connection.receive_data()
    if ack != 0:
        raise RuntimeError(f"expected slave ACK 00, received {ack:02x}")
    length = connection.receive_stuffed()
    response = bytes(connection.receive_stuffed() for _ in range(length))
    received_crc = connection.receive_stuffed()
    expected_crc = crc8(bytes([length]) + response)
    if received_crc != expected_crc:
        raise RuntimeError(
            f"slave CRC mismatch: received {received_crc:02x}, expected {expected_crc:02x}"
        )
    log(f"Slave response: {response.hex()} (CRC {received_crc:02x})")
    connection.send_echoed(0)
    connection.send_echoed(SYN)
    log("Transaction complete")
    return TransactionResult(telegram, response, received_crc)


# --- Argument parsing ---------------------------------------------------------


def hex_byte(value):
    try:
        byte = int(value, 16)
    except ValueError as error:
        raise argparse.ArgumentTypeError("must be a hexadecimal byte") from error
    if not 0 <= byte <= 0xFF:
        raise argparse.ArgumentTypeError("must be between 00 and ff")
    return byte


def hex_bytes(value):
    text = "".join(value.split())
    try:
        payload = bytes.fromhex(text)
    except ValueError as error:
        raise argparse.ArgumentTypeError(
            "must be hexadecimal bytes (whitespace-separated or joined)"
        ) from error
    if not payload:
        raise argparse.ArgumentTypeError("must not be empty")
    return payload


def telegram_body(value):
    try:
        body = bytes(int(token, 16) for token in value.split())
    except ValueError as error:
        raise argparse.ArgumentTypeError(
            "must be whitespace-separated hexadecimal bytes"
        ) from error
    if len(body) < 4:
        raise argparse.ArgumentTypeError("need at least ZZ PB SB NN (4 bytes)")
    if len(body) != 4 + body[3]:
        raise argparse.ArgumentTypeError(
            f"NN declares {body[3]} data bytes but {len(body) - 4} follow"
        )
    return body


# --- Runner -------------------------------------------------------------------


def run_once(host, port, enhanced, source, body, timeout):
    log(f"Connecting to {host}:{port}")
    with socket.create_connection((host, port), timeout) as sock:
        sock.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
        return transaction(Connection(sock, enhanced, timeout), source, body)


def main():
    global _QUIET
    parser = argparse.ArgumentParser(
        description=__doc__,
        epilog="Actively transmits on the eBUS using the chosen master "
        "address (default: 31).",
    )
    parser.add_argument("host", help="adapter hostname or IP address")
    parser.add_argument(
        "port", type=int, help="bridge port (3333: regular, 3335: enhanced)"
    )
    parser.add_argument(
        "--hex",
        type=telegram_body,
        default=DEFAULT_BODY,
        metavar="ZZ PB SB NN [Data]",
        help="telegram body without source address "
        "(default: 08 07 04 00, the device scan)",
    )
    parser.add_argument(
        "--source",
        type=hex_byte,
        default=0x31,
        help="source/arbitration address in hex (default: 31)",
    )
    parser.add_argument(
        "--expect",
        type=hex_bytes,
        metavar="HEX",
        help="fail unless the slave response equals this payload",
    )
    parser.add_argument(
        "--repeat",
        type=int,
        default=1,
        help="run the transaction N times, reconnecting each time (default: 1)",
    )
    parser.add_argument(
        "--enhanced",
        action="store_true",
        help="force enhanced framing (auto for port 3335)",
    )
    parser.add_argument(
        "--timeout",
        type=float,
        default=5.0,
        help="maximum seconds waiting for each response (default: 5)",
    )
    parser.add_argument(
        "--json",
        action="store_true",
        help="emit one JSON record per run on stdout instead of a progress log",
    )
    args = parser.parse_args()
    if not 0 < args.timeout < float("inf"):
        parser.error("--timeout must be a positive finite number")
    if args.repeat < 1:
        parser.error("--repeat must be at least 1")
    enhanced = args.enhanced or args.port == 3335
    _QUIET = args.json

    failures = 0
    records = []
    try:
        for run in range(args.repeat):
            if args.repeat > 1 and not args.json:
                log(f"Run {run + 1}/{args.repeat}")
            record = {"run": run + 1}
            try:
                started = time.monotonic()
                result = run_once(
                    args.host, args.port, enhanced, args.source, args.hex, args.timeout
                )
                record["elapsed_ms"] = round((time.monotonic() - started) * 1000, 1)
                if args.expect is not None and result.response != args.expect:
                    raise RuntimeError(
                        "expect mismatch: got "
                        f"{result.response.hex()}, want {args.expect.hex()}"
                    )
                record.update(
                    ok=True,
                    telegram=result.telegram.hex(),
                    response=result.response.hex(),
                )
            except (OSError, ValueError, RuntimeError) as error:
                record.update(ok=False, error=str(error))
                failures += 1
                if not args.json:
                    log(f"ERROR: {error}")
            records.append(record)
            if args.json:
                print(json.dumps(record, sort_keys=True), flush=True)
        if args.json:
            print(
                json.dumps(
                    {
                        "summary": True,
                        "total": args.repeat,
                        "failed": failures,
                    },
                    sort_keys=True,
                ),
                flush=True,
            )
        elif failures:
            log(f"{args.repeat - failures}/{args.repeat} runs passed")
        elif args.repeat > 1:
            log(f"all {args.repeat} runs passed")
        return 1 if failures else 0
    except KeyboardInterrupt:
        if args.json:
            print(
                json.dumps(
                    {"summary": True, "total": args.repeat, "failed": failures},
                    sort_keys=True,
                ),
                flush=True,
            )
        log("Interrupted")
        return 130


if __name__ == "__main__":
    sys.exit(main())
