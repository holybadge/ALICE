#!/usr/bin/python3
"""Short WebKitGTK compatibility check against an already running app harness.

Run with the system Python (PyGObject, WebKit2 4.1 and Pycairo are required):
  GDK_BACKEND=x11 WEBKIT_DISABLE_COMPOSITING_MODE=1 xvfb-run -a -s "-screen 0 1920x1080x24" /usr/bin/python3 \
    scripts/test_desktop_webkit.py

The ephemeral browser uses synthetic harness data. Software compositing checks
layout and interaction compatibility; it does not measure GPU performance.
"""

import argparse
import json
import os
from pathlib import Path
import sys
import time

import gi

gi.require_version("Gtk", "3.0")
gi.require_version("WebKit2", "4.1")
gi.require_foreign("cairo")
from gi.repository import GLib, Gtk, WebKit2  # noqa: E402


class WebKitAudit:
    def __init__(self, url, output):
        self.output = output
        self.output.mkdir(parents=True, exist_ok=True)
        self.results = []
        self.context = WebKit2.WebContext.new_ephemeral()
        self.view = WebKit2.WebView.new_with_context(self.context)
        self.window = Gtk.Window()
        self.window.set_decorated(False)
        self.window.set_default_size(1440, 900)
        self.window.add(self.view)
        self.window.show_all()
        self.view.load_uri(url)
        self.masonry_geometry = {}

    def async_result(self, start, finish, timeout=10):
        loop = GLib.MainLoop()
        result = {}

        def completed(source, task, *_):
            try:
                result["value"] = finish(task)
            except Exception as error:
                result["error"] = error
            loop.quit()

        def expired():
            result["error"] = TimeoutError("WebKit operation timed out")
            loop.quit()
            return GLib.SOURCE_REMOVE

        timer = GLib.timeout_add_seconds(timeout, expired)
        start(completed)
        loop.run()
        if not isinstance(result.get("error"), TimeoutError):
            GLib.source_remove(timer)
        if "error" in result:
            raise result["error"]
        return result.get("value")

    def evaluate(self, expression):
        script = "JSON.stringify((" + expression + "))"
        value = self.async_result(
            lambda callback: self.view.evaluate_javascript(
                script, -1, None, None, None, callback, None
            ),
            self.view.evaluate_javascript_finish,
        )
        return json.loads(value.to_string())

    def wait(self, expression, label, timeout=15):
        deadline = time.monotonic() + timeout
        last = None
        while time.monotonic() < deadline:
            try:
                last = self.evaluate(expression)
                if last:
                    return last
            except GLib.Error as error:
                # A navigation can replace the JS world before the fixture loads.
                last = str(error)
            loop = GLib.MainLoop()
            GLib.timeout_add(75, lambda: (loop.quit(), GLib.SOURCE_REMOVE)[1])
            loop.run()
        raise AssertionError(f"{label} did not become ready: {last!r}")

    def check(self, name, expression):
        result = self.evaluate(expression)
        if not result.get("pass"):
            raise AssertionError(f"{name}: {json.dumps(result, ensure_ascii=False)}")
        self.results.append({"check": name, **result})
        print(json.dumps(self.results[-1], ensure_ascii=False), flush=True)

    def click(self, element_expression):
        self.evaluate("""(() => {
          const element = """ + element_expression + """;
          if (!element || element.disabled) throw Error('Click target missing or disabled');
          element.scrollIntoView({block: 'nearest', inline: 'nearest'});
          const bounds = element.getBoundingClientRect();
          const x = bounds.left + bounds.width / 2;
          const y = bounds.top + bounds.height / 2;
          if (!element.contains(document.elementFromPoint(x, y))) {
            throw Error('Click target is obscured: ' + element.textContent);
          }
          const options = {bubbles: true, composed: true, pointerId: 1,
            pointerType: 'mouse', clientX: x, clientY: y, button: 0};
          element.dispatchEvent(new PointerEvent('pointerdown', {...options, buttons: 1}));
          element.focus();
          element.dispatchEvent(new PointerEvent('pointerup', {...options, buttons: 0}));
          element.click();
          return true;
        })()""")

    def click_selector(self, selector):
        self.click("document.querySelector(" + json.dumps(selector) + ")")

    def click_text(self, selector, text):
        self.click(
            "[...document.querySelectorAll(" + json.dumps(selector) + ")]"
            ".find(element => element.textContent.trim() === " + json.dumps(text) + ")"
        )

    def snapshot(self, name):
        self.wait("document.getAnimations().every(animation => animation.playState !== 'running' || "
                  "animation.effect?.getTiming().iterations === Infinity)", "surface animations")
        surface = self.async_result(
            lambda callback: self.view.get_snapshot(
                WebKit2.SnapshotRegion.VISIBLE,
                WebKit2.SnapshotOptions.NONE,
                None, callback, None,
            ),
            self.view.get_snapshot_finish,
        )
        path = self.output / f"{name}.png"
        surface.write_to_png(str(path))
        return str(path.resolve())

    def gallery(self, name):
        # Let sidebar transitions and the ResizeObserver finish before taking
        # dimensions; a temporarily narrower canvas can already pass overflow.
        self.evaluate("window.__webkitAuditLayout = null")
        self.wait("""(() => {
          const viewport = document.querySelector('.gallery-viewport');
          const canvas = document.querySelector('.gallery-canvas');
          if (!viewport || !canvas) return false;
          const size = [innerWidth, viewport.clientWidth, canvas.getBoundingClientRect().width].join(':');
          if (window.__webkitAuditLayout?.size !== size) {
            window.__webkitAuditLayout = {size, since: performance.now()};
            return false;
          }
          return performance.now() - window.__webkitAuditLayout.since >= 180;
        })()""", "gallery layout settling")
        geometry = """(() => {
          const viewport = document.querySelector('.gallery-viewport');
          const canvas = document.querySelector('.gallery-canvas');
          const shell = document.querySelector('.gallery-shell');
          if (!viewport || !canvas || !shell) return {pass: false};
          const width = viewport.clientWidth;
          const canvasWidth = canvas.getBoundingClientRect().width;
          const mode = ['masonry', 'grid', 'list'].find(name => shell.classList.contains(name)) || 'unknown';
          const card = shell.querySelector('.image-card');
          const cardWidth = card?.getBoundingClientRect().width || 0;
          const nestedOverflow = viewport.scrollWidth >= Math.max(width, canvasWidth) - 1;
          const boundedDocument = document.documentElement.scrollWidth <= innerWidth + 1;
          const pass = mode === 'masonry'
            ? width > 100 && canvasWidth > 0 && cardWidth > 0 && nestedOverflow && boundedDocument
            : width > 100 && viewport.scrollWidth <= width + 1 && canvasWidth <= width + 1 && boundedDocument;
          return {pass, mode,
            windowWidth: innerWidth, viewportWidth: width,
            scrollWidth: viewport.scrollWidth, canvasWidth, cardWidth,
            renderedCards: document.querySelectorAll('.image-card').length};
        })()"""
        self.wait("(" + geometry + ").pass", name)
        result = self.evaluate(geometry)
        if result.get("mode") == "masonry":
            key = str(result["windowWidth"])
            baseline = self.masonry_geometry.setdefault(key, result)
            if abs(result["cardWidth"] - baseline["cardWidth"]) > 1 or \
                    abs(result["canvasWidth"] - baseline["canvasWidth"]) > 1:
                raise AssertionError(
                    f"{name}: masonry geometry changed after sidebar toggle: "
                    f"baseline={baseline!r}, current={result!r}"
                )
            result["stableCardWidth"] = True
            result["stableCanvasWidth"] = True
        self.results.append({"check": name, **result})
        print(json.dumps(self.results[-1], ensure_ascii=False), flush=True)

    def run_width(self, width):
        self.window.resize(width, 900)
        self.wait(f"innerWidth === {width} && innerHeight === 900", "window resize")
        self.wait("Boolean(window.__taggerHarness && document.querySelector('.image-card img'))",
                  "synthetic app harness")

        for expanded in (True, False):
            current = self.evaluate(
                "document.querySelector('.sidebar-toggle').getAttribute('aria-pressed') === 'true'"
            )
            if current != expanded:
                self.click_selector(".sidebar-toggle")
            state = "details-open" if expanded else "details-closed"
            self.gallery(f"{width}-gallery-{state}")
            self.snapshot(f"webkit-{width}-gallery-{state}")

        self.evaluate("""(() => {
          const card = document.querySelector('.image-card');
          const r = card.getBoundingClientRect();
          card.dispatchEvent(new MouseEvent('contextmenu', {bubbles: true, cancelable: true,
            clientX: r.left + 40, clientY: r.top + 40}));
          return true;
        })()""")
        self.wait("Boolean(document.querySelector('.image-context-menu'))", "image menu")
        self.click_text(".image-context-menu button", "找相似图片")
        self.wait("Boolean(document.querySelector('.search-result-banner')) && document.querySelectorAll('.gallery-viewport .image-card').length >= 4",
                  "inline similarity hits")
        self.click_text(".result-algorithm-switch button", "传统指纹")
        self.wait("document.querySelector('.gallery-viewport').textContent.includes('文件哈希相同')", "fingerprint hits in main gallery")
        self.check(f"{width}-fingerprints", """(() => {
          const banner = document.querySelector('.search-result-banner');
          const card = document.querySelector('.gallery-viewport .image-card');
          const r = card.getBoundingClientRect();
          return {pass: banner.scrollWidth <= banner.clientWidth + 1 &&
            card.contains(document.elementFromPoint(r.left + 20, r.top + 20)) &&
            document.querySelector('.gallery-viewport').textContent.includes('文件哈希相同')};
        })()""")
        self.snapshot(f"webkit-{width}-fingerprints")
        self.click_text(".search-result-banner button", "返回图库")
        self.wait("!document.querySelector('.search-result-banner')", "exit fingerprint result view")

        self.click_selector(".query-console-trigger")
        self.wait("Boolean(document.querySelector('.filters.expanded'))", "query panel")
        self.click_text(".omni-search .search-modes button", "标签")
        self.wait("document.activeElement.name === 'tag-query'", "tag mode")
        self.evaluate("""(() => {
          const input = document.activeElement;
          window.initialFilterHeight = document.querySelector('.filters').offsetHeight;
          Object.getOwnPropertyDescriptor(HTMLInputElement.prototype, 'value').set.call(input, 'cat');
          input.dispatchEvent(new Event('input', {bubbles: true}));
          return true;
        })()""")
        self.wait("Boolean(document.querySelector('.inline-tag-results-portal .search-results li'))", "floating tag results")
        self.check(f"{width}-tag-overlay", """(() => {
          const panel = document.querySelector('.filters');
          const list = document.querySelector('.inline-tag-results-portal');
          const r = list.getBoundingClientRect();
          return {pass: panel.offsetHeight === window.initialFilterHeight &&
            getComputedStyle(list).position === 'fixed' && r.bottom <= innerHeight &&
            list.contains(document.elementFromPoint(r.left + 15, r.bottom - 12)),
            panelBottom: panel.getBoundingClientRect().bottom, listBottom: r.bottom};
        })()""")
        self.snapshot(f"webkit-{width}-tag-overlay")
        self.click_selector(".inline-tag-results-portal .search-results-dismiss")
        self.click_text(".omni-search .search-modes button", "语义")
        self.wait("document.activeElement.matches('.semantic-text-input')", "semantic search focus")
        self.evaluate("""(() => {
          const input = document.querySelector('.omni-search .semantic-text-input');
          Object.getOwnPropertyDescriptor(HTMLInputElement.prototype, 'value').set.call(input, '海边');
          input.dispatchEvent(new Event('input', {bubbles:true}));
          input.closest('form').dispatchEvent(new Event('submit', {bubbles:true, cancelable:true}));
          return true;
        })()""")
        self.wait("Boolean(document.querySelector('.search-result-banner')) && Boolean(document.querySelector('.gallery-result-badge'))",
                  "semantic search hits in main gallery")
        self.snapshot(f"webkit-{width}-semantic-results")
        self.click_text(".search-result-banner button", "返回图库")
        self.wait("!document.querySelector('.search-result-banner')", "exit semantic result view")
        self.click_text(".omni-search .search-modes button", "文件名")
        self.wait("document.activeElement.name === 'filter-filename'", "return to filename mode")
        self.click_selector(".query-console-trigger")
        self.wait("Boolean(document.querySelector('.filters.expanded'))", "reopen filters after semantic search")
        if not self.evaluate("document.querySelector('.advanced-filters').open"):
            self.click_selector(".advanced-filters > summary")
        self.wait("Boolean(document.querySelector('.advanced-filters[open] .filter-criteria-grid'))",
                  "advanced filters")
        self.check(f"{width}-filters-actions", """(() => {
          const panel = document.querySelector('.filters.expanded');
          const footer = panel.querySelector('.filter-footer');
          const actions = [...footer.querySelectorAll('button')];
          const visible = element => {
            const r = element.getBoundingClientRect();
            return r.width > 0 && r.height > 0 && r.top >= 0 && r.left >= 0 &&
              r.bottom <= innerHeight && r.right <= innerWidth &&
              element.contains(document.elementFromPoint(r.left + r.width / 2, r.top + r.height / 2));
          };
          const r = panel.getBoundingClientRect();
          return {pass: actions.every(visible) && panel.scrollWidth <= panel.clientWidth + 1,
            panelHeight: r.height, panelTop: r.top, panelBottom: r.bottom,
            scrollHeight: panel.scrollHeight, clientHeight: panel.clientHeight,
            actions: actions.map(element => ({text: element.textContent, visible: visible(element)}))};
        })()""")
        self.snapshot(f"webkit-{width}-advanced-filters")

        if not self.evaluate("document.querySelector('.saved-query-panel').open"):
            self.click_selector(".saved-query-panel > summary")
        self.click_text(".saved-query-controls button", "保存当前")
        self.wait("Boolean(document.querySelector('[aria-modal=true] input') === document.activeElement)",
                  "saved query dialog focus")
        self.check(f"{width}-saved-query-dialog", """(() => {
          const dialog = document.querySelector('[aria-modal=true]');
          const r = dialog.getBoundingClientRect();
          const focused = dialog.contains(document.activeElement) && document.activeElement.tagName === 'INPUT';
          return {pass: focused && r.top >= 0 && r.left >= 0 && r.bottom <= innerHeight &&
            r.right <= innerWidth && dialog.contains(document.elementFromPoint(r.left + r.width / 2, r.top + r.height / 2)),
            label: dialog.getAttribute('aria-label'), focused,
            width: r.width, height: r.height, top: r.top};
        })()""")
        self.snapshot(f"webkit-{width}-saved-query-dialog")
        self.click_text("[aria-modal=true] button", "取消")
        self.wait("!document.querySelector('[aria-modal=true]')", "dialog dismissal")

        self.click_selector(".date-filter-trigger[aria-label='修改日期起点']")
        self.wait("Boolean(document.querySelector('.date-filter-popover'))", "date portal")
        self.click_selector(".date-filter-popover [aria-label='月份']")
        self.wait("Boolean(document.querySelector('[role=listbox][aria-label=月份]'))", "month portal")
        self.snapshot(f"webkit-{width}-date-month-portal")
        self.click_selector("[role=listbox][aria-label=月份] [aria-posinset='2']")
        self.wait("Boolean(document.querySelector('.date-filter-popover [aria-label=月份]')?.textContent.includes('2 月'))",
                  "month selection")
        self.check(f"{width}-date-portal-month", """(() => {
          const date = document.querySelector('.date-filter-popover');
          const month = date?.querySelector('[aria-label=月份]');
          const r = date?.getBoundingClientRect();
          return {pass: Boolean(date && month?.textContent.includes('2 月') &&
            document.querySelector('.filters.expanded') && r.top >= 0 && r.left >= 0 &&
            r.bottom <= innerHeight && r.right <= innerWidth),
            month: month?.textContent, focusedLabel: document.activeElement?.getAttribute('aria-label')};
        })()""")
        self.click_text(".date-filter-actions button", "完成")
        self.wait("!document.querySelector('.date-filter-popover') && "
                  "/-02-/.test(document.querySelector('.date-filter-trigger[aria-label=修改日期起点]').textContent)",
                  "date commit")
        self.click_selector(".date-filter-clear[aria-label='清除修改日期起点']")
        self.click_selector("[aria-label='关闭筛选面板']")
        self.wait("!document.querySelector('.filters.expanded')", "query panel dismissal")

    def pagination(self, url):
        base = url.rsplit("/", 1)[0] + "/interaction-harness.html?pagination&manual-page&mode=grid"
        for case in ("move", "pagination-reset", "top"):
            self.view.load_uri(base + "&" + case)
            self.wait(f"location.search.endsWith('&{case}') && Boolean(document.querySelector('.image-card'))",
                      "pagination fixture")
            viewport = "document.querySelector('.gallery-viewport')"
            self.evaluate(f"{viewport}.scrollTop = {viewport}.scrollHeight")
            self.wait("Boolean(document.querySelector('.gallery-status-loading'))", "pending page")
            self.evaluate(f"{viewport}.scrollTop = " + ("0" if case == "top" else f"{viewport}.scrollTop - 640"))
            self.evaluate(f"{viewport}.dispatchEvent(new Event('scroll'))")
            self.wait("!document.querySelector('.is-scrolling')", "user scroll")
            expected = self.evaluate(f"{viewport}.scrollTop")
            if (case == "top") != (expected == 0):
                raise AssertionError(f"Unexpected {case} scroll target: {expected}")
            self.evaluate("window.dispatchEvent(new Event('append-page'))")
            self.wait("document.querySelector('.gallery-status').textContent.includes('已加载 1040 张') && "
                      "!document.querySelector('.is-scrolling')", "appended page")
            self.check(f"append-{case}", f"""({{
                pass: Math.abs({viewport}.scrollTop - {expected}) <= 2,
                expected: {expected}, actual: {viewport}.scrollTop
            }})""")

    def settings_tray(self, url):
        self.view.load_uri(url.split("?")[0] + "?case=inference-progress-bar")
        self.wait("Boolean(document.querySelector('.task-progress .task-ep-badge'))", "active tray")
        self.click_text(".sidebar button", "设置")
        self.wait("Boolean(document.querySelector('.settings-nav-item[data-settings-tab=\"ai\"]'))", "ai tab")
        self.click_selector('.settings-nav-item[data-settings-tab="ai"]')
        self.wait("Boolean(document.querySelector('.settings-page .semantic-model-item'))", "models")
        for width in (1800, 1040):
            self.window.resize(width, 900)
            self.wait(f"innerWidth === {width}", "settings resize")
            self.check(f"{width}-settings-tray", """(() => {
              const page = document.querySelector('.settings-page');
              page.scrollTop = page.scrollHeight;
              const tray = document.querySelector('.task-progress');
              const r = tray.getBoundingClientRect();
              const gap = page.getBoundingClientRect().right - r.right;
              return {pass: gap >= 32 && page.scrollTop > 0 && page.scrollWidth <= page.clientWidth + 1 &&
                tray.contains(document.elementFromPoint(r.left + 20, r.top + 24)),
                scrollbarClearance: gap, scrollTop: page.scrollTop, clientWidth: page.clientWidth,
                scrollWidth: page.scrollWidth};
            })()""")
            self.snapshot(f"webkit-{width}-settings-tray")
            self.click_selector('.task-tray-toggle[aria-expanded="true"]')
            self.wait("Boolean(document.querySelector('.task-progress.collapsed'))", "collapsed tray")
            self.check(f"{width}-tray-progress-only", """(() => {
              const tray = document.querySelector('.task-progress');
              const bar = tray.querySelector('[role=progressbar]');
              const r = bar.getBoundingClientRect();
              return {pass: !tray.textContent.trim() && r.height > 0 && r.height <= 10 &&
                document.elementFromPoint(r.left + r.width / 2, r.top + r.height / 2)?.matches('.task-tray-toggle')};
            })()""")
            self.click_selector('.task-tray-toggle[aria-expanded="false"]')
            self.wait("Boolean(document.querySelector('.task-progress-header'))", "expanded tray")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--url", default="http://127.0.0.1:1422/app-harness.html")
    parser.add_argument("--output-dir", type=Path, default=Path(".ci/gui-audit"))
    args = parser.parse_args()
    audit = WebKitAudit(args.url, args.output_dir)
    report = {
        "engine": f"WebKitGTK {WebKit2.get_major_version()}.{WebKit2.get_minor_version()}.{WebKit2.get_micro_version()}",
        "ephemeral": audit.context.is_ephemeral(),
        "softwareCompositing": os.environ.get("WEBKIT_DISABLE_COMPOSITING_MODE") == "1",
        "url": args.url,
        "checks": audit.results,
    }
    try:
        for width in (1440, 1040):
            audit.run_width(width)
        audit.settings_tray(args.url)
        audit.pagination(args.url)
        report["passed"] = True
    except Exception as error:
        report["passed"] = False
        report["error"] = str(error)
        try:
            report["failureScreenshot"] = audit.snapshot("webkit-failure")
        except Exception as snapshot_error:
            report["snapshotError"] = str(snapshot_error)
    finally:
        path = args.output_dir / "webkit-results.json"
        path.write_text(json.dumps(report, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")
        audit.window.destroy()
    print(json.dumps({"passed": report["passed"], "report": str(path.resolve()),
                      "error": report.get("error")}, ensure_ascii=False), flush=True)
    return 0 if report["passed"] else 1


if __name__ == "__main__":
    sys.exit(main())
