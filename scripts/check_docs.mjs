#!/usr/bin/env node
import { existsSync, readdirSync, readFileSync } from "node:fs";
import { dirname, posix, relative, resolve, sep } from "node:path";
import { fileURLToPath } from "node:url";

const repoRoot = resolve(dirname(fileURLToPath(import.meta.url)), "..");
const docsRoot = resolve(repoRoot, "docs");

const errors = [];

function toPosix(relPath) {
  return relPath.split(sep).join(posix.sep);
}

function walkMarkdown(dirPath) {
  const results = [];
  for (const entry of readdirSync(dirPath, { withFileTypes: true })) {
    const fullPath = resolve(dirPath, entry.name);
    if (entry.isDirectory()) {
      results.push(...walkMarkdown(fullPath));
    } else if (entry.isFile() && entry.name.endsWith(".md")) {
      results.push(fullPath);
    }
  }
  return results.sort();
}

function stripCodeBlocksAndInlineCode(markdown) {
  const lines = markdown.split(/\r?\n/);
  const kept = [];
  let inFence = false;
  let fenceChar = "";
  let fenceLen = 0;

  for (const line of lines) {
    const trimmed = line.trimStart();
    if (!inFence) {
      const open = trimmed.match(/^(`{3,}|~{3,})/);
      if (open) {
        inFence = true;
        fenceChar = open[1][0];
        fenceLen = open[1].length;
        kept.push("");
        continue;
      }
      // Replace inline code spans so example links inside backticks are ignored.
      kept.push(line.replace(/`[^`]*`/g, ""));
    } else {
      const close = trimmed.match(/^(`{3,}|~{3,})\s*$/);
      if (close && close[1][0] === fenceChar && close[1].length >= fenceLen) {
        inFence = false;
        fenceChar = "";
        fenceLen = 0;
      }
      kept.push("");
    }
  }
  return kept.join("\n");
}

function extractRelativeLinks(markdown) {
  const cleaned = stripCodeBlocksAndInlineCode(markdown);
  const links = [];
  const regex = /!?\[[^\]]*\]\(([^)\r\n]+)\)/g;
  let match;
  while ((match = regex.exec(cleaned)) !== null) {
    let rawTarget = match[1].trim();
    if (rawTarget.startsWith("<") && rawTarget.endsWith(">")) {
      rawTarget = rawTarget.slice(1, -1).trim();
    } else {
      // Strip optional Markdown link title: path "title"
      const titleMatch = rawTarget.match(/^(\S+)\s+["'(]/);
      if (titleMatch) {
        rawTarget = titleMatch[1];
      }
    }
    if (
      !rawTarget ||
      rawTarget.startsWith("#") ||
      /^[a-zA-Z][a-zA-Z0-9+.-]*:/.test(rawTarget)
    ) {
      continue;
    }
    const cleanPath = rawTarget.split("#")[0].split("?")[0];
    if (!cleanPath) {
      continue;
    }
    let decoded = cleanPath;
    try {
      decoded = decodeURIComponent(cleanPath);
    } catch {
      // Leave undecoded if malformed percent-encoding; existence check will flag it.
    }
    links.push({ rawTarget, targetPath: decoded });
  }
  return links;
}

// 1. Validate relative Markdown links across top-level READMEs, component READMEs, and docs/**/*.md.
const markdownFiles = [
  resolve(repoRoot, "README.md"),
  resolve(repoRoot, "README.en.md"),
  resolve(repoRoot, "CONTRIBUTING.md"),
  resolve(repoRoot, "apps/desktop/README.md"),
  resolve(repoRoot, "assets/branding/README.md"),
  resolve(repoRoot, "scripts/README.md"),
  resolve(repoRoot, "skills/alice-cli/SKILL.md"),
  ...walkMarkdown(docsRoot),
].filter((p) => existsSync(p));

let checkedLinks = 0;
for (const filePath of markdownFiles) {
  const relFile = toPosix(relative(repoRoot, filePath));
  const content = readFileSync(filePath, "utf8");
  const links = extractRelativeLinks(content);
  for (const { rawTarget, targetPath } of links) {
    checkedLinks += 1;
    const resolvedTarget = resolve(dirname(filePath), targetPath);
    const relFromRoot = relative(repoRoot, resolvedTarget);
    if (relFromRoot.startsWith("..")) {
      errors.push(
        `[broken-link] ${relFile}: link "${rawTarget}" resolves outside repository`
      );
      continue;
    }
    if (!existsSync(resolvedTarget)) {
      errors.push(
        `[broken-link] ${relFile}: target "${rawTarget}" does not exist (${toPosix(relFromRoot)})`
      );
    }
  }
}

// 2. Validate docs/README.md index coverage for docs/*.md and the schema snapshot.
const docsIndexPath = resolve(docsRoot, "README.md");
const docsIndexContent = readFileSync(docsIndexPath, "utf8");
const docsIndexTargets = new Set(
  extractRelativeLinks(docsIndexContent).map(({ targetPath }) =>
    toPosix(relative(repoRoot, resolve(docsRoot, targetPath)))
  )
);

function requireIndexed(relPaths, category) {
  for (const relPath of relPaths) {
    if (!docsIndexTargets.has(relPath)) {
      errors.push(
        `[missing-index] docs/README.md does not link ${category}: ${relPath}`
      );
    }
  }
}

const topLevelDocs = readdirSync(docsRoot, { withFileTypes: true })
  .filter((entry) => entry.isFile() && entry.name.endsWith(".md") && entry.name !== "README.md")
  .map((entry) => entry.name)
  .sort()
  .map((name) => `docs/${name}`);

requireIndexed(topLevelDocs, "doc");
requireIndexed(["docs/schema.sql"], "schema snapshot");

// 3. Validate SQLite schema version parity across migrations, the snapshot, CMake, C++, and Rust backup.
const migrationsDir = "libs/catalog/migrations";
const schemaFiles = readdirSync(resolve(repoRoot, migrationsDir), { withFileTypes: true })
  .filter((entry) => entry.isFile() && /^schema-v\d+\.sql$/.test(entry.name))
  .map((entry) => entry.name)
  .sort((a, b) => {
    const na = Number(a.match(/\d+/)[0]);
    const nb = Number(b.match(/\d+/)[0]);
    return na - nb;
  });

const schemaNumbers = schemaFiles.map((name) => Number(name.match(/\d+/)[0]));
let maxSchemaVersion = 0;
if (schemaNumbers.length === 0) {
  errors.push(`[schema-sync] No ${migrationsDir}/schema-v*.sql files found`);
} else {
  for (let i = 0; i < schemaNumbers.length; i += 1) {
    if (schemaNumbers[i] !== i + 1) {
      errors.push(
        `[schema-sync] ${migrationsDir}/schema-v*.sql is not contiguous 1..N (got ${schemaNumbers.join(", ")})`
      );
      break;
    }
  }
  maxSchemaVersion = schemaNumbers[schemaNumbers.length - 1];
}

function readSchemaUpperBound(relPath, regex, label) {
  const fullPath = resolve(repoRoot, relPath);
  if (!existsSync(fullPath)) {
    errors.push(`[schema-sync] Missing ${relPath}`);
    return null;
  }
  const text = readFileSync(fullPath, "utf8");
  const match = text.match(regex);
  if (!match?.[1]) {
    errors.push(`[schema-sync] Could not extract ${label} from ${relPath}`);
    return null;
  }
  return Number(match[1]);
}

const snapshotVersion = readSchemaUpperBound(
  "docs/schema.sql",
  /^-- ALICE catalog schema snapshot: v(\d+)\b/,
  "snapshot schema version"
);
const cmakeMax = readSchemaUpperBound(
  "libs/catalog/CMakeLists.txt",
  /foreach\s*\(\s*version\s+RANGE\s+1\s+(\d+)\s*\)/,
  "CMake schema RANGE upper bound"
);
const cppMax = readSchemaUpperBound(
  "libs/catalog/src/catalog_database.cpp",
  /if\s*\(\s*version\s*>\s*(\d+)\s*\)/,
  "C++ schema upper bound"
);
const rustMax = readSchemaUpperBound(
  "apps/desktop/src-tauri/src/catalog_backup.rs",
  /manifest\.schema_version\s*>\s*(\d+)/,
  "Rust backup schema upper bound"
);

for (const [label, value] of [
  ["docs/schema.sql", snapshotVersion],
  ["libs/catalog/CMakeLists.txt", cmakeMax],
  ["libs/catalog/src/catalog_database.cpp", cppMax],
  ["apps/desktop/src-tauri/src/catalog_backup.rs", rustMax],
]) {
  if (value !== null && maxSchemaVersion > 0 && value !== maxSchemaVersion) {
    errors.push(
      `[schema-sync] Schema version mismatch: latest migration is v${maxSchemaVersion}, but ${label} has v${value}`
    );
  }
}

if (errors.length > 0) {
  console.error(`Documentation check FAILED (${errors.length} issue(s)):`);
  for (const err of errors) {
    console.error(`  - ${err}`);
  }
  process.exit(1);
}

console.log(
  `Docs check OK: ${markdownFiles.length} markdown files, ${checkedLinks} relative links, ${topLevelDocs.length} indexed docs, schema v${maxSchemaVersion} synced across migrations/snapshot/CMake/C++/Rust.`
);
