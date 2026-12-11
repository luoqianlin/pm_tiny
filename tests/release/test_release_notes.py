#!/usr/bin/env python3

import importlib.util
import json
import pathlib
import tarfile
import tempfile
import unittest


ROOT = pathlib.Path(__file__).resolve().parents[2]
MODULE_PATH = ROOT / "scripts" / "release" / "generate_release_notes.py"
SPEC = importlib.util.spec_from_file_location("generate_release_notes", str(MODULE_PATH))
notes = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(notes)


class ReleaseNotesTest(unittest.TestCase):
    def test_notes_include_build_environment_and_source_fallback(self):
        with tempfile.TemporaryDirectory(prefix="pm-tiny-notes-test-") as temporary:
            root = pathlib.Path(temporary)
            stage = root / "pm-tiny-4.1.1-linux-x86_64"
            stage.mkdir()
            (stage / "RELEASE-METADATA.json").write_text(json.dumps({
                "version": "4.1.1", "architecture": "x86_64",
                "build_environment": {"compiler": "GCC 9.4.0", "os": "Ubuntu 20.04"},
                "compatibility": {"max_glibc": "2.17"},
            }), encoding="utf-8")
            archive_path = root / "pm-tiny-4.1.1-linux-x86_64.tar.gz"
            with tarfile.open(archive_path, "w:gz") as archive:
                archive.add(stage, arcname=stage.name)
            output = root / "notes.md"
            notes.generate(type("Args", (), {
                "assets_dir": root, "version": "4.1.1", "output": output,
                "compatibility_notice": "not compatible with 1.1.4",
                "migration_note": "re-add environment configuration",
                "ai_model": "gpt-5.6-sol medium"})())
            content = output.read_text(encoding="utf-8")
            self.assertIn("GCC 9.4.0", content)
            self.assertIn("Build PM_Tiny from source", content)
            self.assertIn("not compatible with 1.1.4", content)
            self.assertIn("gpt-5.6-sol medium", content)

    def test_missing_build_environment_is_rejected(self):
        with tempfile.TemporaryDirectory(prefix="pm-tiny-notes-test-") as temporary:
            root = pathlib.Path(temporary)
            stage = root / "pm-tiny-4.1.1-linux-x86_64"
            stage.mkdir()
            (stage / "RELEASE-METADATA.json").write_text(
                '{"version":"4.1.1","architecture":"x86_64"}\n', encoding="utf-8")
            archive_path = root / "pm-tiny-4.1.1-linux-x86_64.tar.gz"
            with tarfile.open(archive_path, "w:gz") as archive:
                archive.add(stage, arcname=stage.name)
            with self.assertRaisesRegex(ValueError, "build_environment"):
                notes.generate(type("Args", (), {
                    "assets_dir": root, "version": "4.1.1", "output": root / "notes.md",
                    "compatibility_notice": "compatibility",
                    "migration_note": "migration",
                    "ai_model": "model"})())


if __name__ == "__main__":
    unittest.main()
