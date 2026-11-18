#!/usr/bin/env python3
"""End-to-end Model Context Protocol (MCP) JSON-RPC 2.0 test client for Baccan Studio (M5, QA-5).

Validates:
  1. JSON-RPC 2.0 handshake (`initialize`, `resources/list`, `tools/list`)
  2. Creating an Instrument Track + Aux Reverb Track + Send routing
  3. Writing a chord progression via `clip_create_midi`, tweaking synth parameters & mixer strip
  4. Starting playback via `transport_set_state`
  5. Inspecting state via all 4 MCP Resources (`baccan://project/summary`, `baccan://tracks/{id}`,
     `baccan://plugins/{id}/parameters`, `baccan://mixer/routing`)
  6. Undoing every AI mutation via `CommandBus` (`command_undo`) and redoing (`command_redo`)
"""

from __future__ import annotations

import argparse
import json
import socket
import subprocess
import sys
from typing import Any


class McpTransport:
    def request(self, method: str, params: dict[str, Any] | None = None) -> dict[str, Any]:
        raise NotImplementedError

    def close(self) -> None:
        pass


class UnixSocketTransport(McpTransport):
    def __init__(self, sock_path: str) -> None:
        self._sock = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        self._sock.settimeout(5.0)
        self._sock.connect(sock_path)
        self._file = self._sock.makefile("r", encoding="utf-8")
        self._next_id = 1

    def request(self, method: str, params: dict[str, Any] | None = None) -> dict[str, Any]:
        req = {
            "jsonrpc": "2.0",
            "id": self._next_id,
            "method": method,
            "params": params or {},
        }
        self._next_id += 1
        payload = json.dumps(req) + "\n"
        self._sock.sendall(payload.encode("utf-8"))
        line = self._file.readline()
        if not line:
            raise RuntimeError("EOF from MCP Unix socket")
        return json.loads(line)

    def close(self) -> None:
        self._file.close()
        self._sock.close()


class StdioSubprocessTransport(McpTransport):
    def __init__(self, binary_path: str) -> None:
        self._proc = subprocess.Popen(
            [binary_path, "--mcp-stdio"],
            stdin=subprocess.PIPE,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            text=True,
        )
        self._next_id = 1

    def request(self, method: str, params: dict[str, Any] | None = None) -> dict[str, Any]:
        assert self._proc.stdin is not None and self._proc.stdout is not None
        req = {
            "jsonrpc": "2.0",
            "id": self._next_id,
            "method": method,
            "params": params or {},
        }
        self._next_id += 1
        self._proc.stdin.write(json.dumps(req) + "\n")
        self._proc.stdin.flush()
        line = self._proc.stdout.readline()
        if not line:
            stderr_out = self._proc.stderr.read() if self._proc.stderr else ""
            raise RuntimeError(f"EOF from baccan-studio --mcp-stdio: {stderr_out}")
        return json.loads(line)

    def close(self) -> None:
        if self._proc.stdin:
            self._proc.stdin.close()
        self._proc.wait(timeout=5.0)


def call_tool(client: McpTransport, name: str, arguments: dict[str, Any]) -> dict[str, Any]:
    resp = client.request("tools/call", {"name": name, "arguments": arguments})
    if "error" in resp:
        raise AssertionError(f"Tool {name} returned JSON-RPC error: {resp['error']}")
    result = resp["result"]
    if result.get("isError"):
        raise AssertionError(f"Tool {name} failed: {result}")
    return result["structuredContent"]


def read_resource(client: McpTransport, uri: str) -> dict[str, Any]:
    resp = client.request("resources/read", {"uri": uri})
    if "error" in resp:
        raise AssertionError(f"Resource {uri} error: {resp['error']}")
    contents = resp["result"]["contents"]
    assert len(contents) == 1 and contents[0]["uri"] == uri
    return json.loads(contents[0]["text"])


def run_acceptance_suite(client: McpTransport) -> None:
    # 1. Initialize handshake
    init_resp = client.request("initialize", {"clientInfo": {"name": "test_mcp_client", "version": "1.0"}})
    assert init_resp["result"]["serverInfo"]["name"] == "baccan-studio-mcp"

    # 2. Verify resources/list and tools/list
    res_list = client.request("resources/list")["result"]["resources"]
    res_uris = {r["uri"] for r in res_list}
    assert "baccan://project/summary" in res_uris
    assert "baccan://tracks/{track_id}" in res_uris
    assert "baccan://plugins/{instance_id}/parameters" in res_uris
    assert "baccan://mixer/routing" in res_uris

    tools_list = client.request("tools/list")["result"]["tools"]
    tool_names = {t["name"] for t in tools_list}
    for expected_tool in (
        "transport_set_state",
        "track_create",
        "clip_create_midi",
        "plugin_load",
        "plugin_set_param",
        "mixer_set_strip",
        "send_set_routing",
    ):
        assert expected_tool in tool_names, f"Missing tool {expected_tool}"

    # 3. Record initial summary
    initial_summary = read_resource(client, "baccan://project/summary")
    initial_track_count = len(initial_summary["tracks"])
    initial_bpm = float(initial_summary["bpm"])

    # 4. Create Instrument Track + load BasicSynth + tweak Cutoff
    inst_res = call_tool(client, "track_create", {"name": "AI Chord Synth", "kind": "instrument"})
    inst_track_id = int(inst_res["track_id"])
    assert inst_track_id > 0

    load_inst = call_tool(
        client,
        "plugin_load",
        {
            "track_id": inst_track_id,
            "slot_role": "instrument",
            "plugin_id": "builtin.basic_synth",
        },
    )
    synth_instance_id = int(load_inst["instance_id"])
    assert synth_instance_id > 0

    call_tool(
        client,
        "plugin_set_param",
        {
            "instance_id": synth_instance_id,
            "param_id": 3,
            "normalized_value": 0.72,
        },
    )

    plugin_params = read_resource(client, f"baccan://plugins/{synth_instance_id}/parameters")
    assert plugin_params["plugin_id"] == "builtin.basic_synth"
    param_3 = next(p for p in plugin_params["parameters"] if int(p["id"]) == 3)
    assert abs(float(param_3["normalized_value"]) - 0.72) < 0.02

    # 5. Create Aux Reverb Track + load reverb + configure Send
    aux_res = call_tool(client, "track_create", {"name": "AI Reverb Bus", "kind": "aux"})
    aux_track_id = int(aux_res["track_id"])
    assert aux_track_id > 0

    call_tool(
        client,
        "plugin_load",
        {
            "track_id": aux_track_id,
            "slot_role": "insert_fx",
            "slot_index": 0,
            "plugin_id": "builtin.reverb",
        },
    )

    call_tool(
        client,
        "send_set_routing",
        {
            "source_track_id": inst_track_id,
            "aux_track_id": aux_track_id,
            "enabled": True,
            "gain_db": -4.5,
            "pre_fader": False,
        },
    )

    # 6. Adjust Mixer strip on the Instrument Track
    call_tool(
        client,
        "mixer_set_strip",
        {
            "track_id": inst_track_id,
            "gain_db": -2.0,
            "pan": -0.15,
            "mute": False,
            "solo": False,
        },
    )

    # 7. Write a 2-bar chord progression (Cmin7 -> Fmin7)
    chord_notes = [
        # Bar 1: Cmin7 (C4, Eb4, G4, Bb4)
        {"pitch": 60, "velocity": 100, "start_beat": 0.0, "length_beats": 3.75},
        {"pitch": 63, "velocity": 95, "start_beat": 0.0, "length_beats": 3.75},
        {"pitch": 67, "velocity": 95, "start_beat": 0.0, "length_beats": 3.75},
        {"pitch": 70, "velocity": 90, "start_beat": 0.0, "length_beats": 3.75},
        # Bar 2: Fmin7 (F4, Ab4, C5, Eb5)
        {"pitch": 65, "velocity": 102, "start_beat": 4.0, "length_beats": 3.75},
        {"pitch": 68, "velocity": 96, "start_beat": 4.0, "length_beats": 3.75},
        {"pitch": 72, "velocity": 96, "start_beat": 4.0, "length_beats": 3.75},
        {"pitch": 75, "velocity": 92, "start_beat": 4.0, "length_beats": 3.75},
    ]
    clip_res = call_tool(
        client,
        "clip_create_midi",
        {
            "track_id": inst_track_id,
            "name": "AI Cmin7-Fmin7 Progression",
            "start_beat": 0.0,
            "length_beats": 8.0,
            "notes_array": chord_notes,
        },
    )
    assert int(clip_res["clip_id"]) > 0

    # 8. Start playback at 124 BPM
    call_tool(
        client,
        "transport_set_state",
        {"bpm": 124.0, "position_beats": 0.0, "playing": True},
    )

    # 9. Verify via Resources
    summary_after = read_resource(client, "baccan://project/summary")
    assert len(summary_after["tracks"]) == initial_track_count + 2
    assert abs(float(summary_after["bpm"]) - 124.0) < 1e-3
    assert summary_after["playing"] is True

    track_detail = read_resource(client, f"baccan://tracks/{inst_track_id}")
    assert track_detail["name"] == "AI Chord Synth"
    assert len(track_detail["clips"]) == 1
    assert len(track_detail["clips"][0]["notes"]) == 8

    routing = read_resource(client, "baccan://mixer/routing")
    assert any(
        int(s["source_track_id"]) == inst_track_id and int(s["aux_track_id"]) == aux_track_id
        for s in routing["sends"]
    )

    # 10. Verify every AI mutation is undoable via CommandBus (9 mutations total)
    for _ in range(9):
        call_tool(client, "command_undo", {})

    summary_undone = read_resource(client, "baccan://project/summary")
    assert len(summary_undone["tracks"]) == initial_track_count
    assert abs(float(summary_undone["bpm"]) - initial_bpm) < 1e-3

    # Redo all 9 AI mutations so the session ends with the AI composition active
    for _ in range(9):
        call_tool(client, "command_redo", {})

    summary_redone = read_resource(client, "baccan://project/summary")
    assert len(summary_redone["tracks"]) == initial_track_count + 2


def main() -> int:
    parser = argparse.ArgumentParser(description="Baccan Studio MCP acceptance test client")
    parser.add_argument("--socket", help="Connect to an active MCP Unix domain socket")
    parser.add_argument("--binary", help="Spawn baccan-studio --mcp-stdio from executable path")
    args = parser.parse_args()

    if not args.socket and not args.binary:
        parser.error("Specify either --socket <path> or --binary <path>")

    transport: McpTransport
    if args.socket:
        transport = UnixSocketTransport(args.socket)
    else:
        transport = StdioSubprocessTransport(args.binary)

    try:
        run_acceptance_suite(transport)
    finally:
        transport.close()

    print("MCP end-to-end acceptance suite PASSED.")
    return 0


if __name__ == "__main__":
    sys.exit(main())
