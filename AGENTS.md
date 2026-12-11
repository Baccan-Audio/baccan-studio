# AGENTS.md — Instructions for AI development agents

This file is read by development agents (Antigravity and similar) before touching the code.
The rules here are **binding**.

## Work order

1. Read [ROADMAP.md](ROADMAP.md) and work **only** on the current milestone, in the listed order.
2. Do not start the next milestone until the current one's *Acceptance* section is fully satisfied (clean build + green tests).
3. When done, update ROADMAP, CHANGELOG and, if needed, `docs/`. Close the matching GitHub issue, if there is one.
4. Keep [docs/PROGRESS.md](docs/PROGRESS.md) current (state at the top, log at the bottom) and commit often, so work can be resumed in a new session.
5. Everything in the repository is written in **English**.

## Non-negotiable invariants

1. **Real-time safety** — in `AudioEngine::process()` and everything it calls: no heap (`new/delete/malloc/free`, resizing `std::vector`/`std::string`), no blocking locks, no I/O, logging or blocking syscalls. Details: [docs/AUDIO_ENGINE.md](docs/AUDIO_ENGINE.md).
2. **Cross-thread communication** only via lock-free SPSC queues, atomics, or immutable execution plans swapped atomically. Removed nodes go to the *graveyard* queue.
3. **Single CommandBus** — every `ProjectModel` mutation (from UI, MCP or extensions) goes through the `CommandBus` and is undoable.
4. **1:1 routing** — every Source Track has exactly one Channel Strip; Aux tracks receive only via Sends, Group tracks only via output assignment (D-016); the graph rejects cycles (output, send and sidechain edges together).
5. **Stable C ABI** for `baccan_extension_api.h`: never break compatibility without bumping `BACCAN_EXT_API_VERSION`.
6. **Clean build**: `-Wall -Wextra -Werror` on project targets (not on third-party dependencies).
7. **Mandatory AI / MCP & CLI Control for First-Party Plugins** — every first-party Baccan Audio plugin (present and future, in `plugins/baccan-synth`, `plugins/baccan-fx`, or new submodule repos) MUST expose 100 % self-describing parameters (`id`, `name`, `slug`, `group`, `unit`, `default_normalized`, formatted value) and factory presets (`preset_count()`, `preset_name()`, `load_preset()`), and MUST be inspectable (`baccan://plugins/catalog`, `baccan://plugins/{instance_id}/parameters`) and autonomously controllable by numeric ID or human/slug name (`plugin_set_param`, `plugin_set_params_batch`, `plugin_load_preset`) via the MCP Server and CLI (`tools/baccan_ctl.py`) with all mutations routed through `CommandBus` (undoable/redoable).
8. **Complete MCP and CLI control** — whatever a person can do in the application, an AI client can do through the MCP server, and therefore through the CLI (`tools/baccan_ctl.py`). A change that adds a user action adds its tool (described arguments, a reason for every refusal, no silent success) and extends the tests (`tests/ai/test_mcp_audit.cpp`, `tools/test_mcp_song.py`) in the same change.

9. **Documented commands** — every user action has an entry in the command catalogue (`src/core/command_catalog.cpp`): title, where it lives, shortcut, description, user-guide section and MCP tool. Global shortcuts are dispatched from the catalogue, never by a separate `ImGui::Shortcut`. The same change regenerates `docs/COMMANDS.md` (`BACCAN_UPDATE_DOCS=1 ctest -R "command reference"`) and explains the feature in `docs/USER_GUIDE.md`. Details: [docs/HELP_AND_DOCS.md](docs/HELP_AND_DOCS.md).

## References

- Specification: [SPEC.md](SPEC.md)
- Architecture: [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md)
- Decisions: [docs/DECISIONS.md](docs/DECISIONS.md)
- Original Italian draft (read-only archive): [docs/reference/spec-v0.1-originale.txt](docs/reference/spec-v0.1-originale.txt)
