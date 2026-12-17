from pathlib import Path
from tempfile import TemporaryDirectory
import unittest
from unittest.mock import patch

from scripts.linux_bundle_audit import (
    AUDIT_SYSTEM_LIBRARY_DIRS,
    FORBIDDEN_NEEDED_PREFIXES,
    audit_binary,
    parse_dynamic_section,
    parse_ldd,
)


class LinuxBundleAuditTest(unittest.TestCase):
    def test_audit_library_order_prefers_distribution_over_host_cuda(self):
        self.assertEqual(AUDIT_SYSTEM_LIBRARY_DIRS[0], "/usr/lib/x86_64-linux-gnu")
        self.assertTrue("libcudart.so.14".startswith(FORBIDDEN_NEEDED_PREFIXES))

    def test_parses_dynamic_dependencies_and_search_paths(self):
        needed, paths = parse_dynamic_section(
            """
 0x0000000000000001 (NEEDED) Shared library: [libonnxruntime.so.1]
 0x000000000000001d (RUNPATH) Library runpath: [$ORIGIN/lib:/opt/legacy]
"""
        )
        self.assertEqual(needed, ["libonnxruntime.so.1"])
        self.assertEqual(paths, ["$ORIGIN/lib", "/opt/legacy"])

    def test_parses_resolved_and_missing_ldd_entries(self):
        dependencies = parse_ldd(
            """
libonnxruntime.so.1 => /tmp/runtime/libonnxruntime.so.1 (0x1)
libopencv_core.so.410 => /usr/lib/x86_64-linux-gnu/libopencv_core.so.410 (0x2)
libmissing.so.1 => not found
/lib64/ld-linux-x86-64.so.2 (0x3)
"""
        )
        self.assertEqual(
            dependencies["libonnxruntime.so.1"],
            "/tmp/runtime/libonnxruntime.so.1",
        )
        self.assertIsNone(dependencies["libmissing.so.1"])
        self.assertEqual(
            dependencies["ld-linux-x86-64.so.2"],
            "/lib64/ld-linux-x86-64.so.2",
        )

    def test_rejects_pinned_libonnxruntime_needed_entry(self):
        with TemporaryDirectory() as directory:
            root = Path(directory)
            binary = root / "tagger_local_backend"
            binary.write_bytes(b"\x7fELF")
            with patch(
                "scripts.linux_bundle_audit.run_tool",
                return_value=(
                    " 0x0000000000000001 (NEEDED) Shared library: [libonnxruntime.so.1]\n"
                ),
            ):
                with self.assertRaisesRegex(ValueError, "dynamically"):
                    audit_binary(binary, root, "sidecar", [], [])


if __name__ == "__main__":
    unittest.main()
