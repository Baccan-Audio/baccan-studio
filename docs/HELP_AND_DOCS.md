# Help, command search and keeping the documentation current

Baccan Studio has one list of its commands, the **command catalogue**
([src/core/command_catalog.cpp](../src/core/command_catalog.cpp)). Everything that tells a person
what a command is called, where it lives and which keys run it reads that list:

| Reads the catalogue | What it shows |
|---------------------|---------------|
| **Help → Search commands** (`Ctrl+Shift+P`) and the search field at the top of the Help menu | Find a command by name, by what it does or by shortcut; run it, or go to its panel |
| The **File**, **Edit**, **View** and **Help** menus | Titles and shortcuts of their items |
| The global shortcuts (`AppShell::handle_shortcuts`) | Dispatched from the catalogue: a shortcut works exactly as written there |
| **Help → Keyboard Shortcuts** | Every command that has a shortcut, by category |
| `help_search_commands` (MCP) and `baccan_ctl.py commands` | The same search for an AI assistant and the command line |
| [docs/COMMANDS.md](COMMANDS.md) | The command reference, **generated** from the catalogue |

So the menus, the keys, the search and the reference cannot disagree. The tests make sure they stay
that way (`tests/core/test_command_catalog.cpp`, `tests/ui/test_command_palette_ui.cpp`,
`tests/ai/test_mcp_audit.cpp`):

- ids are unique; every entry has a title, a category, a place and a description;
- no two global shortcuts are the same, nor two shortcuts of one panel;
- every global shortcut can be parsed into keys;
- every link to the user guide points at a heading that exists in [USER_GUIDE.md](USER_GUIDE.md);
- every MCP tool named in the catalogue exists;
- **docs/COMMANDS.md is exactly what the catalogue generates.**

## A catalogue entry

```cpp
b.add("timeline.split",                         // id: stable, dotted
      "Split clips at the playhead",            // title, as the menu or button says it
      "Timeline: right-click a clip → Split at playhead / Split here",  // where, for the mouse
      "Ctrl+B", kPanel, "timeline",             // shortcut, where it works, the panel it lives in
      "Cuts the selected clips in two at the playhead.",                // what it does
      "split cut divide razor scissors",        // more words people search with
      kGuideClips,                              // the USER_GUIDE.md section (heading anchor)
      "clip_split");                            // the MCP tool that does the same
```

- **Scope.** `kGlobal`: the application dispatches the shortcut, anywhere in the window — the entry
  must be bound (below). `kPanel`: the panel handles the key while it has the focus; the entry
  documents it and the palette brings that panel forward. `kNone`: no shortcut.
- **Bound or not.** `AppShell::Impl::bind_commands()` gives a command what it runs
  (`commands.bind("file.save", ...)`). An unbound command is still found: the palette shows its panel
  and says in the menu bar where it is and which keys run it.

## Adding a feature, a panel or a plugin

1. **A new user action** adds its catalogue entry in the same change (as it adds its MCP tool,
   AGENTS.md rule 8). If it has a global shortcut, bind it in `bind_commands()` and do **not** add a
   separate `ImGui::Shortcut` call: the catalogue dispatches it.
2. **A new panel** needs nothing: every panel added to the `PanelHost` becomes a *Show* command
   named after it (category *Panels*). Add catalogue entries for the panel's own buttons and shortcuts with
   `panel` set to its id, and a picture of it to `GUIDE_SHOTS` in
   [tools/take_screenshots.py](../tools/take_screenshots.py).
3. **Commands registered while the application runs** (a feature that only exists on some systems, a
   plugin's window) use `CommandRegistry::add(info, run, enabled)` with their own `owner`, and
   `remove_owner(owner)` when they go away. **Extension actions** (C ABI) are registered automatically
   (category *Extensions*).
4. **Regenerate the reference** and commit it with the change:

   ```bash
   cmake --build build/debug
   BACCAN_UPDATE_DOCS=1 ctest --test-dir build/debug -R "command reference"
   ```

5. **Explain it in [USER_GUIDE.md](USER_GUIDE.md)** in the section the entry's `guide` names (or a new
   section; the test checks the anchor exists).

## Before every release

- [ ] `ctest` passes: the reference is current, the links and tools exist.
- [ ] Every new feature of the release is in the catalogue and explained in the user guide.
- [ ] Pictures retaken from the current interface, offscreen and silent:
      `python3 tools/take_screenshots.py --binary build/release/baccan-studio`
      (README, website and `docs/images/` for the guide; `--only guide` for the guide alone). Look at
      each picture: a panel that moved needs its crop box changed in `GUIDE_SHOTS`.
- [ ] The *Unreleased* section of [CHANGELOG.md](../CHANGELOG.md) names the user-visible changes.

## Where the documents are opened from

**Help → User Guide** and **Help → Command Reference** open the installed copy
(`<prefix>/share/doc/baccan-studio/`), then the source tree's `docs/`, then the online copy on
GitHub. `BACCAN_DOCS_DIR` points them at another folder. **Read in the guide** in the search window
opens the guide at the command's section.

## Scripted pictures

`BACCAN_COMMAND_SEARCH=<words>` opens the search window with those words typed and
`BACCAN_SHORTCUTS=1` the Keyboard Shortcuts window, a few frames after the start, as the other
scripted-run variables of [UI_DESIGN.md](UI_DESIGN.md). `tools/take_screenshots.py` uses them.
