import { StrictMode } from "react";
import { createRoot } from "react-dom/client";
import { mockIPC, mockWindows } from "@tauri-apps/api/mocks";
import { emit } from "@tauri-apps/api/event";
import type { GalleryImage } from "./virtual-gallery";
import "./style.css";

const scenarioCase = new URLSearchParams(location.search).get("case");
const sidebarInteractionCase = scenarioCase === "sidebar-interactions";
const collectionSize = scenarioCase === "gallery-10k" || scenarioCase === "gallery-benchmark"
  ? 5000 : scenarioCase === "semantic-show-more" ? 280 : 180;
let failFirstSemanticExpansion = scenarioCase === "semantic-show-more";
const collectionIds = [
  "01900000-0000-7000-8000-000000000001",
  "01900000-0000-7000-8000-000000000002",
];
const collections = collectionIds.map((id, index) => ({
  id,
  name: index === 0 ? "图库 A" : "图库 B",
  createdAt: 1000 + index,
  updatedAt: 1000 + index,
  imageCount: collectionSize,
  coverImageId: null as string | null,
}));
const makeImages = (collectionIndex: number): GalleryImage[] =>
  Array.from({ length: collectionSize }, (_, index) => ({
    imageId: `01910000-0000-7000-8${collectionIndex}00-${String(index).padStart(12, "0")}`,
    path: sidebarInteractionCase ? `C:\\pics\\reference-${index}.jpg` : `/fixture/${collectionIndex}/${index}.jpg`,
    displayName: sidebarInteractionCase ? `reference-${index}.jpg` : `${collectionIndex === 0 ? "alpha" : "beta"}-${String(index).padStart(3, "0")}.jpg`,
    width: index % 3 === 0 ? 1200 : 800,
    height: index % 4 === 0 ? 1400 : 600,
    fileSize: 2048 + index,
    createdAt: 1000 + index,
    mimeType: "image/jpeg",
    modifiedAt: 1000 + index,
    importedAt: 2000 + index,
    availability: "available",
    colorBucket: index % 12,
    hue: (index % 12) * 30,
    saturation: 0.62,
    lightness: 0.58,
    transparentRatio: 0,
    primaryRgb: 0x6f89b3,
    dominantColors: [
      { rank: 0, weight: 0.55, rgb: 0x6f89b3, oklabL: 0.58, oklabA: 0.01, oklabB: 0.04, colorBucket: index % 12 },
      { rank: 1, weight: 0.3, rgb: 0xd8c8a8, oklabL: 0.8, oklabA: 0.0, oklabB: 0.05, colorBucket: 12 },
      { rank: 2, weight: 0.15, rgb: 0x30343c, oklabL: 0.2, oklabA: 0.0, oklabB: 0.0, colorBucket: 12 },
    ],
    favorite: index % 9 === 0,
    rating: index % 6,
    note: sidebarInteractionCase ? Array.from({ length: 24 }, (_, line) => `备注参考 ${line + 1}`).join("\n") : index % 7 === 0 ? "构图参考" : "",
  }));
const imagesByCollection = [makeImages(0), makeImages(1)];
const allImages = [...imagesByCollection[0], ...imagesByCollection[1]];
if (scenarioCase === "round5-ux") {
  allImages[0].displayName = "very-long-illustrator-artwork-2026-12-07-commission-final-v3-highres-master-export-0001.png";
  allImages[0].path = `/fixture/0/${allImages[0].displayName}`;
  allImages[1].availability = "missing";
}
const memberships = imagesByCollection.map((images) => new Set(images.map((image) => image.imageId)));
// Synthetic local artwork keeps visual fixtures deterministic and entirely offline.
const fixtureThumbnail = (image: GalleryImage) => {
  const hue = image.hue ?? 210;
  const width = image.width ?? 800;
  const height = image.height ?? 600;
  return btoa(`<svg xmlns="http://www.w3.org/2000/svg" width="${width}" height="${height}" viewBox="0 0 800 600"><defs><linearGradient id="sky" x2="0" y2="1"><stop stop-color="hsl(${hue},42%,78%)"/><stop offset="1" stop-color="hsl(${hue + 35},30%,93%)"/></linearGradient></defs><rect width="800" height="600" fill="url(#sky)"/><circle cx="590" cy="140" r="70" fill="hsl(${hue + 55},65%,85%)"/><path d="M0 420L190 180L400 430L600 260L800 440V600H0Z" fill="hsl(${hue},28%,48%)"/><path d="M0 540L270 360L520 550L800 390V600H0Z" fill="hsl(${hue},30%,30%)"/><text x="35" y="565" fill="white" font-size="24" font-family="sans-serif">${image.displayName} / SYNTHETIC FIXTURE</text></svg>`);
};
interface HarnessRequest {
  id: number;
  method: string;
  params: Record<string, unknown>;
}
interface HarnessControl {
  requests: HarnessRequest[];
  pending: HarnessRequest[];
  holdNext: (method: string, collectionId?: string) => void;
  progress: (completed: number, type?: string) => Promise<void>;
  release: (id: number) => void;
  image: (imageId: string) => GalleryImage | undefined;
  openCollection: (collectionId: string) => Promise<void>;
  exchangeFailureCount: number;
  dialogResults: (string | string[] | null)[];
  cancelNextDialog: boolean;
  lastClipboardText?: string;
  failNextClipboardWrite?: boolean;
  disableSystemTrash?: boolean;
  lastOverwriteHashes?: string[];
}
const holds: Array<{ method: string; collectionId?: string }> = [];
const releaseRequests = new Map<number, () => void>();
let requestId = 0;
let uuidCounter = 0;
const savedQueries = [{
  id: "01920000-0000-7000-8000-000000000001",
  name: "横向参考",
  queryVersion: 1,
  query: { collectionId: collectionIds[0], draft: null },
  createdAt: 1000,
  updatedAt: 1000,
}];

declare global {
  interface Window {
    __taggerHarness: HarnessControl;
    __taggerAppHarnessThumbnailProfiles: string[];
    __taggerNativePreviewRequests: Array<{
      images: GalleryImage[];
      activeImageId: string;
      viewerId?: string | null;
      colorScheme?: "light" | "dark";
      accentPalette?: string;
    }>;
    __taggerNativeThemeRequests: Array<{ colorScheme?: "light" | "dark"; accentPalette?: string }>;
    __taggerNativePreviewAttempts: number;
    __taggerEmitNativeNavigate: (imageId: string, direction: -1 | 1, viewerId?: string) => Promise<void>;
  }
}
let progress = { completed: 12, type: "inference", updatedAt: Date.now() };
const watchedDirectories: Array<{
  path: string;
  collectionId: string | null;
  paused: boolean;
  exists: boolean;
  pendingSync: boolean;
  lastSyncedAt: number | null;
  lastError: string | null;
}> = [
  {
    path: "/fixture/watched-gallery",
    collectionId: collections[0]?.id ?? null,
    paused: false,
    exists: true,
    pendingSync: false,
    lastSyncedAt: 1733500000000,
    lastError: null,
  },
];
window.__taggerHarness = {
  progress: (completed, type = "inference") => {
    progress = { completed, type, updatedAt: progress.updatedAt + 2000 };
    return emit("backend-event", { v: 1, event: "job.updated", data: progress });
  },
  requests: [],
  pending: [],
  holdNext: (method, collectionId) => { holds.push({ method, collectionId }); },
  release: (id) => { releaseRequests.get(id)?.(); },
  image: (imageId) => allImages.find((image) => image.imageId === imageId),
  openCollection: (collectionId) => emit("native-preview-open-collection", { collectionId }),
  exchangeFailureCount: 1,
  dialogResults: [],
  cancelNextDialog: false,
};
window.__taggerAppHarnessThumbnailProfiles = [];
window.__taggerNativePreviewRequests = [];
window.__taggerNativeThemeRequests = [];
window.__taggerNativePreviewAttempts = 0;
window.__taggerEmitNativeNavigate = (imageId, direction, viewerId = "01999999-0000-7000-8000-000000000001") =>
  emit("native-preview-navigate", { viewerId, imageId, direction });

const recordRequest = async (method: string, params: Record<string, unknown>) => {
  const request = { id: ++requestId, method, params: structuredClone(params) };
  window.__taggerHarness.requests.push(request);
  const collectionId = ((params.query as Record<string, unknown> | undefined)?.collectionId ?? params.collectionId) as string | undefined;
  const held = holds.findIndex((hold) => hold.method === method &&
    (hold.collectionId === undefined || hold.collectionId === collectionId));
  if (held >= 0) {
    holds.splice(held, 1);
    window.__taggerHarness.pending.push(request);
    await new Promise<void>((resolve) => releaseRequests.set(request.id, resolve));
    releaseRequests.delete(request.id);
    window.__taggerHarness.pending = window.__taggerHarness.pending.filter((item) => item.id !== request.id);
  }
};

mockWindows("main");
// Simulate a cold result outside the gallery viewport, with no job event.
let coldSemanticImage: string | undefined;
let coldThumbnailCreated = false;
let windowsMlInstalled = scenarioCase === "inference-progress-bar";
let customTagDictionary: {
  entries: Record<string, string[]>;
  count: number;
  sourceName: string | null;
  updatedAt: number | null;
} = { entries: {}, count: 0, sourceName: null, updatedAt: null };
let runtimeStatus = {
  platform: scenarioCase === "cuda-windows" ? "windows" : "linux",
  supported: scenarioCase !== "cuda-windows", configured: false, active: false, restartRequired: false,
  directory: null as string | null, error: null as string | null,
  hostProbe: {
    detectedGpu: "NVIDIA GeForce RTX 5060",
    driverVersion: "595.99.02",
    systemCudaFound: scenarioCase !== "cuda-windows",
    systemCudnnFound: scenarioCase !== "cuda-windows",
    discoveredRuntimeDirs: scenarioCase === "cuda-windows" ? [] : ["/opt/onnxruntime"],
  },
};
mockIPC(async (command, args) => {
  if (command === "choose_collection_cover") return ["/fixture/cover.jpg", `data:image/svg+xml;base64,${fixtureThumbnail(allImages[2])}`];
  if (command === "tag_translations_get_custom") return customTagDictionary;
  if (command === "tag_translations_import_custom") {
    await recordRequest(command, (args ?? {}) as Record<string, unknown>);
    customTagDictionary = {
      entries: { hatsune_miku: ["初音殿下", "世界第一公主殿下"] },
      count: 1,
      sourceName: "custom-tags.csv",
      updatedAt: Date.now(),
    };
    return customTagDictionary;
  }
  if (command === "tag_translations_reset_custom") {
    await recordRequest(command, (args ?? {}) as Record<string, unknown>);
    customTagDictionary = { entries: {}, count: 0, sourceName: null, updatedAt: null };
    return customTagDictionary;
  }
  if (command === "tag_translations_set_language") {
    await recordRequest(command, (args ?? {}) as Record<string, unknown>);
    return null;
  }
  if (command === "inference_runtime_status") return runtimeStatus;
  if (command === "system_trash_available") return !window.__taggerHarness.disableSystemTrash;
  if (command === "install_cuda_runtime" || command === "use_bundled_inference_runtime" || command === "restart_backend") {
    await recordRequest(command, (args ?? {}) as Record<string, unknown>);
    if (command === "install_cuda_runtime" && scenarioCase === "cuda-failure") {
      throw new Error("CUDA 检查失败：组件不完整，当前配置未改变");
    }
    const enableCuda = command === "install_cuda_runtime" ? true : command === "use_bundled_inference_runtime" ? false : runtimeStatus.configured;
    runtimeStatus = {
      ...runtimeStatus,
      configured: enableCuda,
      active: enableCuda,
      restartRequired: false,
      directory: enableCuda ? "/fixture/inference-runtimes/cuda-mock" : null,
    };
    return runtimeStatus;
  }
  if (command === "plugin:opener|open_url" || command === "restart_application") {
    await recordRequest(command, (args ?? {}) as Record<string, unknown>);
    return null;
  }
  if (command === "create_uuid_v7") return `01999999-0000-7000-8001-${String(++uuidCounter).padStart(12, "0")}`;
  if (command === "native_preview_open") {
    if (!new URLSearchParams(window.location.search).has("native")) {
      throw new Error("native viewer is unavailable in the browser harness");
    }
    window.__taggerNativePreviewAttempts += 1;
    if (new URLSearchParams(window.location.search).has("native-retry") &&
        window.__taggerNativePreviewAttempts === 1) {
      throw new Error("simulated stale native viewer pipe");
    }
    const request = (args as { request: { images: GalleryImage[]; activeImageId: string } }).request;
    window.__taggerNativePreviewRequests.push(request);
    return (request as { viewerId?: string | null }).viewerId
      ?? `01999999-0000-7000-8000-${String(window.__taggerNativePreviewAttempts).padStart(12, "0")}`;
  }
  if (command === "native_preview_theme") {
    window.__taggerNativeThemeRequests.push(args as { colorScheme?: "light" | "dark"; accentPalette?: string });
    return null;
  }
  if (command === "plugin:clipboard-manager|write_text") {
    if (window.__taggerHarness.failNextClipboardWrite) {
      window.__taggerHarness.failNextClipboardWrite = false;
      throw new Error("Clipboard unavailable");
    }
    window.__taggerHarness.lastClipboardText = String((args as { text?: unknown }).text ?? "");
    return null;
  }
  if (command === "plugin:app|version") {
    return "0.2.2";
  }
  if (command === "list_watched_directories") {
    await recordRequest(command, {});
    return watchedDirectories.map((item) => ({ ...item }));
  }
  if (command === "watch_directory") {
    await recordRequest(command, args as Record<string, unknown>);
    const path = String((args as { path?: unknown }).path ?? "/fixture/new-directory");
    const collectionId = ((args as { collectionId?: string | null }).collectionId ?? null);
    const existing = watchedDirectories.find((item) => item.path === path);
    if (existing) {
      existing.collectionId = collectionId;
      existing.paused = false;
      return { ...existing };
    }
    const created = {
      path,
      collectionId,
      paused: false,
      exists: true,
      pendingSync: false,
      lastSyncedAt: null,
      lastError: null,
    };
    watchedDirectories.push(created);
    return { ...created };
  }
  if (command === "unwatch_directory") {
    await recordRequest(command, args as Record<string, unknown>);
    const path = String((args as { path?: unknown }).path ?? "");
    const idx = watchedDirectories.findIndex((item) => item.path === path);
    if (idx >= 0) watchedDirectories.splice(idx, 1);
    return null;
  }
  if (command === "set_watched_directory_paused") {
    await recordRequest(command, args as Record<string, unknown>);
    const path = String((args as { path?: unknown }).path ?? "");
    const paused = Boolean((args as { paused?: unknown }).paused);
    const found = watchedDirectories.find((item) => item.path === path);
    if (!found) throw new Error("directory is not currently watched");
    found.paused = paused;
    return { ...found };
  }
  if (command === "sync_watched_directory_now") {
    await recordRequest(command, args as Record<string, unknown>);
    const path = String((args as { path?: unknown }).path ?? "");
    const found = watchedDirectories.find((item) => item.path === path);
    if (!found) throw new Error("directory is not currently watched");
    found.lastSyncedAt = Date.now();
    return { ...found };
  }
  if (command === "trash_catalog_images") {
    await recordRequest(command, args as Record<string, unknown>);
    const ids = new Set(Array.isArray((args as { imageIds?: unknown }).imageIds)
      ? ((args as { imageIds: unknown[] }).imageIds.map(String))
      : []);
    let trashed = 0;
    for (let i = allImages.length - 1; i >= 0; i -= 1) {
      if (ids.has(allImages[i].imageId)) {
        allImages.splice(i, 1);
        trashed += 1;
      }
    }
    return {
      trashedFileCount: trashed,
      removedImageCount: trashed,
      failedImageCount: 0,
      complete: true,
      failures: [],
    };
  }
  if (command === "copy_image_to_clipboard") {
    await recordRequest(command, args as Record<string, unknown>);
    return null;
  }
  if (command === "classify_dropped_paths") {
    await recordRequest(command, args as Record<string, unknown>);
    const paths = Array.isArray((args as { paths?: unknown }).paths)
      ? (args as { paths: unknown[] }).paths.map(String)
      : [];
    return {
      directories: paths.filter((p) => !p.includes(".")),
      imageFiles: paths.filter((p) => /\.(png|jpe?g|webp|gif|bmp|avif)$/i.test(p)),
      unsupportedCount: 0,
    };
  }
  if (command === "download_model_package") {
    await recordRequest(command, args as Record<string, unknown>);
    const modelId = String((args as { modelId?: unknown }).modelId ?? "wd-eva02-large-tagger-v3");
    const source = String((args as { source?: unknown }).source ?? "huggingface");
    const isTagger = modelId === "wd-eva02-large-tagger-v3";
    return {
      modelId,
      kind: isTagger ? "tagger" : "semantic",
      semanticPreset: isTagger ? null : modelId.startsWith("clip") ? "clip" : "siglip2",
      source,
      directory: `/fixture/downloaded-models/${modelId}`,
      files: [{ relativePath: isTagger ? "model.onnx" : "onnx/vision_model.onnx", sizeBytes: 1234567, sha256: "a".repeat(64) }],
    };
  }
  if (command === "cancel_model_download") {
    await recordRequest(command, {});
    return true;
  }
  if (command === "check_for_updates") {
    await recordRequest(command, {});
    return {
      currentVersion: "0.2.2",
      latestVersion: "0.3.0",
      updateAvailable: true,
      releaseUrl: "https://github.com/holybadge/ALICE/releases/tag/v0.3.0",
      releaseName: "ALICE 0.3.0",
      publishedAt: "2026-12-20T00:00:00Z",
      status: "update_available",
    };
  }
  if (command === "plugin:dialog|open" || command === "plugin:dialog|save") {
    await recordRequest(command, args as Record<string, unknown>);
    if (window.__taggerHarness.cancelNextDialog) {
      window.__taggerHarness.cancelNextDialog = false;
      return null;
    }
    if (command === "plugin:dialog|open" && window.__taggerHarness.dialogResults.length) {
      return window.__taggerHarness.dialogResults.shift();
    }
    if (command === "plugin:dialog|open" && (args as { options?: { directory?: boolean } }).options?.directory) return scenarioCase === "filter-results-below-click" ? "/fixture/" + "long_path/".repeat(59) + "album" : "/fixture/new-directory";
    const filters = (args as { options?: { filters?: Array<{ extensions?: string[] }> } }).options?.filters ?? [];
    if (command === "plugin:dialog|open" && filters.some((item) => item.extensions?.includes("csv") && !item.extensions.includes("taggerpack"))) {
      return "/fixture/custom-tags.csv";
    }
    if (filters.some((item) => item.extensions?.includes("alicebackup"))) {
      return "/fixture/catalog-backup.alicebackup";
    }
    return command === "plugin:dialog|open" ? "/fixture/import.taggerpack" : "/fixture/export.taggerpack";
  }
  if (
    command === "catalog_backup_create" ||
    command === "catalog_backup_inspect" ||
    command === "catalog_backup_restore"
  ) {
    await recordRequest(command, (args ?? {}) as Record<string, unknown>);
    return {
      path: String((args as { destination?: unknown; source?: unknown })?.destination ?? (args as { source?: unknown })?.source ?? "/fixture/catalog-backup.alicebackup"),
      fileSize: 524288,
      databaseSize: 1048576,
      databaseSha256: "b".repeat(64),
      schemaVersion: 6,
      imageCount: allImages.length,
      collectionCount: collections.length,
      createdAt: 1733500000000,
    };
  }
  if (command === "preview_catalog_import") {
    await recordRequest(command, args as Record<string, unknown>);
    if (!scenarioCase?.startsWith("taggerpack-conflicts")) {
      return { imageCount: 2, hashMatches: 0, conflicts: [] };
    }
    return {
      imageCount: 3,
      hashMatches: 2,
      conflicts: [{
        contentSha256: "a".repeat(64),
        existingImageId: allImages[0].imageId,
        existingDisplayName: allImages[0].displayName,
        importedDisplayName: "imported-reference.png",
        currentTags: [{ name: "character", category: 4, confidence: 0.91, source: "model:v1", state: "accepted" }],
        importedTags: [
          { name: "character", category: 4, confidence: 0.78, source: "model:v2", state: null },
          { name: "blue_hair", category: 0, confidence: 0.66, source: "model:v2", state: null },
        ],
      }],
    };
  }
  if (command === "import_catalog_data" || command === "export_catalog_data") {
    const params = args as Record<string, unknown>;
    await recordRequest(command, params);
    if (command === "import_catalog_data") {
      if (scenarioCase === "exchange-import-rejected") throw new Error("taggerpack manifest is not valid JSON");
      window.__taggerHarness.lastOverwriteHashes = Array.isArray(params.overwriteHashes)
        ? (params.overwriteHashes as unknown[]).map(String)
        : [];
    }
    if (command === "export_catalog_data") {
      const index = collectionIds.indexOf(String(params.collectionId));
      return { imageCount: index >= 0 ? memberships[index].size : allImages.length, importedCount: 0, failedCount: 0, failures: [] };
    }
    const failedCount = window.__taggerHarness.exchangeFailureCount;
    const importedCount = failedCount === 1 ? 2 : 0;
    return {
      imageCount: importedCount + failedCount,
      importedCount,
      failedCount,
      failures: Array.from({ length: Math.min(100, failedCount) }, (_, index) => ({
        recordNumber: failedCount === 1 ? 2 : index + 1,
        displayName: failedCount === 1 ? "missing.jpg" : `missing-${String(index + 1).padStart(3, "0")}.jpg`,
        code: failedCount === 1 ? "missing_local_original" : "file_not_found",
        stage: "source",
        message: failedCount === 1 ? "Local original not found" : "Source file was not found",
      })),
    };
  }
  if (command !== "backend_request") return null;
  const invokeArgs = args as Record<string, unknown>;
  const method = invokeArgs.method as string;
  const params = (invokeArgs.params ?? {}) as Record<string, unknown>;
  if (scenarioCase === "gallery-10k" && method === "thumbnails.fetch" &&
      (params.imageIds as string[])[0] === allImages[24].imageId) {
    window.__taggerHarness.holdNext(method);
  }
  await recordRequest(method, params);
  if (method === "health") {
    if (scenarioCase === "cuda-windows" || scenarioCase === "inference-progress-bar") {
      return {
        status: "ready",
        apiVersion: "1.0",
        catalogSchemaVersion: 8,
        capabilities: [
          "embeddings.semantic.v1",
          "embeddings.textSearch.v1",
          "embeddings.index.v1",
          "inference.windowsMl.v1",
        ],
        inferenceBackends: [
          {
            id: "windowsMl",
            name: windowsMlInstalled
              ? "Windows ML (NVIDIA TensorRT RTX)"
              : "Windows ML (DirectML)",
            available: true,
            hardwareAccelerated: true,
            reason: "",
          },
          { id: "onnxCpu", name: "ONNX Runtime CPU", available: true, hardwareAccelerated: false, reason: "" },
        ],
      };
    }
    return {
      status: "ready",
      apiVersion: "1.0",
      catalogSchemaVersion: 8,
      capabilities: scenarioCase === "fingerprints-only" ? ["duplicates.similar.v1"] :
        ["duplicates.similar.v1", "embeddings.semantic.v1", "embeddings.textSearch.v1", "embeddings.index.v1"],
    };
  }
  if (method === "inference.windowsMl.status" || method === "inference.windowsMl.installProviders") {
    if (method === "inference.windowsMl.installProviders") {
      windowsMlInstalled = true;
    }
    return {
      supported: true,
      hardwareAccelerated: true,
      activeProvider: windowsMlInstalled ? "NvTensorRtRtxExecutionProvider" : "DmlExecutionProvider",
      summary: windowsMlInstalled ? "NvTensorRtRtxExecutionProvider" : "DmlExecutionProvider",
      error: null,
      catalogProviders: [
        {
          name: "NvTensorRtRtxExecutionProvider",
          version: "1.8.0",
          packageFamilyName: "Microsoft.Windows.AI.NvTensorRtRtx",
          readyState: windowsMlInstalled ? "ready" : "notPresent",
          certification: "certified",
          error: null,
        },
      ],
      epDevices: [
        {
          epName: windowsMlInstalled ? "NvTensorRtRtxExecutionProvider" : "DmlExecutionProvider",
          epVendor: windowsMlInstalled ? "NVIDIA" : "Microsoft",
          deviceType: "gpu",
          deviceVendor: "NVIDIA",
        },
      ],
    };
  }
  if (method === "collections.cover.set") {
    const collection = collections.find((item) => item.id === params.id);
    if (!collection) throw new Error("unknown collection");
    collection.coverImageId = params.imageId as string | null;
    return { collection };
  }
  if (method === "collections.list") return { collections: collections.map((collection, index) => ({
    ...collection, imageCount: memberships[index].size,
    ...(scenarioCase === "filter-results-below-click" ? {
      automaticCoverImageId: imagesByCollection[index][0].imageId,
      hasExplicitCover: Boolean(collection.coverImageId),
      coverImageId: collection.coverImageId ?? imagesByCollection[index][0].imageId,
    } : {}),
  })) };
  if (method === "models.list") return { models: new URLSearchParams(location.search).get("case") === "exchange-import-scope"
    ? [{ modelId: "fixture-model", revision: "fixture-v1", tagCount: 1, backendPreference: ["cpu"] }]
    : [] };
  if (method === "savedQueries.list") return { savedQueries };
  if (method === "jobs.list") {
    if (scenarioCase === "inference-progress-bar") {
      return {
        jobs: [
          {
            id: progress.type === "inference" ? "01999999-0000-7000-8000-000000000777" : "01999999-0000-7000-8000-000000000778",
            ...progress,
            status: "running",
            total: 48,
            errorCode: null,
            errorMessage: null,
            payload: {
              imageCount: 48,
              modelId: "wd-eva02-large-tagger-v3",
              revision: "9e768793060c",
              selectedBackend: "windowsMl",
              batchSize: 4,
            },
          },
        ],
      };
    }
    return { jobs: [] };
  }
  if (method === "collections.create") {
    return { collection: { id: String(params.id), name: String(params.name), imageCount: 0 } };
  }
  if (method === "images.importFiles") {
    const paths = params.paths as string[];
    return {
      imported: paths.length,
      reused: 0,
      failed: 0,
      items: paths.map((path, index) => ({ displayName: path.split("/").at(-1), status: "imported", imageId: allImages[index].imageId })),
    };
  }
  if (method === "directories.scan") return { job: { id: params.id, type: "directoryScan", status: "queued", completed: 0, total: 0, errorCode: null, errorMessage: null, payload: {}, updatedAt: Date.now() } };
  if (method === "images.query") {
    const query = params.query as Record<string, unknown>;
    const collectionId = query.collectionId as string | undefined;
    const collectionIndex = collectionIds.indexOf(collectionId ?? "");
    const source = collectionIndex >= 0
      ? allImages.filter((image) => memberships[collectionIndex].has(image.imageId))
      : allImages;
    const filename = (query.filename as { value?: string } | undefined)?.value ?? "";
    const favorite = typeof query.favorite === "boolean" ? query.favorite : undefined;
    const minimumRating = typeof query.minimumRating === "number" ? query.minimumRating : undefined;
    const hasNote = typeof query.hasNote === "boolean" ? query.hasNote : undefined;
    const filtered = source.filter((image) => {
      if (filename && !image.displayName.includes(filename)) return false;
      if (favorite !== undefined && Boolean(image.favorite) !== favorite) return false;
      if (minimumRating !== undefined && (image.rating ?? 0) < minimumRating) return false;
      if (hasNote !== undefined && Boolean(image.note?.trim()) !== hasNote) return false;
      return true;
    });
    const offset = typeof params.cursor === "string" ? Number(params.cursor) : 0;
    const limit = Number(query.limit ?? 60);
    return {
      items: filtered.slice(offset, offset + limit).map((image) => ({ ...image })),
      totalCount: filtered.length,
      nextCursor: offset + limit < filtered.length ? String(offset + limit) : null,
    };
  }
  if (method === "images.availability.check") {
    const ids = Array.isArray(params.imageIds) ? (params.imageIds as string[]) : [];
    return {
      items: ids.map((imageId) => {
        const image = allImages.find((item) => item.imageId === imageId);
        return { imageId, availability: image?.availability ?? "missing" };
      }),
    };
  }
  if (method === "thumbnails.fetch") {
    window.__taggerAppHarnessThumbnailProfiles.push(String(params.profile));
    return { items: (params.imageIds as string[]).map((imageId) => {
      const image = allImages.find((item) => item.imageId === imageId);
      if (imageId === coldSemanticImage && !coldThumbnailCreated) {
        return { imageId, ready: false, mimeType: null, base64: null };
      }
      return { imageId, ready: Boolean(image), mimeType: image ? "image/svg+xml" : null, base64: image ? fixtureThumbnail(image) : null };
    }) };
  }
  if (method === "images.attributes.update") {
    const image = allImages.find((item) => item.imageId === params.imageId);
    if (!image) throw new Error("fixture image was not found");
    image.favorite = Boolean(params.favorite);
    image.rating = params.rating as number | null;
    image.note = String(params.note);
    return { imageId: image.imageId, favorite: image.favorite, rating: image.rating, note: image.note, updatedAt: params.updatedAt };
  }
  if (method === "collections.images.remove" || method === "collections.images.add") {
    const index = collectionIds.indexOf(String(params.collectionId));
    if (index < 0) throw new Error("fixture collection was not found");
    let changed = 0;
    for (const imageId of params.imageIds as string[]) {
      if (method === "collections.images.remove") changed += Number(memberships[index].delete(imageId));
      else if (!memberships[index].has(imageId)) { memberships[index].add(imageId); changed += 1; }
    }
    return { collectionId: params.collectionId, requestedImageCount: (params.imageIds as string[]).length,
      removedImageCount: changed, addedImageCount: changed, deletedImageCount: 0 };
  }
  if (method === "collections.rename" || method === "collections.cover.set") {
    const collection = collections.find((item) => item.id === params.id);
    if (!collection) throw new Error("fixture collection was not found");
    if (method === "collections.rename") collection.name = String(params.name);
    return { collection };
  }
  if (method === "thumbnails.create" && coldSemanticImage && (params.imageIds as string[]).includes(coldSemanticImage)) {
    coldThumbnailCreated = true;
  }
  if (method === "thumbnails.create") return { job: { id: params.id, type: "thumbnail", status: "queued", completed: 0, total: (params.imageIds as string[]).length, errorCode: null, errorMessage: null, payload: {}, updatedAt: Date.now() } };
  if (method === "images.preview.fetch") return { imageId: params.imageId, mimeType: "image/svg+xml", base64: "", width: 640, height: 480 };
  if (method === "images.tags.get" && scenarioCase === "rejected-only") {
    return { imageId: params.imageId, pixelFormat: "RGB24", collections: [], effectiveTags: [],
      manualDecisions: [{ tagId: "tag-rejected", name: "omitted", category: 0, state: "rejected" }] };
  }
  if (method === "images.tags.get") return { imageId: params.imageId, pixelFormat: "RGB24", collections: [{ id: collectionIds[0], name: collections[0].name }], effectiveTags: sidebarInteractionCase
    ? Array.from({ length: 32 }, (_, index) => ({ tagId: `sidebar-tag-${index}`, name: `copy_tag_${String(index).padStart(2, "0")}`, category: index < 8 ? 4 : 0, confidence: 0.9, source: "model" }))
    : scenarioCase === "tag-translations"
      ? [
        { tagId: "tag-miku", name: "hatsune_miku", category: 4, confidence: 0.97, source: "model" },
        { tagId: "tag-blue-eyes", name: "blue_eyes", category: 0, confidence: 0.92, source: "model" },
        { tagId: "tag-general", name: "general", category: 9, confidence: 0.99, source: "model" },
      ]
      : [{ tagId: "tag-character", name: "Character A", category: 4, confidence: 0.9, source: "model" }], manualDecisions: [] };
  if (method === "images.tags.batchGet") return { items: (params.imageIds as string[]).map((imageId, index) => ({ imageId, pixelFormat: "RGB24", collections: [{ id: collectionIds[index % collectionIds.length], name: collections[index % collections.length].name }], effectiveTags: [{ tagId: "tag-character", name: "Character A", category: 4, confidence: 0.9, source: "model" }, { tagId: `tag-${index % 3}`, name: `general_${index % 3}`, category: 0, confidence: 0.8, source: "model" }], manualDecisions: [] })) };
  if (method === "tags.search") {
    const names = Array.isArray(params.names) ? (params.names as string[]) : [];
    const queryText = typeof params.query === "string" ? params.query : "";
    const out: Array<{ tagId: string; name: string; category: number; sourceCount: number }> = [];
    const seen = new Set<string>();
    names.slice(0, 5).forEach((name, index) => {
      if (seen.has(name)) return;
      seen.add(name);
      out.push({
        tagId: `fixture-name-${name}`,
        name,
        category: name === "hatsune_miku" ? 4 : 0,
        sourceCount: 5000 - index * 100,
      });
    });
    if (queryText) {
      for (const index of [0, 1, 2]) {
        const name = `${queryText}_${index}`;
        if (seen.has(name)) continue;
        seen.add(name);
        out.push({
          tagId: `fixture-${queryText}-${index}`,
          name,
          category: 0,
          sourceCount: 20 - index,
        });
      }
    }
    return { tags: out };
  }
  if (method === "models.install") return { id: params.id };
  if (method === "embeddings.models.install") {
    return { modelId: "siglip2-base", modelRevision: "a".repeat(64), displayName: "SigLIP 2 Base (224)", supportsTextSearch: true };
  }
  if (method === "embeddings.models.list") {
    if (Object.keys(params).length > 0) {
      throw new Error("embeddings.models.list requires empty params");
    }
    return {
      schemaVersion: 1,
      totalCatalogImages: allImages.length,
      models: [
        {
          modelId: "siglip2-base",
          modelRevision: "a".repeat(64),
          displayName: "SigLIP 2 Base (224)",
          dimension: 768,
          dtype: "fp16",
          imageCount: scenarioCase === "no-index" ? 0 : Math.max(1, allImages.length - 2),
          totalCatalogImages: allImages.length,
          installed: true,
          supportsTextSearch: true,
          supportsImageSearch: true,
        },
      ],
    };
  }
  if (method === "embeddings.index") {
    return {
      schemaVersion: 1,
      alreadyIndexed: false,
      missingCount: 2,
      job: {
        id: "01900000-0000-7000-8000-000000000999",
        type: "embeddings.index",
        status: "queued",
        completed: 0,
        total: 2,
        createdAt: Date.now(),
        updatedAt: Date.now(),
        payload: {
          modelId: String(params.modelId ?? "siglip2-base"),
          modelRevision: String(params.modelRevision ?? "a".repeat(64)),
          displayName: "SigLIP 2 Base (224)",
          quantization: "fp16",
          batchSize: Number(params.batchSize ?? 8),
        },
      },
    };
  }
  if (method === "duplicates.list") return { schemaVersion: 1, duplicateGroups: [] };
  if (method === "duplicates.similar") {
    const referenceIndexed = params.imageId !== allImages[1].imageId;
    const candidates = referenceIndexed ? allImages.filter((item) => item.imageId !== params.imageId) : [];
    return {
      schemaVersion: 1, referenceIndexed, compared: candidates.length,
      hits: candidates.slice(0, 6).map((image, i) => ({ image, sameContentHash: i === 0, differingBits: i * 7 })),
    };
  }
  if (method === "embeddings.search") {
    if (scenarioCase === "missing-seed") throw new Error("seed_not_indexed: reference image is not indexed for this model (retryable=false)");
    const pos = Array.isArray(params.positiveImageIds) ? (params.positiveImageIds as string[]) : [];
    const neg = Array.isArray(params.negativeImageIds) ? (params.negativeImageIds as string[]) : [];
    const queryText = typeof params.queryText === "string" ? params.queryText.trim() : "";
    const excluded = new Set([...pos, ...neg]);
    const filterObj = params.filter as { collectionId?: string } | undefined;
    const collectionIndex = collectionIds.indexOf(filterObj?.collectionId ?? "");
    const pool = collectionIndex >= 0
      ? allImages.filter((image) => memberships[collectionIndex].has(image.imageId))
      : allImages;
    const candidates = pool.filter((image) => !excluded.has(image.imageId));
    const ordered = queryText.length > 0 ? [...candidates].reverse() : candidates;
    if (scenarioCase === "semantic-cold" && queryText) coldSemanticImage = ordered[0]?.imageId;
    const limit = scenarioCase === "semantic-show-more" ? Number(params.limit) : 6;
    if (failFirstSemanticExpansion && limit > 80) {
      failFirstSemanticExpansion = false;
      throw new Error("test: semantic expansion failed");
    }
    const hits = ordered.slice(0, limit).map((image, idx) => ({
      score: Math.max(0.55, 0.96 - idx * 0.05 - neg.length * 0.02),
      image: { ...image },
    }));
    return {
      schemaVersion: 1,
      modelId: String(params.modelId ?? "siglip2-base"),
      modelRevision: String(params.modelRevision ?? "a".repeat(64)),
      dimension: 768,
      candidateCount: candidates.length,
      totalIndexedCount: Math.max(1, allImages.length - 2),
      elapsedMs: 4.2,
      hits,
    };
  }
  if (method === "embeddings.clusters") {
    return {
      schemaVersion: 1,
      modelId: String(params.modelId ?? "siglip2-base"),
      modelRevision: String(params.modelRevision ?? "a".repeat(64)),
      minimumSimilarity: Number(params.minimumSimilarity ?? 0.9),
      clusters: [
        {
          averageSimilarity: 0.94,
          images: [{ ...allImages[0] }, { ...allImages[1] }, { ...allImages[2] }],
        },
      ],
    };
  }
  throw new Error(`unhandled mock backend method: ${method}`);
}, { shouldMockEvents: true });

void import("./app").then(({ default: App }) => {
  createRoot(document.getElementById("root")!).render(
    <StrictMode>
      <App />
    </StrictMode>,
  );
});
