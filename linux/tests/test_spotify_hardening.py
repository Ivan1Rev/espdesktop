"""Self-review probes: token file safety, URL parser agreement, the installer."""
from __future__ import annotations

import contextlib
import io
import os
import stat
import sys
import tempfile
import unittest
from pathlib import Path

LINUX = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(LINUX))
sys.path.insert(0, str(LINUX / "tools"))

from espdesktop_companion import spotify_bridge  # noqa: E402
from espdesktop_companion.now_playing import artwork_url_allowed  # noqa: E402

import install_spicetify_extension as installer  # noqa: E402


class TokenFileSafetyTests(unittest.TestCase):
    def setUp(self) -> None:
        self.directory = tempfile.TemporaryDirectory()
        self.root = Path(self.directory.name)

    def tearDown(self) -> None:
        self.directory.cleanup()

    def test_symlinked_token_is_not_followed(self) -> None:
        elsewhere = self.root / "elsewhere"
        elsewhere.write_text("ab" * 32 + "\n")
        os.chmod(elsewhere, 0o644)
        target = self.root / "config" / "spotify-token"
        target.parent.mkdir()
        target.symlink_to(elsewhere)
        self.assertIsNone(spotify_bridge.read_token(target))
        token = spotify_bridge.load_or_create_token(target)
        self.assertNotEqual(token, "ab" * 32)
        self.assertFalse(target.is_symlink())
        self.assertEqual(stat.S_IMODE(target.stat().st_mode), 0o600)
        # The symlink's old target is untouched: neither rewritten nor chmodded.
        self.assertEqual(elsewhere.read_text(), "ab" * 32 + "\n")
        self.assertEqual(stat.S_IMODE(elsewhere.stat().st_mode), 0o644)

    def test_fifo_does_not_block(self) -> None:
        target = self.root / "spotify-token"
        os.mkfifo(target)
        self.assertIsNone(spotify_bridge.read_token(target))
        token = spotify_bridge.load_or_create_token(target)
        self.assertTrue(spotify_bridge.valid_token(token))
        self.assertTrue(target.is_file())


class ArtworkUrlParserTests(unittest.TestCase):
    def test_qt_and_python_must_agree(self) -> None:
        self.assertTrue(artwork_url_allowed("https://i.scdn.co/image/ab67616d0000b273abc"))
        self.assertTrue(artwork_url_allowed("https://i.scdn.co:443/image/x"))
        for url in (
            "https://i.scdn.co\\@evil.example/image/x",
            "https://i.scdn.co\\.evil.example/image/x",
            "https://evil.example\\@i.scdn.co/image/x",
            "https://i.scdn.co@evil.example/image/x",
            "https://i.scdn.co.evil.example/image/x",
            "https://i.scdn.co:8443/image/x",
            "http://i.scdn.co/image/x",
            "https://I.SCDN.CO./image/x",
            "https://i.scdn.co/",
        ):
            with self.subTest(url=url):
                self.assertFalse(artwork_url_allowed(url))


class InstallerTests(unittest.TestCase):
    def setUp(self) -> None:
        self.directory = tempfile.TemporaryDirectory()
        self.root = Path(self.directory.name)
        self.token_file = self.root / "companion" / "spotify-token"

    def tearDown(self) -> None:
        self.directory.cleanup()

    def run_installer(self, *args: str) -> tuple[int, str, str]:
        out, err = io.StringIO(), io.StringIO()
        with contextlib.redirect_stdout(out), contextlib.redirect_stderr(err):
            code = installer.main([*args, "--token-file", str(self.token_file)])
        return code, out.getvalue(), err.getvalue()

    def test_real_template_has_the_placeholders(self) -> None:
        template = installer.TEMPLATE.read_text(encoding="utf-8")
        filled = installer.render(template, "cd" * 32, 24848)
        self.assertNotIn("__ESPDESKTOP_", filled)
        self.assertIn("const TOKEN = '" + "cd" * 32 + "';", filled)
        self.assertIn("const PORT_SETTING = '24848';", filled)

    def test_render_refusals(self) -> None:
        with self.assertRaises(installer.InstallError):
            installer.render("no placeholders", "cd" * 32, 24848)
        with self.assertRaises(installer.InstallError):
            installer.render("__ESPDESKTOP_TOKEN__ __ESPDESKTOP_OTHER__", "cd" * 32, 24848)
        with self.assertRaises(installer.InstallError):
            installer.render("__ESPDESKTOP_TOKEN__", "cd" * 32, 30000)

    def test_dry_run_writes_nothing(self) -> None:
        destination = self.root / "out" / "ext.js"
        code, out, _ = self.run_installer("--dry-run", "--dest", str(destination))
        self.assertEqual(code, 0)
        self.assertIn("Dry run", out)
        self.assertFalse(destination.exists())
        self.assertFalse(self.token_file.exists())

    def test_install_writes_private_file_and_never_prints_the_token(self) -> None:
        destination = self.root / "out"
        destination.mkdir()
        code, out, err = self.run_installer("--dest", str(destination))
        self.assertEqual(code, 0, err)
        written = destination / installer.EXTENSION_NAME
        token = spotify_bridge.read_token(self.token_file)
        self.assertIsNotNone(token)
        self.assertEqual(stat.S_IMODE(written.stat().st_mode), 0o600)
        self.assertIn(token, written.read_text(encoding="utf-8"))
        self.assertNotIn(token, out + err)
        self.assertIn("spicetify config extensions", out)
        self.assertEqual([p.name for p in destination.iterdir()], [installer.EXTENSION_NAME])

    def test_symlinked_destination_is_replaced_not_followed(self) -> None:
        victim = self.root / "victim.txt"
        victim.write_text("keep me")
        destination = self.root / "ext.js"
        destination.symlink_to(victim)
        code, _, err = self.run_installer("--dest", str(destination))
        self.assertEqual(code, 0, err)
        self.assertFalse(destination.is_symlink())
        self.assertEqual(victim.read_text(), "keep me")

    def test_bad_port(self) -> None:
        code, _, err = self.run_installer("--dry-run", "--dest", str(self.root / "x.js"), "--port", "80")
        self.assertEqual(code, 2)
        self.assertIn("--port", err)


if __name__ == "__main__":
    unittest.main()
