import { spawnSync } from "node:child_process";
import { copyFileSync, mkdirSync, mkdtempSync, rmSync } from "node:fs";
import { tmpdir } from "node:os";
import { dirname, join, resolve } from "node:path";
import { fileURLToPath } from "node:url";

const root = resolve(dirname(fileURLToPath(import.meta.url)), "..");
const desktop = join(root, "apps/desktop");
const source = join(root, "assets/branding/alice-logo.svg");
const staging = mkdtempSync(join(tmpdir(), "alice-brand-icons-"));

try {
  const result = spawnSync(process.execPath, [
    join(desktop, "node_modules/@tauri-apps/cli/tauri.js"),
    "icon", source, "--output", staging,
  ], { cwd: desktop, stdio: "inherit", windowsHide: true });
  if (result.error) throw result.error;
  if (result.status !== 0) throw new Error(`Icon generation failed (${result.status}).`);
  const icons = join(desktop, "src-tauri/icons");
  const publicDir = join(desktop, "public");
  mkdirSync(icons, { recursive: true });
  mkdirSync(publicDir, { recursive: true });
  for (const name of ["32x32.png", "128x128.png", "128x128@2x.png", "icon.png", "icon.ico"]) {
    copyFileSync(join(staging, name), join(icons, name));
  }
  copyFileSync(source, join(publicDir, "alice-logo.svg"));
  console.log("Updated ALICE desktop and web icons from the approved SVG.");
} finally {
  rmSync(staging, { recursive: true, force: true });
}
