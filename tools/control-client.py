#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-only
#
# Eigind Score, control channel client. Sends one request to a running app started
# with --control PORT and prints the reply line. Standard library only.
#
# usage: control-client.py PORT METHOD [JSON_PARAMS] [--token T | --token-file F]
#
# The token is taken from --token, then --token-file, then EIGIND_SCORE_CONTROL_TOKEN.
# Exit status: 0 when the reply has "ok": true, 1 otherwise, 2 for usage errors.

import argparse
import json
import os
import socket
import sys

ENV_TOKEN = "EIGIND_SCORE_CONTROL_TOKEN"
MAX_REPLY_BYTES = 512 * 1024 * 1024


def read_token(args):
    if args.token is not None:
        return args.token.strip()
    if args.token_file is not None:
        with open(args.token_file, "r", encoding="utf-8") as handle:
            return handle.read().strip()
    return os.environ.get(ENV_TOKEN, "").strip()


def main(argv):
    parser = argparse.ArgumentParser(description="Send one request to Eigind Score's control channel.")
    parser.add_argument("port", type=int, help="the port the app listens on (--control PORT)")
    parser.add_argument("method", help="for example app.ping, project.info, action.dispatch")
    parser.add_argument("params", nargs="?", default="{}", help="the params as a JSON object (default {})")
    group = parser.add_mutually_exclusive_group()
    group.add_argument("--token", help="the control token")
    group.add_argument("--token-file", help="a file holding the control token")
    parser.add_argument("--timeout", type=float, default=120.0, help="seconds to wait for the reply (default 120)")
    args = parser.parse_args(argv)

    try:
        params = json.loads(args.params)
    except json.JSONDecodeError as error:
        print("params are not valid JSON: %s" % error, file=sys.stderr)
        return 2
    if not isinstance(params, dict):
        print("params must be a JSON object", file=sys.stderr)
        return 2

    token = read_token(args)
    if not token:
        print("no token: give --token, --token-file or set %s" % ENV_TOKEN, file=sys.stderr)
        return 2

    request = {"id": 1, "method": args.method, "params": params, "token": token}
    line = (json.dumps(request) + "\n").encode("utf-8")

    with socket.create_connection(("127.0.0.1", args.port), timeout=args.timeout) as sock:
        sock.sendall(line)
        buffer = b""
        while b"\n" not in buffer:
            chunk = sock.recv(65536)
            if not chunk:
                break
            buffer += chunk
            if len(buffer) > MAX_REPLY_BYTES:
                print("reply too large", file=sys.stderr)
                return 1

    text = buffer.split(b"\n", 1)[0].decode("utf-8", "replace")
    if not text:
        print("the app closed the connection without a reply", file=sys.stderr)
        return 1

    try:
        reply = json.loads(text)
    except json.JSONDecodeError:
        print(text)
        return 1

    print(json.dumps(reply, indent=2, ensure_ascii=False))
    return 0 if reply.get("ok") else 1


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
