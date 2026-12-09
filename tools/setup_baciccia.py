#!/usr/bin/env python3
"""Optionally install pinned Baciccia sound libraries; does not require a running DAW."""

from __future__ import annotations

import sys

if sys.version_info < (3, 10):  # before anything newer is parsed, so the reason is readable
    print(f"Baciccia setup: Python 3.10 or newer is needed (found {sys.version_info[0]}.{sys.version_info[1]})",
          file=sys.stderr)
    sys.exit(1)

import argparse
from dataclasses import dataclass
import hashlib
import http.client
import json
import os
from pathlib import Path
import shutil
import stat
import tempfile
from typing import BinaryIO
import urllib.parse
import urllib.request
import zipfile
import zlib


CHUNK_SIZE = 1024 * 1024
MARKER = ".baccan-install.json"
GENERATED = {MARKER, "SOURCE.json", "credits.json"}


@dataclass(frozen=True)
class Library:
    id: str
    folder: str
    source: str
    version: str
    authors: list[str]
    licence: str
    licence_file: str
    archive_url: str
    archive_root: str
    sha256: str
    archive_bytes: int
    unpacked_bytes: int
    members: int
    programs: list[str]

    @property
    def marker(self) -> dict[str, str]:
        return {"id": self.id, "version": self.version, "sha256": self.sha256}


def read_manifest(manifest: Path | None = None) -> dict[str, Library]:
    if manifest is None:
        here = Path(__file__).resolve().parent
        manifest = here / "downloads.json"  # CMake installs both files together
        if not manifest.is_file():
            manifest = here.parent / "assets" / "sound-catalog" / "downloads.json"
    data = json.loads(manifest.read_text(encoding="utf-8"))
    if data["format"] != 1:
        raise ValueError("Unsupported sound download manifest")
    libraries = [Library(**row) for row in data["libraries"]]
    return {lib.id: lib for lib in libraries}


def packs_dir() -> Path:
    if data := os.environ.get("BACCAN_DATA_DIR"):
        return Path(data) / "packs"
    if xdg := os.environ.get("XDG_DATA_HOME"):
        return Path(xdg) / "baccan-studio" / "packs"
    if home := os.environ.get("HOME"):
        return Path(home) / ".local" / "share" / "baccan-studio" / "packs"
    return Path(tempfile.gettempdir()) / "baccan-studio-data" / "packs"


def https_url(url: str) -> bool:
    parts = urllib.parse.urlsplit(url)
    return parts.scheme == "https" and bool(parts.hostname) and parts.username is None


class HttpsOnlyRedirect(urllib.request.HTTPRedirectHandler):
    def redirect_request(self, req, fp, code, msg, headers, newurl):
        if not https_url(newurl):
            raise ValueError("The download attempted to redirect outside HTTPS")
        return super().redirect_request(req, fp, code, msg, headers, newurl)


def report(enabled: bool, *words: object) -> None:
    """One machine-readable progress line for the application (`--progress`)."""
    if enabled:
        print("progress", *words, flush=True)


def verified_copy(source: BinaryIO, target: Path, lib: Library, progress: bool = False) -> None:
    digest = hashlib.sha256()
    length = 0
    with target.open("xb") as out:
        while chunk := source.read(CHUNK_SIZE):
            length += len(chunk)
            if length > lib.archive_bytes:
                raise ValueError("Archive exceeds the expected download size")
            digest.update(chunk)
            out.write(chunk)
            report(progress, "download", length, lib.archive_bytes)
    if length != lib.archive_bytes or digest.hexdigest() != lib.sha256:
        raise ValueError("Archive size or SHA-256 does not match the manifest")


def fetch_archive(lib: Library, archive: Path | None, target: Path, progress: bool = False) -> None:
    if archive is not None:
        if not archive.is_file():
            raise ValueError(f"Not a regular archive file: {archive}")
        with archive.open("rb") as source:
            verified_copy(source, target, lib, progress)
        return
    if not https_url(lib.archive_url):
        raise ValueError("The download URL must use HTTPS")
    opener = urllib.request.build_opener(HttpsOnlyRedirect())
    request = urllib.request.Request(lib.archive_url, headers={"User-Agent": "Baccan-Studio-Sound-Setup"})
    with opener.open(request, timeout=30) as response:
        verified_copy(response, target, lib, progress)


def archive_parts(name: str) -> list[str]:
    parts = name.removesuffix("/").split("/")
    if "\\" in name or "\0" in name or any(p in ("", ".", "..") or ":" in p for p in parts):
        raise ValueError(f"Unsafe archive path: {name!r}")
    return parts


def extract_archive(archive: Path, destination: Path, lib: Library) -> None:
    with zipfile.ZipFile(archive) as zip_file:
        entries = zip_file.infolist()
        if len(entries) != lib.members or sum(e.file_size for e in entries) != lib.unpacked_bytes:
            raise ValueError("Archive contents do not match the expected size and entry count")
        seen = set()
        for entry in entries:
            parts = archive_parts(entry.orig_filename)
            if parts[0] != lib.archive_root or entry.orig_filename != entry.filename:
                raise ValueError(f"Unexpected archive path: {entry.orig_filename!r}")
            rel = tuple(parts[1:])
            mode = stat.S_IFMT(entry.external_attr >> 16) if entry.create_system == 3 else 0
            expected = stat.S_IFDIR if entry.is_dir() else stat.S_IFREG
            if mode not in (0, expected) or entry.flag_bits & 1 or entry.compress_type not in (
                zipfile.ZIP_STORED, zipfile.ZIP_DEFLATED
            ):
                raise ValueError(f"Unsupported archive entry: {entry.filename!r}")
            if rel in seen or (rel and rel[0] in GENERATED):
                raise ValueError(f"Duplicate or reserved archive path: {entry.filename!r}")
            seen.add(rel)
            target = destination.joinpath(*rel)
            if entry.is_dir():
                target.mkdir(parents=True, exist_ok=True)
                continue
            if not rel:
                raise ValueError("The archive root must be a directory")
            target.parent.mkdir(parents=True, exist_ok=True)
            with zip_file.open(entry) as source, target.open("xb") as out:
                shutil.copyfileobj(source, out, CHUNK_SIZE)

    for path in [lib.licence_file, *lib.programs]:
        if not destination.joinpath(*archive_parts(path)).is_file():
            raise ValueError(f"Expected file is missing: {path}")


def existing_install(destination: Path, lib: Library) -> bool:
    if not destination.exists() and not destination.is_symlink():
        return False
    try:
        if not destination.is_symlink() and json.loads((destination / MARKER).read_text(encoding="utf-8")) == lib.marker:
            return True
    except (OSError, ValueError):
        pass
    raise ValueError(f"Destination already exists, left untouched: {destination}")


def install(lib: Library, root: Path, archive: Path | None = None, progress: bool = False) -> tuple[Path, bool]:
    if archive_parts(lib.folder) != [lib.folder] or lib.folder.startswith("."):
        raise ValueError("Invalid library folder in the manifest")
    destination = root / lib.folder
    if existing_install(destination, lib):
        return destination, False
    root.mkdir(parents=True, exist_ok=True)
    required = lib.archive_bytes + lib.unpacked_bytes
    if shutil.disk_usage(root).free < required:
        raise ValueError(f"Not enough free space in {root}: need at least {required:,} bytes")

    # A hidden folder is invisible to the app's scanner, and keeps the final rename on one filesystem.
    with tempfile.TemporaryDirectory(prefix=".baciccia-", dir=root) as work:
        snapshot = Path(work) / "download.zip"
        fetch_archive(lib, archive, snapshot, progress)
        report(progress, "extract")
        payload = Path(work) / "library"
        payload.mkdir()
        extract_archive(snapshot, payload, lib)
        records = {
            "SOURCE.json": {"name": lib.folder, "repository": lib.source, "commit": lib.version},
            "credits.json": {"authors": lib.authors, "source": lib.source,
                             "version": lib.version, "licence": lib.licence},
            MARKER: lib.marker,
        }
        for name, record in records.items():
            with (payload / name).open("x", encoding="utf-8") as out:
                json.dump(record, out, indent=2, ensure_ascii=False)
                out.write("\n")
        if existing_install(destination, lib):
            return destination, False
        try:
            payload.rename(destination)
        except OSError:
            if existing_install(destination, lib):
                return destination, False
            raise
    return destination, True


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    # Test fixtures only: the application never passes a manifest of its own choosing.
    parser.add_argument("--manifest", type=Path, help=argparse.SUPPRESS)
    sub = parser.add_subparsers(dest="command", required=True)
    sub.add_parser("list", help="list available libraries without downloading anything")
    setup = sub.add_parser("install", help="install one verified library")
    setup.add_argument("library", help="library id from list")
    setup.add_argument("--archive", type=Path, help="verify and install an existing ZIP without network access")
    setup.add_argument("--yes", action="store_true", help="explicitly consent to a non-interactive install")
    setup.add_argument("--progress", action="store_true", help="print machine-readable progress lines")
    args = parser.parse_args()

    try:
        libraries = read_manifest(args.manifest)
        root = packs_dir()
        if args.command == "list":
            for lib in libraries.values():
                print(f"{lib.id}: {lib.folder} ({lib.archive_bytes / 1e6:.0f} MB download, {lib.licence})")
            return 0
        if args.library not in libraries:
            parser.error(f"unknown library {args.library!r}; use list to see available IDs")
        lib = libraries[args.library]
        if existing_install(root / lib.folder, lib):
            print(f"Already installed: {root / lib.folder}")
            return 0
        print(f"{lib.folder} — {', '.join(lib.authors)} — {lib.licence}")
        print(f"Archive: {args.archive if args.archive is not None else lib.archive_url}")
        print(f"Destination: {root / lib.folder}")
        print(f"Temporary disk space: at least {(lib.archive_bytes + lib.unpacked_bytes) / 1e6:.0f} MB")
        if not args.yes:
            if not sys.stdin.isatty():
                raise ValueError("Use --yes to consent to a non-interactive install")
            if input("Install this library? [y/N] ").strip().lower() not in ("y", "yes"):
                print("Nothing installed.")
                return 0
        path, changed = install(lib, root, args.archive, args.progress)
        print(f"{'Installed' if changed else 'Already installed'}: {path}")
        if changed:
            print("Open Baciccia or select Rescan if its browser is already open.")
        return 0
    except EOFError:
        print("Nothing installed.")
        return 0
    except KeyboardInterrupt:
        print("Installation cancelled.", file=sys.stderr)
        return 130
    except (OSError, ValueError, http.client.HTTPException, zipfile.BadZipFile, zlib.error) as e:
        print(f"Baciccia setup: {e}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
