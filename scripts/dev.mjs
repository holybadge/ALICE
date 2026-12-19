#!/usr/bin/env node
//
// Cross-platform development, build, test, and packaging entry point for ALICE.
// Invoked via root package.json scripts (e.g. `npm run doctor`, `npm run dev`, `npm run check`).

import { spawnSync } from "node:child_process";
import fs from "node:fs";
import os from "node:os";
import path from "node:path";
import { fileURLToPath } from "node:url";

const __dirname = path.dirname(fileURLToPath(import.meta.url));
const repoRoot = path.resolve(__dirname, "..");
const desktopDir = path.join(repoRoot, "apps", "desktop");
const tauriDir = path.join(desktopDir, "src-tauri");
const isWin = process.platform === "win32";

function run(cmd, args, options = {}) {
  const { cwd = repoRoot, env = process.env, capture = false, allowFail = false, shell = false } = options;
  const result = spawnSync(cmd, args, {
    cwd,
    env,
    stdio: capture ? ["ignore", "pipe", "pipe"] : "inherit",
    encoding: "utf8",
    shell,
  });
  if (result.error) {
    if (allowFail) return { status: 1, stdout: "", stderr: String(result.error) };
    throw result.error;
  }
  if (!allowFail && result.status !== 0) {
    process.exit(result.status ?? 1);
  }
  return result;
}

function runNpm(args, options = {}) {
  if (process.env.npm_execpath && fs.existsSync(process.env.npm_execpath)) {
    return run(process.execPath, [process.env.npm_execpath, ...args], options);
  }
  return run(isWin ? "npm.cmd" : "npm", args, { ...options, shell: isWin });
}

function runPwsh(scriptRelativePath, extraArgs = []) {
  const scriptPath = path.join(repoRoot, scriptRelativePath);
  const pwsh = commandExists("pwsh") ? "pwsh" : "powershell";
  run(pwsh, ["-NoProfile", "-File", scriptPath, ...extraArgs]);
}

function commandExists(name) {
  const probe = run(isWin ? "where" : "which", [name], { capture: true, allowFail: true });
  return probe.status === 0;
}

function firstLine(cmd, args) {
  const res = run(cmd, args, { capture: true, allowFail: true });
  if (res.status !== 0) return null;
  const line = (res.stdout || res.stderr || "").split(/\r?\n/).find((l) => l.trim().length > 0);
  return line ? line.trim() : "";
}

function getRustHostTriple() {
  const res = run("rustc", ["-vV"], { capture: true, allowFail: true });
  if (res.status !== 0) {
    throw new Error("rustc is unavailable; install stable Rust before building or running desktop.");
  }
  const match = (res.stdout || "").match(/^host:\s*(\S+)/m);
  if (!match) {
    throw new Error("Unable to determine Rust host triple from `rustc -vV`.");
  }
  return match[1];
}

function hasValidLinuxOrt(dir) {
  if (!dir || !fs.existsSync(dir)) return false;
  const hasHeader =
    fs.existsSync(path.join(dir, "include", "onnxruntime_cxx_api.h")) ||
    fs.existsSync(path.join(dir, "include", "onnxruntime", "onnxruntime_cxx_api.h"));
  const hasLib =
    fs.existsSync(path.join(dir, "lib", "libonnxruntime.so")) ||
    fs.existsSync(path.join(dir, "lib", "libonnxruntime.so.1")) ||
    fs.existsSync(path.join(dir, "lib64", "libonnxruntime.so")) ||
    fs.existsSync(path.join(dir, "lib64", "libonnxruntime.so.1"));
  return hasHeader && hasLib;
}

function hasValidWindowsOrt(dir) {
  if (!dir || !fs.existsSync(dir)) return false;
  const hasCore =
    fs.existsSync(path.join(dir, "include", "onnxruntime_cxx_api.h")) &&
    fs.existsSync(path.join(dir, "lib", "onnxruntime.lib")) &&
    fs.existsSync(path.join(dir, "lib", "onnxruntime.dll"));
  if (!hasCore) return false;
  const hasWinMl =
    fs.existsSync(path.join(dir, "include", "WinMLEpCatalog.h")) &&
    fs.existsSync(path.join(dir, "lib", "Microsoft.Windows.AI.MachineLearning.lib")) &&
    fs.existsSync(path.join(dir, "lib", "Microsoft.Windows.AI.MachineLearning.dll"));
  const hasLegacyShared = fs.existsSync(path.join(dir, "lib", "onnxruntime_providers_shared.dll"));
  return hasWinMl || hasLegacyShared;
}

function detectOrtRoot() {
  const candidates = [];
  for (const key of ["ONNXRUNTIME_ROOT_DIR", "ORT_ROOT", "TAGGER_LINUX_ORT_ROOT"]) {
    if (process.env[key]) candidates.push(process.env[key]);
  }
  if (isWin) {
    candidates.push(path.join(repoRoot, ".ci", "onnxruntime-windows"));
    if (process.env.LOCALAPPDATA) {
      const depsDir = path.join(process.env.LOCALAPPDATA, "ALICE-deps");
      if (fs.existsSync(depsDir)) {
        for (const entry of fs.readdirSync(depsDir).sort().reverse()) {
          if (entry.toLowerCase().startsWith("onnxruntime")) {
            candidates.push(path.join(depsDir, entry));
          }
        }
      }
    }
    return candidates.find(hasValidWindowsOrt) ?? null;
  }

  const userDeps = path.join(os.homedir(), ".local", "share", "ALICE-deps");
  if (fs.existsSync(userDeps)) {
    for (const entry of fs.readdirSync(userDeps).sort().reverse()) {
      if (entry.startsWith("onnxruntime")) {
        candidates.push(path.join(userDeps, entry));
      }
    }
  }
  candidates.push("/opt/onnxruntime");
  const userRuntime = path.join(os.homedir(), ".local", "share", "tagger", "runtime");
  if (fs.existsSync(userRuntime)) {
    for (const entry of fs.readdirSync(userRuntime).sort().reverse()) {
      if (entry.startsWith("onnxruntime")) {
        candidates.push(path.join(userRuntime, entry));
      }
    }
  }
  candidates.push("/usr");
  return candidates.find(hasValidLinuxOrt) ?? null;
}

function ensureDesktopDeps() {
  const tauriCli = path.join(desktopDir, "node_modules", "@tauri-apps", "cli", "tauri.js");
  if (!fs.existsSync(tauriCli)) {
    console.log("[dev] Installing frontend dependencies (apps/desktop)...");
    runNpm(["ci", "--prefix", "apps/desktop"]);
  }
}

function linuxPreset(flags) {
  if (flags.has("--trt")) return "linux-release-trt";
  if (flags.has("--release")) return "linux-release";
  return "linux-debug";
}

function linuxBuildDir(preset) {
  return path.join(repoRoot, "build", preset);
}

function configureLinux(preset, { fresh = false, extra = [] } = {}) {
  const args = ["--preset", preset];
  if (fresh) args.push("--fresh");
  const hasExplicitOrt = extra.some((a) => a.startsWith("-DONNXRUNTIME_ROOT_DIR="));
  if (!hasExplicitOrt) {
    const ort = detectOrtRoot();
    if (ort) {
      args.push(`-DONNXRUNTIME_ROOT_DIR=${ort}`);
    }
  }
  args.push(...extra);
  console.log(`[dev] cmake ${args.join(" ")}`);
  run("cmake", args);
}

function cachedOrtMatchesDetected(cacheFile, detectedOrt) {
  if (!detectedOrt || !fs.existsSync(cacheFile)) return true;
  const content = fs.readFileSync(cacheFile, "utf8");
  const libMatch = content.match(/^ONNXRUNTIME_LIBRARY:FILEPATH=(.*)$/m);
  if (!libMatch) return false;
  const cachedLib = libMatch[1].trim();
  if (!cachedLib || !fs.existsSync(cachedLib)) return false;
  try {
    const resolvedLib = fs.realpathSync(cachedLib);
    const resolvedOrt = fs.realpathSync(detectedOrt);
    return resolvedLib === resolvedOrt || resolvedLib.startsWith(resolvedOrt + path.sep);
  } catch {
    return cachedLib.startsWith(detectedOrt);
  }
}

function ensureLinuxConfigured(preset, { fresh = false, extra = [] } = {}) {
  const cacheFile = path.join(linuxBuildDir(preset), "CMakeCache.txt");
  if (fresh || !fs.existsSync(cacheFile)) {
    configureLinux(preset, { fresh, extra });
    return;
  }
  const hasExplicitOrt = extra.some((a) => a.startsWith("-DONNXRUNTIME_ROOT_DIR="));
  if (!hasExplicitOrt) {
    const ort = detectOrtRoot();
    if (ort && !cachedOrtMatchesDetected(cacheFile, ort)) {
      console.log(
        `[dev] Existing CMake cache (${preset}) is linked against a different ONNX Runtime; reconfiguring with ${ort}...`,
      );
      configureLinux(preset, { fresh: true, extra });
    }
  }
}

function stageLinuxBinary(preset, binaryName, { required = true } = {}) {
  const src = path.join(linuxBuildDir(preset), binaryName);
  if (!fs.existsSync(src)) {
    if (required) {
      throw new Error(`Built binary not found: ${src}`);
    }
    return;
  }
  const triple = getRustHostTriple();
  const destDir = path.join(tauriDir, "binaries");
  const dest = path.join(destDir, `${binaryName}-${triple}`);
  fs.mkdirSync(destDir, { recursive: true });

  let needsCopy = true;
  if (fs.existsSync(dest)) {
    const srcStat = fs.statSync(src);
    const dstStat = fs.statSync(dest);
    if (srcStat.size === dstStat.size && srcStat.mtimeMs <= dstStat.mtimeMs) {
      needsCopy = false;
    }
  }
  if (needsCopy) {
    fs.copyFileSync(src, dest);
    fs.chmodSync(dest, 0o755);
    console.log(`[dev] Staged ${binaryName} -> ${path.relative(repoRoot, dest)}`);
  }
}

function stageLinuxSidecar(preset) {
  stageLinuxBinary(preset, "alice-gallery", { required: true });
  stageLinuxBinary(preset, "tagger_inference_worker", { required: false });
}

function buildLinuxBackend(preset, { fresh = false, target = null, targets = null, stage = true, extra = [] } = {}) {
  ensureLinuxConfigured(preset, { fresh });
  const buildArgs = ["--build", "--preset", preset];
  const requestedTargets = targets ?? (target ? [target] : null);
  if (requestedTargets && requestedTargets.length > 0) {
    buildArgs.push("--target", ...requestedTargets);
  }
  buildArgs.push(...extra);
  console.log(`[dev] cmake ${buildArgs.join(" ")}`);
  run("cmake", buildArgs);
  if (stage) {
    if (!requestedTargets || requestedTargets.includes("alice-gallery")) {
      stageLinuxBinary(preset, "alice-gallery", { required: true });
    }
    if (!requestedTargets || requestedTargets.includes("tagger_inference_worker")) {
      stageLinuxBinary(preset, "tagger_inference_worker", { required: false });
    }
  }
}

function parseFlags(argv, knownValueFlags = new Set()) {
  const flags = new Set();
  const values = new Map();
  const extra = [];
  let passthrough = false;
  for (let i = 0; i < argv.length; i += 1) {
    const arg = argv[i];
    if (passthrough) {
      extra.push(arg);
      continue;
    }
    if (arg === "--") {
      passthrough = true;
      continue;
    }
    if (knownValueFlags.has(arg) && i + 1 < argv.length) {
      values.set(arg, argv[++i]);
      continue;
    }
    if (arg.startsWith("--")) {
      flags.add(arg);
    } else {
      extra.push(arg);
    }
  }
  return { flags, values, extra };
}

function cmdDoctor() {
  let missingCount = 0;
  const report = (level, name, detail) => {
    const tag = level === "ok" ? "[ok]     " : level === "warn" ? "[warn]   " : "[missing]";
    if (level === "missing") missingCount += 1;
    console.log(`${tag} ${name.padEnd(26)} ${detail}`);
  };

  console.log(`ALICE Toolchain Check (${process.platform} / ${process.arch})`);
  console.log("-".repeat(72));

  report("ok", "node", process.version);
  const npmVer = firstLine(isWin ? "npm.cmd" : "npm", ["--version"]);
  report(npmVer ? "ok" : "missing", "npm", npmVer ?? "Install Node.js 22.12+ LTS");

  const rustcVer = firstLine("rustc", ["--version"]);
  report(rustcVer ? "ok" : "missing", "rustc", rustcVer ?? "Install stable Rust via rustup");
  const cargoVer = firstLine("cargo", ["--version"]);
  report(cargoVer ? "ok" : "missing", "cargo", cargoVer ?? "Install stable Rust via rustup");

  const cmakeVer = firstLine("cmake", ["--version"]);
  report(cmakeVer ? "ok" : isWin ? "warn" : "missing", "cmake", cmakeVer ?? (isWin ? "Not on PATH (build_windows_host.ps1 can use VS bundled CMake)" : "Install cmake >= 3.24"));
  const ninjaVer = firstLine("ninja", ["--version"]);
  report(ninjaVer ? "ok" : isWin ? "warn" : "missing", "ninja", ninjaVer ?? (isWin ? "Not on PATH (build_windows_host.ps1 can use VS bundled Ninja)" : "Install ninja-build"));

  const pyCmd = isWin ? "python" : "python3";
  const pyVer = firstLine(pyCmd, ["--version"]);
  report(pyVer ? "ok" : "warn", pyCmd, pyVer ?? "Optional for Python tests and bundle audits");

  if (isWin) {
    const pwshVer = firstLine("pwsh", ["--version"]);
    report(pwshVer ? "ok" : "missing", "pwsh (PowerShell 7)", pwshVer ?? "Install PowerShell 7+");

    const vswhere = path.join(
      process.env["ProgramFiles(x86)"] || "C:\\Program Files (x86)",
      "Microsoft Visual Studio",
      "Installer",
      "vswhere.exe",
    );
    if (fs.existsSync(vswhere)) {
      const vs = firstLine(vswhere, [
        "-latest",
        "-products",
        "*",
        "-requires",
        "Microsoft.VisualStudio.Component.VC.Tools.x86.x64",
        "-property",
        "installationPath",
      ]);
      report(vs ? "ok" : "missing", "Visual Studio C++", vs ?? "Install Desktop development with C++ workload");
    } else {
      report("missing", "Visual Studio C++", "vswhere.exe not found");
    }

    const vcpkgRoot = process.env.VCPKG_ROOT || (commandExists("vcpkg") ? path.dirname(firstLine("where", ["vcpkg"]) || "") : "");
    report(vcpkgRoot ? "ok" : "warn", "vcpkg", vcpkgRoot || "Set VCPKG_ROOT or pass -VcpkgRoot to build_windows_host.ps1");
  } else {
    const cxxVer = firstLine("c++", ["--version"]);
    report(cxxVer ? "ok" : "missing", "C++ compiler", cxxVer ?? "Run: sudo bash scripts/install_linux_build_dependencies.sh");
    for (const pkg of ["openssl", "sqlite3", "jsoncpp", "webkit2gtk-4.1"]) {
      const ver = firstLine("pkg-config", ["--modversion", pkg]);
      report(ver ? "ok" : "missing", `pkg-config:${pkg}`, ver ?? "Run: sudo bash scripts/install_linux_build_dependencies.sh");
    }
    const opencvVer =
      firstLine("pkg-config", ["--modversion", "opencv4"]) ??
      firstLine("pkg-config", ["--modversion", "opencv5"]) ??
      (fs.existsSync("/usr/lib/cmake/opencv4/OpenCVConfig.cmake")
        ? "CMake OpenCV4"
        : fs.existsSync("/usr/lib/cmake/opencv5/OpenCVConfig.cmake")
          ? "CMake OpenCV5"
          : fs.existsSync("/usr/lib64/cmake/opencv4/OpenCVConfig.cmake")
            ? "CMake OpenCV4"
            : null);
    report(opencvVer ? "ok" : "missing", "OpenCV", opencvVer ?? "Run: sudo bash scripts/install_linux_build_dependencies.sh");
  }

  const ortRoot = detectOrtRoot();
  report(
    ortRoot ? "ok" : "missing",
    "ONNX Runtime SDK",
    ortRoot ?? (isWin
      ? "Run: pwsh scripts/prepare_windows_onnxruntime.ps1 (or set ONNXRUNTIME_ROOT_DIR)"
      : "Set ONNXRUNTIME_ROOT_DIR or install SDK under /opt/onnxruntime"),
  );

  const hasDesktopDeps = fs.existsSync(path.join(desktopDir, "node_modules", "@tauri-apps", "cli", "tauri.js"));
  report(hasDesktopDeps ? "ok" : "warn", "apps/desktop deps", hasDesktopDeps ? "installed" : "Run: npm ci --prefix apps/desktop (auto-installed by `npm run dev`)");

  if (rustcVer) {
    const triple = getRustHostTriple();
    const sidecarName = `alice-gallery-${triple}${isWin ? ".exe" : ""}`;
    const sidecarPath = path.join(tauriDir, "binaries", sidecarName);
    report(fs.existsSync(sidecarPath) ? "ok" : "warn", "staged sidecar", fs.existsSync(sidecarPath) ? path.relative(repoRoot, sidecarPath) : "Not staged yet (run `npm run build:backend` or `npm run dev`)");
  }

  console.log("-".repeat(72));
  if (missingCount > 0) {
    console.log(`Found ${missingCount} missing prerequisite(s). See docs/${isWin ? "build-windows.md" : "build-linux.md"}.`);
    process.exit(1);
  }
  console.log("Environment ready. Run `npm run dev` to start desktop or `npm run check` to verify everything.");
}

function cmdConfigure(argv) {
  const { flags, extra } = parseFlags(argv);
  if (isWin) {
    const psArgs = ["-ConfigureOnly"];
    if (flags.has("--fresh")) psArgs.push("-Fresh");
    psArgs.push(...extra);
    runPwsh("scripts/build_windows_host.ps1", psArgs);
    return;
  }
  configureLinux(linuxPreset(flags), { fresh: flags.has("--fresh"), extra });
}

function cmdBackend(argv) {
  const { flags, values, extra } = parseFlags(argv, new Set(["--target"]));
  if (isWin) {
    const psArgs = [];
    if (flags.has("--fresh")) psArgs.push("-Fresh");
    psArgs.push(...extra);
    runPwsh("scripts/build_windows_host.ps1", psArgs);
    return;
  }
  buildLinuxBackend(linuxPreset(flags), {
    fresh: flags.has("--fresh"),
    target: values.get("--target") ?? null,
    stage: !flags.has("--no-stage"),
    extra,
  });
}

function syncWindowsDevRuntime() {
  const debugDir = path.join(tauriDir, "target", "debug");
  if (!fs.existsSync(debugDir)) return;
  const stagedRuntime = path.join(tauriDir, "resources", "windows", "runtime", "lib");
  if (!fs.existsSync(stagedRuntime)) return;
  const stagedDlls = new Set(
    fs.readdirSync(stagedRuntime).filter((name) => name.toLowerCase().endsWith(".dll")),
  );
  // Remove stale ORT/CUDA DLLs from previous dev runs so Windows DLL loader
  // does not pick up mismatched provider libraries beside alice-gallery.exe.
  const stalePrefixes = [
    "onnxruntime",
    "cublas",
    "cudart",
    "cudnn",
    "cufft",
    "nvblas",
    "nvjitlink",
    "nvrtc",
    "directml",
    "microsoft.windows.ai.machinelearning",
  ];
  for (const entry of fs.readdirSync(debugDir)) {
    const lower = entry.toLowerCase();
    if (!lower.endsWith(".dll")) continue;
    if (stalePrefixes.some((prefix) => lower.startsWith(prefix)) && !stagedDlls.has(entry)) {
      try {
        fs.unlinkSync(path.join(debugDir, entry));
      } catch {
        /* ignore if locked */
      }
    }
  }
  for (const dll of stagedDlls) {
    const src = path.join(stagedRuntime, dll);
    const dst = path.join(debugDir, dll);
    let needsCopy = true;
    if (fs.existsSync(dst)) {
      const s = fs.statSync(src);
      const d = fs.statSync(dst);
      if (s.size === d.size && s.mtimeMs <= d.mtimeMs) needsCopy = false;
    }
    if (needsCopy) {
      fs.copyFileSync(src, dst);
    }
  }
  const stagedWorker = path.join(tauriDir, "binaries", "tagger_inference_worker-x86_64-pc-windows-msvc.exe");
  if (fs.existsSync(stagedWorker)) {
    const dstWorker = path.join(debugDir, "tagger_inference_worker.exe");
    let needsCopy = true;
    if (fs.existsSync(dstWorker)) {
      const s = fs.statSync(stagedWorker);
      const d = fs.statSync(dstWorker);
      if (s.size === d.size && s.mtimeMs <= d.mtimeMs) needsCopy = false;
    }
    if (needsCopy) {
      fs.copyFileSync(stagedWorker, dstWorker);
    }
  }
}

function cmdDev(argv) {
  const { flags, extra } = parseFlags(argv);
  ensureDesktopDeps();
  if (!flags.has("--no-backend")) {
    if (isWin) {
      const stagedSidecar = path.join(tauriDir, "binaries", "alice-gallery-x86_64-pc-windows-msvc.exe");
      if (flags.has("--rebuild-backend") || !fs.existsSync(stagedSidecar)) {
        runPwsh("scripts/build_windows_host.ps1");
      }
      syncWindowsDevRuntime();
    } else {
      buildLinuxBackend(linuxPreset(flags), {
        targets: ["alice-gallery", "tagger_inference_worker"],
        stage: true,
      });
    }
  }
  runNpm(["--prefix", "apps/desktop", "run", "tauri", "--", "dev", ...extra]);
}

function cmdTestCpp(argv) {
  const { flags, extra } = parseFlags(argv);
  if (isWin) {
    const psArgs = [];
    if (flags.has("--fresh")) psArgs.push("-Fresh");
    psArgs.push(...extra);
    runPwsh("scripts/build_windows_host.ps1", psArgs);
    return;
  }
  const preset = linuxPreset(flags);
  buildLinuxBackend(preset, { fresh: flags.has("--fresh"), stage: true });
  console.log(`[dev] ctest --preset ${preset}`);
  run("ctest", ["--preset", preset, ...extra]);
}

function cmdTestPython() {
  const pyCmd = isWin ? "python" : "python3";
  run(pyCmd, ["-m", "unittest", "discover", "-s", "tests", "-p", "test_*.py"]);
}

function cmdTest(argv) {
  cmdTestCpp(argv);
  cmdTestPython();
  ensureDesktopDeps();
  runNpm(["run", "desktop:build"]);
  runNpm(["run", "desktop:test"]);
  runNpm(["run", "rust:fmt"]);
  runNpm(["run", "rust:check"]);
  runNpm(["run", "rust:test"]);
}

function cmdCheck(argv) {
  const { flags } = parseFlags(argv);
  const fast = flags.has("--fast");
  const skipCpp = flags.has("--skip-cpp");

  runNpm(["run", "version:check"]);
  runNpm(["run", "docs:check"]);
  if (!fast && !skipCpp) {
    cmdTestCpp([]);
  }
  ensureDesktopDeps();
  runNpm(["run", "desktop:build"]);
  if (!fast) {
    runNpm(["run", "desktop:test"]);
  }
  runNpm(["run", "rust:fmt"]);
  runNpm(["run", "rust:check"]);
  if (!fast) {
    runNpm(["run", "rust:test"]);
  }
}

function cmdPackage(argv) {
  const { flags, extra } = parseFlags(argv);
  if (flags.has("--flatpak")) {
    if (process.platform !== "linux") throw new Error("Flatpak packaging requires Linux");
    if (flags.has("--appimage") || flags.has("--stage-only")) {
      throw new Error("--flatpak cannot be combined with --appimage or --stage-only");
    }
    run("bash", [path.join(repoRoot, "scripts", "build_linux_desktop_flatpak.sh")]);
    return;
  }
  ensureDesktopDeps();
  if (isWin) {
    if (flags.has("--stage-only")) {
      runPwsh("scripts/stage_windows_desktop_bundle.ps1", extra);
      return;
    }
    runPwsh("scripts/build_windows_installer.ps1", extra);
    return;
  }
  const env = { ...process.env };
  if (!env.TAGGER_LINUX_ORT_ROOT) {
    const ort = detectOrtRoot();
    if (ort) env.TAGGER_LINUX_ORT_ROOT = ort;
  }
  if (flags.has("--stage-only")) {
    run("bash", [path.join(repoRoot, "scripts", "stage_linux_desktop_bundle.sh"), ...extra], { env });
    return;
  }
  if (flags.has("--appimage")) {
    run("bash", [path.join(repoRoot, "scripts", "stage_linux_desktop_bundle.sh")], { env });
    runNpm(["--prefix", "apps/desktop", "run", "tauri", "--", "build", "--bundles", "appimage", ...extra], { env });
    return;
  }
  run("bash", [path.join(repoRoot, "scripts", "build_linux_desktop_deb.sh"), ...extra], { env });
}

function printHelp() {
  console.log(`Usage: node scripts/dev.mjs <command> [options]

Commands:
  doctor       Check required toolchain, SDKs, and staged artifacts
  configure    Configure C++ build (Linux CMake preset / Windows host probe)
  backend      Build C++ backend and stage Tauri sidecar
  dev          Ensure sidecar + frontend deps, then launch Tauri desktop dev
  test-cpp     Build C++ and run unit tests (CTest / Windows host checks)
  test-python  Run repository Python unittest suite
  test         Run C++, Python, frontend, and Rust tests
  check        Full local gate (version sync + C++ + frontend + Rust; --fast for quick check)
  package      Build package (Linux defaults to .deb; --flatpak/--appimage/--stage-only; Windows installer args)
`);
}

const [command, ...rest] = process.argv.slice(2);
switch (command) {
  case "doctor":
    cmdDoctor();
    break;
  case "configure":
    cmdConfigure(rest);
    break;
  case "backend":
    cmdBackend(rest);
    break;
  case "dev":
    cmdDev(rest);
    break;
  case "test-cpp":
    cmdTestCpp(rest);
    break;
  case "test-python":
    cmdTestPython();
    break;
  case "test":
    cmdTest(rest);
    break;
  case "check":
    cmdCheck(rest);
    break;
  case "package":
    cmdPackage(rest);
    break;
  case "-h":
  case "--help":
  case undefined:
    printHelp();
    break;
  default:
    console.error(`Unknown command: ${command}`);
    printHelp();
    process.exit(1);
}
