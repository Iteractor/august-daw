#!/usr/bin/env python3
"""Tiny stdlib-only JSON-RPC client for the August DAW MCP TCP server.

August's live-session MCP transport is newline-delimited JSON on TCP (not HTTP).
Enable it in August: Settings -> MCP -> allow local clients; the default port is
8723, but check the port shown in Settings (many setups use 1313).

Examples:
  python scripts/august_mcp.py --port 1313 ping
  python scripts/august_mcp.py --port 1313 tools
  python scripts/august_mcp.py --port 1313 help
  python scripts/august_mcp.py --port 1313 call project_get_summary
  python scripts/august_mcp.py --port 1313 call note_add '{"clip_id": 3, "pitch": 60, "start_beat": 0}'
  python scripts/august_mcp.py --port 1313 call mix_set_param args.json

Set AUGUST_MCP_HOST / AUGUST_MCP_PORT instead of passing --host/--port.
"""
from __future__ import annotations

import argparse
import json
import os
import socket
import sys
from typing import Any


class McpError(RuntimeError):
    pass


class Client:
    def __init__(self, host: str, port: int, timeout: float) -> None:
        self.sock = socket.create_connection((host, port), timeout=timeout)
        self.sock.settimeout(timeout)
        self.rfile = self.sock.makefile("rb")
        self.next_id = 1

    def close(self) -> None:
        try:
            self.rfile.close()
        finally:
            self.sock.close()

    def _send(self, obj: dict[str, Any]) -> None:
        data = (json.dumps(obj, ensure_ascii=False, separators=(",", ":")) + "\n").encode("utf-8")
        self.sock.sendall(data)

    def notify(self, method: str, params: dict[str, Any] | None = None) -> None:
        msg: dict[str, Any] = {"jsonrpc": "2.0", "method": method}
        if params is not None:
            msg["params"] = params
        self._send(msg)

    def request(self, method: str, params: dict[str, Any] | None = None) -> Any:
        request_id = self.next_id
        self.next_id += 1
        msg: dict[str, Any] = {"jsonrpc": "2.0", "id": request_id, "method": method}
        if params is not None:
            msg["params"] = params
        self._send(msg)
        while True:
            line = self.rfile.readline()
            if not line:
                raise McpError("connection closed by August")
            line = line.strip()
            if not line:
                continue
            try:
                reply = json.loads(line.decode("utf-8", errors="replace"))
            except json.JSONDecodeError:
                continue  # some builds log to stdout; ignore non JSON lines
            if not isinstance(reply, dict):
                continue
            if reply.get("id") != request_id:
                continue  # server notification or unrelated response
            if "error" in reply and reply["error"] is not None:
                err = reply["error"]
                raise McpError(err.get("message", str(err)) if isinstance(err, dict) else str(err))
            return reply.get("result")

    def handshake(self) -> dict[str, Any]:
        result = self.request(
            "initialize",
            {
                "protocolVersion": "2024-11-05",
                "capabilities": {},
                "clientInfo": {"name": "august-mcp-skill", "version": "1.0.0"},
            },
        )
        self.notify("notifications/initialized", {})
        return result if isinstance(result, dict) else {}

    def tools(self) -> list[dict[str, Any]]:
        result = self.request("tools/list", {})
        tools = result.get("tools", []) if isinstance(result, dict) else []
        return [t for t in tools if isinstance(t, dict)]

    def call(self, name: str, arguments: dict[str, Any]) -> Any:
        return self.request("tools/call", {"name": name, "arguments": arguments})


def extract_text(result: Any) -> str:
    """MCP tools/call result -> readable text, preserving structured JSON when possible."""
    if not isinstance(result, dict):
        return json.dumps(result, ensure_ascii=False, indent=2)
    content = result.get("content")
    if isinstance(content, list):
        parts = []
        for item in content:
            if isinstance(item, dict) and item.get("type") == "text":
                text = str(item.get("text", ""))
                try:
                    parsed = json.loads(text)
                    return json.dumps(parsed, ensure_ascii=False, indent=2)
                except Exception:
                    parts.append(text)
        if parts:
            return "\n".join(parts)
    return json.dumps(result, ensure_ascii=False, indent=2)


def parse_args(args: list[str]) -> dict[str, Any]:
    if not args or args == ["-"]:
        raw = sys.stdin.read()
    elif len(args) == 1:
        raw = args[0]
        if os.path.isfile(raw):
            with open(raw, "r", encoding="utf-8-sig") as f:
                raw = f.read()
    else:
        raise McpError("pass arguments as one JSON string, a JSON file, or '-' for stdin")
    if not raw.strip():
        return {}
    value = json.loads(raw)
    if not isinstance(value, dict):
        raise McpError("tool arguments must be a JSON object")
    return value


def main(argv: list[str] | None = None) -> int:
    try:
        sys.stdout.reconfigure(encoding="utf-8")
    except Exception:
        pass
    parser = argparse.ArgumentParser(description="August DAW MCP TCP client (one-line JSON-RPC)")
    parser.add_argument("--host", default=os.environ.get("AUGUST_MCP_HOST", "127.0.0.1"))
    parser.add_argument("--port", type=int, default=int(os.environ.get("AUGUST_MCP_PORT", "8723")))
    parser.add_argument("--timeout", type=float, default=20.0)
    sub = parser.add_subparsers(dest="command", required=True)
    sub.add_parser("ping", help="initialize + MCP ping")
    sub.add_parser("tools", help="initialize + tools/list (name + short description)")
    sub.add_parser("help", help="initialize + tools/call server_help")
    p = sub.add_parser("call", help="initialize + tools/call <tool> [JSON]")
    p.add_argument("tool")
    p.add_argument("args", nargs="*")
    ns = parser.parse_args(argv)

    # The app default is 8723, but many existing setups use 1313 (as in the
    # examples here). If the port was not chosen explicitly, try both.
    candidates = [ns.port]
    raws = argv if argv is not None else sys.argv[1:]
    explicit_port = any(a == "--port" or a.startswith("--port=") for a in raws)
    if not explicit_port and "AUGUST_MCP_PORT" not in os.environ and ns.port == 8723:
        candidates.append(1313)
    client = None
    connect_error: OSError | None = None
    for port in candidates:
        try:
            client = Client(ns.host, port, ns.timeout)
            break
        except OSError as e:
            connect_error = e
    if client is None:
        raise connect_error if connect_error is not None else McpError("cannot connect")
    try:
        init = client.handshake()
        if ns.command == "ping":
            result = client.request("ping", {})
            print(json.dumps(result, ensure_ascii=False))
            return 0
        if ns.command == "tools":
            for t in client.tools():
                desc = str(t.get("description", "")).strip().splitlines()
                print(f"{t.get('name', '?')}: {desc[0] if desc else ''}")
            return 0
        if ns.command == "help":
            result = client.call("server_help", {})
        elif ns.command == "call":
            result = client.call(ns.tool, parse_args(ns.args))
        else:
            raise McpError("unknown command")
        print(extract_text(result))
        if isinstance(result, dict) and result.get("isError"):
            return 1
        return 0
    except (OSError, McpError, json.JSONDecodeError) as e:
        print(f"august-mcp error: {e}", file=sys.stderr)
        if isinstance(e, OSError):
            print("Is August running and MCP enabled in Settings -> MCP? Check host/port.", file=sys.stderr)
        return 2
    finally:
        client.close()


if __name__ == "__main__":
    raise SystemExit(main())
