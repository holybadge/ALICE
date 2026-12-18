import assert from "node:assert/strict";
import { existsSync } from "node:fs";
import { fileURLToPath } from "node:url";
import { chromium, expect } from "@playwright/test";
import { createServer } from "vite";

const server = await createServer({
  root: fileURLToPath(new URL(".", import.meta.url)),
  plugins: [{
    name: "language-test-react",
    resolveId: id => id === "/test-react.js" ? id : null,
    load: id => id === "/test-react.js" ? `
      import { createElement } from "react";
      import { createRoot } from "react-dom/client";
      export { createElement, createRoot };
    ` : null,
  }],
  configLoader: "runner",
  server: { host: "127.0.0.1", port: 1422, strictPort: false },
});
let browser;
try {
  await server.listen();
  browser = await chromium.launch({
    executablePath: process.env.CHROME_BIN,
    channel: !process.env.CHROME_BIN && !existsSync(chromium.executablePath()) ? "chrome" : undefined,
  });
  const page = await browser.newPage();
  page.setDefaultTimeout(8000);
  const errors = [];
  page.on("pageerror", error => errors.push(error.message));
  await page.goto(new URL("app-harness.html", server.resolvedUrls.local[0]).href);
  const sidebar = page.locator(".sidebar");
  await sidebar.getByText("设置", { exact: true }).click();
  await page.getByRole("button", { name: /English/ }).click();
  await expect(page.locator("html")).toHaveAttribute("lang", "en");
  for (const tabId of ["appearance", "browsing", "directories", "ai", "data", "system"]) {
    await page.locator(`.settings-nav-item[data-settings-tab="${tabId}"]`).click();
    const text = (await page.locator(".settings-page").innerText())
      .replace(/简体中文/g, "")
      .replace(/图库 [A-Z]/g, "");
    assert(!/\p{Script=Han}/u.test(text), `English settings tab ${tabId} leaked Chinese text: ${text}`);
    if (tabId === "ai") {
      await expect(page.getByText("Local models", { exact: true }).first()).toBeVisible();
    }
    if (tabId === "data") {
      await expect(page.getByText("Catalog backup and restore", { exact: true })).toBeVisible();
    }
  }
  await expect(page.locator(".settings-group")).not.toHaveCount(0);
  await sidebar.getByText("Overview", { exact: true }).click();
  await page.getByRole("button", { name: "View", exact: true }).click();
  await expect(page.locator(".view-menu-popover")).not.toContainText(/\p{Script=Han}/u);
  await page.keyboard.press("Escape");
  await sidebar.getByText("Collections", { exact: true }).click();
  await page.getByText("New collection", { exact: true }).click();
  await expect(page.locator(".collection-dialog")).toBeVisible();
  await expect(page.locator(".collection-dialog")).not.toContainText(/\p{Script=Han}/u);
  await page.reload();
  await expect(sidebar.getByText("Settings", { exact: true })).toBeVisible();

  // Mount a durable notification alongside the harness so we can switch language mid-task.
  await page.evaluate(async () => {
    const { createElement, createRoot } = await import("/test-react.js");
    const { default: NotificationStack } = await import("/src/notification-stack.tsx");
    const host = document.body.appendChild(document.createElement("div"));
    host.id = "test-notifications";
    createRoot(host).render(createElement(NotificationStack, {
      messages: [{ id: 1, kind: "notice", text: "已创建图库“{0}”。", values: ["设置 {0} $&"] }],
      importFailures: [], exchangeFailureCount: null,
      localImport: { imported: 3, reused: 2, completed: 5, total: 8 },
    }));
  });
  const stack = page.locator("#test-notifications");
  await expect(stack).toContainText("Created collection “设置 {0} $&”.");
  await expect(stack).toContainText("Added 3");
  await expect(stack.getByRole("button", { name: "Dismiss notification" })).toBeVisible();
  await sidebar.getByText("Settings", { exact: true }).click();
  await page.locator('.settings-nav-item[data-settings-tab="appearance"]').click();
  await page.getByText("简体中文", { exact: true }).click();
  await expect(stack).toContainText("已创建图库“设置 {0} $&”。");
  await expect(stack).toContainText("新增 3");
  assert.deepEqual(errors, []);
  console.log("Desktop UI language checks passed.");
} finally {
  await browser?.close();
  await server.close();
}
