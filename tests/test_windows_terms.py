"""Exercise the generated NSIS download checks without running setup."""
from pathlib import Path
import sys
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'scripts'))
from check_windows_terms import audit_online_bootstrapper


ONLINE = '''!define INSTALLWEBVIEW2MODE "downloadBootstrapper"
!define WEBVIEW2BOOTSTRAPPERPATH ""
!define WEBVIEW2INSTALLERPATH ""
Section WebView2
  !if "${INSTALLWEBVIEW2MODE}" == "downloadBootstrapper"
    NSISdl::download "https://go.microsoft.com/fwlink/p/?LinkId=2124703" "installer.exe"
  !endif
  !if "${INSTALLWEBVIEW2MODE}" == "offlineInstaller"
    File "${WEBVIEW2INSTALLERPATH}"
  !endif
SectionEnd
'''


class OnlineSetupTest(unittest.TestCase):
    def test_selected_download_branch(self):
        audit_online_bootstrapper(ONLINE)

    def test_changed_origin_mode_or_embedded_path_requires_review(self):
        for old, new in [('2124703', '1234'), ('go.microsoft.com', 'example.org'),
                         ('downloadBootstrapper', 'offlineInstaller'),
                         ('WEBVIEW2INSTALLERPATH ""', 'WEBVIEW2INSTALLERPATH "setup.exe"'),
                         ('NSISdl::download', '; NSISdl::download'),
                         ('Section WebView2', 'Section WebView2\nSectionEnd')]:
            with self.subTest(change=new), self.assertRaises(ValueError):
                audit_online_bootstrapper(ONLINE.replace(old, new, 1))


if __name__ == '__main__':
    unittest.main()
