#!/usr/bin/env python3
"""Check the reviewed Microsoft runtime set and the generated Tauri NSIS definition."""
import argparse
import hashlib
from pathlib import Path
import re

from stage_windows_notices import DESKTOP, FONTS, LICENSES, PORTS, component_terms

# Windows App SDK 2.6.5 self-contained x64 output, ML 2.6.93, and
# VS Community 2026 VC/Redist/MSVC/14.52.37025/x64/Microsoft.VC145.CRT.
REVIEWED = {
    'DirectML.dll': 'f81905a5feb4dfbae53a07da8b82ea9c52103a60a6d69ed747d84101c6b9c7cf',
    'Microsoft.Windows.AI.MachineLearning.dll': 'a10d8b8ab76ffd8d4a74698413b36aec0d4e6db143f9a9030369839f6097d01b',
    'onnxruntime.dll': 'be92027b29e6336605f481448e62d65eb182e396cffc01251508aa8d027822e4',
    'msvcp140.dll': '59d325227321d52b9a523ea401ce6787a5d59f78229a0ff3a6f124e5d3445685',
    'msvcp140_1.dll': '1c6522f4d005539109aa040f063659704bfda94a224142f50942573cfbcf7ec9',
    'vcruntime140.dll': 'eb1ee979bf02324712346e5bdbfc59c785388bc50d18cc2688aae4b0734915a0',
    'vcruntime140_1.dll': 'a14b4a42a2c6df04d6d53a8340816023d953406f7f3d94996c7cab30c414ff63',
    'notices/WindowsML-license.txt': '49ebddb80055d5a634b9a0b5f517b1e619e45379668e15be90b89fec2fe71bd3',
    'notices/WindowsML-ThirdPartyNotices.txt': 'c53a76501ef60db6f865f20599f220761201ac4057683acefdab37d861b86622',
}


def audit_payload(app: Path) -> None:
    notices = app / 'notices'
    expected = {f'{port}.txt' for port in PORTS} | {
        'frontend.txt', 'rust.txt', 'nsis.txt', 'webview2-sdk.txt', 'windows-runtime.txt',
        'WindowsML-license.txt', 'WindowsML-ThirdPartyNotices.txt', 'windows-ml-package.json',
        'microsoft-components.txt',
    }
    for name in sorted(expected):
        path = notices / name
        if not path.is_file() or not path.read_bytes().strip():
            raise ValueError(f'Missing or empty Windows notice: {name}')
    rust = (notices / 'rust.txt').read_text('utf-8')
    for name, (_, notice) in FONTS.items():
        if f'fonts/{name}: {notice}' not in rust:
            raise ValueError(f'Missing font attribution: {name}')
    for name in ('webview2-sdk.txt', 'nsis.txt'):
        if (notices / name).read_text('utf-8') != (LICENSES / name).read_text('utf-8'):
            raise ValueError(f'Changed Windows notice: {name}')
    for name, digest in REVIEWED.items():
        if hashlib.sha256((app / name).read_bytes()).hexdigest() != digest:
            raise ValueError(f'Review changed Microsoft input and terms: {name}')
    if hashlib.sha256((app / 'LICENSE').read_bytes().replace(b'\r\n', b'\n')).hexdigest() != (
            '3972dc9744f6499f0f9b2dbf76696f2ae7ad8af9b23dde66d6af86c9dfb36986'):
        raise ValueError('Expected complete GNU GPLv3 text')
    terms = component_terms(app / 'notices')
    if (app / 'notices/microsoft-components.txt').read_bytes() != terms:
        raise ValueError('Microsoft component agreement differs from reviewed notices')


def audit_online_bootstrapper(script: str) -> None:
    # The generated template includes inactive branches for embedded modes.
    # Check the selected mode and the actual download in its active branch.
    directives = ('!define INSTALLWEBVIEW2MODE "downloadBootstrapper"',
                  '!define WEBVIEW2BOOTSTRAPPERPATH ""', '!define WEBVIEW2INSTALLERPATH ""')
    if not set(directives).issubset(script.splitlines()):
        raise ValueError('Online setup must use the WebView2 download bootstrapper')
    section = script.partition('Section WebView2')[2].partition('SectionEnd')[0]
    branch = section.partition('!if "${INSTALLWEBVIEW2MODE}" == "downloadBootstrapper"')[2].partition('!endif')[0]
    urls = re.findall(r'^\s*NSISdl::download\s+"([^"]+)"', branch, re.M)
    if urls != ['https://go.microsoft.com/fwlink/p/?LinkId=2124703']:
        raise ValueError('Review the Microsoft WebView2 bootstrapper download source')


def audit_definition(app: Path, definition: Path) -> None:
    terms = (app / 'notices/microsoft-components.txt').read_bytes()
    script = definition.read_text(encoding='utf-8-sig')
    for directive, expected in [('!define LICENSE', None), ('!include', DESKTOP / 'src-tauri/windows/component-terms.nsh')]:
        filename = 'license_file' if expected is None else expected.name
        match = re.search(r'^' + directive + r' "([^"\n]*' + re.escape(filename) + r')"', script, re.M)
        if not match or match.start() > script.index('!insertmacro MUI_PAGE_LICENSE "${LICENSE}"'):
            raise ValueError(f'Missing NSIS agreement input: {filename}')
        path = Path(match[1])
        if (expected is None and path.read_bytes() != b'\xef\xbb\xbf' + terms) or (expected and not path.samefile(expected)):
            raise ValueError(f'Wrong NSIS agreement input: {path}')
    if not (script.index('!insertmacro MUI_PAGE_LICENSE') < script.index('Section WebView2') < script.index('Section Install')):
        raise ValueError('NSIS must show terms before installation')
    if 'WebView2FixedRuntime' in script or 'fixedRuntime' in script:
        raise ValueError('Unexpected Fixed WebView2 runtime')
    if 'WebView2 mode: Online' in (app / 'notices/windows-runtime.txt').read_text('utf-8').splitlines():
        audit_online_bootstrapper(script)


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('app', type=Path)
    mode = parser.add_mutually_exclusive_group(required=True)
    mode.add_argument('--definition', type=Path)
    mode.add_argument('--unpacked-online', action='store_true', help='Audit the extracted Online payload only')
    args = parser.parse_args()
    audit_payload(args.app)
    if args.unpacked_online:
        if (args.app / 'WebView2FixedRuntime').exists() or 'WebView2 mode: Online' not in (
                args.app / 'notices/windows-runtime.txt').read_text('utf-8').splitlines():
            raise ValueError('Expected Online Evergreen payload')
        print('Verified Online Microsoft inputs, GPLv3, notices and component agreement.')
    else:
        audit_definition(args.app, args.definition)
        print('Verified Microsoft files, complete GPLv3 and NSIS terms wiring.')
