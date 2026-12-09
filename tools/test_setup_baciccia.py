"""Offline tests for the optional Baciccia library installer."""

from dataclasses import replace
import hashlib
import json
import os
from pathlib import Path
import stat
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch
import warnings
import zipfile

from setup_baciccia import MARKER, Library, install, packs_dir, read_manifest


class InstallerTests(unittest.TestCase):
    def setUp(self):
        work = tempfile.TemporaryDirectory()
        self.addCleanup(work.cleanup)
        self.base = Path(work.name)
        self.packs = self.base / "packs"

    def archive(self, extra=()):
        archive = self.base / "test.zip"
        with zipfile.ZipFile(archive, "w", compression=zipfile.ZIP_DEFLATED) as bundle:
            bundle.writestr("upstream/LICENSE", "CC0")
            bundle.writestr("upstream/test.sfz", "<region> sample=samples/note.wav\n")
            bundle.writestr("upstream/samples/note.wav", "fixture")
            for name in extra:
                bundle.writestr(name, "unexpected")
        with zipfile.ZipFile(archive) as bundle:
            entries = bundle.infolist()
        lib = Library("test", "Test Library", "https://example.org/upstream", "example-commit",
                      ["Fixture Author"], "CC0-1.0", "LICENSE", "https://example.org/download",
                      "upstream", hashlib.sha256(archive.read_bytes()).hexdigest(),
                      archive.stat().st_size, sum(e.file_size for e in entries), len(entries), ["test.sfz"])
        return archive, lib

    def test_offline_install_and_idempotence(self):
        archive, lib = self.archive()
        with patch("urllib.request.build_opener", side_effect=AssertionError("offline install attempted HTTP")):
            destination, changed = install(lib, self.packs, archive)
        self.assertTrue(changed)
        self.assertEqual(destination, self.packs / "Test Library")
        self.assertEqual((destination / "samples/note.wav").read_text(), "fixture")
        credits = json.loads((destination / "credits.json").read_text())
        self.assertEqual(credits, {"authors": lib.authors, "source": lib.source,
                                    "version": lib.version, "licence": lib.licence})
        self.assertEqual(json.loads((destination / MARKER).read_text()), lib.marker)
        archive.unlink()
        self.assertEqual(install(lib, self.packs, archive), (destination, False))
        self.assertEqual(list(self.packs.iterdir()), [destination])

    def test_wrong_checksum_cleans_temporary_files(self):
        archive, lib = self.archive()
        with self.assertRaisesRegex(ValueError, "SHA-256"):
            install(replace(lib, sha256="0" * 64), self.packs, archive)
        self.assertEqual(list(self.packs.iterdir()), [])

    def test_wrong_size_cleans_temporary_files(self):
        archive, lib = self.archive()
        with self.assertRaisesRegex(ValueError, "exceeds"):
            install(replace(lib, archive_bytes=1), self.packs, archive)
        self.assertEqual(list(self.packs.iterdir()), [])

    def test_existing_user_files_are_not_replaced(self):
        archive, lib = self.archive()
        destination = self.packs / lib.folder
        destination.mkdir(parents=True)
        (destination / "local.sfz").write_text("user data")
        with self.assertRaisesRegex(ValueError, "left untouched"):
            install(lib, self.packs, archive)
        self.assertEqual((destination / "local.sfz").read_text(), "user data")

    def test_archive_paths_types_and_duplicates(self):
        symlink = zipfile.ZipInfo("upstream/samples/link")
        symlink.create_system = 3
        symlink.external_attr = (stat.S_IFLNK | 0o777) << 16
        cases = [("upstream/../outside.txt", "Unsafe"), ("/upstream/file.wav", "Unsafe"),
                 ("unrelated/file.wav", "Unexpected"), (symlink, "Unsupported"),
                 ("upstream/credits.json", "reserved"), ("upstream/test.sfz", "Duplicate")]
        for entry, reason in cases:
            with self.subTest(entry=entry), warnings.catch_warnings():
                warnings.simplefilter("ignore", UserWarning)  # duplicate fixture member
                archive, lib = self.archive([entry])
                with self.assertRaisesRegex(ValueError, reason):
                    install(lib, self.packs, archive)
                self.assertEqual(list(self.packs.iterdir()), [])

    def test_scan_root_matches_xdg_conventions(self):
        with patch.dict(os.environ, {"BACCAN_DATA_DIR": str(self.base)}, clear=True):
            self.assertEqual(packs_dir(), self.packs)
        with patch.dict(os.environ, {"XDG_DATA_HOME": str(self.base)}, clear=True):
            self.assertEqual(packs_dir(), self.base / "baccan-studio" / "packs")
        with patch.dict(os.environ, {"HOME": str(self.base)}, clear=True):
            self.assertEqual(packs_dir(), self.base / ".local/share/baccan-studio/packs")

    def test_noninteractive_cli_requires_consent(self):
        cli = Path(__file__).with_name("setup_baciccia.py")
        env = {**os.environ, "BACCAN_DATA_DIR": str(self.base)}
        result = subprocess.run([sys.executable, str(cli), "install", "rubner-double-bass"],
                                env=env, stdin=subprocess.DEVNULL, capture_output=True, text=True, timeout=5)
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("Use --yes", result.stderr)
        self.assertFalse(self.packs.exists())

    def test_manifest_matches_catalog_and_has_credits(self):
        catalog_file = Path(__file__).resolve().parents[1] / "assets/sound-catalog/catalog.json"
        catalog = json.loads(catalog_file.read_text())
        for lib in read_manifest().values():
            self.assertEqual(lib.licence, "CC0-1.0")
            self.assertTrue(lib.authors and all(lib.authors))
            self.assertTrue(lib.source.startswith("https://"))
            self.assertRegex(lib.sha256, r"^[a-f0-9]{64}$")
            entry = next(row for row in catalog["libraries"] if row["folder"] == lib.folder)
            self.assertEqual(entry["version"], lib.version)
            self.assertEqual(set(lib.programs), {p["file"] for p in entry["programs"] if not p.get("hidden")})


if __name__ == "__main__":
    unittest.main()
