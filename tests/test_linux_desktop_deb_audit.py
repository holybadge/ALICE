import unittest
from pathlib import Path
from tempfile import TemporaryDirectory

from scripts.linux_bundle_audit import notice_hashes

from scripts.audit_linux_desktop_deb import (
    missing_required_dependencies,
    parse_dependencies,
)
from scripts.patch_linux_desktop_deb import patch_control


class LinuxDesktopDebAuditTest(unittest.TestCase):
    def test_parses_versioned_and_unversioned_dependencies(self):
        self.assertEqual(
            parse_dependencies(
                "libc6 (>= 2.39), libopencv-core410,\n libstdc++6 (>= 14)"
            ),
            ["libc6", "libopencv-core410", "libstdc++6"],
        )

    def test_accepts_ubuntu_2404_and_debian_13_soname_dependencies(self):
        base = ["libc6", "libgcc-s1", "libsqlite3-0", "libstdc++6", "libwebkit2gtk-4.1-0"]
        noble = base + [
            "libgtk-3-0t64", "libjsoncpp25", "libopencv-core406t64",
            "libopencv-imgcodecs406t64", "libopencv-imgproc406t64", "libopencv-videoio406t64",
        ]
        trixie = base + [
            "libgtk-3-0", "libjsoncpp26", "libopencv-core410",
            "libopencv-imgcodecs410", "libopencv-imgproc410", "libopencv-videoio410",
        ]
        self.assertEqual(missing_required_dependencies(noble), [])
        self.assertEqual(missing_required_dependencies(trixie), [])
        self.assertEqual(
            missing_required_dependencies(base + ["libgtk-3-0t64"]),
            ["jsoncpp", "OpenCV core", "OpenCV imgcodecs", "OpenCV imgproc", "OpenCV videoio"],
        )

    def test_adds_legacy_package_compatibility(self):
        control = patch_control("Package: alice\nVersion: 0.1.0\n")
        self.assertIn("Package: alice-desktop\n", control)
        self.assertIn("Provides: tagger (= 0.1.0)\n", control)
        self.assertIn("Replaces: tagger (<= 0.1.0)\n", control)
        self.assertIn("Conflicts: tagger (<= 0.1.0)\n", control)

    def test_replaces_tauri_dependencies_with_elf_requirements(self):
        actual = "libssl4 (>= 4.0.0), libgtk-3-0t64 (>= 3.24.30)"
        control = patch_control("Package: alice\nDepends: libgtk-3-0, libssl3t64\n", actual)
        self.assertIn(f"Depends: {actual}\n", control)
        self.assertNotIn("libssl3", control)
        with self.assertRaisesRegex(ValueError, "Depends"):
            patch_control("Package: alice\n", actual)

    def test_notices_require_nonempty_upstream_text(self):
        with TemporaryDirectory() as directory:
            root = Path(directory)
            notices = root / "notices"
            (notices / "onnxruntime").mkdir(parents=True)
            for name in ("LICENSE", "NOTICE", "WINDOWS-ML-EXCEPTION.txt", "frontend.txt", "onnxruntime/LICENSE",
                         "onnxruntime/ThirdPartyNotices.txt", "onnxruntime/VERSION_NUMBER"):
                (notices / name).write_text("fixture", encoding="utf-8")
            hashes = notice_hashes(root / "lib")
            self.assertEqual(len(hashes), 7)
            self.assertIn("WINDOWS-ML-EXCEPTION.txt", hashes)
            (notices / "onnxruntime/LICENSE").write_text(" ", encoding="utf-8")
            with self.assertRaisesRegex(ValueError, "onnxruntime/LICENSE"):
                notice_hashes(root / "lib")

    def test_rejects_preexisting_compatibility_fields(self):
        with self.assertRaisesRegex(ValueError, "already defines Provides"):
            patch_control("Package: alice\nProvides: tagger\n")

    def test_rejects_an_unexpected_package_identity(self):
        with self.assertRaisesRegex(ValueError, "Package: alice"):
            patch_control("Package: unrelated\nVersion: 0.1.0\n")


if __name__ == "__main__":
    unittest.main()
