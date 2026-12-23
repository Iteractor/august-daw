---
name: august-mcp
description: Operate a running August DAW session through its built-in MCP server over localhost TCP (one JSON-RPC object per line). Use for composing or editing MIDI, mixing, automation, BPM, synth/effect plugins, project queries, saving and offline rendering in August.
license: MIT
---

# August DAW MCP

August is a Windows DAW with a built-in MCP server. The live session is controlled
with the **TCP transport**: newline-delimited JSON-RPC 2.0 on `127.0.0.1`, one
JSON object per line. It is **not HTTP/SSE**. The default port is `8723`; check
**August → Settings → MCP** (many setups use `1313`). The server also exposes a
stdio mode for clients configured to launch a command.

When the user asks to write, inspect, mix, automate, add a plugin to, or render
an August project, use this skill and the live MCP server.

## Quick start

1. Confirm with the user that August is running with the target project open,
   and that **Settings → MCP → allow local MCP clients** is enabled.
2. Use the bundled stdlib-only helper from this skill directory:

```powershell
python scripts/august_mcp.py --port 1313 ping
python scripts/august_mcp.py --port 1313 tools
python scripts/august_mcp.py --port 1313 help
python scripts/august_mcp.py --port 1313 call project_get_summary
python scripts/august_mcp.py --port 1313 call project_list_tracks
```

`--host` defaults to `127.0.0.1`; `--port` defaults to `AUGUST_MCP_PORT` or 8723.
With no explicit port the helper tries 8723 and then 1313, covering both common setups.

3. **First read `server_help`** (`... help`) on every new connection. It returns
   examples, the workflow, rules and the dynamic `tool_groups` list, so it is
   always authoritative for the current build. Then read the project state
   (`project_get_summary`, `project_list_tracks`, `project_list_clips`, etc.)
   before writing anything.

## Raw protocol (for any MCP client / harness)

For a client that can launch a stdio MCP server, configure a server entry:

```json
{
  "mcpServers": {
    "august": {
      "command": "D:\\path\\to\\August.exe",
      "args": ["--mcp", "D:\\work\\song.jhost"]
    }
  }
}
```

The file path may be omitted (new untitled project) or may be a not-yet-existing
`.jhost` save destination. Headless `--mcp` has no audio device and cannot load
third-party plugins; use the live TCP session for playback, levels and plugins.

For raw TCP, open a socket to `127.0.0.1:<port>`, send one JSON object followed by
`\n`, and read one JSON reply per line. Handshake first:

```json
{"jsonrpc":"2.0","id":1,"method":"initialize","params":{"protocolVersion":"2024-11-05","capabilities":{},"clientInfo":{"name":"my-agent","version":"1.0"}}}
{"jsonrpc":"2.0","method":"notifications/initialized","params":{}}
{"jsonrpc":"2.0","id":2,"method":"tools/list","params":{}}
{"jsonrpc":"2.0","id":3,"method":"tools/call","params":{"name":"server_help","arguments":{}}}
```

The `notifications/initialized` message has no reply. Responses may arrive with
notifications in between; match by `id`. The handshake response also includes
`instructions` written for external agents.

## What you can do (grouped; call `server_help` for the live list)

- **Read first:** `server_help`, `project_get_summary`, `project_list_tracks`,
  `project_list_clips`, `project_list_notes`, `project_list_automation`,
  `project_list_tempo_markers`, `mix_get_graph`, `mix_get_param`,
  `transport_get_state`, `meter_get_levels`.
- **Compose / arrange:** `project_add_track`, `clip_add_midi`, `clip_move`,
  `clip_resize`, `clip_delete`, `clip_duplicate` (MIDI only), `clip_split`,
  `clip_set_stretch`, `clip_set_gain`, `clip_set_fade`; `note_add`, `note_update`,
  `note_delete`, `notes_add_many` (batch, up to 4096); `project_set_bpm`,
  `project_set_time_signature`, `project_set_grid`; `project_set_track_volume` (dB),
  `project_set_track_pan`, `project_set_track_flag`; tempo markers
  (`project_list_tempo_markers` / `project_set_tempo_marker` / `project_remove_tempo_marker`).
- **Mix:** `mix_set_param` / `mix_add_node` (built-in node physical value — check
  its range with `mix_get_param`), `automation_add_track`, `automation_create`,
  `automation_add_point`, `automation_write_point`, `automation_set_curve`.
- **Plugins (VST3 / CLAP):** `plugin_list_installed` reads the plugin-library
  cache (rescan in August if stale), `plugin_add_to_track` loads an instrument
  or effect, `plugin_get_params` / `plugin_set_param` use **value01 0..1**.
  Prefer `plugin_get_presets` → `plugin_load_preset` before micro-tuning a
  plugin. `plugin_get_params` returns index, name, value01, text and range.
- **Transport / history / file:** `transport_play`, `transport_stop`,
  `transport_seek`, `transport_set_loop`, `project_undo`, `project_redo`,
  `project_save`, `file_import_audio`.
- **Render / analyse:** `export_audio` (`.wav` / `.ogg` / `.mp3`; MP3 needs LAME
  on the machine), `export_midi` (keeps MPE per-channel data), `analysis_get_loudness`,
  `analysis_get_spectrum`, `analysis_detect_key`.
- **Web:** `web_search`, `web_fetch` (if enabled by the August build).

## Interface conventions

- Tool names are snake_case with a group prefix (`project_`, `clip_`, `note_`,
  `mix_`, `automation_`, `transport_`, `export_`, `file_`, `plugin_`,
  `analysis_`, `web_`, `server_`, `meter_`). Dotted names are accepted as aliases.
- Success replies are `{ok: true, ...}`. Failures are always
  `{ok: false, error, message}` — never a broken connection. Check `isError` / `ok`
  even when the JSON-RPC envelope itself succeeded.
- Writes take one undo step per call and include an `undo` name; delete-style
  tools require `confirm: true`.
- Argument names are stable: `track_id`, `clip_id`, `note_id`, `node_id`,
  `param_index`, `start_beat`, `length_beats`, `beat`, `value`. Always obtain ids
  from the matching `*_list_*` / `*_get_*` tool first.
- Third-party plugins are **VST3 / CLAP**. Built-in node parameters use physical
  values; plugin parameters use `value01` 0..1.

## Non-negotiable workflow rules

1. **Never invent ids.** Call the relevant `*_list_*` / `*_get_*` tool first and
   use the ids it returned. Ids can change after project load or edit.
2. **One write per call** unless the tool explicitly says batch (`notes_add_many`,
   `automation_add_point` etc.). Each successful write is normally one undo step.
3. **Look before destructive actions.** Deleting tracks/clips/notes or loading a
   project may require `confirm: true`; only pass it after the user agrees.
   In a live TCP session `project_load` is forbidden — ask the user to open the
   project from August's UI.
4. **Save explicitly.** Editing tools do not necessarily save to disk; finish a
   task with `project_save` when the user expects the project to persist.
5. **Use the right value scale.** `mix_set_param` takes a built-in node's
   physical value (dB, Hz, %, see `mix_get_param`); `plugin_set_param` takes
   normalized `value01` (0..1).
6. **Check tool replies.** A non-error JSON-RPC response can still contain
   `isError: true` / `ok: false`; report the real error, don't claim success.
7. **Don't run two clients that write the same live session at once.** Read
   tools are safe; serialize writes.
8. **Summarise what changed in user terms** (tracks, bars, notes, plugin names,
   files produced) and mention where exported files were written.

## Worked patterns

Make a quick 4-bar melody (always list tracks first to get `track_id`):

```powershell
python scripts/august_mcp.py --port 1313 call project_list_tracks
python scripts/august_mcp.py --port 1313 call clip_add_midi '{"track_id": 1, "start_beat": 0, "length_beats": 16}'
python scripts/august_mcp.py --port 1313 call notes_add_many '{"clip_id": 2, "notes": [{"pitch": 60, "start_beat": 0, "length_beats": 0.5, "velocity": 0.8}, {"pitch": 64, "start_beat": 1, "length_beats": 0.5, "velocity": 0.8}]}'
python scripts/august_mcp.py --port 1313 call project_save
```

For an instrument track, load a plugin or use an existing built-in instrument
node, then add notes to a MIDI clip on that track. For a mix task, first read
`mix_get_graph(track_id)`; node and pin ids are per-track. For renders, call
`export_audio` with an absolute output path and tell the user the result path.

For a large tool result, save the printed JSON to a file in your working
directory and inspect it there; the helper reads JSON arguments from a string,
a file path, or stdin (`-`). Errors go to stderr and the helper exits non-zero.

## Installing this skill in another harness

This directory uses the common Agent Skills layout: a folder named `august-mcp`
containing `SKILL.md` with YAML frontmatter (`name`, `description`) plus optional
`scripts/` and `references/`. Copy or symlink this whole folder into the harness's
skills directory (for example `~/.claude/skills/`, `~/.codex/skills/`, or the
equivalent directory documented by that harness), then restart/reload skills.
Harnesses that support MCP natively can instead use the stdio JSON configuration
above. The helper has no third-party Python dependencies.
