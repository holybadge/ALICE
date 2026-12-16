#!/usr/bin/env node
import { readFileSync } from "node:fs";
import { resolve, dirname } from "node:path";
import { fileURLToPath } from "node:url";

const repoRoot = resolve(dirname(fileURLToPath(import.meta.url)), "..");

function readJsonVersion(relPath) {
  const data = JSON.parse(readFileSync(resolve(repoRoot, relPath), "utf8"));
  if (typeof data.version !== "string" || !data.version.trim()) {
    throw new Error(`${relPath}: missing version field`);
  }
  return data.version.trim();
}

function readRegexVersion(relPath, pattern) {
  const text = readFileSync(resolve(repoRoot, relPath), "utf8");
  const match = text.match(pattern);
  if (!match?.[1]) {
    throw new Error(`${relPath}: could not extract version`);
  }
  return match[1].trim();
}

function lockVersions(file) {
  const { version, packages } = JSON.parse(readFileSync(resolve(repoRoot, file), "utf8"));
  return [{ file, version }, { file: `${file} (root package)`, version: packages[""].version }];
}

const sources = [
  ...lockVersions("package-lock.json"),
  ...lockVersions("apps/desktop/package-lock.json"),
  {
    file: "pyproject.toml",
    version: readRegexVersion("pyproject.toml", /^version\s*=\s*"([^"]+)"/m),
  },
  {
    file: "uv.lock",
    version: readRegexVersion("uv.lock", /^name = "alice"\s+version = "([^"]+)"/m),
  },
  {
    file: "apps/desktop/src-tauri/Cargo.lock",
    version: readRegexVersion("apps/desktop/src-tauri/Cargo.lock", /^name = "alice-desktop"\s+version = "([^"]+)"/m),
  },
  { file: "package.json", version: readJsonVersion("package.json") },
  {
    file: "apps/desktop/package.json",
    version: readJsonVersion("apps/desktop/package.json"),
  },
  {
    file: "apps/desktop/src-tauri/tauri.conf.json",
    version: readJsonVersion("apps/desktop/src-tauri/tauri.conf.json"),
  },
  {
    file: "apps/desktop/src-tauri/Cargo.toml",
    version: readRegexVersion(
      "apps/desktop/src-tauri/Cargo.toml",
      /^version\s*=\s*"([^"]+)"/m
    ),
  },
  {
    file: "CMakeLists.txt",
    version: readRegexVersion(
      "CMakeLists.txt",
      /project\s*\(\s*ALICE[\s\S]*?VERSION\s+([0-9]+\.[0-9]+\.[0-9]+)/m
    ),
  },
];

const unique = new Set(sources.map((s) => s.version));
if (unique.size !== 1) {
  console.error("Version mismatch across repository manifests:");
  for (const s of sources) {
    console.error(`  ${s.file}: ${s.version}`);
  }
  process.exit(1);
}

const [version] = unique;
console.log(`Version sync OK: ${version} (${sources.length} version fields)`);
