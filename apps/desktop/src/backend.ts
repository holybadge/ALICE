import { getDesktopPreferences } from "./preferences";
import { getVersion } from "@tauri-apps/api/app";
import { convertFileSrc, invoke } from "@tauri-apps/api/core";
import { listen, type UnlistenFn } from "@tauri-apps/api/event";

let cachedTaggerAssetOrigin: string | null | undefined;

function getTaggerAssetOrigin(): string | null {
  if (cachedTaggerAssetOrigin !== undefined) return cachedTaggerAssetOrigin;
  if (typeof window === "undefined") {
    cachedTaggerAssetOrigin = null;
    return null;
  }
  const internals = (window as { __TAURI_INTERNALS__?: { convertFileSrc?: unknown } })
    .__TAURI_INTERNALS__;
  if (!internals || typeof internals.convertFileSrc !== "function") {
    cachedTaggerAssetOrigin = null;
    return null;
  }
  try {
    const probed = convertFileSrc("probe", "tagger-asset");
    const suffix = "/probe";
    cachedTaggerAssetOrigin = probed.endsWith(suffix)
      ? probed.slice(0, -suffix.length)
      : null;
  } catch {
    cachedTaggerAssetOrigin = null;
  }
  return cachedTaggerAssetOrigin;
}

export function canStreamBinaryThumbnails(): boolean {
  return getTaggerAssetOrigin() !== null;
}

export function buildTaggerAssetThumbnailUrl(
  imageId: string,
  profile: "economy" | "balanced" | "quality",
): string | null {
  const origin = getTaggerAssetOrigin();
  if (!origin) return null;
  return `${origin}/thumbnail/${profile}/${encodeURIComponent(imageId)}`;
}

export const BACKEND_METHODS = [
  "health",
  "inference.windowsMl.status",
  "inference.windowsMl.installProviders",
  "catalog.relinkPrefix",
  "models.list",
  "models.install",
  "inference.create",
  "collections.create",
  "collections.rename",
  "collections.cover.set",
  "collections.delete",
  "collections.images.remove",
  "collections.images.add",
  "images.deleteOriginals",
  "images.removeFromIndex",
  "images.files.copy",
  "collections.list",
  "savedQueries.create",
  "savedQueries.list",
  "savedQueries.rename",
  "savedQueries.delete",
  "images.query",
  "images.summaries",
  "images.attributes.update",
  "images.availability.check",
  "images.importFiles",
  "directories.scan",
  "thumbnails.create",
  "thumbnails.fetch",
  "images.preview.fetch",
  "tags.search",
  "images.tags.get",
  "images.tags.batchGet",
  "images.tags.manual",
  "images.generationMetadata.get",
  "tags.sidecar.export",
  "tags.sidecar.import",
  "duplicates.create",
  "duplicates.similar",
  "duplicates.list",
  "duplicates.review",
  "duplicates.excludePair",
  "duplicates.detect",
  "embeddings.models.list",
  "embeddings.models.install",
  "embeddings.upsert",
  "embeddings.missing",
  "embeddings.deleteModel",
  "embeddings.search",
  "embeddings.clusters",
  "embeddings.index",
  "jobs.list",
  "jobs.update",
] as const;

export type BackendMethod = (typeof BACKEND_METHODS)[number];
export type JsonObject = Record<string, unknown>;

export interface BackendEvent {
  v: 1;
  event: string;
  data: JsonObject;
}

export interface NativePreviewNavigateEvent {
  viewerId: string;
  imageId: string;
  direction: -1 | 1;
}

export interface NativePreviewOpenCollectionEvent {
  viewerId: string;
  collectionId: string;
}

export interface NativePreviewAttributesUpdatedEvent {
  viewerId: string;
  imageId: string;
  favorite: boolean;
  rating: number | null;
  note: string;
}

export type NativePreviewAccentPalette = "gold" | "red" | "pink" | "blue" | "white" | "green";

export function createUuidV7(): Promise<string> {
  return invoke<string>("create_uuid_v7");
}

export function restartApplication(): Promise<void> {
  return invoke<void>("restart_application");
}

export interface HostAccelerationProbe {
  detectedGpu: string | null;
  driverVersion: string | null;
  systemCudaFound: boolean;
  systemCudnnFound: boolean;
  discoveredRuntimeDirs: string[];
}

export interface InferenceRuntimeStatus {
  platform: string;
  supported: boolean;
  configured: boolean;
  active: boolean;
  restartRequired: boolean;
  directory: string | null;
  error: string | null;
  hostProbe?: HostAccelerationProbe;
}

export function getInferenceRuntimeStatus(): Promise<InferenceRuntimeStatus> {
  return invoke<InferenceRuntimeStatus>("inference_runtime_status");
}

export function installCudaRuntime(source: string): Promise<InferenceRuntimeStatus> {
  return invoke<InferenceRuntimeStatus>("install_cuda_runtime", { source });
}

export function useBundledInferenceRuntime(): Promise<InferenceRuntimeStatus> {
  return invoke<InferenceRuntimeStatus>("use_bundled_inference_runtime");
}

export function restartBackend(): Promise<InferenceRuntimeStatus> {
  return invoke<InferenceRuntimeStatus>("restart_backend");
}

export async function openNativePreview(
  images: ReadonlyArray<{
    imageId: string;
    displayName: string;
    width: number | null;
    height: number | null;
    fileSize: number | null;
    createdAt: number | null;
    mimeType: string | null;
    modifiedAt: number | null;
    importedAt: number;
    availability: string;
    favorite?: boolean;
    rating?: number | null;
    previewDataUrl?: string;
    dominantColors?: ReadonlyArray<{ rgb: number; weight: number }>;
  }>,
  activeImageId: string,
  colorScheme: "light" | "dark",
  accentPalette: NativePreviewAccentPalette,
  viewerId?: string,
): Promise<string> {
  const request = { images, activeImageId, colorScheme, accentPalette, uiLanguage: getDesktopPreferences().uiLanguage, viewerId: viewerId ?? null };
  try {
    return await invoke<string>("native_preview_open", { request });
  } catch (firstReason) {
    // A viewer can exit between the Rust registry's try_wait and pipe write.
    // One bounded retry lets the command observe and replace that stale child.
    await new Promise((resolve) => window.setTimeout(resolve, 80));
    try {
      return await invoke<string>("native_preview_open", { request });
    } catch (secondReason) {
      throw new Error(
        `native preview failed after retry: ${String(secondReason)}; initial failure: ${String(firstReason)}`,
      );
    }
  }
}

export function syncNativePreviewTheme(
  colorScheme: "light" | "dark",
  accentPalette: NativePreviewAccentPalette,
): Promise<void> {
  return invoke<void>("native_preview_theme", { colorScheme, accentPalette });
}

export interface WatchedDirectoryStatus {
  path: string;
  collectionId: string | null;
  paused: boolean;
  exists: boolean;
  pendingSync: boolean;
  lastSyncedAt: number | null;
  lastError: string | null;
}

export interface UpdateCheckResult {
  currentVersion: string;
  latestVersion: string | null;
  updateAvailable: boolean;
  releaseUrl: string;
  releaseName: string | null;
  publishedAt: string | null;
  status: "up_to_date" | "update_available" | "no_releases";
}

export function watchDirectory(
  path: string,
  collectionId: string | null,
): Promise<WatchedDirectoryStatus> {
  return invoke<WatchedDirectoryStatus>("watch_directory", { path, collectionId });
}

export function listWatchedDirectories(): Promise<WatchedDirectoryStatus[]> {
  return invoke<WatchedDirectoryStatus[]>("list_watched_directories");
}

export function unwatchDirectory(path: string): Promise<void> {
  return invoke<void>("unwatch_directory", { path });
}

export function setWatchedDirectoryPaused(
  path: string,
  paused: boolean,
): Promise<WatchedDirectoryStatus> {
  return invoke<WatchedDirectoryStatus>("set_watched_directory_paused", { path, paused });
}

export interface TrashFailure {
  imageId: string;
  path: string | null;
  message: string;
}

export interface TrashCatalogImagesResult {
  trashedFileCount: number;
  removedImageCount: number;
  failedImageCount: number;
  complete: boolean;
  failures: TrashFailure[];
}

export function trashCatalogImages(
  imageIds: string[],
): Promise<TrashCatalogImagesResult> {
  return invoke<TrashCatalogImagesResult>("trash_catalog_images", { imageIds });
}

export function syncWatchedDirectoryNow(path: string): Promise<WatchedDirectoryStatus> {
  return invoke<WatchedDirectoryStatus>("sync_watched_directory_now", { path });
}

export interface StorageModeInfo {
  portable: boolean;
  dataDir: string;
  reason: "env" | "marker" | "directory" | "standard";
  markerPath: string | null;
}

export async function getStorageModeInfo(): Promise<StorageModeInfo | null> {
  try {
    return await invoke<StorageModeInfo>("storage_mode_info");
  } catch {
    return null;
  }
}

export interface PathRelinkSample {
  imageId: string;
  oldPath: string;
  newPath: string;
  targetExists: boolean;
}

export interface PathRelinkResult extends JsonObject {
  matchedCount: number;
  updatedCount: number;
  conflictCount: number;
  existingTargetCount: number;
  missingTargetCount: number;
  dryRun: boolean;
  samples: PathRelinkSample[];
}

export function relinkCatalogPathPrefix(params: {
  oldPrefix: string;
  newPrefix: string;
  dryRun: boolean;
  verifyDisk?: boolean;
  sampleLimit?: number;
}): Promise<PathRelinkResult> {
  return callBackend<PathRelinkResult>("catalog.relinkPrefix", {
    schemaVersion: 1,
    oldPrefix: params.oldPrefix,
    newPrefix: params.newPrefix,
    dryRun: params.dryRun,
    verifyDisk: params.verifyDisk ?? true,
    sampleLimit: params.sampleLimit ?? 8,
  });
}

export function checkForUpdates(): Promise<UpdateCheckResult> {
  return invoke<UpdateCheckResult>("check_for_updates");
}

export async function getAppVersion(): Promise<string> {
  try {
    return await getVersion();
  } catch {
    return "0.2.1";
  }
}

export interface CustomTagDictionaryPayload {
  entries: Record<string, string[]>;
  count: number;
  sourceName: string | null;
  updatedAt: number | null;
}

export function getCustomTagDictionary(): Promise<CustomTagDictionaryPayload> {
  return invoke<CustomTagDictionaryPayload>("tag_translations_get_custom");
}

export function importCustomTagDictionary(path: string): Promise<CustomTagDictionaryPayload> {
  return invoke<CustomTagDictionaryPayload>("tag_translations_import_custom", { path });
}

export function resetCustomTagDictionary(): Promise<CustomTagDictionaryPayload> {
  return invoke<CustomTagDictionaryPayload>("tag_translations_reset_custom");
}

export function syncTagDisplayLanguage(language: "zh" | "bilingual" | "en"): Promise<void> {
  return invoke<void>("tag_translations_set_language", { language });
}

export interface DataExchangeFailure {
  recordNumber: number;
  displayName: string;
  code: string;
  stage: "source" | "attributes" | "tags";
  message: string;
}

export interface DataExchangeResult {
  imageCount: number;
  importedCount: number;
  failedCount: number;
  filteredCount?: number;
  /** First 100 failures; failedCount includes every unsuccessful record. */
  failures: DataExchangeFailure[];
}

export interface ExportPrivacyOptions {
  stripPrivateMetadata?: boolean;
  allowedRatings?: string[] | null;
}

export type TagConflictPolicy = "skip" | "merge" | "overwrite";

export interface CatalogBackupInfo {
  path: string;
  createdAt: number;
  schemaVersion: number;
  fileSize: number;
  databaseSize: number;
  databaseSha256: string;
  imageCount: number;
  collectionCount: number;
}

export interface TagExchangeDetail {
  name: string;
  category: number;
  confidence: number | null;
  source: string;
  state: string | null;
}

export interface TaggerpackConflict {
  contentSha256: string;
  existingImageId: string;
  existingDisplayName: string;
  importedDisplayName: string;
  currentTags: TagExchangeDetail[];
  importedTags: TagExchangeDetail[];
}

export interface ImportPreview {
  imageCount: number;
  hashMatches: number;
  conflicts: TaggerpackConflict[];
}

export function exportCatalogData(
  destination: string,
  format: "json" | "csv" | "taggerpack",
  collectionId: string | null,
  includeOriginals = false,
  privacy?: ExportPrivacyOptions,
): Promise<DataExchangeResult> {
  return invoke<DataExchangeResult>("export_catalog_data", {
    destination, format, collectionId, includeOriginals, privacy: privacy ?? null,
  });
}

export function importCatalogData(
  source: string,
  collectionId: string | null,
  overwriteHashes: string[] = [],
  conflictPolicy: TagConflictPolicy = "skip",
): Promise<DataExchangeResult> {
  return invoke<DataExchangeResult>("import_catalog_data", {
    source, collectionId, overwriteHashes, conflictPolicy,
  });
}

export function previewCatalogImport(source: string): Promise<ImportPreview> {
  return invoke<ImportPreview>("preview_catalog_import", { source });
}

export function createCatalogBackup(destination: string): Promise<CatalogBackupInfo> {
  return invoke<CatalogBackupInfo>("catalog_backup_create", { destination });
}

export function inspectCatalogBackup(source: string): Promise<CatalogBackupInfo> {
  return invoke<CatalogBackupInfo>("catalog_backup_inspect", { source });
}

export interface DroppedPathsSummary {
  directories: string[];
  imageFiles: string[];
  unsupportedCount: number;
}

export interface DownloadableModelInfo {
  id: string;
  displayName: string;
  kind: "tagger" | "semantic" | string;
  semanticPreset: string | null;
  hfRepo: string;
  msRepo: string;
  files: string[];
}

export interface DownloadedFileRecord {
  relativePath: string;
  sizeBytes: number;
  sha256: string;
}

export interface ModelDownloadResult {
  modelId: string;
  kind: string;
  semanticPreset: string | null;
  source: string;
  directory: string;
  files: DownloadedFileRecord[];
}

export interface ModelDownloadProgressEvent {
  modelId: string;
  source: string;
  fileIndex: number;
  fileCount: number;
  currentFile: string;
  fileBytes: number;
  phase: "downloading" | "verifying" | "verified" | "completed" | string;
}

export function copyImageToClipboard(path: string): Promise<void> {
  return invoke<void>("copy_image_to_clipboard", { path });
}

export function classifyDroppedPaths(paths: string[]): Promise<DroppedPathsSummary> {
  return invoke<DroppedPathsSummary>("classify_dropped_paths", { paths });
}

export function listDownloadableModels(): Promise<DownloadableModelInfo[]> {
  return invoke<DownloadableModelInfo[]>("list_downloadable_models");
}

export function downloadModelPackage(
  modelId: string,
  source: "huggingface" | "modelscope",
): Promise<ModelDownloadResult> {
  return invoke<ModelDownloadResult>("download_model_package", { modelId, source });
}

export function cancelModelDownload(): Promise<boolean> {
  return invoke<boolean>("cancel_model_download");
}

export function onModelDownloadProgress(
  handler: (event: ModelDownloadProgressEvent) => void,
): Promise<UnlistenFn> {
  return listen<ModelDownloadProgressEvent>("model.download.progress", ({ payload }) =>
    handler(payload),
  );
}

export function restoreCatalogBackup(source: string): Promise<CatalogBackupInfo> {
  return invoke<CatalogBackupInfo>("catalog_backup_restore", { source });
}

export async function callBackend<T extends JsonObject>(
  method: BackendMethod,
  params: JsonObject = {},
): Promise<T> {
  return invoke<T>("backend_request", { method, params });
}

export function onBackendEvent(
  handler: (event: BackendEvent) => void,
): Promise<UnlistenFn> {
  return listen<BackendEvent>("backend-event", ({ payload }) => handler(payload));
}

export function onNativePreviewNavigate(
  handler: (event: NativePreviewNavigateEvent) => void,
): Promise<UnlistenFn> {
  return listen<NativePreviewNavigateEvent>("native-preview-navigate", ({ payload }) => {
    if ((payload.direction === -1 || payload.direction === 1) && payload.imageId && payload.viewerId) {
      handler(payload);
    }
  });
}

export function onNativePreviewOpenCollection(
  handler: (event: NativePreviewOpenCollectionEvent) => void,
): Promise<UnlistenFn> {
  return listen<NativePreviewOpenCollectionEvent>("native-preview-open-collection", ({ payload }) => {
    if (payload.viewerId && payload.collectionId) handler(payload);
  });
}

export function onNativePreviewAttributesUpdated(
  handler: (event: NativePreviewAttributesUpdatedEvent) => void,
): Promise<UnlistenFn> {
  return listen<NativePreviewAttributesUpdatedEvent>("native-preview-attributes-updated", ({ payload }) => {
    if (payload.viewerId && payload.imageId && typeof payload.favorite === "boolean") {
      handler(payload);
    }
  });
}
