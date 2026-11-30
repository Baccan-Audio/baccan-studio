# Instrument definitions: teaching Baccan about a plugin's libraries

Baccan can list the instruments that third-party plugins have installed (for example the Kontakt
libraries that Native Access put on the disk) and put one on a track for a person or an AI client.
It knows nothing about any vendor: everything it knows comes from **definition files**, small JSON
documents that anyone can write. This page explains the format and how to contribute one.

Users: the [user guide](USER_GUIDE.md#preset-library-and-installed-instruments) explains the
*My Presets* and *Instruments* tabs. Clients: [AI_LAYER.md](AI_LAYER.md#preset-library-and-instrument-catalogue).
Why it works this way: [D-028](DECISIONS.md#d-028--third-party-instruments-through-saved-plugin-states-and-declarative-definitions-unreleased).

## How it works

1. A definition says **where the libraries are**, **which files are instruments**, **how names come
   from paths**, and **which plugin loads them**.
2. Baccan scans on first use (never at start-up) and lists each file as a catalogue entry with a
   status:
   - **ready** — a saved preset holds this instrument: `instrument_load` puts it on a track in one step.
   - **needs_capture** — the plugin is installed. Baccan puts it on a track and opens its window; the
     person loads the file in the plugin **once**, and *Capture* (`instrument_capture`) saves the
     plugin's state as a preset with the entry's names.
   - **unavailable** — the plugin is missing or failed its scan; the reason is given.
3. A preset is the plugin's own saved state (what a project stores too), plus Baccan's description
   of it. Baccan never reads, writes or builds a vendor's file format or plugin state.

Nothing appears when a definition finds no library, and nothing asks the person to install anything.

## Where definitions live

| Folder | What |
|--------|------|
| `assets/instrument-definitions/` (installed as `share/baccan-studio/instrument-definitions/`) | Shipped with Baccan |
| `<data>/instrument-definitions/` (`~/.local/share/baccan-studio/instrument-definitions/`, or `$BACCAN_DATA_DIR/instrument-definitions/`) | Your own |

A file of your own with the `id` of a shipped one replaces it. A file that cannot be read is listed
under `definition_errors` (MCP `instrument_catalog`, CLI `instrument definitions`) with the reason; the
others still work. After editing a definition, *Rescan* (or `rescan: true`) reads it again.

## The format

```json
{
  "format": "baccan-instrument-definition",
  "format_version": 1,
  "id": "kontakt-libraries",
  "name": "Kontakt libraries",
  "description": "What it covers, in one or two sentences.",
  "plugin": { "names": ["Kontakt 8", "Kontakt 7"], "vendor": "Native Instruments" },
  "libraries": [ ... ],
  "files": [ ... ],
  "load": { "method": "manual", "steps": [ ... ] }
}
```

| Key | Meaning |
|-----|---------|
| `id` | One word, no spaces or slashes. Part of every entry id, so keep it stable |
| `plugin.names` | Plugin names as the plugin scan shows them (Settings → Plugins); the first installed one is used |
| `plugin.vendor` | Optional: only plugins of this vendor match |
| `libraries` | Where library folders are (below) |
| `files` | Which files are instruments and how they are named (below) |
| `load.method` | `manual`, the only method: a person loads the file in the plugin once |
| `load.steps` | What the person is told. `{plugin}`, `{name}`, `{library}`, `{file}` and `{windows_file}` are filled in |

### Libraries

Two kinds of source. Paths may use `${HOME}`, `${data}` (Baccan's data folder) and
`${wine_prefix}` (every Wine prefix Baccan finds, as Settings → Plugins does); any path part may
hold `*` or `?`.

```json
{ "kind": "folders", "paths": ["${HOME}/Sample Libraries/*"] }
```

Each matching folder is a library, named after the folder.

```json
{ "kind": "json_field",
  "files": "${wine_prefix}/drive_c/users/Public/Documents/Native Instruments/installed_products/*.json",
  "path_field": "ContentDir", "version_field": "ContentVersion" }
```

Each matching JSON file names one library (named after the file): `path_field` is its folder, a
Windows path inside that prefix (`Z:\...`, translated through the prefix's drive links) or a Linux
one; `version_field` is optional. **Only these two text fields are read.** Such files may hold licence
or account data: Baccan does not keep, show or log anything else from them, and a definition must not
ask for it.

### Files

```json
{
  "kind": "instrument",
  "include": ["Instruments/**/*.nki"],
  "exclude": ["**/.previews/**"],
  "base": "Instruments",
  "strip": ["^{library} - ", "^[0-9]+\\s*-?\\s+"],
  "split": { "separator": " - ", "fields": ["instrument", "articulation"] },
  "folders": { "strip": ["^[0-9]+\\s*-?\\s*"], "fields": ["category", "family", "group"] },
  "tags": ["orchestral"]
}
```

| Key | Meaning |
|-----|---------|
| `kind` | Shown to the person and the client (`instrument`, `snapshot`, `preset`, ...) |
| `include` / `exclude` | Globs relative to the library folder, any letter case: `**` any folders, `*` and `?` within one name. Only the folders before the first wildcard are walked, so keep a literal start (`Instruments/...`) for large libraries |
| `strip` | Regular expressions (ECMAScript) removed in turn from the file name without its extension; `{library}` stands for the library's name |
| `split` | Cuts the stripped name at `separator` into the named `fields` |
| `folders` | The folders between `base` and the file, each stripped by `strip`, give the named `fields` in order |
| `tags` | Words added to every entry of this rule |

Example: `Nucleus/Instruments/02 Single Patches/02 Strings/01 16 Violins/Nucleus - 03 16 Violins - Spiccato.nki`
becomes the entry *16 Violins - Spiccato* with `instrument` *16 Violins*, `articulation` *Spiccato*,
`category` *Single Patches*, `family` *Strings*, `group` *16 Violins*. The field names are free;
`instrument`, `articulation`, `family` and `category` are copied into the preset's description when it
is captured, and searches look at every field.

Limits: at most 20 000 entries per library and 400 000 files walked per scan; a list file larger than
4 MB is skipped.

## Adding a definition

1. Write the file in your own folder and press *Rescan* in the Instruments tab, or run
   `python3 tools/baccan_ctl.py instrument list --rescan`. Check `definition_errors`, the names, and
   that no unrelated files appear (`exclude`).
2. Load one entry and capture it, to check that the plugin really restores the instrument from its
   state (open a new project, `instrument load` the same entry, play a note).
3. To share it, open a pull request that adds it to `assets/instrument-definitions/`, saying which
   plugin version and libraries you checked, and on which system.

## What may be shared, and what may not

| May be shared (in this repository) | Must never be shared |
|------------------------------------|----------------------|
| Definition files: folder patterns, globs, naming rules, steps | Plugin states and preset files (`<data>/presets/...`): they are the vendor's data and may embed licensed content |
| Descriptions you wrote yourself: ranges, keyswitches, controllers, articulations, tags | Vendor content: instruments, samples, snapshots, artwork, manuals, or text copied from them |
| The names of products and file patterns needed to find them | Licence, serial, account or activation data, or any field of a vendor's list file other than the folder and version |
| | Your personal paths (`/home/you/...`, a disk's mount point): use `${HOME}`, `${wine_prefix}` and `${data}` |

Shipped definitions must not claim ranges or keyswitches nobody verified. Such descriptions belong
in a person's own presets (`preset_set_info`), where they can check them by ear.

## Checking a definition without the plugin

The catalogue tests (`tests/ai/test_mcp_presets.cpp`) build libraries of empty files in a temporary
folder and use a test plugin with a state. A new rule can be checked the same way: a definition, a
few empty files named like the real ones, and the expected fields.
