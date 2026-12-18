import { setTimeout as delay } from "node:timers/promises";

const assert = (condition, message) => {
  if (!condition) throw new Error(message);
};

// Uses trusted CDP input: dispatching DOM wheel events or constructing a Selection
// would bypass the browser behavior that these regressions need to exercise.
export async function testSidebarInteractions({ cdp, evaluate, waitUntil, click, key, loadApp, captureScreenshot }) {
  const mouse = (type, point, extra = {}) => cdp.call("Input.dispatchMouseEvent", { type, ...point, ...extra });
  const shortcut = async (letter) => {
    const params = { key: letter, code: `Key${letter.toUpperCase()}`, modifiers: 2, windowsVirtualKeyCode: letter.toUpperCase().charCodeAt(0) };
    await cdp.call("Input.dispatchKeyEvent", { type: "keyDown", ...params });
    await cdp.call("Input.dispatchKeyEvent", { type: "keyUp", ...params });
  };
  await cdp.call("Emulation.setDeviceMetricsOverride", { width: 1440, height: 640, deviceScaleFactor: 1, mobile: false });
  try {
    await loadApp("sidebar-interactions");
    await click(".image-card-action");
    await waitUntil("document.querySelectorAll('.tag-editor .display-tag').length >= 16", "sidebar fixture tags did not load");
    const expected = Array.from({ length: 32 }, (_, index) => `copy_tag_${String(index).padStart(2, "0")}`).join(", ");
    assert(await evaluate("document.querySelector('.sidebar-all-tags').getAttribute('aria-expanded') === 'false'"), "copy fixture should start collapsed");
    await click('.tag-section-header button[aria-label="复制全部标签"]');
    await waitUntil(`window.__taggerHarness.lastClipboardText === ${JSON.stringify(expected)}`, "copy all omitted collapsed tags");
    const wheelOver = async (selector, edge = false) => {
      const setup = await evaluate(`(async () => {
        const panel = document.querySelector('.tag-editor');
        const target = document.querySelector(${JSON.stringify(selector)});
        target.scrollIntoView({ block: 'center', behavior: 'instant' });
        if (${edge}) panel.scrollTop = (panel.scrollHeight - panel.clientHeight) / 2;
        if (target instanceof HTMLTextAreaElement) target.scrollTop = 0;
        await new Promise((resolve) => requestAnimationFrame(() => requestAnimationFrame(resolve)));
        const bounds = target.getBoundingClientRect();
        const outer = panel.getBoundingClientRect();
        const x = ${edge} ? outer.left + 3 : (bounds.left + bounds.right) / 2;
        const y = ${edge} ? (outer.top + outer.bottom) / 2 : Math.max(outer.top + 4, Math.min(outer.bottom - 4, (bounds.top + bounds.bottom) / 2));
        const hit = document.elementFromPoint(x, y);
        return { x, y, before: panel.scrollTop, max: panel.scrollHeight - panel.clientHeight,
          hit: ${edge} ? panel === hit : target === hit || target.contains(hit),
          hitDescription: hit?.outerHTML.slice(0, 140), galleryTop: document.querySelector('.gallery-viewport').scrollTop };
      })()`);
      assert(setup.max > 150 && setup.hit, `sidebar wheel fixture missed ${selector}: ${JSON.stringify(setup)}`);
      const deltaY = setup.before > 120 ? -100 : 100;
      await mouse("mouseMoved", { x: setup.x, y: setup.y });
      await mouse("mouseWheel", { x: setup.x, y: setup.y }, { deltaX: 0, deltaY });
      await waitUntil(`Math.abs(document.querySelector('.tag-editor').scrollTop - ${setup.before}) > 2`,
        `sidebar did not scroll over ${selector}${edge ? ' (panel edge)' : ''}: ${JSON.stringify(setup)}`, 2500);
      await delay(180);
      assert(await evaluate(`document.querySelector('.gallery-viewport').scrollTop === ${setup.galleryTop}`),
        `sidebar wheel leaked into the gallery over ${selector}`);
    };
    await wheelOver(".tag-category-group > header");
    await click(".sidebar-all-tags");
    await waitUntil("document.querySelectorAll('.tag-editor .display-tag').length === 32", "sidebar tags did not expand");
    // Verify expanded tag state persists across switching to another image.
    await evaluate("document.querySelectorAll('.image-card .image-card-action')[1]?.click()");
    await delay(120);
    await waitUntil("document.querySelectorAll('.tag-editor .display-tag').length === 32 && JSON.parse(localStorage.getItem('tagger-desktop-preferences-v1') || '{}').showAllSidebarTags === true", "expanded sidebar tag state was not remembered across image switches");
    await evaluate("document.querySelectorAll('.image-card .image-card-action')[0]?.click()");
    await delay(120);
    await waitUntil("document.querySelectorAll('.tag-editor .display-tag').length === 32", "expanded sidebar tag state did not remain active on original image");
    for (const selector of [".detail-header h2", ".tag-category-group > header", ".tag-flow .display-tag", ".detail-more > summary", ".detail-path dd", ".dominant-color-item code", ".note-editor textarea"]) {
      await wheelOver(selector);
    }
    await wheelOver(".tag-editor", true);

    // A long note first scrolls its own content; at its top edge the same upward
    // gesture must continue scrolling the surrounding inspector.
    const note = await evaluate(`(async () => {
      const input = document.querySelector('.note-editor textarea');
      input.scrollIntoView({ block: 'center', behavior: 'instant' });
      input.scrollTop = input.scrollHeight - input.clientHeight;
      await new Promise((resolve) => requestAnimationFrame(resolve));
      const bounds = input.getBoundingClientRect();
      return { x: bounds.left + bounds.width / 2, y: bounds.top + bounds.height / 2, before: input.scrollTop,
        panelTop: document.querySelector('.tag-editor').scrollTop };
    })()`);
    assert(note.before > 100, "sidebar note fixture did not overflow");
    await mouse("mouseMoved", { x: note.x, y: note.y });
    await mouse("mouseWheel", { x: note.x, y: note.y }, { deltaX: 0, deltaY: -70 });
    await waitUntil(`document.querySelector('.note-editor textarea').scrollTop < ${note.before - 2}`, "long note did not scroll internally");
    await delay(180);
    assert(await evaluate(`document.querySelector('.tag-editor').scrollTop === ${note.panelTop}`), "scrolling inside a long note moved the whole inspector prematurely");
    await wheelOver(".note-editor textarea");

    const origin = await evaluate("location.origin");
    await cdp.call("Browser.grantPermissions", { origin, permissions: ["clipboardReadWrite", "clipboardSanitizedWrite"] });
    const gallerySelection = await evaluate("[...document.querySelectorAll('.image-card.selected')].map((node) => node.dataset.imageId).join(',')");
    const dragAndCopy = async (selector) => {
      const text = await evaluate(`(async () => {
        const target = document.querySelector(${JSON.stringify(selector)});
        target.scrollIntoView({ block: 'center', behavior: 'instant' });
        document.activeElement?.blur();
        window.getSelection().removeAllRanges();
        await new Promise((resolve) => requestAnimationFrame(() => requestAnimationFrame(resolve)));
        const walker = document.createTreeWalker(target, NodeFilter.SHOW_TEXT);
        const nodes = [];
        while (walker.nextNode()) if (walker.currentNode.textContent.trim()) nodes.push(walker.currentNode);
        const first = nodes[0], last = nodes.at(-1);
        const startRange = document.createRange(), endRange = document.createRange();
        startRange.setStart(first, 0); startRange.setEnd(first, 1);
        endRange.setStart(last, last.length - 1); endRange.setEnd(last, last.length);
        const start = startRange.getBoundingClientRect(), end = endRange.getBoundingClientRect();
        return { expected: target.textContent.trim(), start: { x: start.left + 0.1, y: start.top + start.height / 2 },
          end: { x: end.right - 0.1, y: end.top + end.height / 2 } };
      })()`);
      await mouse("mouseMoved", text.start);
      await mouse("mousePressed", text.start, { button: "left", buttons: 1, clickCount: 1 });
      for (let step = 1; step <= 8; step += 1) {
        await mouse("mouseMoved", { x: text.start.x + (text.end.x - text.start.x) * step / 8,
          y: text.start.y + (text.end.y - text.start.y) * step / 8 }, { button: "left", buttons: 1 });
      }
      await mouse("mouseReleased", text.end, { button: "left", buttons: 0, clickCount: 1 });
      const selected = await evaluate("window.getSelection().toString()");
      assert(selected === text.expected, `sidebar drag could not select ${selector}: ${JSON.stringify({ expected: text.expected, selected })}`);
      await shortcut("c");
      await waitUntil(`navigator.clipboard.readText().then((value) => value === ${JSON.stringify(text.expected)})`,
        `Ctrl+C did not copy selected sidebar text from ${selector}`, 2500);
      // Paste through the browser's default keyboard action, independent of the
      // Tauri clipboard mock used by explicit context-menu copy commands.
      await evaluate(`(() => {
        const probe = document.createElement('textarea');
        probe.id = 'sidebar-copy-probe';
        probe.style.cssText = 'position:fixed;left:0;bottom:0;width:10px;height:10px;opacity:0';
        document.body.append(probe); probe.focus();
      })()`);
      await shortcut("v");
      await waitUntil(`document.querySelector('#sidebar-copy-probe').value === ${JSON.stringify(text.expected)}`,
        `Ctrl+V did not paste selected sidebar text from ${selector}`, 2500);
      await evaluate("document.querySelector('#sidebar-copy-probe').remove()");
      assert(await evaluate("[...document.querySelectorAll('.image-card.selected')].map((node) => node.dataset.imageId).join(',')") === gallerySelection,
        `sidebar text selection changed gallery selection for ${selector}`);
    };
    for (const selector of [".detail-header h2", ".detail-path dd", ".dominant-color-item code", ".tag-flow .display-tag"]) {
      await dragAndCopy(selector);
    }

    // Selecting tag text must retain its existing right-click actions.
    const tagPoint = await evaluate(`(() => {
      const target = document.querySelector('.tag-flow .display-tag');
      const bounds = target.getBoundingClientRect();
      return { x: bounds.left + bounds.width / 2, y: bounds.top + bounds.height / 2, name: target.textContent };
    })()`);
    await mouse("mousePressed", { x: tagPoint.x, y: tagPoint.y }, { button: "right", buttons: 2, clickCount: 1 });
    await mouse("mouseReleased", { x: tagPoint.x, y: tagPoint.y }, { button: "right", buttons: 0, clickCount: 1 });
    await waitUntil("Boolean(document.querySelector('.tag-context-menu'))", "selectable tag lost its context menu");
    await click(".tag-context-menu [role=menuitem]");
    await waitUntil(`window.__taggerHarness.lastClipboardText === ${JSON.stringify(tagPoint.name)}`, "tag context-menu copy stopped working");
    await click(".dominant-color-panel > summary");
    assert(await evaluate("!document.querySelector('.dominant-color-panel').open && document.querySelector('.note-panel').open"), "selectable sidebar text broke independent disclosures");
    await click(".dominant-color-panel > summary");
    await click(".note-panel > summary");
    assert(await evaluate("!document.querySelector('.note-panel').open && document.querySelector('.dominant-color-panel').open"), "note disclosure no longer operates independently");
    await click(".note-panel > summary");
    await click(".sidebar-all-tags");
    await waitUntil("document.querySelectorAll('.tag-editor .display-tag').length < 32 && JSON.parse(localStorage.getItem('tagger-desktop-preferences-v1') || '{}').showAllSidebarTags === false", "collapsing sidebar tags did not persist preference");
    await key("Escape");
    await captureScreenshot("sidebar-scroll-and-copy");

    // Interface language is a desktop preference, not a tag dictionary mode.
    await cdp.call("Emulation.setDeviceMetricsOverride", { width: 1040, height: 800, deviceScaleFactor: 1, mobile: false });
    await click(".sidebar-settings");
    await waitUntil("Boolean(document.querySelector('.ui-language'))", "language controls missing");
    assert(await evaluate(`document.querySelector('.ui-language [lang="en"]').textContent.includes('实验性')`), "experimental English is not marked in Chinese");
    const tagLanguage = await evaluate(`JSON.parse(localStorage.getItem('tagger-desktop-preferences-v1')).tagDisplayLanguage`);
    await click('.ui-language [lang="en"]');
    await waitUntil(`document.documentElement.lang === 'en' && document.querySelector('.settings-page h1')?.textContent === 'Settings'`, "English selection did not update the page");
    assert(await evaluate(`JSON.parse(localStorage.getItem('tagger-desktop-preferences-v1')).tagDisplayLanguage === ${JSON.stringify(tagLanguage)}`), "interface language changed tag display language");
    for (const tabId of ["appearance", "browsing", "directories", "ai", "data", "system"]) {
      await click(`.settings-nav-item[data-settings-tab="${tabId}"]`);
      await waitUntil(`document.querySelector('.settings-nav-item[data-settings-tab="${tabId}"]')?.getAttribute('aria-selected') === 'true'`, `settings tab ${tabId} did not activate`);
      const leakedHan = await evaluate(`(() => {
        const text = (document.querySelector('.settings-page')?.innerText || '')
          .replace(/简体中文/g, '')
          .replace(/图库 [A-Z]/g, '');
        const match = text.match(/[^\\n]*\\p{Script=Han}[^\\n]*/u);
        return match ? match[0] : null;
      })()`);
      assert(!leakedHan, `English settings tab ${tabId} leaked Chinese text: ${leakedHan}`);
      assert(await evaluate(`Array.from(document.querySelectorAll('.sidebar button, .settings-page .segmented button, .settings-page .setting-row')).every(node => node.scrollWidth <= node.clientWidth + 1)`), `English controls overflow at 1040 px on tab ${tabId}`);
    }
    await click('.settings-nav-item[data-settings-tab="appearance"]');
    await waitUntil(`document.querySelector('.ui-language button[lang="en"]')?.textContent.includes('experimental')`, "experimental English is not marked in English");
    await captureScreenshot("settings-english");
    await loadApp("language-reload");
    await waitUntil(`document.documentElement.lang === 'en' && document.querySelector('.sidebar-settings')?.textContent === 'Settings'`, "English preference was not restored");
    await click(".sidebar-settings");
    await waitUntil(`Boolean(document.querySelector('.ui-language [aria-pressed=true][lang=en]'))`, "English control not selected after reload");
    await click('.ui-language [lang="zh-CN"]');
    await waitUntil(`document.documentElement.lang === 'zh-CN' && document.querySelector('.sidebar-settings')?.textContent === '设置'`, "could not switch back to Chinese");
  } finally {
    await cdp.call("Emulation.clearDeviceMetricsOverride");
  }
}
