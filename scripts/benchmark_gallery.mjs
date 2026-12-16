// Build the synthetic harness separately. Never ship it in the desktop bundle.
import { chromium } from '@playwright/test';
import { existsSync } from 'node:fs';
import { mkdtemp, rm } from 'node:fs/promises';
import { createRequire } from 'node:module';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import { fileURLToPath, pathToFileURL } from 'node:url';

const root = fileURLToPath(new URL('../apps/desktop/', import.meta.url));
const desktop = createRequire(join(root, 'package.json'));
const { build, preview } = await import(pathToFileURL(desktop.resolve('vite')).href);
const outDir = await mkdtemp(join(tmpdir(), 'alice-gallery-'));
const config = {
  root,
  configLoader: 'runner',
  logLevel: 'error',
  build: { outDir, rollupOptions: { input: join(root, 'app-harness.html') } },
};

// Run inside the page so CDP polling latency is not part of the timings.
async function measure(multiSelect) {
  const frame = () => new Promise(resolve => requestAnimationFrame(resolve));
  const until = async (predicate, name) => {
    const start = performance.now();
    while (!predicate()) {
      if (performance.now() - start > 10000) throw new Error(`Timeout: ${name}`);
      await frame();
    }
  };
  const viewport = () => document.querySelector('.gallery-viewport');
  const visible = () => {
    const box = viewport().getBoundingClientRect();
    return [...viewport().querySelectorAll('.image-card')].filter(card => {
      const rect = card.getBoundingClientRect();
      return rect.bottom > box.top && rect.top < box.bottom && rect.right > box.left && rect.left < box.right;
    });
  };
  const ready = () => {
    const cards = visible();
    return cards.length > 0 && cards.every(card => card.querySelector('img')?.naturalWidth > 0);
  };
  const title = () => document.querySelector('.browser-title h1')?.textContent;
  const sidebar = name => [...document.querySelectorAll('.sidebar button')].find(b => b.textContent.trim() === name);
  const reads = () => window.__taggerHarness.requests
    .filter(r => r.method === 'thumbnails.fetch')
    .flatMap(r => r.params.imageIds);
  await until(() => viewport() && ready(), 'overview thumbnails');
  const firstScreenMs = performance.now();
  if (multiSelect) {
    for (const card of visible().slice(0, 8)) card.querySelector('input').click();
    await until(() => document.querySelectorAll('.image-card.selected').length === 8, 'multi-selection');
  }
  // Let startup/route animations settle outside the measured scrolling window.
  await new Promise(resolve => setTimeout(resolve, 500));
  // Count DOM work without forcing layout for every card on each frame.
  const canvas = viewport().querySelector('.gallery-canvas');
  let newCards = 0, placeholders = 0, lateImages = 0, peakCards = 0;
  const observer = new MutationObserver(records => {
    for (const record of records) {
      for (const node of record.addedNodes) {
        if (node.nodeName === 'IMG') lateImages++;
        if (node.classList?.contains('image-card')) {
          newCards++;
          if (!node.querySelector('img')) placeholders++;
        }
      }
    }
  });
  let uncoveredFrames = 0;
  observer.observe(canvas, { childList: true, subtree: true });
  const deltas = [];
  let last = await frame();
  let jumps = 0;
  for (let i = 0; i < 120; i++) {
    const target = (i + 1) * 120;
    viewport().scrollTop = target;
    const now = await frame();
    const view = viewport();
    if (view.scrollTop < target - 2) jumps++;
    const first = canvas.firstElementChild?.getBoundingClientRect();
    const end = canvas.lastElementChild?.getBoundingClientRect();
    const bounds = view.getBoundingClientRect();
    // A single grid gap is expected at either edge.
    if (!first || !end || first.top > bounds.top + 6 || end.bottom < bounds.bottom - 6) uncoveredFrames++;
    peakCards = Math.max(peakCards, newCards);
    newCards = 0;
    deltas.push(now - last);
    last = now;
  }
  await until(() => ready() && !viewport().classList.contains('is-scrolling'), 'scroll settling');
  observer.disconnect();
  const top = viewport().scrollTop;
  const card = visible()[0];
  const id = card.dataset.imageId;
  card.querySelector('input').click();
  await until(() => card.classList.contains('selected'), 'selection');
  const scrollReads = reads();
  sidebar('图库').click();
  await until(() => document.querySelectorAll('.collection-card-open').length === 2, 'collection list');
  const open = [...document.querySelectorAll('.collection-card-open')]
    .find(b => b.querySelector('strong').textContent === '图库 B');
  const start = performance.now();
  open.click();
  await until(() => title() === '图库 B' && viewport() && ready(), 'collection thumbnails');
  const switchMs = performance.now() - start;
  await new Promise(resolve => setTimeout(resolve, 500));
  const priorReads = reads().length;
  const back = performance.now();
  sidebar('总览').click();
  await until(() => title() === '全部图片' && viewport() && ready(), 'overview restoration');
  const overviewReadyMs = performance.now() - back;
  await new Promise(resolve => setTimeout(resolve, 500));
  const restored = Math.abs(viewport().scrollTop - top) <= 2 &&
    document.querySelector('.image-card.selected')?.dataset.imageId === id;
  deltas.sort((a, b) => a - b);
  return {
    firstScreenMs, switchMs, overviewReadyMs, scrollPx: top, jumps, restored,
    peakCards, placeholders, lateImages, uncoveredFrames,
    scrollMs: deltas.reduce((sum, delta) => sum + delta, 0),
    framesOver25Ms: deltas.filter(n => n > 25).length,
    frameP95Ms: deltas[Math.ceil(deltas.length * 0.95) - 1],
    framesOver50Ms: deltas.filter(n => n > 50).length,
    scrollReads: scrollReads.length,
    duplicateReads: scrollReads.length - new Set(scrollReads).size,
    restoreReads: reads().length - priorReads,
  };
}

let server, browser;
try {
  await build(config);
  server = await preview({ ...config, preview: { host: '127.0.0.1', port: 0 } });
  const executablePath = process.env.CHROME_BIN ?? ['/usr/bin/google-chrome', '/usr/bin/chromium'].find(existsSync);
  browser = await chromium.launch({ executablePath });
  const runs = [];
  for (let i = 0; i < 5; i++) {
    const page = await browser.newPage({ viewport: { width: 1800, height: 960 } });
    await page.addInitScript(() => {
      localStorage.setItem('tagger-desktop-preferences-v1', JSON.stringify({ defaultGalleryMode: 'grid' }));
    });
    await page.goto(`${server.resolvedUrls.local[0]}app-harness.html?case=gallery-benchmark`, { waitUntil: 'domcontentloaded' });
    const result = await page.evaluate(measure, process.argv.includes('--selection'));
    if (!result.restored || result.jumps || result.uncoveredFrames || result.scrollPx !== 14400) process.exitCode = 1;
    runs.push(result);
    console.log(JSON.stringify(result));
    await page.context().close();
  }
  const median = Object.fromEntries(Object.keys(runs[0])
    .filter(key => typeof runs[0][key] === 'number')
    .map(key => [key, runs.map(run => run[key]).sort((a, b) => a - b)[Math.floor(runs.length / 2)]]));
  console.log(JSON.stringify({ chromium: browser.version(), restoredRuns: runs.filter(run => run.restored).length, median }));
} finally {
  await browser?.close();
  await server?.close();
  await rm(outDir, { recursive: true, force: true });
}
