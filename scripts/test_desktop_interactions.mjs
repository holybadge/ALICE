#!/usr/bin/env node
/* Dependency-free Chrome CDP interaction gate; WebKitGTK coverage is in test_desktop_webkit.py. */

import { spawn, spawnSync } from "node:child_process";
import { existsSync, mkdirSync, mkdtempSync, rmSync, writeFileSync } from "node:fs";
import { basename, dirname, join, resolve } from "node:path";
import { fileURLToPath } from "node:url";
import { setTimeout as delay } from "node:timers/promises";
import { testSidebarInteractions } from "./test_sidebar_interactions.mjs";

const repository = resolve(dirname(fileURLToPath(import.meta.url)), "..");
const vitePort = 1421;
const debuggingPort = 9223;
const profileRoot = join(repository, ".ci", "browser-profiles");
mkdirSync(profileRoot, { recursive: true });
const temporaryProfile = mkdtempSync(join(profileRoot, "tagger-chrome-cdp-"));
const childLogs = [];
const screenshotDirectory = process.env.ALICE_GUI_SCREENSHOT_DIR
  ? resolve(repository, process.env.ALICE_GUI_SCREENSHOT_DIR)
  : null;
if (screenshotDirectory) mkdirSync(screenshotDirectory, { recursive: true });

// Runs in the page, so color-mix(), inherited variables and the cascade are resolved by Chrome.
function checkThemeMatrix() {
  const root = document.documentElement;
  const { theme, palette } = root.dataset;
  const probe = document.createElement('div');
  probe.innerHTML = `<style>* { transition: none !important; }</style>
    <div class="ai-runtime-actions"><button class="ai-primary-action">安装组件</button></div>
    <div class="ai-control-meta"><span class="setting-badge"></span></div>
    <div class="image-card active selected"></div>`;
  probe.style.cssText = 'position:fixed; top:0; left:0; width:180px; visibility:hidden';
  document.body.append(probe);
  const badge = probe.querySelector('.setting-badge');
  badge.textContent = 'ModelNameWithoutBreaks'.repeat(10);
  const action = probe.querySelector('button');
  const ctx = document.createElement('canvas').getContext('2d', { willReadFrequently: true });
  function luminance(color) {
    ctx.clearRect(0, 0, 1, 1);
    ctx.fillStyle = color;
    ctx.fillRect(0, 0, 1, 1);
    const [r, g, b, a] = ctx.getImageData(0, 0, 1, 1).data;
    if (a !== 255) throw new Error(`Expected opaque color, got ${color}`);
    const linear = (n) => n <= 10 ? n / 3294.6 : ((n / 255 + 0.055) / 1.055) ** 2.4;
    return 0.2126 * linear(r) + 0.7152 * linear(g) + 0.0722 * linear(b);
  }
  const failures = [];
  function check(label, foreground, background, minimum = 4.5) {
    const a = luminance(foreground), b = luminance(background);
    const ratio = (Math.max(a, b) + 0.05) / (Math.min(a, b) + 0.05);
    if (ratio < minimum) failures.push(`${root.dataset.theme}/${root.dataset.palette} ${label}: ${ratio.toFixed(2)}`);
  }
  try {
    for (const mode of ['light', 'dark']) {
      root.dataset.theme = mode;
      for (const option of document.querySelectorAll('.palette-options button')) {
        root.dataset.palette = option.dataset.palette;
        const token = (name) => getComputedStyle(root).getPropertyValue('--ui-' + name).trim();
        const card = getComputedStyle(probe.querySelector('.image-card'));
        if (luminance(card.outlineColor) !== luminance(token('focus-border'))) {
          failures.push(`${mode}/${option.dataset.palette} checked card lost its focus color`);
        }
        if (option.dataset.palette === 'gold' && luminance(token('focus-border')) < (mode === 'light' ? 0.20 : 0.65)) {
          failures.push(`${mode}/gold focus too dim`);
        }
        for (const bg of ['canvas', 'surface', 'surface-raised', 'control', 'control-hover']) {
          check(`muted/${bg}`, token('text-muted'), token(bg));
          check(`focus/${bg}`, token('focus-border'), token(bg), 3);
        }
        for (const element of [action, badge, document.querySelector('.sidebar button.active'),
          document.querySelector('.theme-segment [aria-pressed="true"]')]) {
          const style = getComputedStyle(element);
          check(element.className, style.color, style.backgroundColor);
        }
        check('primary hover', getComputedStyle(action).color, token('accent-hover'));
        check('selected hover', token('accent-ink'), token('control-active-hover'));
      }
    }
    if (badge.scrollWidth > badge.clientWidth || badge.clientWidth > probe.clientWidth || badge.clientHeight < 30) {
      failures.push('long setting status did not wrap');
    }
    return failures;
  } finally {
    root.dataset.theme = theme;
    root.dataset.palette = palette;
    probe.remove();
  }
}

function browserExecutable() {
  const configured = process.env.CHROME_BIN;
  if (configured) return configured;
  if (process.platform !== "win32") {
    for (const candidate of ["google-chrome", "google-chrome-stable", "chromium", "chromium-browser"]) {
      const probe = spawnSync("which", [candidate], { encoding: "utf8" });
      if (probe.status === 0 && probe.stdout.trim()) return probe.stdout.trim();
    }
    return "google-chrome";
  }

  const candidates = [
    join(process.env.PROGRAMFILES ?? "", "Google/Chrome/Application/chrome.exe"),
    join(process.env["PROGRAMFILES(X86)"] ?? "", "Google/Chrome/Application/chrome.exe"),
    join(process.env.LOCALAPPDATA ?? "", "Google/Chrome/Application/chrome.exe"),
    join(process.env.PROGRAMFILES ?? "", "Microsoft/Edge/Application/msedge.exe"),
    join(process.env["PROGRAMFILES(X86)"] ?? "", "Microsoft/Edge/Application/msedge.exe"),
  ];
  const executable = candidates.find((candidate) => existsSync(candidate));
  if (!executable) throw new Error("Chrome or Edge executable was not found");
  return executable;
}

function start(command, args) {
  const child = spawn(command, args, {
    cwd: repository,
    detached: true,
    stdio: ["ignore", "pipe", "pipe"],
  });
  const collect = (data) => {
    childLogs.push(data.toString());
    if (childLogs.length > 80) childLogs.shift();
  };
  child.stdout.on("data", collect);
  child.stderr.on("data", collect);
  return child;
}

async function waitForJson(url, timeoutMilliseconds = 20000) {
  const deadline = Date.now() + timeoutMilliseconds;
  while (Date.now() < deadline) {
    try {
      const response = await fetch(url, { signal: AbortSignal.timeout(2000) });
      if (response.ok) return await response.json();
    } catch {
      // Process startup is expected to race the first probes.
    }
    await delay(100);
  }
  throw new Error(`timed out waiting for ${url}`);
}

async function waitForHttp(url, timeoutMilliseconds = 20000) {
  const deadline = Date.now() + timeoutMilliseconds;
  while (Date.now() < deadline) {
    try {
      const response = await fetch(url, { signal: AbortSignal.timeout(2000) });
      if (response.ok) return;
    } catch {
      // Process startup is expected to race the first probes.
    }
    await delay(100);
  }
  throw new Error(`timed out waiting for ${url}`);
}

class CdpClient {
  constructor(url) {
    this.nextId = 1;
    this.pending = new Map();
    this.socket = new WebSocket(url);
    this.socket.addEventListener("close", () => this.rejectPending(new Error("Chrome CDP connection closed")));
    this.socket.addEventListener("error", () => this.rejectPending(new Error("Chrome CDP connection failed")));
  }

  async open() {
    await new Promise((resolveOpen, rejectOpen) => {
      const timer = setTimeout(() => finish(new Error("Chrome CDP connection timed out")), 10000);
      const onOpen = () => finish();
      const onError = () => finish(new Error("Chrome CDP connection failed before opening"));
      const finish = (error) => {
        clearTimeout(timer);
        this.socket.removeEventListener("open", onOpen);
        this.socket.removeEventListener("error", onError);
        this.socket.removeEventListener("close", onError);
        if (error) rejectOpen(error);
        else resolveOpen();
      };
      this.socket.addEventListener("open", onOpen, { once: true });
      this.socket.addEventListener("error", onError, { once: true });
      this.socket.addEventListener("close", onError, { once: true });
    });
    this.socket.addEventListener("message", ({ data }) => {
      const message = JSON.parse(data);
      if (!message.id) return;
      const pending = this.pending.get(message.id);
      if (!pending) return;
      this.pending.delete(message.id);
      clearTimeout(pending.timer);
      if (message.error) pending.reject(new Error(JSON.stringify(message.error)));
      else pending.resolve(message.result);
    });
  }

  call(method, params = {}) {
    if (this.socket.readyState !== WebSocket.OPEN) return Promise.reject(new Error(`Chrome CDP is unavailable: ${method}`));
    const id = this.nextId++;
    return new Promise((resolveCall, rejectCall) => {
      const timer = setTimeout(() => {
        this.pending.delete(id);
        rejectCall(new Error(`Chrome CDP request timed out: ${method}`));
      }, 15000);
      this.pending.set(id, { resolve: resolveCall, reject: rejectCall, timer });
      try { this.socket.send(JSON.stringify({ id, method, params })); } catch (error) {
        this.pending.delete(id);
        clearTimeout(timer);
        rejectCall(error);
      }
    });
  }

  rejectPending(error) {
    for (const pending of this.pending.values()) {
      clearTimeout(pending.timer);
      pending.reject(error);
    }
    this.pending.clear();
  }

  close() {
    this.rejectPending(new Error("Chrome CDP client closed"));
    this.socket.close();
  }
}

async function stop(child) {
  if (child.exitCode !== null || child.signalCode !== null) return;
  if (process.platform === "win32") {
    const taskkill = spawn("taskkill.exe", ["/pid", String(child.pid), "/t", "/f"], {
      stdio: "ignore",
    });
    await new Promise((resolveExit) => taskkill.once("exit", resolveExit));
    return;
  }
  try { process.kill(-child.pid, "SIGTERM"); } catch (error) {
    if (error?.code === "ESRCH") return;
    throw error;
  }
  await Promise.race([
    new Promise((resolveExit) => child.once("exit", resolveExit)),
    delay(2000).then(() => {
      try {
        process.kill(-child.pid, "SIGKILL");
      } catch (error) {
        if (error?.code !== "ESRCH") throw error;
      }
    }),
  ]);
}

async function removeTemporaryProfile(path) {
  let lastError;
  for (let attempt = 0; attempt < 12; attempt += 1) {
    try {
      rmSync(path, { recursive: true, force: true });
      return;
    } catch (error) {
      lastError = error;
      // Chrome helpers can briefly recreate files after the browser leader exits.
      await delay(100);
    }
  }
  throw lastError;
}

function assert(condition, message) {
  if (!condition) throw new Error(message);
}

let vite;
let chrome;
let cdp;
const captureScreenshot = async (name) => {
  if (!screenshotDirectory || !cdp) return;
  const { data } = await cdp.call("Page.captureScreenshot", { format: "png", captureBeyondViewport: false });
  writeFileSync(join(screenshotDirectory, `${name}.png`), Buffer.from(data, "base64"));
};
try {
  const browser = browserExecutable();
  const npmArguments = ["--prefix", "apps/desktop", "run", "dev", "--", "--host", "127.0.0.1", "--port", String(vitePort)];
  vite = process.platform === "win32"
    ? start(process.env.ComSpec ?? "cmd.exe", ["/d", "/s", "/c", "npm", ...npmArguments])
    : start("npm", npmArguments);
  await waitForHttp(`http://127.0.0.1:${vitePort}/interaction-harness.html`);
  chrome = start(browser, [
    "--headless=new",
    "--no-sandbox",
    "--disable-dev-shm-usage",
    `--remote-debugging-port=${debuggingPort}`,
    `--user-data-dir=${temporaryProfile}`,
    "--window-size=1440,900",
    `http://127.0.0.1:${vitePort}/interaction-harness.html`,
  ]);
  const targets = await waitForJson(`http://127.0.0.1:${debuggingPort}/json`);
  const target = targets.find((candidate) => candidate.type === "page" && candidate.url.includes("interaction-harness"));
  if (!target) throw new Error("Chrome did not expose a page target");
  cdp = new CdpClient(target.webSocketDebuggerUrl);
  await cdp.open();
  await cdp.call("Runtime.enable");

  const evaluate = async (expression) => {
    const result = await cdp.call("Runtime.evaluate", { expression, returnByValue: true, awaitPromise: true });
    if (result.exceptionDetails) throw new Error(result.exceptionDetails.exception?.description ?? result.exceptionDetails.text);
    return result.result.value;
  };
  const waitUntil = async (expression, message, timeout = 12000) => {
    const deadline = Date.now() + timeout;
    while (Date.now() < deadline) {
      try { if (await evaluate(expression)) return; } catch {
        // Navigation destroys the previous execution context before the fixture mounts.
      }
      await delay(40);
    }
    throw new Error(message);
  };
  const click = (selector) => evaluate(`document.querySelector(${JSON.stringify(selector)}).click()`);
  const clickText = (selector, text) => evaluate(`(() => {
    const button = [...document.querySelectorAll(${JSON.stringify(selector)})].find((item) => item.textContent.trim() === ${JSON.stringify(text)});
    if (!button) throw new Error('control was not found: ' + ${JSON.stringify(text)});
    button.click();
  })()`);
  const selectSearchMode = async (label) => {
    await click(".omni-search .search-mode-trigger");
    await waitUntil("Boolean(document.querySelector('.search-mode-menu'))", `search mode menu did not open for ${label}`);
    await evaluate(`(() => {
      const option = [...document.querySelectorAll('.search-mode-menu [role="menuitemradio"]')]
        .find((item) => item.textContent.trim() === ${JSON.stringify(label)});
      if (!option) throw new Error('search mode option was not found: ' + ${JSON.stringify(label)});
      option.click();
    })()`);
  };
  const setValue = (selector, value) => evaluate(`(() => {
    const input = document.querySelector(${JSON.stringify(selector)});
    const prototype = input instanceof HTMLTextAreaElement ? HTMLTextAreaElement.prototype : HTMLInputElement.prototype;
    Object.getOwnPropertyDescriptor(prototype, 'value').set.call(input, ${JSON.stringify(value)});
    input.dispatchEvent(new Event('input', { bubbles: true }));
  })()`);
  const key = async (value, modifiers = 0) => {
    const codes = { Tab: 9, Enter: 13, Escape: 27, Home: 36, End: 35, ArrowUp: 38, ArrowDown: 40, a: 65 };
    const code = value.length === 1 ? `Key${value.toUpperCase()}` : value;
    await cdp.call("Input.dispatchKeyEvent", { type: "keyDown", key: value, code, modifiers, windowsVirtualKeyCode: codes[value] ?? 0, text: value === "Enter" ? "\r" : undefined });
    await cdp.call("Input.dispatchKeyEvent", { type: "keyUp", key: value, code, modifiers, windowsVirtualKeyCode: codes[value] ?? 0 });
  };
  const pointerClick = async (selector, verifyHit = false) => {
    const point = await evaluate(`(async () => {
      const element = document.querySelector(${JSON.stringify(selector)});
      element.scrollIntoView({ block: 'nearest' });
      await new Promise((resolve) => requestAnimationFrame(resolve));
      const bounds = element.getBoundingClientRect();
      const x = bounds.left + bounds.width / 2;
      const y = bounds.top + bounds.height / 2;
      const hit = document.elementFromPoint(x, y);
      return { x, y, hit: element === hit || element.contains(hit), target: hit?.outerHTML.slice(0, 300) };
    })()`);
    if (verifyHit) assert(point.hit, `pointer missed ${selector}: ${point.target}`);
    const { x, y } = point;
    await cdp.call("Input.dispatchMouseEvent", { type: "mousePressed", x, y, button: "left", buttons: 1, clickCount: 1 });
    await cdp.call("Input.dispatchMouseEvent", { type: "mouseReleased", x, y, button: "left", buttons: 0, clickCount: 1 });
  };
  const loadApp = async (scenario, native = false) => {
    const search = `?case=${scenario}${native ? "&native" : ""}`;
    await cdp.call("Page.navigate", { url: `http://127.0.0.1:${vitePort}/app-harness.html${search}` });
    await waitUntil(`location.search === ${JSON.stringify(search)} && Boolean(window.__taggerHarness && document.querySelector('.image-card'))`, `${scenario}: application did not render`);
  };
  const showCollectionCards = async () => {
    if (await evaluate("Boolean(document.querySelector('.collection-card-open'))")) return;
    if (!(await evaluate("Boolean(document.querySelector('.collection-back'))"))) {
      await clickText('.sidebar button', '图库');
      await waitUntil("Boolean(document.querySelector('.collection-card-open, .collection-back'))", 'gallery route did not restore');
    }
    if (await evaluate("Boolean(document.querySelector('.collection-back'))")) await click('.collection-back');
    await waitUntil("Boolean(document.querySelector('.collection-card-open'))", 'collection cards did not render');
  };
  const openCollection = async (name) => {
    await showCollectionCards();
    await evaluate(`(() => {
      const button = [...document.querySelectorAll('.collection-card-open')].find((item) => item.querySelector('strong').textContent === ${JSON.stringify(name)});
      button.click();
    })()`);
    await waitUntil(`Boolean(document.querySelector('.collection-back')) && document.querySelector('.browser-title h1')?.textContent.includes(${JSON.stringify(name)})`, `gallery route did not open: ${name}`);
  };
  const deadline = Date.now() + 15000;
  while (!(await evaluate("Boolean(document.querySelector('#interaction-ready .image-card'))"))) {
    if (Date.now() >= deadline) throw new Error("interaction fixture did not render");
    await delay(50);
  }

  const geometry = await evaluate(`(() => {
    const viewport = document.querySelector('.gallery-viewport');
    const cards = [...document.querySelectorAll('.image-card')];
    const first = cards[0].getBoundingClientRect();
    const second = cards[1].getBoundingClientRect();
    const bounds = viewport.getBoundingClientRect();
    const startX = (first.right + second.left) / 2;
    const startY = Math.min(first.bottom, second.bottom) - 24;
    return {
      startX,
      startY,
      startTarget: document.elementFromPoint(startX, startY)?.className ?? "",
      viewportLeft: bounds.left + viewport.clientLeft,
      viewportTop: bounds.top + viewport.clientTop,
      viewportRight: bounds.left + viewport.clientLeft + viewport.clientWidth,
      viewportBottom: bounds.top + viewport.clientTop + viewport.clientHeight,
      scrollbarX: bounds.left + viewport.clientWidth + 2,
      scrollbarY: bounds.top + bounds.height / 2,
      scrollWidth: document.documentElement.scrollWidth,
    };
  })()`);
  await cdp.call("Input.dispatchMouseEvent", { type: "mouseMoved", x: geometry.startX, y: geometry.startY });
  await cdp.call("Input.dispatchMouseEvent", { type: "mousePressed", x: geometry.startX, y: geometry.startY, button: "left", buttons: 1, clickCount: 1 });
  await cdp.call("Input.dispatchMouseEvent", { type: "mouseMoved", x: 8, y: 8, button: "left", buttons: 1 });
  await delay(80);
  const marqueeDuringDrag = await evaluate(`(() => {
    const marquee = document.querySelector('.selection-marquee');
    if (!marquee) return null;
    const rect = marquee.getBoundingClientRect();
    return { left: rect.left, top: rect.top, right: rect.right, bottom: rect.bottom, scrollWidth: document.documentElement.scrollWidth };
  })()`);
  assert(marqueeDuringDrag, `marquee disappeared after leaving the gallery viewport: ${JSON.stringify(geometry)}`);
  assert(marqueeDuringDrag.left >= geometry.viewportLeft - 1 &&
    marqueeDuringDrag.top >= geometry.viewportTop - 1 &&
    marqueeDuringDrag.right <= geometry.viewportRight + 1 &&
    marqueeDuringDrag.bottom <= geometry.viewportBottom + 1,
  "marquee escaped into application navigation or detail regions");
  assert(marqueeDuringDrag.scrollWidth === geometry.scrollWidth, "marquee changed document scrollWidth");
  await cdp.call("Input.dispatchMouseEvent", { type: "mouseReleased", x: 8, y: 8, button: "left", buttons: 0, clickCount: 1 });
  await delay(50);
  assert(!(await evaluate("Boolean(document.querySelector('.selection-marquee'))")), "marquee remained after pointer release");

  const scrollDragY = Math.min(geometry.viewportBottom - 36, geometry.startY + 150);
  await cdp.call("Input.dispatchMouseEvent", { type: "mouseMoved", x: geometry.startX, y: geometry.startY });
  await cdp.call("Input.dispatchMouseEvent", { type: "mousePressed", x: geometry.startX, y: geometry.startY, button: "left", buttons: 1, clickCount: 1 });
  await cdp.call("Input.dispatchMouseEvent", { type: "mouseMoved", x: geometry.startX + 90, y: scrollDragY, button: "left", buttons: 1 });
  await delay(40);
  const beforeMarqueeScroll = await evaluate(`(() => {
    const viewport = document.querySelector('.gallery-viewport');
    const rect = document.querySelector('.selection-marquee').getBoundingClientRect();
    return { top: rect.top, bottom: rect.bottom, scrollTop: viewport.scrollTop };
  })()`);
  await cdp.call("Input.dispatchMouseEvent", {
    type: "mouseWheel", x: geometry.startX + 90, y: scrollDragY,
    deltaX: 0, deltaY: 120, button: "none", buttons: 1,
  });
  await waitUntil(`document.querySelector('.gallery-viewport').scrollTop > ${beforeMarqueeScroll.scrollTop + 20}`, "wheel did not scroll the gallery during marquee selection");
  await delay(60);
  const afterMarqueeScroll = await evaluate(`(() => {
    const viewport = document.querySelector('.gallery-viewport');
    const rect = document.querySelector('.selection-marquee').getBoundingClientRect();
    return { top: rect.top, bottom: rect.bottom, scrollTop: viewport.scrollTop };
  })()`);
  assert(afterMarqueeScroll.scrollTop > beforeMarqueeScroll.scrollTop + 20, "wheel did not scroll the gallery during marquee selection");
  assert(afterMarqueeScroll.top < beforeMarqueeScroll.top - 20, "marquee anchor did not move with scrolled gallery content");
  assert(Math.abs(afterMarqueeScroll.bottom - beforeMarqueeScroll.bottom) < 3, "marquee pointer edge moved away from the stationary pointer while scrolling");
  await cdp.call("Input.dispatchMouseEvent", { type: "mouseReleased", x: geometry.startX + 90, y: scrollDragY, button: "left", buttons: 0, clickCount: 1 });
  await delay(50);
  assert(!(await evaluate("Boolean(document.querySelector('.selection-marquee'))")), "scrolled marquee remained after pointer release");

  await cdp.call("Input.dispatchMouseEvent", { type: "mouseMoved", x: geometry.scrollbarX, y: geometry.scrollbarY });
  await cdp.call("Input.dispatchMouseEvent", { type: "mousePressed", x: geometry.scrollbarX, y: geometry.scrollbarY, button: "left", buttons: 1, clickCount: 1 });
  await cdp.call("Input.dispatchMouseEvent", { type: "mouseMoved", x: geometry.scrollbarX - 160, y: geometry.scrollbarY, button: "left", buttons: 1 });
  await delay(50);
  assert(!(await evaluate("Boolean(document.querySelector('.selection-marquee'))")), "scrollbar drag incorrectly started a marquee");
  await cdp.call("Input.dispatchMouseEvent", { type: "mouseReleased", x: geometry.scrollbarX - 160, y: geometry.scrollbarY, button: "left", buttons: 0, clickCount: 1 });

  const focusGeometry = await evaluate(`(() => {
    const viewport = document.querySelector('.gallery-viewport').getBoundingClientRect();
    const actions = [...document.querySelectorAll('.image-card-action')].filter((action) => {
      const bounds = action.getBoundingClientRect();
      return bounds.top >= viewport.top && bounds.bottom <= viewport.bottom;
    });
    return actions.slice(0, 2).map((action) => {
      const bounds = action.getBoundingClientRect();
      return { x: bounds.left + bounds.width / 2, y: bounds.top + bounds.height / 2 };
    });
  })()`);
  for (const point of focusGeometry) {
    await cdp.call("Input.dispatchMouseEvent", { type: "mousePressed", ...point, button: "left", buttons: 1, clickCount: 1 });
    await cdp.call("Input.dispatchMouseEvent", { type: "mouseReleased", ...point, button: "left", buttons: 0, clickCount: 1 });
    await cdp.call("Input.dispatchKeyEvent", { type: "keyDown", key: " ", code: "Space" });
    await cdp.call("Input.dispatchKeyEvent", { type: "keyUp", key: " ", code: "Space" });
  }
  const focusRing = await evaluate(`(() => {
    const card = document.querySelector('.image-card.active');
    const action = card?.querySelector('.image-card-action');
    if (!card || !action) return null;
    const cardStyle = getComputedStyle(card);
    const actionStyle = getComputedStyle(action);
    return {
      insetLayers: (cardStyle.boxShadow.match(/inset/g) ?? []).length,
      cardOutline: cardStyle.outlineStyle,
      cardOutlineWidth: cardStyle.outlineWidth,
      actionOutline: actionStyle.outlineStyle,
    };
  })()`);
  assert(focusRing && focusRing.insetLayers === 0 && focusRing.cardOutline === "solid" &&
    focusRing.cardOutlineWidth === "2px" &&
    focusRing.actionOutline === "none", `focus ring was layered: ${JSON.stringify(focusRing)}`);

  await evaluate("location.href = '/interaction-harness.html?pagination&mode=grid&locate'");
  await delay(300);
  const locateDeadline = Date.now() + 15000;
  while (!(await evaluate("!document.querySelector('.gallery-status')?.textContent.includes('正在加载') && document.querySelector('.gallery-viewport').scrollTop > 3000"))) {
    if (Date.now() >= locateDeadline) {
      const state = await evaluate(`({
        url: location.href,
        status: document.querySelector('.gallery-status')?.textContent,
        scrollTop: document.querySelector('.gallery-viewport')?.scrollTop,
      })`);
      throw new Error(`locate fixture did not settle on the requested image: ${JSON.stringify(state)}`);
    }
    await delay(50);
  }
  await delay(600);
  const loadedBeforePagination = await evaluate(`Number(
    /已加载 (\\d+) 张/.exec(document.querySelector('.gallery-status').textContent)?.[1]
  )`);
  const beforePagination = await evaluate(`(() => {
    const viewport = document.querySelector('.gallery-viewport');
    viewport.scrollTop = viewport.scrollHeight;
    viewport.dispatchEvent(new Event('scroll'));
    return viewport.scrollTop;
  })()`);
  const paginationDeadline = Date.now() + 15000;
  while (!(await evaluate(`document.querySelector('.gallery-status')?.textContent.includes('已加载 ${loadedBeforePagination + 240} 张')`))) {
    if (Date.now() >= paginationDeadline) throw new Error("pagination fixture did not load another page");
    await delay(50);
  }
  await delay(500);
  const afterPagination = await evaluate("document.querySelector('.gallery-viewport').scrollTop");
  assert(afterPagination >= beforePagination - 2,
    `pagination repeated the locate request: before=${beforePagination}, after=${afterPagination}`);

  // Hold the response until the user has moved away from the original anchor.
  // Also reproduce WebKit's transient zero *during* append, not a user scroll to 0.
  for (const scenario of ["move", "top", "pagination-reset"]) {
    const query = `?pagination&manual-page&mode=grid&${scenario}`;
    await cdp.call("Page.navigate", { url: `http://127.0.0.1:${vitePort}/interaction-harness.html${query}` });
    await waitUntil(`location.search === ${JSON.stringify(query)} && Boolean(document.querySelector('.image-card'))`,
      `${scenario}: manual pagination did not load`);
    await evaluate(`(() => {
      const view = document.querySelector('.gallery-viewport');
      view.scrollTop = view.scrollHeight;
    })()`);
    await waitUntil("Boolean(document.querySelector('.gallery-status-loading'))", `${scenario}: missing page request`);
    const expected = await evaluate(`(async () => {
      const view = document.querySelector('.gallery-viewport');
      view.scrollTop = ${scenario === "top" ? "0" : "view.scrollTop - 640"};
      await new Promise(resolve => requestAnimationFrame(() => requestAnimationFrame(resolve)));
      return view.scrollTop;
    })()`);
    await waitUntil("!document.querySelector('.is-scrolling')", `${scenario}: user scroll did not settle`);
    await evaluate("window.dispatchEvent(new Event('append-page'))");
    await waitUntil("document.querySelector('.gallery-status')?.textContent.includes('已加载 1040 张') && !document.querySelector('.is-scrolling')",
      `${scenario}: page did not settle`);
    const actual = await evaluate("document.querySelector('.gallery-viewport').scrollTop");
    assert((scenario === "top" ? expected === 0 : expected > 0) && Math.abs(actual - expected) <= 2,
      `${scenario}: pagination changed scroll position: expected=${expected}, actual=${actual}`);
  }

  await evaluate("location.href = '/app-harness.html'");
  const appDeadline = Date.now() + 15000;
  while (!(await evaluate("Boolean(document.querySelector('.query-console-trigger') && document.querySelectorAll('.image-card').length >= 3)"))) {
    if (Date.now() >= appDeadline) throw new Error("application harness did not render the browser workspace");
    await delay(50);
  }
  await evaluate("[...document.querySelectorAll('.sidebar button')].find((button) => button.textContent.includes('设置')).click()");
  await waitUntil("document.querySelectorAll('.palette-options button').length === 6", "settings palette options did not mount");
  const themeContract = await evaluate(`(async () => {
    const expected = ['gold', 'red', 'pink', 'blue', 'white', 'green'];
    const buttons = [...document.querySelectorAll('.palette-options button')];
    const samples = [];
    for (const value of expected) {
      const button = buttons.find((candidate) => candidate.dataset.palette === value);
      button.click();
      await new Promise((resolve) => setTimeout(resolve, 0));
      const root = getComputedStyle(document.documentElement);
      const swatch = getComputedStyle(button.querySelector('.palette-swatch'));
      samples.push({
        value,
        applied: document.documentElement.dataset.palette,
        accent: root.getPropertyValue('--ui-accent').trim(),
        selection: root.getPropertyValue('--ui-selection-border').trim(),
        fingerprint: swatch.backgroundImage,
        synced: window.__taggerNativeThemeRequests.at(-1)?.accentPalette,
      });
    }
    return { labels: buttons.map((button) => button.textContent.trim()), samples };
  })()`);
  assert(themeContract.labels.length === 6,
    `theme selector did not expose six palettes: ${JSON.stringify(themeContract)}`);
  assert(themeContract.samples.every((sample) => sample.applied === sample.value && sample.synced === sample.value &&
    sample.accent && sample.selection && sample.accent !== sample.selection && sample.fingerprint !== 'none'),
  `theme semantic roles or native sync diverged: ${JSON.stringify(themeContract)}`);
  assert(new Set(themeContract.samples.map((sample) => sample.accent)).size === 6 &&
    new Set(themeContract.samples.map((sample) => sample.selection)).size === 6,
  `theme palettes reused primary or selection colors: ${JSON.stringify(themeContract)}`);
  const selectSettingsTab = async (tabId) => {
    await waitUntil(`Boolean(document.querySelector('.settings-nav-item[data-settings-tab="${tabId}"]'))`, `settings tab ${tabId} did not mount`);
    await click(`.settings-nav-item[data-settings-tab="${tabId}"]`);
    await waitUntil(`document.querySelector('.settings-nav-item[data-settings-tab="${tabId}"]')?.getAttribute('aria-selected') === 'true'`, `settings tab ${tabId} did not activate`);
  };
  const themeFailures = await evaluate(`(${checkThemeMatrix})()`);
  assert(!themeFailures.length, `theme contrast or layout: ${themeFailures.join(', ')}`);
  // Verify cross-tab settings search works and clears cleanly.
  await setValue('.settings-search input[type="search"]', 'cuda');
  await waitUntil("Boolean(document.querySelector('.settings-search-results .ai-accel-card'))", 'settings search did not surface AI acceleration card');
  await click('.settings-search-clear');
  await waitUntil("!document.querySelector('.settings-search-results')", 'clearing settings search did not restore tabbed pane');
  await evaluate(`(() => {
    const reduced = document.querySelector('.setting-checkboxes input[aria-label="减少界面动画"]');
    if (reduced && !reduced.checked) reduced.click();
  })()`);
  await waitUntil("document.documentElement.dataset.motion === 'reduced'", 'reduced motion preference did not apply');
  await selectSettingsTab('browsing');
  await evaluate(`(() => {
    const layout = [...document.querySelectorAll('.settings-group button')].find((button) => button.textContent.trim() === '网格');
    layout?.click();
  })()`);
  await selectSettingsTab('system');
  const settingsPreferences = await evaluate(`(() => {
    const diagnostics = document.querySelector('.settings-diagnostic-preview');
    return {
      layoutStored: JSON.parse(localStorage.getItem('tagger-desktop-preferences-v1') || '{}').defaultGalleryMode,
      reducedMotion: document.documentElement.dataset.motion,
      diagnostics: diagnostics?.textContent || '',
      hasCopy: [...document.querySelectorAll('.settings-group button')].some((button) => button.textContent.includes('复制诊断摘要')),
    };
  })()`);
  assert(settingsPreferences.layoutStored === 'grid' &&
    settingsPreferences.hasCopy && !/[A-Za-z]:\\/.test(settingsPreferences.diagnostics),
    `settings preferences or diagnostics were incomplete: ${JSON.stringify(settingsPreferences)}`);
  await click('.settings-help[aria-label="预览将复制的内容"]');
  await delay(20);
  const diagnosticText = await evaluate("document.querySelector('.settings-diagnostic-preview pre')?.textContent || ''");
  assert(diagnosticText && !/[A-Za-z]:\\/.test(diagnosticText) && !diagnosticText.includes('/fixture/') && !diagnosticText.includes('alpha-000') && !diagnosticText.includes('构图参考'), `diagnostics leaked image metadata: ${diagnosticText}`);
  await key('Escape');
  await clickText('.settings-group button', '复制诊断摘要');
  await waitUntil(`window.__taggerHarness.lastClipboardText === ${JSON.stringify(diagnosticText)}`, 'diagnostics copy did not use the displayed report');
  await selectSettingsTab('browsing');
  const hasDetailsPreference = await evaluate(`(() => [...document.querySelectorAll('.settings-group .setting-row input')]
    .some((input) => ['展开主导色', '展开备注'].includes(input.closest('label')?.textContent.trim())))()`);
  assert(!hasDetailsPreference, 'details disclosure controls should not be exposed in settings');
  await selectSettingsTab('ai');
  for (const [label, repo] of [['打标模型目录要求', 'fireicewolf/wd-eva02-large-tagger-v3'], ['语义模型目录要求', 'onnx-community/siglip2-base-patch16-256-ONNX']]) {
    const url = `https://modelscope.cn/models/${repo}`;
    await click(`.settings-help[aria-label="${label}"]`);
    await click(`.settings-help-dialog a[href="${url}"]`);
    await waitUntil(`window.__taggerHarness.requests.some(r => r.method === 'plugin:opener|open_url' && r.params.url === ${JSON.stringify(url)})`, `ModelScope link failed for ${repo}`);
    await key('Escape');
  }
  await click('.ai-accel-footer .settings-help');
  assert(await evaluate("document.querySelector('.cuda-setup-guide').textContent.includes('Linux x64') && document.querySelector('.cuda-setup-guide').textContent.includes('libonnxruntime_providers_cuda.so')"), 'Linux CUDA setup steps were missing');
  await click('.cuda-setup-links a');
  await waitUntil("window.__taggerHarness.requests.some((item) => item.method === 'plugin:opener|open_url' && item.params.url === 'https://www.nvidia.com/Download/index.aspx')", 'CUDA guide did not open the official driver link');
  await key("Escape");
  await evaluate("window.__taggerHarness.cancelNextDialog = true");
  await clickText('[aria-label="CUDA 组件配置"] button', '导入目录');
  await delay(50);
  assert(await evaluate("!window.__taggerHarness.requests.some((item) => item.method === 'install_cuda_runtime')"), 'cancelling the directory picker started an import');
  await clickText('[aria-label="CUDA 组件配置"] button', '一键启用本地 CUDA');
  await waitUntil("window.__taggerHarness.requests.some((item) => item.method === 'install_cuda_runtime' && item.params.source === '/opt/onnxruntime')", 'one-click detected CUDA runtime was not dispatched');
  await waitUntil("document.querySelector('[aria-label=\"CUDA 组件配置\"]').textContent.includes('恢复 CPU 运行库')", 'hot-applied CUDA runtime did not expose CPU restore');
  assert(await evaluate("!window.__taggerHarness.requests.some((item) => item.method === 'restart_application')"), 'hot-applied CUDA runtime should not require full application restart');
  await clickText('[aria-label="CUDA 组件配置"] button', '恢复 CPU 运行库');
  await waitUntil("window.__taggerHarness.requests.some((item) => item.method === 'use_bundled_inference_runtime')", 'CPU restore was not dispatched');
  for (const scenario of ['cuda-windows', 'cuda-failure']) {
    await evaluate("localStorage.setItem('tagger-inference-backend', 'onnxCuda')");
    await loadApp(scenario);
    await clickText('.sidebar button', '设置');
    await selectSettingsTab('ai');
    await waitUntil("Boolean(document.querySelector('.ai-accel-footer .settings-help'))", 'CUDA guide did not appear');
    await click('.ai-accel-footer .settings-help');
    if (scenario === 'cuda-windows') {
      assert(await evaluate("document.querySelector('.cuda-setup-guide').textContent.includes('Windows ML') && document.querySelector('.cuda-setup-guide').textContent.includes('DirectML') && !document.querySelector('.cuda-setup-guide').textContent.includes('libonnxruntime.so.1')"), 'Windows guide did not show Windows ML instructions');
      await key('Escape');
      assert(await evaluate("!document.querySelector('[aria-label=\"CUDA 组件配置\"]')"), 'Windows mode should not expose manual CUDA runtime import controls');
      await waitUntil(`localStorage.getItem('tagger-inference-backend') === 'auto' &&
        document.querySelector('.backend-options button[aria-pressed=true]')?.textContent.trim() === '自动'`,
        'legacy Windows CUDA preference was not migrated to automatic selection');
      await waitUntil("Boolean(document.querySelector('.semantic-model-actions button'))", 'semantic model did not load');
      await clickText('.semantic-model-actions button', '增量更新索引');
      await waitUntil(`window.__taggerHarness.requests.some(r => r.method === 'embeddings.index' &&
        !('requestedBackend' in r.params))`, 'semantic index still pinned a backend after Windows CUDA migration');
      const windowsMlNotice = (text) => `(() => {
        const button = document.querySelector('.ai-runtime-actions button[aria-describedby="windows-ml-download-notice"]');
        const notice = button?.parentElement.nextElementSibling;
        return notice?.id === 'windows-ml-download-notice' && notice.textContent.trim() === ${JSON.stringify(text)} &&
          notice.getBoundingClientRect().height > 0;
      })()`;
      const windowsMlNoticeZh = '可能联网下载厂商组件，请先查看对应许可条款。';
      await waitUntil(windowsMlNotice(windowsMlNoticeZh), 'Windows ML install button lacked the pre-click download and license notice');
      await selectSettingsTab('appearance');
      await click('.ui-language [lang="en"]');
      await selectSettingsTab('ai');
      await waitUntil(windowsMlNotice('May download vendor components online; review vendor licenses first.'), 'Windows ML notice was not translated');
      await waitUntil(`Boolean(document.querySelector('[aria-label="Semantic model folder requirements"]'))`, 'semantic model help was not translated');
      await click('[aria-label="Semantic model folder requirements"]');
      assert(await evaluate(`document.querySelector('.model-sources')?.textContent.includes('If Hugging Face is unavailable') && document.querySelectorAll('.model-sources a[href^="https://modelscope.cn/"]').length === 4`), 'English model help was incomplete');
      await key('Escape');
      await selectSettingsTab('appearance');
      await click('.ui-language [lang="zh-CN"]');
      await selectSettingsTab('ai');
      await waitUntil(`Boolean(document.querySelector('[aria-label="Windows ML 加速组件"]'))`, 'Chinese settings did not restore');
      await evaluate("window.__taggerHarness.holdNext('inference.windowsMl.installProviders')");
      await clickText('[aria-label="Windows ML 加速组件"] button', '安装厂商加速组件');
      await waitUntil("window.__taggerHarness.pending.some(r => r.method === 'inference.windowsMl.installProviders')", 'Windows ML installProviders RPC was not dispatched');
      await openCollection('图库 A');
      await waitUntil("Boolean(document.querySelector('.image-card'))", 'gallery blocked during Windows ML installation');
      await clickText('.sidebar button', '设置');
      await waitUntil(`Boolean(document.querySelector('[aria-label="Windows ML 加速组件"] button[aria-busy=true]:disabled'))`, 'installation state was lost on navigation');
      await evaluate("window.__taggerHarness.release(window.__taggerHarness.pending.find(r => r.method === 'inference.windowsMl.installProviders').id)");
      await waitUntil("document.querySelector('[aria-label=\"Windows ML 加速组件\"] button')?.textContent.includes('检查加速组件')", 'Windows ML install state did not update to ready');
      assert(await evaluate(windowsMlNotice(windowsMlNoticeZh)), 'Windows ML check button lacked the download and license notice');
    } else {
      assert(await evaluate("localStorage.getItem('tagger-inference-backend') === 'onnxCuda'"), 'Linux CUDA preference was unexpectedly reset');
      await key('Escape');
      await clickText('[aria-label="CUDA 组件配置"] button', '导入目录');
      await waitUntil("document.body.textContent.includes('组件不完整，当前配置未改变')", 'failed CUDA import did not explain the failure');
      await key('Escape');
      assert(await evaluate("!document.querySelector('[aria-label=\"CUDA 组件配置\"]').textContent.includes('恢复 CPU 运行库')"), 'failed CUDA import switched active runtime state');
    }
  }
  await evaluate("localStorage.setItem('tagger-inference-backend', 'onnxCpu')");
  await loadApp('cuda-windows');
  await clickText('.sidebar button', '设置');
  await selectSettingsTab('ai');
  await waitUntil(`localStorage.getItem('tagger-inference-backend') === 'onnxCpu' &&
    document.querySelector('.backend-options button[aria-pressed=true]')?.textContent.includes('CPU')`,
    'Windows migration overwrote an explicit CPU preference');
  await evaluate("localStorage.removeItem('tagger-inference-backend')");
  await loadApp('settings-persistence');
  const persistedLayout = await evaluate("document.querySelector('.gallery-shell')?.classList.contains('grid') && document.documentElement.dataset.motion === 'reduced'");
  assert(persistedLayout, 'default gallery layout was not restored after reload');
  await click('.image-card .image-card-action');
  await waitUntil("Boolean(document.querySelector('.tag-editor'))", 'details panel did not open for preference check');
  assert(await evaluate("document.querySelector('.dominant-color-panel')?.open && document.querySelector('.note-panel')?.open"), 'detail panels should default to expanded each session');
  await click('.note-panel > summary');
  assert(await evaluate("!document.querySelector('.note-panel').open && JSON.parse(localStorage.getItem('tagger-desktop-preferences-v1') || '{}').notePanelExpanded === undefined"), 'note disclosure should remain session scoped');
  await loadApp('settings-details-restored');
  await click('.image-card .image-card-action');
  await waitUntil("Boolean(document.querySelector('.note-panel'))", 'details did not remount after preferences reload');
  assert(await evaluate("document.querySelector('.dominant-color-panel').open && document.querySelector('.note-panel').open"), 'detail panels should reset to expanded on a new session');
  for (const autoWatch of [false, true]) {
    await clickText('.sidebar button', '设置');
    await waitUntil("Boolean(document.querySelector('.settings-page'))", 'settings did not open for directory preference');
    await selectSettingsTab('directories');
    await evaluate(`(() => {
      const input = document.querySelector('.setting-checkboxes input[aria-label="新导入目录自动监控"]');
      if (!input) throw new Error('directory monitoring option was not found');
      if (input.checked !== ${autoWatch}) input.click();
    })()`);
    const beforeDirectory = await evaluate(`({ scan: window.__taggerHarness.requests.filter((item) => item.method === 'directories.scan').length, watch: window.__taggerHarness.requests.filter((item) => item.method === 'watch_directory').length })`);
    await showCollectionCards();
    await click('[aria-label="编辑 图库 A"]');
    await waitUntil("Boolean(document.querySelector('.collection-dialog')) && !document.querySelector('[aria-label=\"图库封面\"]')?.disabled", 'collection editor did not become ready for directory import');
    await clickText('.collection-source-row button', '添加目录');
    await waitUntil("Boolean(document.querySelector('.collection-source-paths [title=\"/fixture/new-directory\"]'))", 'directory fixture was not selected');
    await click('.collection-dialog button[type="submit"]');
    await waitUntil(`!document.querySelector('.collection-dialog') &&
      window.__taggerHarness.requests.filter((item) => item.method === 'directories.scan').length === ${beforeDirectory.scan + 1} &&
      window.__taggerHarness.requests.filter((item) => item.method === 'watch_directory').length === ${beforeDirectory.watch + Number(autoWatch)}`,
    'directory import did not finish registering the scan');
    const afterDirectory = await evaluate(`({ scan: window.__taggerHarness.requests.filter((item) => item.method === 'directories.scan').length, watch: window.__taggerHarness.requests.filter((item) => item.method === 'watch_directory').length, latest: window.__taggerHarness.requests.filter((item) => item.method === 'directories.scan').at(-1) })`);
    assert(afterDirectory.scan === beforeDirectory.scan + 1 && afterDirectory.watch === beforeDirectory.watch + Number(autoWatch) && afterDirectory.latest.params.root === '/fixture/new-directory', `directory import ignored auto-watch=${autoWatch}: ${JSON.stringify({ beforeDirectory, afterDirectory })}`);
  }
  await evaluate(`(() => {
    const value = { defaultGalleryMode: 'masonry', reducedMotion: false, autoWatchDirectories: true, colorPanelExpanded: true, notePanelExpanded: true };
    localStorage.setItem('tagger-desktop-preferences-v1', JSON.stringify(value));
    window.dispatchEvent(new StorageEvent('storage', { key: 'tagger-desktop-preferences-v1', newValue: JSON.stringify(value) }));
  })()`);
  await loadApp('settings-reset');
  await evaluate("[...document.querySelectorAll('.sidebar button')].find((button) => button.textContent.includes('总览')).click()");
  await delay(100);
  const queryEntry = await evaluate(`(() => ({
    insideHeader: Boolean(document.querySelector('.browser-header > .omni-search .query-console-trigger')),
    hasLegacyFab: Boolean(document.querySelector('.filter-fab')),
  }))()`);
  assert(queryEntry.insideHeader && !queryEntry.hasLegacyFab,
    `query entry did not replace the legacy FAB: ${JSON.stringify(queryEntry)}`);
  await evaluate("document.querySelector('.query-console-trigger').click()");
  await delay(50);
  const queryPanel = await evaluate(`(() => ({
    visible: getComputedStyle(document.querySelector('.filters')).display !== 'none',
    title: document.querySelector('.query-panel-header')?.textContent,
    criteria: (() => {
      const panel = document.querySelector('.filters');
      const grid = panel.querySelector('.filter-criteria-grid');
      return {
        direct: grid.parentElement === panel,
        columns: getComputedStyle(grid).gridTemplateColumns.split(' ').length,
        fieldVisible: grid.querySelector('input').getBoundingClientRect().height > 0,
        fits: panel.scrollHeight <= panel.clientHeight + 1 && panel.scrollWidth <= panel.clientWidth + 1,
      };
    })(),
    centerDelta: (() => {
      const panel = document.querySelector('.filters').getBoundingClientRect();
      const main = document.querySelector('.browser-main').getBoundingClientRect();
      return Math.abs((panel.left + panel.width / 2) - (main.left + main.width / 2));
    })(),
  }))()`);
  assert(queryPanel.visible && !queryPanel.title?.includes("查询图片") && queryPanel.criteria.direct && queryPanel.criteria.fieldVisible && queryPanel.centerDelta <= 1.5,
    `query console was incomplete: ${JSON.stringify(queryPanel)}`);
  assert(queryPanel.criteria.columns === 4 && queryPanel.criteria.fits,
    `desktop criteria did not fit in the open popover: ${JSON.stringify(queryPanel.criteria)}`);
  await evaluate(`(() => {
    const input = document.querySelector('[name="filter-filename"]');
    const setter = Object.getOwnPropertyDescriptor(HTMLInputElement.prototype, 'value').set;
    setter.call(input, 'image');
    input.dispatchEvent(new Event('input', { bubbles: true }));
    document.querySelector('.filter-checks input[type="checkbox"]').click();
  })()`);
  await delay(50);
  await evaluate(`[...document.querySelectorAll('.filter-actions button')].find((button) => button.textContent.includes('应用查询')).click()`);
  await delay(150);
  const appliedControls = await evaluate(`(() => ({
    conditions: document.querySelectorAll('.applied-filter-summary > button:not(.clear-all-filters)').length,
    hasClearAll: Boolean(document.querySelector('.applied-filter-summary .clear-all-filters')),
  }))()`);
  assert(appliedControls.conditions >= 2 && appliedControls.hasClearAll,
    `applied conditions were not individually and collectively cancellable: ${JSON.stringify(appliedControls)}`);
  await evaluate("document.querySelector('.applied-filter-summary > button:not(.clear-all-filters)').click()");
  await delay(100);
  const afterSingleCancel = await evaluate("document.querySelectorAll('.applied-filter-summary > button:not(.clear-all-filters)').length");
  assert(afterSingleCancel === appliedControls.conditions - 1, "single applied condition was not cancelled");
  await evaluate("document.querySelector('.applied-filter-summary .clear-all-filters')?.click()");
  await delay(150);
  assert(!(await evaluate("Boolean(document.querySelector('.applied-filter-summary > button:not(.clear-all-filters)'))")),
    "all applied conditions were not cancelled");

  await evaluate(`(() => {
    const cards = [...document.querySelectorAll('.image-card')].slice(0, 3);
    cards[0].querySelector('.image-selector input').click();
    cards[1].querySelector('.image-selector input').click();
    cards[2].querySelector('.image-card-action').click();
  })()`);
  await delay(120);
  assert(await evaluate("Boolean(document.querySelector('.inspector-stack .tag-editor'))"),
    "focused image did not take precedence over the multi-selection inspector");
  const tagAddContract = await evaluate(`(() => ({
    hasBottomButton: Boolean(document.querySelector('.sidebar-tag-add .sidebar-add-tag-button')),
    searchInitiallyHidden: !document.querySelector('.sidebar-tag-add .tag-search'),
  }))()`);
  assert(tagAddContract.hasBottomButton && tagAddContract.searchInitiallyHidden,
    `sidebar tag add contract was not compact: ${JSON.stringify(tagAddContract)}`);
  await evaluate("document.querySelector('.sidebar-add-tag-button').click()");
  await delay(50);
  assert(await evaluate("Boolean(document.querySelector('.sidebar-tag-add .tag-search'))"),
    "sidebar tag search did not open from the add button");
  await evaluate(`(() => {
    const card = document.querySelector('.image-card.active');
    const bounds = card.getBoundingClientRect();
    card.dispatchEvent(new MouseEvent('contextmenu', { bubbles: true, cancelable: true, clientX: bounds.left + 20, clientY: bounds.top + 20 }));
  })()`);
  await delay(80);
  const contextCommands = await evaluate("[...document.querySelectorAll('.image-context-menu button')].map((button) => button.textContent.trim())");
  for (const command of ["复制到图库", "移动到图库", "复制到文件夹", "从当前图库删除", "删除本地文件"]) {
    assert(contextCommands.some((label) => label.includes(command)), `focused image context menu omitted ${command}`);
  }
  await key("ArrowDown");
  assert(await evaluate("document.activeElement?.closest('.image-context-menu') !== null"), "context menu lost keyboard focus");
  await key("Escape");

  const collectionA = "01900000-0000-7000-8000-000000000001";
  const hasAlphaCards = "document.querySelectorAll('.image-meta strong').length > 0 && [...document.querySelectorAll('.image-meta strong')].every((item) => item.textContent.startsWith('alpha-'))";
  const hasBetaCards = "document.querySelectorAll('.image-meta strong').length > 0 && [...document.querySelectorAll('.image-meta strong')].every((item) => item.textContent.startsWith('beta-'))";

  await loadApp("pending-query");
  await evaluate(`window.__taggerHarness.holdNext('images.query', ${JSON.stringify(collectionA)})`);
  await openCollection("图库 A");
  await waitUntil("window.__taggerHarness.pending.some((item) => item.method === 'images.query')", "first-page query was not held");
  await openCollection("图库 B");
  await waitUntil(hasBetaCards, "B did not load while A was pending");
  await evaluate("window.__taggerHarness.pending.forEach((item) => window.__taggerHarness.release(item.id))");
  await delay(80);
  assert(await evaluate(hasBetaCards), "late A response overwrote B");
  await openCollection("图库 A");
  await waitUntil(hasAlphaCards, "returning to a pending session cached an empty first page");
  assert(await evaluate(`window.__taggerHarness.requests.filter((item) => item.method === 'images.query' && item.params.query.collectionId === ${JSON.stringify(collectionA)} && !item.params.cursor).length >= 2`),
    "incomplete session did not retry its first-page request");

  await loadApp("membership-switch");
  await openCollection("图库 A");
  await waitUntil(hasAlphaCards, "membership fixture A did not load");
  await evaluate(`window.confirm = () => true; window.__taggerHarness.holdNext('collections.images.remove', ${JSON.stringify(collectionA)})`);
  await click(".image-selector input");
  await click('[aria-label="更多批量操作"]');
  await clickText(".selection-action-list button", "从当前图库删除");
  await waitUntil("window.__taggerHarness.pending.some((item) => item.method === 'collections.images.remove')", "membership request was not held");
  await openCollection("图库 B");
  await waitUntil(hasBetaCards, "membership fixture B did not load");
  const membershipCheckpoint = await evaluate("window.__taggerHarness.requests.length");
  await evaluate("window.__taggerHarness.pending.forEach((item) => window.__taggerHarness.release(item.id))");
  await waitUntil("window.__taggerHarness.pending.length === 0 && !document.querySelector('.image-card-action')?.disabled", "membership operation did not finish");
  await delay(80);
  assert(await evaluate(hasBetaCards), "membership completion replaced B with A's images");
  assert(await evaluate(`!window.__taggerHarness.requests.slice(${membershipCheckpoint}).some((item) => item.method === 'images.query' && item.params.query.collectionId === ${JSON.stringify(collectionA)})`),
    "membership completion queried a background source into the current gallery");
  await openCollection("图库 A");
  await waitUntil(hasAlphaCards, "invalidated source session did not reload");
  assert(await evaluate(`(() => {
    const removedId = window.__taggerHarness.requests.find((item) => item.method === 'collections.images.remove').params.imageIds[0];
    const removed = window.__taggerHarness.image(removedId).displayName;
    return ![...document.querySelectorAll('.image-meta strong')].some((item) => item.textContent === removed);
  })()`), "removed membership remained in the restored gallery cache");

  await loadApp("viewer-scope", true);
  await openCollection("图库 A");
  await waitUntil(hasAlphaCards, "native fixture A did not load");
  await evaluate("document.querySelector('.image-card-action').dispatchEvent(new MouseEvent('dblclick', { bubbles: true }))");
  await waitUntil("window.__taggerNativePreviewRequests.length === 1", "native viewer session was not opened");
  const originalViewer = await evaluate("window.__taggerNativePreviewRequests[0]");
  await openCollection("图库 B");
  await waitUntil(hasBetaCards, "native fixture B did not load");
  const browserBeforeViewerPage = await evaluate("document.querySelector('.gallery-status').textContent");
  await evaluate(`window.__taggerEmitNativeNavigate(${JSON.stringify(originalViewer.images.at(-1).imageId)}, 1, ${JSON.stringify(originalViewer.viewerId ?? "01999999-0000-7000-8000-000000000001")})`);
  await waitUntil("window.__taggerNativePreviewRequests.length >= 2", "native viewer did not fetch its own next page");
  const viewerPage = await evaluate("window.__taggerNativePreviewRequests.at(-1)");
  assert(viewerPage.images.length > originalViewer.images.length && viewerPage.images.every((image) => image.displayName.startsWith("alpha-")),
    "native viewer pagination mixed another gallery's query into its queue");
  assert(await evaluate(hasBetaCards) && await evaluate("document.querySelector('.gallery-status').textContent") === browserBeforeViewerPage,
    "native viewer pagination changed the browser's independent result list");
  await captureScreenshot("gallery-b-native-session-isolated");

  await loadApp("draft-sort");
  await click(".query-console-trigger");
  await setValue('input[name="filter-filename"]', "beta");
  await waitUntil("document.querySelector('.query-console-trigger').classList.contains('dirty')", "query draft did not become dirty");
  await click(".query-panel-header button");
  await clickText(".toolbar-menu-trigger", "视图");
  await click('[aria-label="排序依据"][aria-haspopup="listbox"]');
  await clickText('.choice-menu-popover [role="option"]', "文件名");
  await waitUntil("window.__taggerHarness.requests.filter((item) => item.method === 'images.query').at(-1)?.params.query.sort.field === 'filename'", "sort did not update the active query");
  assert(await evaluate("!window.__taggerHarness.requests.filter((item) => item.method === 'images.query').at(-1).params.query.filename && document.querySelector('.query-console-trigger').classList.contains('dirty')"),
    "changing sort silently applied the pending filename draft");
  await click(".query-console-trigger");
  await clickText(".filter-actions button", "放弃修改");
  await waitUntil("!document.querySelector('.query-console-trigger').classList.contains('dirty')", "discard did not restore applied query fields");
  await click(".query-console-trigger");
  assert(await evaluate("document.querySelector('input[name=\"filter-filename\"]').value === ''"), "discard retained a cancelled filename");
  await click(".query-panel-header button");

  await loadApp("attributes-preserve-position");
  await openCollection("图库 A");
  await waitUntil(hasAlphaCards, "attribute fixture did not load");
  await evaluate("document.querySelector('.gallery-viewport').scrollTop = 1300");
  await delay(350);
  await evaluate(`(() => {
    const viewport = document.querySelector('.gallery-viewport').getBoundingClientRect();
    const cards = [...document.querySelectorAll('.image-card')].filter((card) => {
      const bounds = card.getBoundingClientRect();
      return bounds.bottom > viewport.top && bounds.top < viewport.bottom;
    });
    cards[0].querySelector('.image-selector input').click();
    cards[1].querySelector('.image-selector input').click();
    cards[2].querySelector('.image-card-action').click();
  })()`);
  await waitUntil("Boolean(document.querySelector('.tag-editor .user-attributes'))", "attribute inspector did not render");
  const attributeBaseline = await evaluate(`(() => ({
    name: document.querySelector('.tag-editor h2').textContent,
    scrollTop: document.querySelector('.gallery-viewport').scrollTop,
    selection: document.querySelector('.selection-toolbar > span').textContent,
    favorite: document.querySelector('.attribute-actions > button').getAttribute('aria-pressed'),
  }))()`);
  await click(".attribute-actions > button");
  await waitUntil(`document.querySelector('.attribute-actions > button')?.getAttribute('aria-pressed') !== ${JSON.stringify(attributeBaseline.favorite)} && !document.querySelector('.attribute-actions > button').disabled`, "favorite did not persist");
  const ratingTarget = await evaluate(`window.__taggerHarness.image(window.__taggerHarness.requests.findLast((item) => item.method === 'images.attributes.update').params.imageId).rating === 5 ? 4 : 5`);
  await click(`.rating-control [aria-label="${ratingTarget} 星"]`);
  await waitUntil(`window.__taggerHarness.requests.findLast((item) => item.method === 'images.attributes.update')?.params.rating === ${ratingTarget} && !document.querySelector('.attribute-actions > button').disabled`, "rating did not persist");
  await setValue('textarea[aria-label="图片备注"]', "saved note");
  await evaluate("window.__taggerHarness.holdNext('images.attributes.update')");
  await click('[aria-label="保存备注"]');
  await waitUntil("window.__taggerHarness.pending.some((item) => item.method === 'images.attributes.update')", "note save was not held");
  await setValue('textarea[aria-label="图片备注"]', "new text while saving");
  await evaluate("window.__taggerHarness.pending.forEach((item) => window.__taggerHarness.release(item.id))");
  await waitUntil("!document.querySelector('[aria-label=\"保存备注\"]')?.disabled", "pending note save did not finish");
  assert(await evaluate("document.querySelector('textarea[aria-label=\"图片备注\"]').value === 'new text while saving'"), "saved response discarded text entered during the request");
  await click('[aria-label="保存备注"]');
  await waitUntil("document.querySelector('[aria-label=\"保存备注\"]')?.disabled && !document.querySelector('.attribute-actions > button')?.disabled", "latest note draft did not persist");
  const attributeAfter = await evaluate(`(() => ({
    name: document.querySelector('.tag-editor h2').textContent,
    scrollTop: document.querySelector('.gallery-viewport').scrollTop,
    selection: document.querySelector('.selection-toolbar > span').textContent,
  }))()`);
  assert(attributeAfter.name === attributeBaseline.name && attributeAfter.selection === attributeBaseline.selection && Math.abs(attributeAfter.scrollTop - attributeBaseline.scrollTop) <= 2,
    `attribute saves reset focus, selection, or scroll: ${JSON.stringify({ attributeBaseline, attributeAfter })}`);
  await captureScreenshot("gallery-attributes-preserved");
  await openCollection("图库 B");
  await waitUntil(hasBetaCards, "attribute fixture B did not load");
  await openCollection("图库 A");
  await waitUntil("Boolean(document.querySelector('.tag-editor textarea'))", "attribute session did not restore its focused image");
  assert(await evaluate(`document.querySelector('.tag-editor h2').textContent === ${JSON.stringify(attributeBaseline.name)} && document.querySelector('.tag-editor textarea').value === 'new text while saving' && document.querySelector('.attribute-actions > button').getAttribute('aria-pressed') !== ${JSON.stringify(attributeBaseline.favorite)}`),
    "returning to the gallery restored stale image attributes");

  await loadApp("navigation-preserves-scroll-after-floating-actions");
  await waitUntil("document.querySelectorAll('.image-card').length >= 3", "overview gallery did not load for floating-action scroll test");
  // 1. Trigger scroll-to-top, then scroll to a middle position and switch across sidebar tabs.
  await evaluate(`(() => {
    const viewport = document.querySelector('.gallery-viewport');
    viewport.scrollTop = 1400;
    viewport.dispatchEvent(new Event('scroll'));
  })()`);
  await waitUntil("Boolean(document.querySelector('[aria-label=\"滚动至顶部\"]'))", "scroll-to-top button did not appear");
  await click('[aria-label="滚动至顶部"]');
  await waitUntil("document.querySelector('.gallery-viewport').scrollTop <= 2", "scroll-to-top button did not return to top");
  await delay(120);
  await evaluate(`(() => {
    const viewport = document.querySelector('.gallery-viewport');
    viewport.scrollTop = 1100;
    viewport.dispatchEvent(new Event('scroll'));
  })()`);
  await delay(120);
  const overviewBeforeNavAfterTop = await evaluate("document.querySelector('.gallery-viewport').scrollTop");
  assert(overviewBeforeNavAfterTop >= 900, `overview did not stay at middle scroll position: ${overviewBeforeNavAfterTop}`);
  await clickText('.sidebar button', '设置');
  await waitUntil("Boolean(document.querySelector('.settings-page'))", "settings page did not mount");
  await clickText('.sidebar button', '用户');
  await waitUntil("Boolean(document.querySelector('.account-page'))", "user page did not mount");
  await clickText('.sidebar button', '图库');
  await waitUntil("Boolean(document.querySelector('.collection-card'))", "collections page did not mount");
  await clickText('.sidebar button', '总览');
  await waitUntil("Boolean(document.querySelector('.gallery-viewport'))", "overview gallery did not remount");
  await delay(550);
  const overviewAfterNavAfterTop = await evaluate("document.querySelector('.gallery-viewport').scrollTop");
  assert(Math.abs(overviewAfterNavAfterTop - overviewBeforeNavAfterTop) <= 4,
    `returning to overview replayed scroll-to-top: before=${overviewBeforeNavAfterTop}, after=${overviewAfterNavAfterTop}`);

  // 2. Trigger focus/locate-selected-image, then scroll elsewhere and switch across sidebar tabs.
  await evaluate(`(() => {
    const viewport = document.querySelector('.gallery-viewport');
    viewport.scrollTop = 0;
    viewport.dispatchEvent(new Event('scroll'));
  })()`);
  await delay(120);
  await click('.image-card .image-card-action');
  await waitUntil("Boolean(document.querySelector('[aria-label=\"定位到聚焦或所选图片\"]'))", "locate button did not appear after focusing an image");
  await evaluate(`(() => {
    const viewport = document.querySelector('.gallery-viewport');
    viewport.scrollTop = 1500;
    viewport.dispatchEvent(new Event('scroll'));
  })()`);
  await delay(120);
  await click('[aria-label="定位到聚焦或所选图片"]');
  await waitUntil("document.querySelector('.gallery-viewport').scrollTop < 400", "locate button did not scroll back to the focused image");
  await delay(500);
  await evaluate(`(() => {
    const viewport = document.querySelector('.gallery-viewport');
    viewport.scrollTop = 1350;
    viewport.dispatchEvent(new Event('scroll'));
  })()`);
  await delay(120);
  const overviewBeforeNavAfterLocate = await evaluate("document.querySelector('.gallery-viewport').scrollTop");
  assert(overviewBeforeNavAfterLocate >= 1100, `overview did not scroll away after locate: ${overviewBeforeNavAfterLocate}`);
  await clickText('.sidebar button', '设置');
  await waitUntil("Boolean(document.querySelector('.settings-page'))", "settings page did not mount after locate");
  await clickText('.sidebar button', '总览');
  await waitUntil("Boolean(document.querySelector('.gallery-viewport'))", "overview gallery did not remount after locate");
  await delay(550);
  const overviewAfterNavAfterLocate = await evaluate("document.querySelector('.gallery-viewport').scrollTop");
  assert(Math.abs(overviewAfterNavAfterLocate - overviewBeforeNavAfterLocate) <= 4,
    `returning to overview replayed locate request: before=${overviewBeforeNavAfterLocate}, after=${overviewAfterNavAfterLocate}`);

  // 3. Verify collection browser also preserves its scroll position across sidebar switches after both actions.
  await openCollection("图库 A");
  await waitUntil(hasAlphaCards, "collection A did not load for scroll persistence check");
  await click('.image-card .image-card-action');
  await evaluate(`(() => {
    const viewport = document.querySelector('.gallery-viewport');
    viewport.scrollTop = 1400;
    viewport.dispatchEvent(new Event('scroll'));
  })()`);
  await delay(120);
  await click('[aria-label="定位到聚焦或所选图片"]');
  await waitUntil("document.querySelector('.gallery-viewport').scrollTop < 400", "collection locate did not scroll to focused image");
  await delay(500);
  await evaluate(`(() => {
    const viewport = document.querySelector('.gallery-viewport');
    viewport.scrollTop = 1200;
    viewport.dispatchEvent(new Event('scroll'));
  })()`);
  await delay(120);
  const collectionBeforeNav = await evaluate("document.querySelector('.gallery-viewport').scrollTop");
  await clickText('.sidebar button', '用户');
  await waitUntil("Boolean(document.querySelector('.account-page'))", "user page did not mount from collection");
  await clickText('.sidebar button', '图库');
  await waitUntil(hasAlphaCards, "collection A did not reopen from sidebar");
  await delay(550);
  const collectionAfterNav = await evaluate("document.querySelector('.gallery-viewport').scrollTop");
  assert(Math.abs(collectionAfterNav - collectionBeforeNav) <= 4,
    `returning to collection replayed locate/scroll-to-top: before=${collectionBeforeNav}, after=${collectionAfterNav}`);

  await loadApp("nested-date-keyboard");
  await click(".query-console-trigger");
  await pointerClick('[aria-label="修改日期起点"]');
  await waitUntil("Boolean(document.querySelector('.date-filter-popover'))", "date picker did not open");
  await pointerClick('.date-filter-popover [aria-label="年份"]');
  await waitUntil("Boolean(document.querySelector('.choice-menu-portal[aria-label=\"年份\"] [role=\"option\"]'))", "year menu did not open");
  const menuFocusBeforeScroll = await evaluate(`(() => {
    const menu = document.querySelector('.choice-menu-portal');
    const bounds = menu.getBoundingClientRect();
    return {
      index: document.activeElement?.getAttribute('aria-posinset'),
      galleryScrollTop: document.querySelector('.gallery-viewport').scrollTop,
      x: bounds.left + bounds.width / 2,
      y: bounds.top + bounds.height / 2,
    };
  })()`);
  await cdp.call("Input.dispatchMouseEvent", {
    type: "mouseWheel", x: menuFocusBeforeScroll.x, y: menuFocusBeforeScroll.y,
    deltaX: 0, deltaY: 900,
  });
  await waitUntil("document.querySelector('.choice-menu-portal')?.scrollTop > 500", "wheel did not scroll the long year list away from its focused option");
  await evaluate("new Promise((resolve) => requestAnimationFrame(() => requestAnimationFrame(resolve)))");
  assert(await evaluate(`document.activeElement?.getAttribute('aria-posinset') === ${JSON.stringify(menuFocusBeforeScroll.index)} && Boolean(document.activeElement.closest('.choice-menu-portal')) && document.querySelectorAll('.choice-menu-portal [role="option"]').length <= 19`),
    "scrolling a virtualized menu unmounted its keyboard focus or unbounded its rendered rows");
  await key("End");
  await waitUntil("document.activeElement?.getAttribute('role') === 'option' && document.activeElement.getAttribute('aria-posinset') === document.activeElement.getAttribute('aria-setsize')", "End did not focus the final virtualized year");
  assert(await evaluate(`(() => {
    const option = document.activeElement;
    const style = getComputedStyle(option);
    return option.matches(':focus-visible') && style.outlineStyle === 'solid' &&
      style.outlineWidth === '2px' && parseFloat(style.outlineOffset) <= -2;
  })()`), 'virtual menu keyboard ring is missing or clipped');
  await delay(450);
  assert(await evaluate(`Math.abs(document.querySelector('.gallery-viewport').scrollTop - ${menuFocusBeforeScroll.galleryScrollTop}) <= 2`),
    "End in a portaled menu scrolled the underlying gallery");
  await key("Home");
  await waitUntil("document.activeElement?.getAttribute('aria-posinset') === '1'", "Home did not restore the first option after menu wheel scrolling");
  await key("ArrowDown");
  await waitUntil("document.activeElement?.getAttribute('aria-posinset') === '2'", "arrow navigation did not continue after virtualized menu scrolling");
  await delay(450);
  assert(await evaluate(`Math.abs(document.querySelector('.gallery-viewport').scrollTop - ${menuFocusBeforeScroll.galleryScrollTop}) <= 2`),
    "arrow navigation in a portaled menu scrolled the underlying gallery");
  await key("End");
  await waitUntil("document.activeElement?.getAttribute('role') === 'option' && document.activeElement.getAttribute('aria-posinset') === document.activeElement.getAttribute('aria-setsize')", "End did not return to the last year");
  const oldestYear = await evaluate("document.activeElement.textContent.trim()");
  await key("Enter");
  await waitUntil("!document.querySelector('.choice-menu-portal')", "year choice did not close");
  assert(await evaluate(`Boolean(document.querySelector('.filters.expanded') && document.querySelector('.date-filter-popover')) && document.querySelector('.date-filter-popover [aria-label="年份"]').textContent.includes(${JSON.stringify(oldestYear)})`),
    "choosing a portaled year dismissed its parent date picker or filter panel");
  await pointerClick('.date-filter-popover [aria-label="年份"]');
  await waitUntil("Boolean(document.querySelector('.choice-menu-portal [aria-selected=\"true\"]'))", "deep selected year was not rendered on reopen");
  const selectedYearVisibility = await evaluate(`(() => {
    const menu = document.querySelector('.choice-menu-portal');
    const selected = menu.querySelector('[aria-selected="true"]').getBoundingClientRect();
    const bounds = menu.getBoundingClientRect();
    return { scrollTop: menu.scrollTop, visible: selected.top >= bounds.top - 1 && selected.bottom <= bounds.bottom + 1 };
  })()`);
  assert(selectedYearVisibility.scrollTop > 1000 && selectedYearVisibility.visible, "reopened long choice list did not scroll to its selected row");
  await key("Escape");
  assert(await evaluate("!document.querySelector('.choice-menu-portal') && Boolean(document.querySelector('.date-filter-popover'))"), "Escape closed multiple overlay levels at once");
  await pointerClick(".date-filter-actions button:last-child");
  await waitUntil("!document.querySelector('.date-filter-popover')", "date commit did not close its picker");
  assert(await evaluate(`Boolean(document.querySelector('.filters.expanded')) && document.querySelector('.date-filter-trigger[aria-label="修改日期起点"]').textContent.includes(${JSON.stringify(oldestYear)})`),
    "date commit did not preserve the filter panel or selected year");
  await captureScreenshot("query-date-filter");
  await clickText(".filter-actions button", "放弃修改");

  await loadApp("modal-focus");
  await showCollectionCards();
  await evaluate("document.querySelector('[aria-label=\"编辑 图库 A\"]').focus()");
  await click('[aria-label="编辑 图库 A"]');
  await waitUntil("Boolean(document.querySelector('[aria-modal=\"true\"]')) && !document.querySelector('[aria-label=\"图库封面\"]')?.disabled", "collection edit dialog did not load");
  await evaluate("new Promise((resolve) => requestAnimationFrame(() => requestAnimationFrame(resolve)))");
  assert(await evaluate("Boolean(document.activeElement?.closest('[aria-modal=\"true\"]'))"), "modal did not take initial focus");
  await evaluate("document.querySelector('[aria-modal=\"true\"] .modal-actions button:last-child').focus()");
  await key("Tab");
  assert(await evaluate("document.activeElement === document.querySelector('[aria-modal=\"true\"] input')"), "Tab escaped the end of the modal");
  await key("Tab", 8);
  assert(await evaluate("document.activeElement === document.querySelector('[aria-modal=\"true\"] .modal-actions button:last-child')"), `Shift+Tab escaped the start of the modal: ${await evaluate("document.activeElement?.outerHTML")}`);
  await key("a", 2);
  assert(await evaluate("document.querySelectorAll('.collection-card.selected').length === 0"), "Ctrl+A in a modal selected background collection cards");
  await pointerClick('[aria-label="图库封面"]');
  await waitUntil("Boolean(document.querySelector('.choice-menu-portal [role=\"option\"]'))", "modal cover choice did not open");
  await key("End");
  await waitUntil("document.activeElement?.getAttribute('aria-posinset') === '181'", "modal long list did not focus its last image");
  await key("Enter");
  await waitUntil("!document.querySelector('.choice-menu-portal')", "modal cover choice did not commit");
  assert(await evaluate("Boolean(document.querySelector('[aria-modal=\"true\"]')) && document.querySelector('[aria-label=\"图库封面\"]').textContent.includes('alpha-179')"), "portal selection closed its modal or lost the chosen cover");
  await pointerClick('[aria-label="图库封面"]');
  await key("Escape");
  assert(await evaluate("!document.querySelector('.choice-menu-portal') && Boolean(document.querySelector('[aria-modal=\"true\"]'))"), "nested Escape closed its modal");
  await captureScreenshot("collection-edit-modal");
  await key("Escape");
  await waitUntil("!document.querySelector('[aria-modal=\"true\"]')", "Escape did not close the modal");
  assert(await evaluate("document.activeElement === document.querySelector('[aria-label=\"编辑 图库 A\"]')"), "modal did not restore focus to its opener");

  await loadApp("tag-search-query-identity");
  await selectSearchMode("标签");
  await setValue('input[aria-label="筛选标签搜索"]', "cat");
  await waitUntil("Boolean(document.querySelector('.search-results strong'))", "tag search fixture returned no results");
  await setValue('input[aria-label="筛选标签搜索"]', "dog");
  await evaluate("document.querySelector('.query-console-trigger').focus(); document.querySelector('input[aria-label=\"筛选标签搜索\"]').focus()");
  assert(await evaluate("!document.querySelector('.search-results')"), "refocusing a changed query reopened stale tag results");

  const assertExchangeInProgress = async (operation) => {
    const progressExpression = `[...document.querySelectorAll('.notification-stack .task-progress.exchange-task[role="status"]')].find((element) => element.getClientRects().length > 0 && element.textContent.includes(${JSON.stringify(operation)}) && /正在|处理中|进行中/.test(element.textContent))`;
    await waitUntil(`Boolean(${progressExpression})`, `${operation}: no visible progress status while the backend request was pending`);
    const progress = await evaluate(`(() => {
      const element = ${progressExpression};
      return { text: element.textContent, sharedBar: Boolean(element.querySelector('.task-progress-bar[role="progressbar"]')), numericProgress: element.hasAttribute('aria-valuenow') || Boolean(element.querySelector('[aria-valuenow], progress[value]')) };
    })()`);
    assert(progress.sharedBar && !progress.numericProgress && !/%/.test(progress.text), `${operation}: displayed fabricated numeric progress for an indeterminate operation`);
  };
  await loadApp("exchange-import-scope");
  await openCollection("图库 A");
  await waitUntil(hasAlphaCards, "data exchange fixture A did not load");
  await click(".query-console-trigger");
  await setValue('input[name="filter-filename"]', "unapplied-import-draft");
  await waitUntil("document.querySelector('.query-console-trigger').classList.contains('dirty')", "import fixture draft was not retained");
  await click(".query-panel-header button");
  await clickText(".toolbar-menu-trigger", "视图");
  await clickText(".menu-layout button", "列表");
  await key("Escape");
  await waitUntil("Boolean(document.querySelector('.gallery-shell.list'))", "import fixture did not switch to list layout");
  await click(".image-card-action");
  await waitUntil("Boolean(document.querySelector('.tag-editor'))", "import fixture did not focus an image");
  await evaluate("window.__taggerHarness.holdNext('plugin:dialog|open'); window.__taggerHarness.holdNext('import_catalog_data')");
  await clickText(".toolbar-menu-trigger", "工具");
  assert(await evaluate("![...document.querySelectorAll('.toolbar-menu-list button')].find((item) => item.textContent.trim() === '运行推理').disabled"),
    "inference fixture was not available before data exchange began");
  await clickText(".toolbar-menu-list button", "导入数据或图库包");
  await waitUntil("window.__taggerHarness.pending.some((item) => item.method === 'plugin:dialog|open')", "data exchange file picker was not held");
  await openCollection("图库 B");
  await waitUntil(hasBetaCards, "B did not load while the import file picker was pending");
  await evaluate("window.__taggerHarness.pending.filter((item) => item.method === 'plugin:dialog|open').forEach((item) => window.__taggerHarness.release(item.id))");
  await waitUntil("window.__taggerHarness.pending.some((item) => item.method === 'import_catalog_data')", "catalog import request was not held");
  assert(await evaluate(`window.__taggerHarness.requests.findLast((item) => item.method === 'import_catalog_data').params.collectionId === ${JSON.stringify(collectionA)}`),
    "import target changed when the browser switched galleries during file selection");
  await assertExchangeInProgress("导入");
  await openCollection("图库 A");
  await waitUntil(hasAlphaCards, "A did not remain browsable during catalog import");
  await waitUntil("Boolean(document.querySelector('.tag-editor'))", "in-progress import did not restore A's focused image");
  await clickText(".toolbar-menu-trigger", "工具");
  assert(await evaluate("[...document.querySelectorAll('.toolbar-menu-list button')].find((item) => item.textContent.trim() === '运行推理').disabled"),
    "inference remained available while data exchange was busy");
  await key("Escape");
  await openCollection("图库 B");
  await waitUntil(hasBetaCards, "B did not remain browsable during catalog import");
  await assertExchangeInProgress("导入");
  const importRefreshCheckpoint = await evaluate("window.__taggerHarness.requests.length");
  await captureScreenshot("catalog-import-in-progress");
  await evaluate("window.__taggerHarness.pending.filter((item) => item.method === 'import_catalog_data').forEach((item) => window.__taggerHarness.release(item.id))");
  await waitUntil(`window.__taggerHarness.requests.slice(${importRefreshCheckpoint}).some((item) => item.method === 'images.query' && item.params.query.collectionId === '01900000-0000-7000-8000-000000000002') && (${hasBetaCards})`,
    "import completion did not refresh the current B gallery");
  await waitUntil("Boolean(document.querySelector('.import-failure-list'))", "mixed import did not show per-record failure details");
  assert(await evaluate("document.querySelector('.import-failure-preview')?.textContent.includes('本地图库未找到')"), "collapsed import failure omitted the missing-local-original reason");
  await pointerClick(".import-failure-list > summary", true);
  await waitUntil("document.querySelector('.import-failure-list')?.open", "failure summary click passed through instead of expanding details");
  const importFailure = await evaluate(`(() => {
    const list = document.querySelector('.import-failure-list');
    return { summary: list.querySelector('summary').textContent, row: [...list.querySelectorAll('.import-failure-row')].find((item) => item.textContent.includes('missing.jpg'))?.textContent ?? '', text: document.querySelector('.notification-stack').textContent };
  })()`);
  assert(/1/.test(importFailure.summary) && /missing\.jpg/.test(importFailure.row) && /第\s*2\s*(?:项|条|行)/.test(importFailure.row) &&
    /仅数据包不含原图/.test(importFailure.row) && /本地图库未找到/.test(importFailure.row),
    `mixed import omitted the record number or localized failure reason: ${JSON.stringify(importFailure)}`);
  assert(/(?:已恢复|已导入|成功)\s*2/.test(importFailure.text), "mixed import omitted its two successful records");
  assert(await evaluate(`!window.__taggerHarness.requests.slice(${importRefreshCheckpoint}).some((item) => item.method === 'images.query' && item.params.query.collectionId === ${JSON.stringify(collectionA)})`),
    "import completion refreshed its source into another gallery's active page");
  await captureScreenshot("catalog-import-mixed-failures");
  await pointerClick(".import-failure-card > button", true);
  await waitUntil("!document.querySelector('.import-failure-card')", "failure-list close click did not dismiss its panel");
  const restoredImportCheckpoint = await evaluate("window.__taggerHarness.requests.length");
  await openCollection("图库 A");
  await waitUntil(`(${hasAlphaCards}) && window.__taggerHarness.requests.slice(${restoredImportCheckpoint}).some((item) => item.method === 'images.query' && item.params.query.collectionId === ${JSON.stringify(collectionA)})`,
    "returning to the imported gallery did not reload its invalidated results");
  assert(await evaluate("Boolean(document.querySelector('.gallery-shell.list')) && document.querySelector('.query-console-trigger').classList.contains('dirty')"),
    "import completion discarded the originating gallery's layout or pending draft");
  assert(await evaluate(`window.__taggerHarness.requests.slice(${restoredImportCheckpoint}).filter((item) => item.method === 'images.query' && item.params.query.collectionId === ${JSON.stringify(collectionA)}).every((item) => !item.params.query.filename)`),
    "reloading after import submitted the originating gallery's unapplied filename draft");
  await click(".query-console-trigger");
  assert(await evaluate("document.querySelector('input[name=\"filter-filename\"]').value === 'unapplied-import-draft'"),
    "import completion lost the originating gallery's filename draft text");
  await captureScreenshot("catalog-import-restored-draft");

  await loadApp("exchange-import-truncated");
  await evaluate("window.__taggerHarness.exchangeFailureCount = 105");
  await clickText(".toolbar-menu-trigger", "工具");
  await clickText(".toolbar-menu-list button", "导入数据或图库包");
  await waitUntil("Boolean(document.querySelector('.import-failure-list'))", "large failed import did not show a failure summary");
  await pointerClick(".import-failure-list > summary", true);
  await waitUntil("document.querySelector('.import-failure-list')?.open", "large failure summary was not reachable by the pointer");
  const truncatedImport = await evaluate(`(() => {
    const list = document.querySelector('.import-failure-list');
    return { summary: list.querySelector('summary').textContent, text: list.textContent, rows: [...list.querySelectorAll('.import-failure-row')].filter((item) => /missing-\\d+\\.jpg/.test(item.textContent)).length };
  })()`);
  assert(/105/.test(truncatedImport.summary) && truncatedImport.rows === 100 && /100/.test(truncatedImport.text) && /仅|前|截断|最多|未显示/.test(truncatedImport.text),
    `failure summary confused the total with its bounded detail list: ${JSON.stringify(truncatedImport)}`);
  assert(truncatedImport.text.includes("导入按项保存，失败项也可能已写入图片或部分属性。已写入的数据会保留，修正失败项后可重试。"),
    "truncated failure details hid the partial-write explanation when the first 100 failures were all source failures");
  await captureScreenshot("catalog-import-truncated-failures");
  await pointerClick(".import-failure-card > button", true);
  await waitUntil("!document.querySelector('.import-failure-card')", "large failure-list close click did not dismiss its panel");

  await loadApp("exchange-import-rejected");
  await clickText(".toolbar-menu-trigger", "工具");
  await clickText(".toolbar-menu-list button", "导入数据或图库包");
  await waitUntil("document.querySelector('.import-failure-card [role=alert]')?.textContent.includes('manifest is not valid JSON')",
    "rejected package did not show its error reason");
  await pointerClick(".import-failure-card > button", true);
  await waitUntil("!document.querySelector('.import-failure-card')", "package error could not be dismissed");

  for (const [label, policy] of [["覆盖", "overwrite"], ["合并", "merge"], ["无（手动处理）", "manual"]]) {
    await loadApp(`taggerpack-conflicts-settings-${policy}`);
    await clickText(".sidebar button", "设置");
    await waitUntil("Boolean(document.querySelector('.settings-page'))", "settings did not open for import policy");
    await selectSettingsTab("browsing");
    const action = '[aria-label="标签导入冲突默认动作"] button';
    await clickText(action, label);
    await waitUntil(`JSON.parse(localStorage.getItem('tagger-desktop-preferences-v1') || '{}').tagImportConflictAction === ${JSON.stringify(policy)}`,
      "taggerpack policy was not saved");
    await loadApp(`taggerpack-conflicts-import-${policy}`);
    await clickText(".toolbar-menu-trigger", "工具");
    await clickText(".toolbar-menu-list button", "导入数据或图库包");
    if (policy === "manual") {
      await waitUntil("Boolean(document.querySelector('.taggerpack-conflict-dialog'))", "manual import skipped conflict review");
      assert(await evaluate("!window.__taggerHarness.requests.some((item) => item.method === 'import_catalog_data')"), "manual import ran before confirmation");
      await clickText(".taggerpack-conflict-dialog button", "取消导入");
    } else {
      await waitUntil(`window.__taggerHarness.requests.some((item) => item.method === 'import_catalog_data' && item.params.conflictPolicy === ${JSON.stringify(policy)})`,
        `automatic ${policy} policy did not reach the backend`);
      assert(await evaluate("!window.__taggerHarness.requests.some((item) => item.method === 'preview_catalog_import')"), "automatic import still ran manual review");
    }
  }
  await evaluate(`(() => {
    const key = 'tagger-desktop-preferences-v1';
    const saved = JSON.parse(localStorage.getItem(key) || '{}');
    delete saved.tagImportConflictAction;
    localStorage.setItem(key, JSON.stringify(saved));
  })()`);

  await loadApp("exchange-export-scope");
  await openCollection("图库 A");
  await waitUntil(hasAlphaCards, "export fixture A did not load");
  await evaluate("window.__taggerHarness.holdNext('plugin:dialog|save'); window.__taggerHarness.holdNext('export_catalog_data')");
  await clickText(".toolbar-menu-trigger", "工具");
  await clickText(".toolbar-menu-list button", "导出图库包（含原图）");
  await waitUntil("window.__taggerHarness.pending.some((item) => item.method === 'plugin:dialog|save')", "export destination picker was not held");
  await openCollection("图库 B");
  await waitUntil(hasBetaCards, "B did not load while the export destination picker was pending");
  await evaluate("window.__taggerHarness.pending.filter((item) => item.method === 'plugin:dialog|save').forEach((item) => window.__taggerHarness.release(item.id))");
  await waitUntil("window.__taggerHarness.pending.some((item) => item.method === 'export_catalog_data')", "catalog export request was not held");
  assert(await evaluate(`(() => {
    const request = window.__taggerHarness.requests.findLast((item) => item.method === 'export_catalog_data');
    const picker = window.__taggerHarness.requests.findLast((item) => item.method === 'plugin:dialog|save');
    return request.params.collectionId === ${JSON.stringify(collectionA)} && request.params.format === 'taggerpack' && request.params.includeOriginals === true &&
      /^ALICE_图库-A_with-originals_\\d{8}-\\d{6}\\.taggerpack$/.test(picker.params.options.defaultPath);
  })()`), "export changed its source gallery or package options during destination selection");
  await assertExchangeInProgress("导出");
  await evaluate("window.__taggerHarness.pending.filter((item) => item.method === 'export_catalog_data').forEach((item) => window.__taggerHarness.release(item.id))");
  await waitUntil("[...document.querySelectorAll('.bottom-message')].some((item) => /已导出.*180/.test(item.textContent))", "export completion did not report the selected gallery's record count");
  assert(await evaluate(hasBetaCards), "export completion disturbed the currently viewed gallery");

  for (const [scenario, dialogCommand, buttonLabel, backendCommand] of [
    ["cancel-import-picker", "plugin:dialog|open", "导入数据或图库包", "import_catalog_data"],
    ["cancel-export-picker", "plugin:dialog|save", "导出图库包（含原图）", "export_catalog_data"],
  ]) {
    await loadApp(scenario);
    await evaluate(`window.__taggerHarness.cancelNextDialog = true; window.__taggerHarness.holdNext(${JSON.stringify(dialogCommand)})`);
    await clickText(".toolbar-menu-trigger", "工具");
    await clickText(".toolbar-menu-list button", buttonLabel);
    await waitUntil(`window.__taggerHarness.pending.some((item) => item.method === ${JSON.stringify(dialogCommand)})`, `${scenario}: file dialog was not held`);
    await clickText(".toolbar-menu-trigger", "工具");
    assert(await evaluate(`[...document.querySelectorAll('.toolbar-menu-list button')].find((item) => item.textContent.trim() === ${JSON.stringify(buttonLabel)}).disabled`),
      `${scenario}: exchange control was not busy while choosing a file`);
    await evaluate(`window.__taggerHarness.pending.filter((item) => item.method === ${JSON.stringify(dialogCommand)}).forEach((item) => window.__taggerHarness.release(item.id))`);
    await waitUntil(`![...document.querySelectorAll('.toolbar-menu-list button')].find((item) => item.textContent.trim() === ${JSON.stringify(buttonLabel)})?.disabled`, `${scenario}: cancelling the picker left the exchange control busy`);
    assert(await evaluate(`!window.__taggerHarness.requests.some((item) => item.method === ${JSON.stringify(backendCommand)}) && !document.querySelector('.exchange-task')`),
      `${scenario}: cancelled file selection invoked the backend or left a progress indicator`);
    await key("Escape");
  }

  await testSidebarInteractions({ cdp, evaluate, waitUntil, click, key, loadApp, captureScreenshot });

  await loadApp("color-groups");
  await click(".image-card-action");
  assert(await evaluate(`(() => {
    const inspector = document.querySelector('.tag-editor');
    const cards = [...inspector.children].slice(-2);
    return cards[0].matches('details.dominant-color-panel') && cards[1].matches('details.note-panel');
  })()`), "color and note cards are not independently collapsible at the sidebar bottom");
  await click(".note-panel > summary");
  assert(await evaluate("!document.querySelector('.note-panel').open && document.querySelector('.dominant-color-panel').open"), "note collapse changed the color panel");
  await click(".note-panel > summary");
  await captureScreenshot("sidebar-bottom-cards");
  await click(".query-console-trigger");
  await click('.color-filter-swatches [aria-label="红"]');
  await click('.color-filter-swatches [aria-label="蓝"]');
  await setValue('input[aria-label="自定义颜色十六进制值"]', '#');
  await clickText('.custom-color-filter button', '添加颜色');
  assert(await evaluate("Boolean(document.querySelector('.color-filter-field [role=alert]'))"), "incomplete HEX was accepted");
  await setValue('input[aria-label="自定义颜色十六进制值"]', '#00ff00');
  await clickText('.custom-color-filter button', '添加颜色');
  await evaluate("document.querySelector('.filters').scrollTop = document.querySelector('.filters').scrollHeight");
  await delay(180);
  await captureScreenshot("grouped-color-query");
  await clickText('.filter-actions button', '应用查询');
  await waitUntil("window.__taggerHarness.requests.findLast((item) => item.method === 'images.query')?.params.query.sort.field === 'colorWeight'", "color weight sort was not submitted");
  assert(await evaluate(`(() => {
    const panel = document.querySelector('.color-filter-field');
    const filters = document.querySelector('.filters');
    return panel && !panel.textContent.includes('任一包含') && !panel.textContent.includes('排除') && !filters.textContent.includes('文件状态');
  })()`), "dominant-color controls or file-status filter were not removed");
  assert(await evaluate(`(() => {
    const colors = window.__taggerHarness.requests.findLast((item) => item.method === 'images.query').params.query.colors;
    return colors.all.length === 3 && colors.all[0].bucket === 0 && colors.all[1].bucket === 8 && colors.all[2].rgb === 65280 && colors.any.length === 0 && colors.none.length === 0;
  })()`), "multiple dominant colors were not submitted as an all-included set");
  await clickText('.clear-all-filters', '全部取消');
  await waitUntil("window.__taggerHarness.requests.findLast((item) => item.method === 'images.query')?.params.query.sort.field === 'importedAt'", "removing last positive color kept invalid color sorting");

  await loadApp("filter-header-stacking");
  await click(".query-console-trigger");
  // A short viewport forces content under the sticky header even with compact filters.
  await cdp.call('Emulation.setDeviceMetricsOverride', { width: 1440, height: 460, deviceScaleFactor: 1, mobile: false });
  const assertHeaderAbove = async (selector) => {
    const result = await evaluate(`(async () => {
      const panel = document.querySelector('.filters');
      const header = document.querySelector('.query-panel-header');
      const content = document.querySelector(${JSON.stringify(selector)});
      const before = content.getBoundingClientRect();
      const top = header.getBoundingClientRect();
      panel.scrollTop += before.top - top.top - (top.height - Math.min(before.height, top.height)) / 2;
      await new Promise((resolve) => requestAnimationFrame(() => requestAnimationFrame(resolve)));
      const bounds = content.getBoundingClientRect();
      const title = header.getBoundingClientRect();
      const x = Math.max(title.left + 24, bounds.left + 12);
      const y = Math.max(title.top + 4, bounds.top + 4);
      const hit = document.elementFromPoint(x, y);
      return { overlaps: bounds.top < title.bottom && bounds.bottom > title.top, headerOnTop: header.contains(hit), hit: hit?.outerHTML.slice(0, 150), background: getComputedStyle(header).backgroundColor };
    })()`);
    assert(result.overlaps && result.headerOnTop && !result.background.startsWith('rgba'), `filter title was covered by ${selector}: ${JSON.stringify(result)}`);
  };
  await assertHeaderAbove('.filters .filter-criteria-grid');
  await cdp.call('Emulation.clearDeviceMetricsOverride');
  await evaluate("document.querySelector('.filters').scrollTop = 0");
  await selectSearchMode("标签");
  await setValue('input[aria-label="筛选标签搜索"]', 'cat');
  await waitUntil("Boolean(document.querySelector('.inline-tag-results-portal .search-results'))", "inline tag results did not open for stacking check");
  assert(await evaluate(`(() => {
    const list = document.querySelector('.inline-tag-results-portal');
    const r = list.getBoundingClientRect();
    return getComputedStyle(list).position === 'fixed' && list.contains(document.elementFromPoint(r.left + 24, r.bottom - 12));
  })()`), 'floating inline tag results were covered');
  await pointerClick('.query-panel-header button', true);
  assert(await evaluate("!document.querySelector('.filters.expanded')"), "overlapping results intercepted filter close");

  await loadApp("view-menu-controls");
  await click('.query-console-trigger');
  await click('.color-filter-swatches [aria-label="红"]');
  await click('.query-panel-header button');
  await clickText('.toolbar-menu-trigger', '视图');
  assert(await evaluate("document.querySelector('.view-sort-section .choice-menu-trigger').textContent.includes('导入时间')"), "view sorting displayed unapplied color draft instead of active sorting");
  await pointerClick('.menu-layout button:nth-child(2)', true);
  await key('a', 2);
  assert(await evaluate("document.querySelectorAll('.image-selector input:checked').length === 0 && !window.getSelection().toString()"), "view panel Ctrl+A selected gallery images or page text");
  await waitUntil("Boolean(document.querySelector('.gallery-shell.grid'))", 'view grid did not apply immediately');
  await pointerClick('.menu-size button:first-child', true);
  assert(await evaluate("document.querySelector('.menu-size button:first-child').getAttribute('aria-pressed') === 'true'"), 'thumbnail size did not expose its selected state');
  const sizes = await evaluate("[...document.querySelectorAll('.menu-size button')].map((button) => button.getBoundingClientRect().width)");
  assert(sizes.length === 3 && Math.max(...sizes) - Math.min(...sizes) < 1, 'grid sizes left unused slots or uneven widths');
  await pointerClick('[aria-label="排序依据"][aria-haspopup="listbox"]', true);
  await key('Escape');
  assert(await evaluate("Boolean(document.querySelector('.view-menu-popover')) && !document.querySelector('.choice-menu-popover') && document.activeElement.getAttribute('aria-label') === '排序依据'"), 'nested sort Escape closed the view panel');
  await key('ArrowDown');
  await clickText('.choice-menu-popover [role="option"]', '文件名');
  await pointerClick('.menu-direction button:last-child', true);
  await waitUntil("window.__taggerHarness.requests.findLast((item) => item.method === 'images.query')?.params.query.sort.direction === 'asc'", 'view direction did not apply');
  assert(await evaluate("document.querySelector('.view-menu-popover') && window.__taggerHarness.requests.findLast((item) => item.method === 'images.query').params.query.sort.field === 'filename' && window.__taggerHarness.requests.findLast((item) => item.method === 'images.query').params.query.colors.all.length === 0"), 'sorting closed view panel or applied draft colors');
  await pointerClick('.menu-layout button:last-child', true);
  assert(await evaluate("Boolean(document.querySelector('.gallery-shell.list')) && !document.querySelector('.menu-size')"), 'list view retained irrelevant image size controls');
  await click('[aria-label="排序依据"][aria-haspopup="listbox"]');
  await clickText('.choice-menu-popover [role="option"]', '随机');
  assert(await evaluate("!document.querySelector('.menu-direction')"), 'random order displayed a meaningless direction control');
  await click('[aria-label="排序依据"][aria-haspopup="listbox"]');
  await key('Tab');
  assert(await evaluate("document.activeElement.getAttribute('aria-label') === '关闭视图菜单'"), 'nested sort Tab did not advance to the panel completion button');
  await key('Tab');
  assert(await evaluate("!document.querySelector('.view-menu-popover') && document.activeElement.classList.contains('sidebar-toggle')"), 'Tab did not exit view panel beside its toolbar trigger');
  await clickText('.toolbar-menu-trigger', '视图');
  await clickText('.menu-layout button', '瀑布流');
  await click('[aria-label="排序依据"][aria-haspopup="listbox"]');
  await clickText('.choice-menu-popover [role="option"]', '导入时间');

  for (const width of [1440, 1040]) {
    await cdp.call('Emulation.setDeviceMetricsOverride', { width, height: 900, deviceScaleFactor: 1, mobile: false });
    for (const theme of ['light', 'dark']) {
      await evaluate(`document.documentElement.dataset.theme = '${theme}'`);
      await delay(180);
      const fit = await evaluate(`(() => {
        const panel = document.querySelector('.view-menu-popover');
        const bounds = panel.getBoundingClientRect();
        return bounds.right <= innerWidth && bounds.bottom <= innerHeight && panel.scrollWidth === panel.clientWidth;
      })()`);
      assert(fit, `view panel overflow at ${width}/${theme}`);
      await captureScreenshot(`view-menu-${width}-${theme}`);
    }
  }
  await key('Escape');
  assert(await evaluate("document.activeElement.textContent.includes('视图')"), 'view Escape did not restore toolbar focus');
  await evaluate("document.documentElement.dataset.theme = 'light'");
  await click('.query-console-trigger');
  await evaluate("document.querySelector('.filters').scrollTop = document.querySelector('.filters').scrollHeight");
  await delay(180);
  const compactColor = await evaluate(`(() => {
    const section = document.querySelector('.color-filter-field');
    return { height: section.getBoundingClientRect().height, overflow: section.scrollWidth > section.clientWidth };
  })()`);
  assert(compactColor.height <= 270 && !compactColor.overflow, `dominant color layout was not compact: ${JSON.stringify(compactColor)}`);
  await captureScreenshot('compact-colors-1040');
  // Exercise the filter layout below the native window minimum without changing the desktop shell.
  await evaluate("document.body.style.minWidth = '0'");
  for (const [width, expectedColumns] of [[850, 3], [720, 2], [540, 1]]) {
    await cdp.call('Emulation.setDeviceMetricsOverride', { width, height: 900, deviceScaleFactor: 1, mobile: false });
    await waitUntil(`innerWidth === ${width}`, `viewport did not resize to ${width}px`);
    const criteria = await evaluate(`(() => {
      const panel = document.querySelector('.filters');
      const grid = panel.querySelector('.filter-criteria-grid');
      return { columns: getComputedStyle(grid).gridTemplateColumns.split(' ').length,
        width: panel.clientWidth, overflow: panel.scrollWidth > panel.clientWidth + 1 };
    })()`);
    assert(criteria.columns === expectedColumns && !criteria.overflow,
      `criteria did not adapt at ${width}px: ${JSON.stringify(criteria)}`);
  }
  await cdp.call('Emulation.setDeviceMetricsOverride', { width: 1040, height: 900, deviceScaleFactor: 1, mobile: false });
  await evaluate("document.body.style.removeProperty('min-width')");

  const copyTags = '.tag-section-header button[aria-label="复制全部标签"]';
  await loadApp('rejected-only');
  await click('.image-card .image-card-action');
  await waitUntil("Boolean(document.querySelector('.rejected-tag-chip'))", 'manual exclusion fixture did not load');
  assert(await evaluate(`document.querySelector('${copyTags}').disabled`), 'only rejected tags should disable copy');

  // Verify M4 Slice 4.1: UI-level Chinese tag translations, alias search, language switch, and custom dictionary override.
  await loadApp('tag-translations');
  await click('.image-card .image-card-action');
  await waitUntil("document.querySelector('.tag-editor')?.textContent.includes('初音未来')", 'built-in Chinese tag translation did not render in detail sidebar');
  assert(await evaluate(`(() => {
    const tags = [...document.querySelectorAll('.tag-editor .display-tag')].map((button) => ({
      text: button.textContent.trim(),
      title: button.title,
    }));
    const miku = tags.find((tag) => tag.text === '初音未来');
    const rating = tags.find((tag) => tag.text === '全年龄');
    return Boolean(miku && miku.title.includes('hatsune_miku') && rating && rating.title.includes('general'));
  })()`), 'detail sidebar did not show Chinese-first labels with English tooltips');
  await evaluate('window.__taggerHarness.failNextClipboardWrite = true');
  await click(copyTags);
  await waitUntil(`document.querySelector('${copyTags}').textContent.includes('复制失败')`, 'clipboard rejection was not visible');
  await click(copyTags);
  await waitUntil(`window.__taggerHarness.lastClipboardText === 'general, hatsune_miku, blue_eyes' && document.querySelector('${copyTags}').textContent.includes('已复制 3 个')`, 'retry did not copy all canonical names in Chinese mode');
  await evaluate(`(() => {
    const target = [...document.querySelectorAll('.tag-editor .display-tag')].find((button) => button.textContent.trim() === '初音未来');
    const box = target.getBoundingClientRect();
    target.dispatchEvent(new MouseEvent('contextmenu', { bubbles: true, cancelable: true, clientX: box.left + 8, clientY: box.top + 8 }));
  })()`);
  await waitUntil("Boolean(document.querySelector('.tag-context-menu'))", 'tag context menu did not open for translated tag');
  await clickText('.tag-context-menu button', '复制标签');
  await waitUntil("window.__taggerHarness.lastClipboardText === 'hatsune_miku'", 'copy tag did not preserve canonical English tag name');
  await click('.query-console-trigger');
  await selectSearchMode("标签");
  await setValue('input[aria-label="筛选标签搜索"]', '初音');
  await waitUntil("Boolean(document.querySelector('.inline-tag-results-portal .search-results strong'))", 'Chinese tag search returned no results');
  const chineseSearchCheck = await evaluate(`(() => {
    const request = window.__taggerHarness.requests.findLast((item) => item.method === 'tags.search');
    const names = Array.isArray(request?.params?.names) ? request.params.names : [];
    const firstTitle = document.querySelector('.inline-tag-results-portal .search-results strong')?.textContent?.trim();
    const list = document.querySelector('.inline-tag-results-portal .search-results');
    const footer = document.querySelector('#gallery-filters > .filter-footer');
    const footerTopBefore = footer.getBoundingClientRect().top;
    const rect = list.getBoundingClientRect();
    list.scrollTop = 120;
    const footerTopAfter = footer.getBoundingClientRect().top;
    return {
      includesMiku: names.includes('hatsune_miku'),
      firstTitle,
      footerStayedStill: Math.abs(footerTopAfter - footerTopBefore) <= 0.5,
      listOnTop: list.contains(document.elementFromPoint(rect.left + 16, rect.top + 8)),
    };
  })()`);
  assert(
    chineseSearchCheck.includesMiku
      && chineseSearchCheck.firstTitle === '初音未来'
      && chineseSearchCheck.footerStayedStill
      && chineseSearchCheck.listOnTop,
    `Chinese alias search or footer stability failed: ${JSON.stringify(chineseSearchCheck)}`,
  );
  await clickText('.search-results li:first-child button', '包含');
  await waitUntil("document.querySelector('.selected-filter-tags')?.textContent.includes('初音未来')", 'selected filter chip did not display translated Chinese tag');
  await clickText('.sidebar button', '设置');
  await selectSettingsTab('browsing');
  await waitUntil("Boolean(document.querySelector('[aria-label=\"标签显示语言\"]'))", 'tag display language setting was not rendered');
  await clickText('[aria-label="标签显示语言"] button', '仅英文');
  await waitUntil("window.__taggerHarness.requests.some((item) => item.method === 'tag_translations_set_language' && item.params.language === 'en')", 'tag language switch did not sync to Rust host');
  await clickText('.sidebar button', '总览');
  await waitUntil("Boolean(document.querySelector('.image-card .image-card-action'))", 'filtered image cards did not render');
  await click('.image-card .image-card-action');
  await waitUntil("document.querySelector('.tag-editor')?.textContent.includes('hatsune_miku')", 'switching tag language to English did not update detail sidebar');
  await clickText('.sidebar button', '设置');
  await selectSettingsTab('browsing');
  await waitUntil(`Boolean(document.querySelector('[aria-label="标签显示语言"] button'))`, 'tag language controls did not remount');
  await clickText('[aria-label="标签显示语言"] button', '中文优先');
  await clickText('[aria-label="标签翻译词典操作"] button', '导入词典');
  await waitUntil("window.__taggerHarness.requests.some((item) => item.method === 'tag_translations_import_custom')", 'custom tag dictionary import was not dispatched');
  await clickText('.sidebar button', '总览');
  await waitUntil("document.querySelector('.tag-editor')?.textContent.includes('初音殿下')", 'custom dictionary did not override built-in tag translation');
  await clickText('.sidebar button', '设置');
  await selectSettingsTab('browsing');
  await waitUntil(`Boolean(document.querySelector('[aria-label="标签翻译词典操作"] button'))`, 'dictionary controls did not remount');
  await clickText('[aria-label="标签翻译词典操作"] button', '恢复默认');
  await waitUntil("window.__taggerHarness.requests.some((item) => item.method === 'tag_translations_reset_custom')", 'custom tag dictionary reset was not dispatched');
  await clickText('.sidebar button', '总览');
  await waitUntil("document.querySelector('.tag-editor')?.textContent.includes('初音未来')", 'resetting custom dictionary did not restore built-in translation');

  await loadApp('round5-ux');
  await waitUntil("document.querySelector('.browser-count-pill')?.textContent.includes('360')", 'initial gallery totalCount pill did not render');
  // 1. Long filename context menu must not overflow horizontally.
  await evaluate(`(() => {
    const card = document.querySelectorAll('.image-card')[0];
    const r = card.getBoundingClientRect();
    card.dispatchEvent(new MouseEvent('contextmenu', { bubbles: true, cancelable: true, clientX: r.left + 40, clientY: r.top + 40 }));
  })()`);
  await waitUntil("Boolean(document.querySelector('.image-context-menu'))", 'long-filename context menu did not open');
  const menuOverflow = await evaluate(`(() => {
    const menu = document.querySelector('.image-context-menu');
    return { clientW: menu.clientWidth, scrollW: menu.scrollWidth };
  })()`);
  assert(menuOverflow.scrollW <= menuOverflow.clientW + 1, `long-filename context menu overflowed: ${JSON.stringify(menuOverflow)}`);
  await key('Escape');

  // 2. Missing original file shows badge, inspector callout, and blocks native preview cleanly.
  assert(await evaluate("Boolean(document.querySelector('.image-card.is-missing .card-missing-badge'))"), 'missing image card did not show missing badge');
  await evaluate("document.querySelector('.image-card.is-missing .image-card-action').click()");
  await waitUntil("Boolean(document.querySelector('.missing-file-callout'))", 'missing image inspector did not show warning callout');
  await clickText('.missing-file-callout-actions button', '重新检测');
  await waitUntil("window.__taggerHarness.requests.some((item) => item.method === 'images.availability.check')", 'missing file recheck button did not call images.availability.check');
  await evaluate("document.querySelector('.image-card.is-missing .image-card-action').dispatchEvent(new MouseEvent('dblclick', { bubbles: true }))");
  await waitUntil("document.querySelector('.bottom-message')?.textContent.includes('原文件不存在')", 'double-clicking missing image did not show friendly warning');

  // 3. Nautilus-style list view: zero gap between rows, header sorting, and marquee starting on a row.
  await clickText('.toolbar-menu-trigger', '视图');
  await clickText('.menu-layout button', '列表');
  await key('Escape');
  await waitUntil("Boolean(document.querySelector('.gallery-shell.list .gallery-list-header'))", 'list view column header bar did not render');
  const listLayoutCheck = await evaluate(`(() => {
    const rows = [...document.querySelectorAll('.gallery-shell.list .image-card')];
    const r0 = rows[0].getBoundingClientRect();
    const r1 = rows[1].getBoundingClientRect();
    return { gap: Math.round(r1.top - r0.bottom), rowHeight: Math.round(r0.height) };
  })()`);
  assert(listLayoutCheck.gap === 0 && listLayoutCheck.rowHeight === 44, `list view rows were not gapless Nautilus-style: ${JSON.stringify(listLayoutCheck)}`);
  await clickText('.gallery-list-header .list-sort-header', '名称');
  await waitUntil("window.__taggerHarness.requests.findLast((item) => item.method === 'images.query')?.params.query.sort.field === 'filename' && window.__taggerHarness.requests.findLast((item) => item.method === 'images.query')?.params.query.sort.direction === 'asc'", 'list header sort did not sort by filename asc');
  await waitUntil(`document.querySelector('.gallery-list-header .list-col-name[aria-sort="ascending"]:enabled') &&
    document.querySelectorAll('.gallery-shell.list .image-card').length >= 3`, 'filename ascending rows did not render');
  await clickText('.gallery-list-header .list-sort-header', '名称');
  await waitUntil("window.__taggerHarness.requests.findLast((item) => item.method === 'images.query')?.params.query.sort.direction === 'desc'", 'second click on list header did not toggle sort direction');
  await waitUntil(`document.querySelector('.gallery-list-header .list-col-name[aria-sort="descending"]:enabled') &&
    document.querySelectorAll('.gallery-shell.list .image-card').length >= 3`, 'filename descending rows did not render');

  // Marquee starting directly over a list row selects multiple rows without requiring empty gutter space.
  const listDrag = await evaluate(`(() => {
    const rows = [...document.querySelectorAll('.gallery-shell.list .image-card')];
    const r0 = rows[0].getBoundingClientRect();
    const r2 = rows[2].getBoundingClientRect();
    return { x1: r0.left + 140, y1: r0.top + r0.height / 2, x2: r2.left + 260, y2: r2.top + r2.height / 2 };
  })()`);
  await cdp.call("Input.dispatchMouseEvent", { type: "mouseMoved", x: listDrag.x1, y: listDrag.y1 });
  await cdp.call("Input.dispatchMouseEvent", { type: "mousePressed", x: listDrag.x1, y: listDrag.y1, button: "left", buttons: 1, clickCount: 1 });
  await cdp.call("Input.dispatchMouseEvent", { type: "mouseMoved", x: listDrag.x2, y: listDrag.y2, button: "left", buttons: 1 });
  await delay(60);
  assert(await evaluate("Boolean(document.querySelector('.selection-marquee'))"), 'dragging over list rows did not activate marquee');
  await cdp.call("Input.dispatchMouseEvent", { type: "mouseReleased", x: listDrag.x2, y: listDrag.y2, button: "left", buttons: 0, clickCount: 1 });
  await waitUntil("document.querySelectorAll('.gallery-shell.list .image-card.selected').length >= 3", 'marquee drag over list rows did not select spanned rows');

  // List view header master checkbox toggles select-all / indeterminate / deselect-all.
  await click('.list-header-selector input');
  await waitUntil("document.querySelector('.list-header-selector input')?.checked === true && document.querySelector('.selection-count-badge')?.textContent?.includes('360')", 'list header master checkbox did not select all images');
  await evaluate("document.querySelector('.gallery-shell.list .image-card .image-selector input').click()");
  await waitUntil("document.querySelector('.list-header-selector input')?.indeterminate === true && !document.querySelector('.list-header-selector input')?.checked", 'list header master checkbox did not enter indeterminate state on partial selection');
  await click('.list-header-selector input');
  await waitUntil("document.querySelector('.list-header-selector input')?.checked === true", 'clicking indeterminate list master checkbox did not re-select all');
  await click('.list-header-selector input');
  await waitUntil("!document.querySelector('.list-header-selector input')?.checked && !document.querySelector('.list-header-selector input')?.indeterminate && !document.querySelector('.selection-count-badge')", 'second click on checked list master checkbox did not clear selection');

  // 4. Unified single count pill in header (no duplicate count in applied-filter strip or gallery-status).
  await click('.query-console-trigger');
  await setValue('input[name="filter-filename"]', 'alpha');
  await clickText('.filter-actions button', '应用查询');
  await waitUntil("document.querySelector('.browser-count-pill.filtered')?.textContent.includes('179 张') && !document.querySelector('.applied-filter-count') && !document.querySelector('.gallery-status')?.textContent.includes('共 179') && !document.querySelector('.gallery-status')?.textContent.includes('·')", 'filtered image count was not consolidated to a single entry without middle dots');

  // 5. Slice 4.2: privacy-preset share export dialog & local consistent backup/restore in Settings.
  await clickText('.toolbar-menu-trigger', '工具');
  await clickText('.toolbar-menu-list button', '分享包导出（隐私预设）…');
  await waitUntil("Boolean(document.querySelector('.share-export-dialog'))", 'share export dialog did not open');
  await clickText('.share-export-dialog [aria-label="分享分级过滤"] button', '仅全年龄');
  await clickText('.share-export-dialog .modal-actions button', '选择保存位置并导出');
  await waitUntil("window.__taggerHarness.requests.some((item) => item.method === 'export_catalog_data' && item.params?.privacy?.stripPrivateMetadata === true && Array.isArray(item.params?.privacy?.allowedRatings) && item.params.privacy.allowedRatings[0] === 'general')", 'privacy-preset share export did not pass privacy options');
  await clickText('.sidebar button', '设置');
  await selectSettingsTab('data');
  await waitUntil("Boolean(document.querySelector('[aria-label=\"整库备份操作\"]'))", 'settings backup section did not mount');
  assert(await evaluate("!document.querySelector('.relink-form')"), 'path relink panel should be collapsed by default');
  await click('.settings-collapsible-trigger');
  await waitUntil("Boolean(document.querySelector('.relink-form'))", 'expanding path relink panel failed');
  await clickText('[aria-label="整库备份操作"] button', '创建整库备份');
  await waitUntil("window.__taggerHarness.requests.some((item) => item.method === 'catalog_backup_create') && document.querySelector('.backup-feedback.success')?.textContent.includes('SHA-256')", 'catalog backup creation did not complete');
  await clickText('[aria-label="整库备份操作"] button', '从备份恢复');
  await waitUntil("Boolean(document.querySelector('.backup-restore-preview'))", 'catalog backup inspect preview did not render');
  await clickText('.backup-restore-preview button', '确认恢复此备份');
  await waitUntil("window.__taggerHarness.requests.some((item) => item.method === 'catalog_backup_restore')", 'catalog backup restore was not dispatched');

  // 6. Slice 4.3: browser in-app fullscreen mode (sidebar & toolbar exit layout, auto-hide floating chrome, zero state reset).
  await clickText('.sidebar button', '总览');
  await waitUntil("document.querySelectorAll('.image-card').length > 0", 'gallery did not return to overview before fullscreen check');
  await evaluate(`(() => {
    const cards = [...document.querySelectorAll('.image-card')];
    cards[0].querySelector('.image-selector input').click();
    cards[1].querySelector('.image-selector input').click();
    cards[1].querySelector('.image-card-action').click();
    const vp = document.querySelector('.gallery-viewport');
    vp.scrollTop = 260;
    vp.dispatchEvent(new Event('scroll'));
  })()`);
  await delay(120);
  const beforeFs = await evaluate(`(() => {
    const ws = document.querySelector('.workspace').getBoundingClientRect();
    const vp = document.querySelector('.gallery-viewport');
    const vpRect = vp.getBoundingClientRect();
    return {
      workspaceLeft: Math.round(ws.left),
      vpWidth: Math.round(vpRect.width),
      vpHeight: Math.round(vpRect.height),
      scrollTop: Math.round(vp.scrollTop),
      selectedCount: document.querySelectorAll('.image-card.selected').length,
      inspectorTitle: document.querySelector('.tag-editor h2, .tag-editor .detail-filename')?.textContent?.trim() ?? document.querySelector('.tag-editor')?.textContent?.slice(0, 60) ?? '',
      resetQueryCount: window.__taggerHarness.requests.filter((item) => item.method === 'images.query' && !item.params?.cursor).length,
    };
  })()`);
  assert(beforeFs.workspaceLeft >= 180 && beforeFs.selectedCount >= 2 && beforeFs.scrollTop > 100, `unexpected pre-fullscreen state: ${JSON.stringify(beforeFs)}`);
  await click('.fullscreen-toggle');
  await waitUntil("Boolean(document.querySelector('.desktop-app.is-browser-fullscreen'))", 'clicking fullscreen toggle did not enter in-app fullscreen');
  await delay(120);
  const inFs = await evaluate(`(() => {
    const sidebarRect = document.querySelector('.sidebar').getBoundingClientRect();
    const ws = document.querySelector('.workspace').getBoundingClientRect();
    const vp = document.querySelector('.gallery-viewport');
    const vpRect = vp.getBoundingClientRect();
    const chrome = document.querySelector('.browser-chrome');
    return {
      sidebarWidth: Math.round(sidebarRect.width),
      workspaceLeft: Math.round(ws.left),
      vpWidth: Math.round(vpRect.width),
      vpHeight: Math.round(vpRect.height),
      scrollTop: Math.round(vp.scrollTop),
      chromeVisible: Boolean(chrome?.classList.contains('visible')),
      selectedBadge: document.querySelector('.selection-count-badge')?.textContent?.trim() ?? '',
      inspectorTitle: document.querySelector('.tag-editor h2, .tag-editor .detail-filename')?.textContent?.trim() ?? document.querySelector('.tag-editor')?.textContent?.slice(0, 60) ?? '',
      hasTagEditor: Boolean(document.querySelector('.tag-editor')),
      resetQueryCount: window.__taggerHarness.requests.filter((item) => item.method === 'images.query' && !item.params?.cursor).length,
    };
  })()`);
  assert(
    inFs.sidebarWidth === 0
      && inFs.workspaceLeft === 0
      && inFs.vpWidth > beforeFs.vpWidth + 150
      && inFs.vpHeight > beforeFs.vpHeight + 30
      && !inFs.chromeVisible
      && inFs.scrollTop > 100
      && inFs.selectedBadge.includes('2')
      && inFs.hasTagEditor
      && inFs.inspectorTitle === beforeFs.inspectorTitle
      && inFs.resetQueryCount === beforeFs.resetQueryCount,
    `in-app fullscreen layout or state preservation failed: before=${JSON.stringify(beforeFs)} after=${JSON.stringify(inFs)}`,
  );
  // Hover top hotspot to reveal floating chrome, then move away to auto-hide.
  const hotspotPt = await evaluate(`(() => {
    const r = document.querySelector('.fullscreen-top-hotspot').getBoundingClientRect();
    return { x: Math.round(r.left + r.width / 2), y: Math.round(r.top + 4) };
  })()`);
  await cdp.call('Input.dispatchMouseEvent', { type: 'mouseMoved', x: hotspotPt.x, y: hotspotPt.y });
  await waitUntil("Boolean(document.querySelector('.browser-chrome.floating.visible'))", 'hovering top edge did not reveal floating fullscreen toolbar');
  await cdp.call('Input.dispatchMouseEvent', { type: 'mouseMoved', x: hotspotPt.x, y: 420 });
  await waitUntil("!document.querySelector('.browser-chrome.floating.visible')", 'moving pointer away did not auto-hide floating fullscreen toolbar');
  // Ctrl+K focuses unified search inside fullscreen; first Escape blurs search without exiting fullscreen; second Escape exits fullscreen.
  await key('k', 2);
  await waitUntil("Boolean(document.activeElement?.closest('.omni-search')) && Boolean(document.querySelector('.browser-chrome.floating.visible'))", 'Ctrl+K inside fullscreen did not focus unified search and reveal floating toolbar');
  await key('Escape');
  await waitUntil("!document.activeElement?.closest('.omni-search') && Boolean(document.querySelector('.desktop-app.is-browser-fullscreen'))", 'Escape closed fullscreen instead of blurring search first');
  await key('Escape');
  await waitUntil("!document.querySelector('.desktop-app.is-browser-fullscreen')", 'second Escape did not exit in-app fullscreen');
  // F11 toggles fullscreen on and off.
  await key('F11');
  await waitUntil("Boolean(document.querySelector('.desktop-app.is-browser-fullscreen'))", 'F11 did not enter in-app fullscreen');
  await key('F11');
  await waitUntil("!document.querySelector('.desktop-app.is-browser-fullscreen') && document.querySelector('.sidebar').getBoundingClientRect().width >= 180", 'second F11 did not exit in-app fullscreen');

  // 7. Frontend polish regression: filter menu clicks below non-empty tag results, new collection dialog,
  //    inference progress bar with EP/hardware model, and power_lines translation.
  await loadApp("filter-results-below-click");
  await click('.query-console-trigger');
  await selectSearchMode("标签");
  await waitUntil("Boolean(document.querySelector('.filters.expanded'))", 'filters panel did not open');
  const emptyFiltersHeight = await evaluate("document.querySelector('.filters').offsetHeight");
  await setValue('input[aria-label="筛选标签搜索"]', 'cat');
  await waitUntil("Boolean(document.querySelector('.inline-tag-results-portal .search-results li'))", 'tag results did not open from unified search');
  assert(await evaluate(`document.querySelector('.filters').offsetHeight === ${emptyFiltersHeight}`), 'tag results resized filters');
  await pointerClick('.inline-tag-results-portal .search-results-dismiss', true);
  await cdp.call('Input.dispatchMouseEvent', { type: 'mouseMoved', x: 50, y: 50 });
  await delay(420);
  assert(await evaluate("!document.querySelector('.inline-tag-results-portal') && document.activeElement.name === 'tag-query'"), 'dismissed candidates reopened on focus, pointer movement or debounce');
  await evaluate("window.__taggerHarness.holdNext('tags.search')");
  await setValue('input[aria-label="筛选标签搜索"]', 'late');
  await waitUntil("window.__taggerHarness.pending.some(r => r.method === 'tags.search')", 'no pending tag request');
  await key('Escape');
  await evaluate("window.__taggerHarness.release(window.__taggerHarness.pending.find(r => r.method === 'tags.search').id)");
  await delay(330);
  assert(await evaluate("Boolean(document.querySelector('.filters.expanded')) && !document.querySelector('.inline-tag-results-portal')"), 'late tag response reopened candidates or closed filters');
  await setValue('input[aria-label="筛选标签搜索"]', 'cat');
  await waitUntil("Boolean(document.querySelector('.inline-tag-results-portal .search-results li'))", 'editing did not reopen candidates');
  const queriesBeforeTagClick = await evaluate("window.__taggerHarness.requests.filter((item) => item.method === 'images.query').length");
  await pointerClick('.inline-tag-results-portal .search-results li:first-child button.tag-action-required', true);
  await waitUntil(`document.querySelectorAll('.selected-filter-tags .tag-chip').length === 1 && Boolean(document.querySelector('.inline-tag-results-portal .search-results li')) && window.__taggerHarness.requests.filter((item) => item.method === 'images.query').length > ${queriesBeforeTagClick}`, 'adding tag filter from omni-search did not apply immediately or closed results');
  await key('Escape');
  await waitUntil("Boolean(document.querySelector('.filters.expanded')) && !document.querySelector('.inline-tag-results-portal .search-results')", 'Escape should close only the floating result list');
  await pointerClick('.saved-query-panel > summary', true);
  await waitUntil("Boolean(document.querySelector('.saved-query-panel')?.open)", 'saved queries did not open after dismissing results');
  await pointerClick('.filter-actions button:first-child', true);
  await waitUntil("Boolean(document.querySelector('.filters.expanded')) && document.querySelectorAll('.selected-filter-tags .tag-chip').length === 0", 'resetting filters failed');
  await pointerClick('.filter-actions button:first-child', true);
  await waitUntil("!document.querySelector('.filters.expanded')", 'closing filters failed');

  // Verify redesigned New Collection dialog renders without step badge and creates cleanly.
  await showCollectionCards();
  await waitUntil("Boolean(document.querySelector('.collection-card.create'))", 'collections grid did not render');
  await click('.collection-card.create');
  await waitUntil("Boolean(document.querySelector('.collection-dialog'))", 'new collection dialog did not open');
  assert(await evaluate("!document.querySelector('.collection-dialog-step') && !document.querySelector('.collection-dialog-help')"), 'old step badge or filler help paragraph still present in redesigned collection dialog');
  await delay(260);
  await captureScreenshot("new-collection-dialog");
  const verifyLongDirectory = async () => {
    await clickText('.collection-source-row button', '添加目录');
    await waitUntil("document.querySelector('.collection-source-paths span')?.title.length > 500", 'long scan directory not selected');
    assert(await evaluate(`['.collection-dialog', '.collection-dialog-form'].every(selector => {
      const node = document.querySelector(selector);
      return node.scrollWidth <= node.clientWidth && node.getBoundingClientRect().right <= innerWidth;
    })`), 'scan directory overflowed the collection dialog');
  };
  await verifyLongDirectory();
  await clickText('.collection-dialog .modal-actions button', '取消');
  await waitUntil("!document.querySelector('.collection-dialog')", 'cancel button did not close collection dialog');

  await click('.collection-edit');
  await waitUntil("Boolean(document.querySelector('.collection-cover-preview img'))", 'automatic cover has no preview');
  assert(await evaluate(`(() => {
    const preview = document.querySelector('.collection-cover-preview img');
    const actual = document.querySelector('.collection-cover img');
    return actual?.src === preview.src && Math.abs(actual.width / actual.height - preview.width / preview.height) < 0.03;
  })()`), 'automatic cover preview differs from card');
  await click('.collection-cover-local-row button');
  await waitUntil("document.querySelector('.collection-cover-preview img')?.src.startsWith('data:image/svg+xml') && document.querySelector('.local-cover-name')?.textContent === 'cover.jpg'", 'local cover not previewed');
  await verifyLongDirectory();
  await clickText('.collection-dialog .modal-actions button', '取消');
  await openCollection('图库 A');
  await waitUntil("document.querySelectorAll('.image-card').length >= 2", 'no images to pin');
  await evaluate(`document.querySelectorAll('.image-card')[1].dispatchEvent(new MouseEvent('contextmenu', {bubbles:true, cancelable:true, clientX:220, clientY:140}))`);
  await waitUntil("document.querySelector('.image-context-menu')?.textContent.includes('设为图库封面')", 'missing cover action');
  await clickText('.image-context-menu button', '设为图库封面');
  await waitUntil("window.__taggerHarness.requests.some(r => r.method === 'collections.cover.set' && r.params.imageId.endsWith('0001') && r.params.id.endsWith('0001'))", 'wrong membership or image pinned');

  await loadApp("mixed-collection-import");
  await showCollectionCards();
  await click('.collection-card.create');
  await evaluate(`window.__taggerHarness.dialogResults.push(
    ['/fixture/First album/'],
    ['/fixture/First album/', '/fixture/Second album', '/fixture/Third album'],
    ['/fixture/one.jpg', '/fixture/two.png'],
    ['/fixture/two.png', '/fixture/three.webp']
  )`);
  const addDirectory = () => clickText('.collection-source-row button', '添加目录');
  const addFiles = () => clickText('.collection-source-row button', '添加图片');
  const nameInput = '.collection-name-field input';
  await addDirectory();
  await waitUntil(`document.querySelector('${nameInput}')?.value === 'First album'`, "single directory did not suggest its name");
  await addDirectory();
  await waitUntil(`document.querySelectorAll('[aria-label="目录"] .collection-source-paths li').length === 3 && document.querySelector('${nameInput}')?.value === ''`,
    "multiple unique directories did not clear the automatic name");
  await setValue(nameInput, "Mixed album");
  await addFiles();
  await waitUntil("document.querySelectorAll('[aria-label=\"图片文件\"] .collection-source-paths li').length === 2", "first batch of files was not selected");
  await addFiles();
  await waitUntil("document.querySelectorAll('[aria-label=\"图片文件\"] .collection-source-paths li').length === 3", "repeated file selection did not append and deduplicate");
  await captureScreenshot("new-collection-mixed-import");
  await click('.collection-dialog button[type="submit"]');
  await waitUntil("window.__taggerHarness.requests.filter((item) => item.method === 'directories.scan').length === 3", "mixed collection did not enqueue all directories");
  assert(await evaluate(`(() => {
    const requests = window.__taggerHarness.requests;
    const collection = requests.find((item) => item.method === 'collections.create')?.params;
    const files = requests.filter((item) => item.method === 'images.importFiles');
    const directories = requests.filter((item) => item.method === 'directories.scan');
    const pickers = requests.filter((item) => item.method === 'plugin:dialog|open');
    return collection?.name === 'Mixed album' && files.length === 1 &&
      files[0].params.paths.join(',') === '/fixture/one.jpg,/fixture/two.png,/fixture/three.webp' &&
      directories.map((item) => item.params.root).join(',') === '/fixture/First album/,/fixture/Second album,/fixture/Third album' &&
      [...files, ...directories].every((item) => item.params.collectionId === collection.id) &&
      pickers.length === 4 && pickers.every((item) => item.params.options.multiple === true);
  })()`), "mixed collection did not route both source types to the new gallery");

  // Verify inference progress bar shows stage, EP label, hardware model, and no middle dots.
  await loadApp("inference-progress-bar");
  await waitUntil("Boolean(document.querySelector('.task-progress .task-ep-badge'))", 'inference progress bar with EP hardware badge did not render');
  await captureScreenshot("inference-progress-bar");
  const progressCheck = await evaluate(`(() => {
    const bar = document.querySelector('.task-progress');
    const text = bar?.textContent ?? '';
    return {
      text,
      hasDot: text.includes('·'),
      hasStage: Boolean(bar?.querySelector('.task-stage-pill')?.textContent?.includes('推理中')),
      hasEp: Boolean(bar?.querySelector('.task-ep-name')?.textContent?.includes('TensorRT RTX')),
      hasHw: Boolean(bar?.querySelector('.task-ep-hardware')?.textContent?.includes('NVIDIA GeForce RTX 5060')),
      hasCounter: Boolean(bar?.querySelector('.task-progress-counter')?.textContent?.includes('12 / 48')),
      hasPercent: Boolean(bar?.querySelector('.task-progress-counter')?.textContent?.includes('25%')),
      roleProgress: bar?.querySelector('.task-progress-bar')?.getAttribute('role') === 'progressbar',
    };
  })()`);
  for (const type of ['inference', 'embeddings.index']) {
    await evaluate(`window.__taggerHarness.progress(12, '${type}')`);
    await waitUntil(`document.querySelector('.task-progress-bar')?.getAttribute('aria-label') === '${type === 'inference' ? '本地推理' : '语义索引'}进度' && document.querySelector('.task-progress-bar')?.getAttribute('aria-valuenow') === '12'`, 'progress job did not load');
    await pointerClick('.task-tray-toggle[aria-expanded="true"]', true);
    await waitUntil("document.querySelector('.task-progress.collapsed')?.textContent.trim() === '' && !document.querySelector('.task-progress-header, .task-progress svg')", 'collapsed tray retained details');
    await evaluate(`window.__taggerHarness.progress(24, '${type}')`);
    await waitUntil("document.querySelector('.task-progress.collapsed [role=progressbar]')?.getAttribute('aria-valuenow') === '24'", 'collapsed progress stopped updating');
    if (type === 'inference') await pointerClick('.task-tray-toggle[aria-expanded="false"]', true);
    else await key('Enter');
    await waitUntil("document.querySelector('.task-progress-counter')?.textContent.includes('预计剩余') && document.querySelector('.task-progress-counter')?.textContent.includes('24 / 48')", 'progress not restored with batch ETA: ' + type);
  }
  assert(!progressCheck.hasDot && progressCheck.hasStage && progressCheck.hasEp && progressCheck.hasHw && progressCheck.hasCounter && progressCheck.hasPercent && progressCheck.roleProgress, `inference progress bar check failed: ${JSON.stringify(progressCheck)}`);

  // Start with the tagging fixture again: active indexing blocks model imports.
  await loadApp('inference-progress-bar');
  await waitUntil("Boolean(document.querySelector('.task-progress .task-ep-badge'))", 'tagging fixture did not reset');
  await clickText('.sidebar button', '设置');
  await selectSettingsTab('ai');
  await waitUntil("Boolean(document.querySelector('.settings-page .semantic-model-item'))", 'model settings unavailable');
  for (const theme of ['light', 'dark']) {
    assert(await evaluate(`(() => {
      document.documentElement.dataset.theme = '${theme}';
      const tray = document.querySelector('.task-progress');
      const r = tray.getBoundingClientRect();
      const page = document.querySelector('.settings-page');
      page.scrollTop = page.scrollHeight;
      return page.getBoundingClientRect().right - r.right >= 32 && getComputedStyle(tray).backgroundColor.startsWith('rgb(') && tray.contains(document.elementFromPoint(r.left + 30, r.top + 16));
    })()`), `${theme}: inference tray is transparent or obstructed in settings`);
  }
  const beforeHelp = await evaluate("document.querySelector('.settings-page').scrollHeight");
  await click('.settings-help[aria-label="语义模型目录要求"]');
  await waitUntil("document.querySelector('.settings-help-dialog')?.textContent.includes('tokenizer.json')", 'missing semantic model help');
  assert(await evaluate(`document.querySelector('.settings-page').scrollHeight === ${beforeHelp}`), 'help changed layout');
  await click('.settings-help-dialog button');
  await clickText('.model-settings button', '导入语义模型');
  await waitUntil(`window.__taggerHarness.requests.some(r => r.method === 'embeddings.models.install' && r.params.sourceDirectory === '/fixture/new-directory' && r.params.preset === 'auto') && document.querySelector('.settings-inline-notice')?.textContent.includes('已导入')`, 'semantic import used the wrong model type or directory');
  await clickText('.model-settings button', '导入打标模型');
  await waitUntil(`window.__taggerHarness.requests.some(r => r.method === 'models.install' && r.params.profile === 'wd-eva02-large-tagger-v3' && r.params.sourceDirectory === '/fixture/new-directory')`, 'tagging import used the wrong model type or directory');

  await loadApp('unified-search');
  await setValue('input[name="filter-filename"]', 'keep-draft');
  await click('.query-console-trigger');
  await selectSearchMode('标签');
  await waitUntil(`document.activeElement.name === 'tag-query' && document.querySelector('.selected-filter-tags').textContent.includes('keep-draft')`, 'tag mode lost the filename condition or focus');
  await selectSearchMode('语义');
  await waitUntil("document.activeElement.matches('.semantic-text-input')", 'semantic mode did not focus unified semantic input');
  await selectSearchMode('文件名');
  await waitUntil(`document.activeElement.name === 'filter-filename' && document.activeElement.value === 'keep-draft'`, 'returning to filename mode lost filter draft');

  // Phase 1 Slice 1: One-step tag search (primary click + Enter apply), Settings watched directories, About update check, and declutter.
  await selectSearchMode('标签');
  await setValue('input[aria-label="筛选标签搜索"]', 'cat');
  await waitUntil("Boolean(document.querySelector('.inline-tag-results-portal .tag-search-item-primary'))", 'primary clickable tag candidate row did not render');
  const queriesBeforePrimary = await evaluate("window.__taggerHarness.requests.filter((item) => item.method === 'images.query').length");
  await pointerClick('.inline-tag-results-portal .tag-search-item-primary', true);
  await waitUntil(`window.__taggerHarness.requests.filter((item) => item.method === 'images.query').length > ${queriesBeforePrimary} && !document.querySelector('.inline-tag-results-portal')`, 'clicking primary tag row did not immediately apply and dismiss');
  assert(await evaluate("window.__taggerHarness.requests.findLast((item) => item.method === 'images.query')?.params?.query?.tags?.all?.length === 1"), 'primary tag click did not send tags.all immediately');

  await clickText('.sidebar button', '设置');
  await selectSettingsTab('directories');
  await waitUntil("Boolean(document.querySelector('.watched-dir-item'))", 'Settings watched directories section did not render');
  assert(await evaluate("document.querySelectorAll('.settings-help[aria-label=\"默认浏览布局说明\"], .settings-help[aria-label=\"标签显示语言说明\"], .settings-help[aria-label=\"减少界面动画说明\"], .settings-help[aria-label=\"新导入目录自动监控说明\"], .settings-help[aria-label=\"主题色说明\"], .settings-help[aria-label=\"缩略图质量说明\"]').length === 0"), 'redundant SettingsHelp icons were not removed');
  await clickText('.watched-dir-actions button', '暂停');
  await waitUntil("window.__taggerHarness.requests.some((r) => r.method === 'set_watched_directory_paused' && r.params.paused === true) && document.querySelector('.watched-dir-item')?.textContent.includes('已暂停')", 'pausing watched directory failed');
  await clickText('.watched-dir-actions button', '立即同步');
  await waitUntil("window.__taggerHarness.requests.some((r) => r.method === 'sync_watched_directory_now')", 'manual watched directory sync failed');
  await clickText('.watched-dir-actions button', '移除');
  await waitUntil("window.__taggerHarness.requests.some((r) => r.method === 'unwatch_directory') && !document.querySelector('.watched-dir-item')", 'removing watched directory failed');
  await selectSettingsTab('system');
  await waitUntil("Boolean(document.querySelector('.about-settings'))", 'Settings About section did not render');
  await clickText('.about-settings button', '检查新版本');
  await waitUntil("window.__taggerHarness.requests.some((r) => r.method === 'check_for_updates') && document.querySelector('.about-update-feedback.available')?.textContent.includes('0.3.0')", 'Settings About manual update check failed');

  // Verify power_lines Chinese dictionary fix.
  const powerLinesEntry = await evaluate("fetch('/tag-translations-zh.json').then((r) => r.json()).then((d) => d.entries?.power_lines ?? null)");
  assert(Array.isArray(powerLinesEntry) && powerLinesEntry[0] === '电线', `power_lines translation was not fixed to 电线: ${JSON.stringify(powerLinesEntry)}`);

  const openSimilarity = async (index) => {
    await waitUntil("document.querySelectorAll('.image-card').length > 4", "gallery cards did not load for similarity test");
    await evaluate(`(() => {
      const card = document.querySelectorAll('.image-card')[${index}];
      const r = card.getBoundingClientRect();
      card.dispatchEvent(new MouseEvent('contextmenu', { bubbles: true, cancelable: true, clientX: r.left + 40, clientY: r.top + 40 }));
    })()`);
    await waitUntil("Boolean(document.querySelector('.image-context-menu'))", "image context menu did not open for similarity search");
    await clickText(".image-context-menu button", "找相似图片");
    await waitUntil("Boolean(document.querySelector('.search-result-banner'))", "inline similarity result banner did not open in main gallery");
  };

  for (const [scenario, prompt] of [['no-index', '当前语义模型尚未建立索引'], ['missing-seed', '参考图尚未建立语义索引']]) {
    await loadApp(scenario);
    await openSimilarity(0);
    await waitUntil(`document.querySelector('.gallery-empty')?.textContent.includes('${prompt}') && Boolean(document.querySelector('.semantic-index-btn'))`, 'missing index guidance: ' + scenario);
    assert(await evaluate("!document.querySelector('.bottom-message.error') && !/service_error|seed_not_indexed/.test(document.body.innerText)"), 'index guidance leaked RPC error');
    if (scenario === 'no-index') {
      assert(await evaluate("!window.__taggerHarness.requests.some(r => r.method === 'embeddings.search')"), 'queried empty index');
      for (const [language, settings, profile, schema, review, noDeletion, groups, recovery] of [
        ['en', '设置', 'Profile', 'Schema v8', 'Duplicates & similar review', 'No files are deleted', 'Semantic groups', 'Build the semantic index in Settings → AI & models first.'],
        ['zh-CN', 'Settings', '用户', '图库结构 v8', '重复与相似审核', '不会删除原图文件', '语义相似组', '请先在「设置 → AI 加速与模型」构建语义索引。'],
      ]) {
        await clickText('.sidebar button', settings);
        await selectSettingsTab('appearance');
        await click(`.ui-language [lang="${language}"]`);
        await clickText('.sidebar button', profile);
        await waitUntil(`document.querySelector('.account-identity > div > span')?.textContent === ${JSON.stringify(schema)}`, `${language}: profile schema version was not localized`);
        await clickText('.workbench-actions button', review);
        await waitUntil(`(() => {
          const footer = document.querySelector('.duplicate-review-actions');
          const note = footer?.querySelector('#duplicate-confirmation-note');
          return footer?.querySelector('button[aria-describedby="duplicate-confirmation-note"]') &&
            note?.textContent === ${JSON.stringify(noDeletion)} && note.getBoundingClientRect().height > 0 &&
            !document.querySelector('.duplicate-review-header p');
        })()`, `${language}: duplicate confirmation note was missing from the action row`);
        await clickText('.duplicate-review [role="tab"]', groups);
        await waitUntil(`document.querySelector('.semantic-empty-state p')?.textContent === ${JSON.stringify(recovery)} &&
          document.querySelector('.semantic-controls-bar > button')?.disabled`, `${language}: disabled group refresh lacked index recovery instructions`);
        await key('Escape');
        await waitUntil("!document.querySelector('.duplicate-review')", 'duplicate review did not close');
      }
    }
  }
  await loadApp("fingerprints-only");
  await openSimilarity(0);
  await waitUntil(`document.querySelectorAll('.gallery-viewport .image-card').length === 6 &&
    document.querySelector('.gallery-viewport').textContent.includes('文件哈希相同') &&
    document.querySelector('.gallery-viewport').textContent.includes('差 ')`, "fingerprint matches did not render inside main gallery with exact and visual badges");
  assert(await evaluate(`!document.querySelector('.search-result-banner').textContent.includes('语义相似') &&
    !window.__taggerHarness.requests.some(r => ['embeddings.search', 'duplicates.create', 'duplicates.detect'].includes(r.method))`),
    "fingerprint search required embeddings or wrote duplicate groups");
  await clickText('.search-result-banner button', '重复整理');
  await waitUntil(`document.querySelector('.duplicate-review .duplicate-empty')?.textContent.includes('列表为空')`, 'duplicate review did not open from banner');
  await key('Escape');
  await waitUntil(`!document.querySelector('.duplicate-review')`, 'review did not close');
  await clickText('.search-result-banner button', '返回图库');
  await waitUntil(`!document.querySelector('.search-result-banner')`, 'returning to gallery did not clear similarity banner');

  await openSimilarity(1);
  await waitUntil(`document.querySelector('.gallery-empty')?.textContent.includes('参考图暂无有效指纹')`, 'missing fingerprint guidance not shown in main gallery');
  await clickText('.search-result-banner button', '返回图库');
  await waitUntil(`!document.querySelector('.search-result-banner') && document.querySelectorAll('.image-card').length > 4`, 'returning to gallery did not restore gallery cards');

  await evaluate(`(() => {
    const cards = document.querySelectorAll('.image-card');
    cards[0].querySelector('.image-selector input').click();
    cards[1].querySelector('.image-selector input').click();
  })()`);
  await waitUntil("document.querySelectorAll('.image-selector input:checked').length === 2", 'selection not ready for duplicate detection');
  await clickText('.toolbar-menu-trigger', '工具');
  await clickText('.toolbar-menu-list button', '重复与相似整理');
  await waitUntil(`Boolean(document.querySelector('.duplicate-review'))`, 'tools did not open unified duplicate & similarity review');
  await click('.duplicate-review .duplicate-detect-btn');
  await waitUntil(`!document.querySelector('.duplicate-review') && document.querySelector('.duplicate-standard-modal dd')?.textContent === '2 张'`,
    'detection did not retain the two checked images for confirmation');

  // Expand the ranked semantic result set without clearing it while loading or on failure.
  await loadApp("semantic-show-more");
  await openSimilarity(0);
  const shownSemanticResults = (count) =>
    `document.querySelector('.semantic-result-expansion [role="status"]')?.textContent.includes('已显示 ${count} 张')`;
  await waitUntil(`${shownSemanticResults(80)} &&
    document.querySelector('.semantic-show-more')?.textContent === '显示更多'`, "initial semantic result limit or expansion button missing");
  await evaluate("window.__taggerHarness.holdNext('embeddings.search')");
  await click(".semantic-show-more");
  await waitUntil(`${shownSemanticResults(80)} &&
    document.querySelector('.semantic-show-more')?.disabled &&
    document.querySelector('.gallery-result-badge') &&
    window.__taggerHarness.pending.some(r => r.method === 'embeddings.search' && r.params.limit === 160)`,
    "loading more did not keep the existing results while requesting a larger limit");
  await evaluate("window.__taggerHarness.release(window.__taggerHarness.pending.find(r => r.method === 'embeddings.search').id)");
  await waitUntil(`${shownSemanticResults(80)} &&
    document.querySelector('.semantic-result-expansion')?.textContent.includes('加载更多失败，请重试。') &&
    !document.querySelector('.semantic-show-more')?.disabled`, "failed expansion did not retain results and allow retry");
  for (const limit of [160, 240, 320, 400, 480, 500]) {
    await click(".semantic-show-more");
    await waitUntil(shownSemanticResults(limit), `semantic search did not expand to ${limit}`);
  }
  assert(await evaluate(`!document.querySelector('.semantic-show-more') &&
    document.querySelector('.semantic-result-expansion')?.textContent.includes('当前上限') &&
    window.__taggerHarness.requests.filter(r => r.method === 'embeddings.search').every(r => r.params.limit <= 500)`),
    "the semantic result limit exceeded the backend maximum or still offered expansion at that maximum");
  await evaluate("document.querySelector('.image-card .gallery-card-seed-actions button[title*=反向排除]').click()");
  await waitUntil(`${shownSemanticResults(80)} &&
    window.__taggerHarness.requests.filter(r => r.method === 'embeddings.search').at(-1)?.params?.negativeImageIds?.length === 1`,
    "changing semantic seeds did not reset the limit to 80");

  // Verify semantic search inside main gallery, algorithm switching, negative seed refinement, and integrated semantic clusters.
  await loadApp("semantic-cold");
  await openSimilarity(0);
  await waitUntil(`document.querySelectorAll('.gallery-viewport .image-card').length >= 4 && document.querySelector('.gallery-result-badge')?.textContent?.endsWith('%')`, 'semantic similarity hits did not render in main gallery');
  assert(await evaluate("!document.querySelector('.semantic-show-more')"), "a short result set offered expansion");
  await clickText('.result-algorithm-switch button', '传统指纹');
  await waitUntil(`document.querySelectorAll('.gallery-viewport .image-card').length === 6 && document.querySelector('.gallery-viewport').textContent.includes('文件哈希相同')`, 'switching to fingerprint algorithm in banner failed');
  await clickText('.result-algorithm-switch button', '语义相似');
  await waitUntil("document.querySelectorAll('.gallery-viewport .image-card').length >= 4 && document.querySelector('.gallery-result-badge')?.textContent?.endsWith('%')", "switching back to semantic similarity failed");

  const initialSemantic = await evaluate(`(() => {
    const searches = window.__taggerHarness.requests.filter((r) => r.method === 'embeddings.search');
    const last = searches[searches.length - 1];
    return {
      modelCalls: window.__taggerHarness.requests.filter((r) => r.method === 'embeddings.models.list').length,
      searchCalls: searches.length,
      sameReference: last?.params?.positiveImageIds?.[0] === window.__taggerHarness.requests.find((r) => r.method === 'duplicates.similar')?.params.imageId,
      posCount: last?.params?.positiveImageIds?.length ?? 0,
      negCount: last?.params?.negativeImageIds?.length ?? 0,
      scoreBadge: document.querySelector('.gallery-result-badge')?.textContent ?? '',
    };
  })()`);
  assert(initialSemantic.modelCalls >= 1 && initialSemantic.searchCalls >= 1 && initialSemantic.sameReference && initialSemantic.posCount === 1 && initialSemantic.negCount === 0 && initialSemantic.scoreBadge.endsWith('%'), `initial semantic search check failed: ${JSON.stringify(initialSemantic)}`);

  // Click minus button on first main-gallery card to add negative seed and re-query.
  await evaluate(`(() => {
    const btn = document.querySelector('.image-card .gallery-card-seed-actions button[title*="反向排除"]');
    if (!btn) throw new Error('missing negative seed button on gallery card');
    btn.click();
  })()`);
  await waitUntil(`window.__taggerHarness.requests.some((r) => r.method === 'embeddings.search' && Array.isArray(r.params?.negativeImageIds) && r.params.negativeImageIds.length === 1)`, "adding negative seed did not re-run embeddings.search with negativeImageIds");

  await evaluate("document.querySelector('.gallery-viewport .image-card:first-child .image-selector input').click()");
  await waitUntil("document.querySelector('.selection-count-badge')?.textContent === '1 张'", "selection before a same-mode re-query failed");

  // Natural language queryText search from unified top omni-search bar.
  await evaluate(`(() => {
    const input = document.querySelector('.omni-search .semantic-text-input');
    if (!input || input.disabled) throw new Error('semantic natural language input missing or disabled');
    const setter = Object.getOwnPropertyDescriptor(window.HTMLInputElement.prototype, 'value').set;
    setter.call(input, '夕阳下的海边少女');
    input.dispatchEvent(new Event('input', { bubbles: true }));
    const form = input.closest('form');
    if (!form) throw new Error('semantic text query form missing');
    form.dispatchEvent(new Event('submit', { bubbles: true, cancelable: true }));
  })()`);
  await waitUntil(`window.__taggerHarness.requests.some((r) => r.method === 'embeddings.search' && r.params?.queryText === '夕阳下的海边少女')`, "natural language semantic search did not submit queryText");

  await waitUntil(`window.__taggerHarness.requests.some(r => r.method === 'thumbnails.create') &&
    [...document.querySelectorAll('.gallery-viewport .image-card')].every(card => card.querySelector('img')?.naturalWidth > 0)`, 'cold semantic thumbnail did not recover in main gallery');
  await waitUntil("!document.querySelector('.selection-count-badge')", "same-mode semantic re-query retained the old selection");
  const indexBtnText = await evaluate(`document.querySelector('.semantic-index-btn')?.textContent?.trim() ?? ''`);
  assert(indexBtnText.includes('补齐索引'), `unexpected semantic index button text: ${indexBtnText}`);
  await click(".semantic-index-btn");
  await waitUntil(`window.__taggerHarness.requests.some((r) => r.method === 'embeddings.index')`, "clicking build semantic index button did not invoke embeddings.index");

  // Verify integrated semantic clusters tab inside DuplicateReview modal.
  await clickText('.toolbar-menu-trigger', '工具');
  await clickText('.toolbar-menu-list button', '重复与相似整理');
  await waitUntil("Boolean(document.querySelector('.duplicate-review'))", "unified duplicate review modal did not open");
  await clickText(".duplicate-review .search-modes button", "语义相似组");
  await waitUntil("document.querySelectorAll('.semantic-cluster-card').length >= 1", "semantic clusters did not render in unified review modal");
  const clusterCheck = await evaluate(`(() => ({
    clusterCalls: window.__taggerHarness.requests.filter((r) => r.method === 'embeddings.clusters').length,
    clusterCards: document.querySelectorAll('.semantic-cluster-card').length,
  }))()`);
  assert(clusterCheck.clusterCalls >= 1 && clusterCheck.clusterCards >= 1, `semantic cluster check failed: ${JSON.stringify(clusterCheck)}`);
  await clickText(".semantic-cluster-card button", "在画廊中找相似");
  await waitUntil("!document.querySelector('.duplicate-review') && Boolean(document.querySelector('.search-result-banner'))", "jumping from semantic cluster to main gallery failed");

  // P0-1 regression: select-all & invert inside result view stay scoped to result hits and physical delete shows scope + sample names.
  await evaluate(`(() => {
    const firstCheckbox = document.querySelector('.gallery-viewport .image-card .image-selector input');
    if (!firstCheckbox) throw new Error('missing checkbox in semantic result view');
    firstCheckbox.click();
  })()`);
  await waitUntil("document.querySelector('.selection-count-badge')?.textContent === '1 张'", "single selection in result view failed");
  const resultHitCount = await evaluate("document.querySelectorAll('.gallery-viewport .image-card').length");
  await click(".selection-toolbar button[aria-label='全选']");
  await waitUntil(`document.querySelector('.selection-count-badge')?.textContent === '${resultHitCount} 张'`,
    "select-all in result view leaked outside result hits");
  await click(".selection-toolbar button[aria-label='反选']");
  await waitUntil("!document.querySelector('.selection-count-badge')", "invert selection in result view did not clear to 0");
  await evaluate(`(() => {
    const firstCheckbox = document.querySelector('.gallery-viewport .image-card .image-selector input');
    if (!firstCheckbox) throw new Error('missing checkbox for delete dialog check');
    firstCheckbox.click();
  })()`);
  await waitUntil("document.querySelector('.selection-count-badge')?.textContent === '1 张'", "re-select in result view failed");
  await click(".selection-toolbar button[aria-label='更多批量操作']");
  await clickText(".selection-actions-menu button", "删除本地文件");
  await waitUntil("Boolean(document.querySelector('.destructive-confirmation')) && document.querySelector('.destructive-confirmation')?.textContent.includes('当前语义搜索结果') && document.querySelectorAll('.destructive-file-samples li').length === 1",
    "physical delete confirmation missing scope label or sample filename");
  // Phase 1 Slice 2: Trash delete is the default, permanent delete requires explicit opt-in.
  await waitUntil("[...document.querySelectorAll('.destructive-confirmation .modal-actions button')].some((b) => b.textContent.trim() === '移至回收站')",
    "delete dialog did not default to OS Trash action");
  await click(".destructive-confirmation .permanent-delete-optin input");
  await waitUntil("[...document.querySelectorAll('.destructive-confirmation .modal-actions button')].some((b) => b.textContent.trim() === '永久删除')",
    "permanent delete opt-in checkbox did not switch primary button to permanent delete");
  await click(".destructive-confirmation .permanent-delete-optin input");
  await waitUntil("[...document.querySelectorAll('.destructive-confirmation .modal-actions button')].some((b) => b.textContent.trim() === '移至回收站')",
    "unchecking permanent delete opt-in did not restore OS Trash button");
  await clickText(".destructive-confirmation button", "取消");
  await waitUntil("!document.querySelector('.destructive-confirmation')", "physical delete dialog did not cancel");
  await evaluate("window.__taggerHarness.disableSystemTrash = true");
  if (!await evaluate("Boolean(document.querySelector('.selection-actions-menu'))")) {
    await click(".selection-toolbar button[aria-label='更多批量操作']");
  }
  await clickText(".selection-actions-menu button", "删除本地文件");
  await waitUntil("document.querySelector('.destructive-confirmation')?.textContent.includes('系统回收站不可用')", "unavailable system Trash was not explained");
  assert(await evaluate("document.querySelectorAll('.destructive-confirmation .modal-actions button').length === 1"),
    "destructive action was offered without a working Trash or permanent-delete consent");
  await click(".destructive-confirmation .permanent-delete-optin input");
  await waitUntil("[...document.querySelectorAll('.destructive-confirmation .modal-actions button')].some((b) => b.textContent.trim() === '永久删除')",
    "explicit permanent delete is unavailable without system Trash");
  await clickText(".destructive-confirmation button", "取消");

  await clickText('.search-result-banner button', '返回图库');
  await waitUntil("!document.querySelector('.search-result-banner')", "exiting search result banner failed");

  // Phase 1 Slice 2: Sidebar Smart Collections apply favorite / rating / note filters in one click.
  await clickText('.sidebar-smart-collections button', '已收藏');
  await waitUntil("document.querySelector('.applied-filter-summary')?.textContent.includes('已收藏')",
    "clicking Smart Collection '已收藏' did not apply favorite filter chip");
  await clickText('.sidebar-smart-collections button', '高评分 4★+');
  await waitUntil("document.querySelector('.applied-filter-summary')?.textContent.includes('评分 ≥4★')",
    "clicking Smart Collection '高评分 4★+' did not apply minimumRating filter chip");
  await click('.applied-filter-summary .clear-all-filters');
  await waitUntil("!document.querySelector('.applied-filter-summary')",
    "clearing Smart Collection filter did not reset active filter bar");

  // Phase 1 Slice 3: Context menu "复制图片" invokes copy_image_to_clipboard,
  // and Settings "在线下载" downloads and triggers models.install automatically.
  await evaluate(`(() => {
    const card = document.querySelector('.image-card');
    const rect = card.getBoundingClientRect();
    card.dispatchEvent(new MouseEvent('contextmenu', { bubbles: true, cancelable: true, clientX: rect.left + 12, clientY: rect.top + 12 }));
  })()`);
  await waitUntil("Boolean(document.querySelector('.image-context-menu'))",
    "image context menu did not open for copyImage check");
  await clickText('.image-context-menu button', '复制图片');
  await waitUntil("window.__taggerHarness.requests.some((r) => r.method === 'copy_image_to_clipboard')",
    "copyImage context menu action did not dispatch copy_image_to_clipboard");

  await clickText('.sidebar button', '设置');
  await selectSettingsTab('ai');
  await waitUntil("Boolean(document.querySelector('.model-settings'))",
    "settings model section did not render");
  await clickText('.model-settings button', '在线下载');
  await waitUntil("Boolean(document.querySelector('.settings-downloader-drawer .model-download-btn'))",
    "online model downloader drawer did not open");
  await click('.settings-downloader-drawer .model-mirror-switch button[data-mirror="modelscope"]');
  await click('.settings-downloader-drawer .model-download-btn');
  await waitUntil("window.__taggerHarness.requests.some((r) => r.method === 'download_model_package' && r.params.source === 'modelscope') && window.__taggerHarness.requests.some((r) => r.method === 'models.install' && r.params.sourceDirectory === '/fixture/downloaded-models/wd-eva02-large-tagger-v3')",
    "one-click model download did not trigger download_model_package and auto-import via models.install");

  // A slow second IPC batch must not block rendering the first 24 thumbnails.
  await cdp.call("Emulation.setDeviceMetricsOverride", { width: 1800, height: 960, deviceScaleFactor: 1, mobile: false });
  await evaluate(`localStorage.setItem('tagger-desktop-preferences-v1', JSON.stringify({defaultGalleryMode:'grid'}))`);
  await loadApp('gallery-10k');
  await waitUntil("window.__taggerHarness.pending.some(r => r.method === 'thumbnails.fetch')", 'second gallery batch did not start');
  const readyCount = `Array.from(document.querySelectorAll('.gallery-viewport .image-card')).slice(0, 24).filter(card => card.querySelector('img')?.naturalWidth > 0).length`;
  await waitUntil(`(${readyCount}) === 24`, 'ready thumbnails waited for later reads');
  await evaluate(`window.__taggerHarness.pending.filter(r => r.method === 'thumbnails.fetch').forEach(r => window.__taggerHarness.release(r.id))`);
  await waitUntil(`(${readyCount}) === 24 && document.querySelectorAll('.gallery-viewport .image-card')[24]?.querySelector('img')?.naturalWidth > 0`, 'second batch did not finish');

  // Hover and click the actual grid control, not an invisible checkbox via JS.
  const gridSelector = '.gallery-shell.grid .image-card:first-child .image-selector input';
  const gridPoint = await evaluate(`(() => {
    const box = document.querySelector('${gridSelector}').getBoundingClientRect();
    return {x: box.left + box.width / 2, y: box.top + box.height / 2};
  })()`);
  await cdp.call('Input.dispatchMouseEvent', { type: 'mouseMoved', ...gridPoint });
  await waitUntil(`getComputedStyle(document.querySelector('${gridSelector}').parentElement).opacity === '1'`, 'grid checkbox not visible on hover');
  assert(await evaluate(`getComputedStyle(document.querySelector('${gridSelector}')).backdropFilter === 'none'`), 'grid checkbox adds a per-card backdrop filter');
  await pointerClick(gridSelector, true);
  await waitUntil(`document.querySelector('${gridSelector}').matches('.has-selection .image-card.selected input:checked')`, 'grid checkbox did not select card');

  const result = {
    schemaVersion: 1,
    firstGalleryBatchReadyBeforeSecond: true,
    gridSelectorClickableWithoutBackdropFilter: true,
    floatingTagResultsPreservedFilterHeight: true,
    coldSemanticThumbnailRecovered: true,
    progressTrayCollapseAndEta: true,
    collectionCoverAndDirectoryLayout: true,
    dismissedTagCandidatesStayClosed: true,
    missingSemanticIndexGuidance: true,
    settingsHelpPreservedLayout: true,
    settingsScrollbarClearedTray: true,
    viewMenuImmediateControlsAndKeyboard: true,
    viewMenuShowsAppliedSort: true,
    compactDominantColorLayout: true,
    dominantColorsAllIncludedAndWeightSortSubmitted: true,
    sidebarBottomCardsCollapseIndependently: true,
    sidebarWheelAndTextClipboard: true,
    browser: `${basename(browser)}-headless-cdp`,
    marqueeConfinedToViewport: true,
    marqueeTrackedContentScroll: true,
    marqueePreservedScrollWidth: true,
    scrollbarDidNotStartMarquee: true,
    focusRingStayedSingleLayer: true,
    locateRequestConsumedOnce: true,
    queryConsoleReplacedFab: true,
    appliedConditionsCancellable: true,
    focusedImageInspectorPrecedence: true,
    focusedImageFileCommandsPresent: true,
    sixThemeSemanticRolesSynced: true,
    incompleteQuerySessionReloaded: true,
    asyncMembershipScopeStayedIsolated: true,
    nativeViewerPaginationStayedIsolated: true,
    sortingPreservedUnappliedDraft: true,
    discardedDraftRestoredAppliedValues: true,
    attributeSavesPreservedFocusSelectionAndScroll: true,
    navigationPreservedScrollAfterFloatingActions: true,
    pendingNoteInputPreserved: true,
    nestedDatePortalStayedOpen: true,
    longChoiceKeyboardAndScrollWorked: true,
    virtualizedMenuWheelPreservedFocusAndGalleryScroll: true,
    modalFocusAndEscapeStayedContained: true,
    changedTagQueryDidNotShowStaleResults: true,
    copyAllEffectiveTagsWorked: true,
    tagTranslationsAndChineseAliasSearchWorked: true,
    round5ListViewMarqueeCountsAndMissingFileUxWorked: true,
    slice42ShareExportAndCatalogBackupWorked: true,
    slice43BrowserInAppFullscreenWorked: true,
    slice55FingerprintSearchWithoutEmbeddingsWorked: true,
    slice53SemanticSearchAndClustersWorked: true,
    slice54NaturalLanguageSearchAndIndexTriggerWorked: true,
    frontendPolishAllSevenItemsVerified: true,
    catalogImportTargetFrozenAcrossPickerAndBackend: true,
    catalogExchangeIndeterminateProgressVisible: true,
    catalogImportMixedFailuresLocalized: true,
    catalogImportFailureDetailsBoundedWithTotal: true,
    catalogFailureDetailsReceivedPointerClicks: true,
    catalogTruncatedFailuresDisclosedPartialWrites: true,
    catalogImportPreservedDraftAndLayout: true,
    catalogExchangeDisabledInferenceWhileBusy: true,
    catalogExportSourceFrozenAcrossPicker: true,
    cancelledExchangePickersRestoredControls: true,
    ...(screenshotDirectory ? { screenshotDirectory } : {}),
  };
  if (screenshotDirectory) {
    rmSync(join(screenshotDirectory, "failure.png"), { force: true });
    writeFileSync(join(screenshotDirectory, "interaction-results.json"), `${JSON.stringify(result, null, 2)}\n`);
  }
  process.stdout.write(`${JSON.stringify(result)}\n`);
} catch (error) {
  await captureScreenshot("failure").catch(() => undefined);
  process.stderr.write(`${error instanceof Error ? error.stack : String(error)}\n`);
  if (childLogs.length) process.stderr.write(childLogs.join("").slice(-8000));
  process.exitCode = 1;
} finally {
  if (cdp) {
    await Promise.race([
      cdp.call("Browser.close").catch(() => undefined),
      delay(1500),
    ]);
    cdp.close();
  }
  if (chrome) await stop(chrome);
  if (vite) await stop(vite);
  await removeTemporaryProfile(temporaryProfile);
}
