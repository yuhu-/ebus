#!/usr/bin/env python3
# Copyright (C) 2026 Roland Jax
# SPDX-License-Identifier: GPL-3.0-or-later

"""Reference client for the eBUS full-telegram TCP interface.

Examples:
  python3 telegram_client.py --host esp-ebus.local "15 07 04 00"
  python3 telegram_client.py --host 192.0.2.10 15070400 fe070400
  python3 telegram_client.py --interactive

The listener is request/response rather than a passive bus tap. Each printed
JSON result contains the completed master telegram and, for master/slave
transactions, the slave response.
"""

import argparse
import json
import socket
import sys
from typing import Iterable


def canonicalize_telegram(text: str) -> str:
    try:
        payload = bytes.fromhex(text)
    except ValueError as error:
        raise ValueError(f"telegram is not valid hexadecimal: {error}") from error
    if not payload:
        raise ValueError("telegram must not be empty")
    return payload.hex()


def exchange(sock: socket.socket, response_file, text: str) -> None:
    telegram = canonicalize_telegram(text)
    sock.sendall(telegram.encode("ascii") + b"\n")
    response_line = response_file.readline()
    if not response_line:
        raise ConnectionError("telegram listener closed the connection")
    try:
        response = json.loads(response_line)
    except json.JSONDecodeError as error:
        raise ValueError(f"listener returned invalid JSON: {error}") from error
    print(json.dumps(response, indent=2, sort_keys=True))


def run(host: str, port: int, timeout: float, telegrams: Iterable[str],
        interactive: bool) -> None:
    with socket.create_connection((host, port), timeout=timeout) as sock:
        sock.settimeout(timeout)
        with sock.makefile("r", encoding="utf-8") as response_file:
            for telegram in telegrams:
                exchange(sock, response_file, telegram)
            if interactive:
                while True:
                    try:
                        text = input("telegram> ").strip()
                    except EOFError:
                        break
                    if text.lower() in {"q", "quit", "exit"}:
                        break
                    if not text:
                        continue
                    exchange(sock, response_file, text)


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--host", default="esp-ebus.local",
                        help="listener hostname or IP (default: esp-ebus.local)")
    parser.add_argument("--port", type=int, default=3336,
                        help="listener port (default: 3336)")
    parser.add_argument("--timeout", type=float, default=10.0,
                        help="connect/response timeout in seconds")
    parser.add_argument("--interactive", action="store_true",
                        help="send telegrams interactively over one connection")
    parser.add_argument("telegrams", nargs="*",
                        help="telegram hex strings, each sent as one request")
    args = parser.parse_args()

    if args.port < 1 or args.port > 65535:
        parser.error("--port must be between 1 and 65535")
    if args.timeout <= 0:
        parser.error("--timeout must be positive")
    if args.interactive and args.telegrams:
        parser.error("provide telegrams or --interactive, not both")
    if not args.interactive and not args.telegrams:
        parser.error("provide at least one telegram or use --interactive")

    try:
        run(args.host, args.port, args.timeout, args.telegrams,
            args.interactive)
    except (OSError, ValueError, ConnectionError) as error:
        print(f"telegram client: {error}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
