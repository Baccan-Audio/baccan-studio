# Contributing to Baccan Studio

## Workflow

- Main branch: `main` — always builds, tests green.
- Work branches: `feat/<milestone>-<description>`, `fix/<description>`, `docs/<description>`.
  Example: `feat/m2-spsc-queue`.

- One PR = one coherent unit of work, linked to its GitHub issue (`Closes #N`) and roadmap item.

## Commits

[Conventional Commits](https://www.conventionalcommits.org/) format:

```text
<type>(<scope>): <short description>
```

Types: `feat`, `fix`, `docs`, `refactor`, `perf`, `test`, `build`, `ci`, `chore`.
Suggested scopes: `core`, `audio`, `ui`, `plugins`, `ai`, `ext`, `worker`, `build`, `docs`.

Example: `feat(audio): add lock-free SpscQueue with concurrency tests`

## PR checklist (Definition of Done)

- [ ] Builds with no warnings (`-Wall -Wextra -Werror`) in Debug and RelWithDebInfo
- [ ] Tests green (`ctest --test-dir build`)
- [ ] No real-time rule violations ([docs/AUDIO_ENGINE.md](docs/AUDIO_ENGINE.md#real-time-rules))
- [ ] Every project mutation goes through the `CommandBus`
- [ ] [ROADMAP.md](ROADMAP.md) updated (items ticked, date bumped)
- [ ] [CHANGELOG.md](CHANGELOG.md) updated under `[Unreleased]`
- [ ] Docs in `docs/` updated if an interface or behaviour changed
- [ ] A new user action is in the command catalogue, `docs/COMMANDS.md` is regenerated and the user guide explains it ([docs/HELP_AND_DOCS.md](docs/HELP_AND_DOCS.md))
- [ ] New architectural decisions recorded in [docs/DECISIONS.md](docs/DECISIONS.md)

## Code style

- C++20, namespace `baccan` (per-module sub-namespaces: `baccan::audio`, `baccan::ui`, …).
- Files: `snake_case.hpp/.cpp`. Types: `PascalCase`. Functions and variables: `snake_case`. Private members: trailing `_` (to be enforced by `.clang-format`, see M0).
- Formatting with `clang-format`, static analysis with `clang-tidy`.
- Real-time DSP code: no exceptions, no RTTI, no allocations in the callback.

## Documentation

- Everything in the repository — docs, code, comments, commit messages, issues — is written in **English**.
- `SPEC.md` is the canonical specification. The original Italian draft in `docs/reference/` is an archive and is never edited.

## Keeping the roadmap in sync

- Each roadmap checkbox maps to a GitHub issue in the matching milestone.
- Closing an issue ⇒ tick the box in [ROADMAP.md](ROADMAP.md) in the same PR.
- Scope changes ⇒ edit the roadmap item and log the reason in [docs/DECISIONS.md](docs/DECISIONS.md).
