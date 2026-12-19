import type {
  DataExchangeFailure,
  ImportPreview,
  JsonObject,
  NativePreviewAccentPalette,
  TagConflictPolicy,
} from "./backend";
import type { ColorFilter } from "./color-query";
import type { GalleryImage, GalleryMode } from "./virtual-gallery";
import type { SortDirection, SortField } from "./view-menu";

export interface Health extends JsonObject {
  status: string;
  apiVersion: string;
  catalogSchemaVersion: number;
  capabilities: string[];
  inferenceBackends?: Array<{
    id: string;
    name: string;
    hardwareAccelerated: boolean;
    available: boolean;
    reason?: string;
  }>;
  modelDiagnostics?: {
    invalidPackageCount: number;
  };
}

export interface WindowsMlCatalogProvider {
  name: string;
  version: string;
  packageFamilyName: string;
  readyState: "ready" | "notReady" | "notPresent" | "unknown";
  certification: "certified" | "uncertified" | "unknown";
  error?: string | null;
}

export interface WindowsMlEpDevice {
  epName: string;
  epVendor: string;
  deviceType: "gpu" | "npu" | "cpu" | "unknown";
  deviceVendor: string;
}

export interface WindowsMlStatusResponse extends JsonObject {
  supported: boolean;
  hardwareAccelerated: boolean;
  activeProvider: string | null;
  summary: string;
  error: string | null;
  catalogProviders: WindowsMlCatalogProvider[];
  epDevices: WindowsMlEpDevice[];
  inferenceBackends?: Health["inferenceBackends"];
}

export interface Collection {
  id: string;
  name: string;
  createdAt: number;
  updatedAt: number;
  imageCount: number;
  coverImageId: string | null;
  automaticCoverImageId?: string | null;
  hasExplicitCover?: boolean;
}

export interface CollectionsResponse extends JsonObject {
  collections: Collection[];
}

export interface SavedQueryItem {
  id: string;
  name: string;
  queryVersion: number;
  query: { collectionId: string | null; draft: unknown };
  createdAt: number;
  updatedAt: number;
}
export interface SavedQueriesResponse extends JsonObject { savedQueries: SavedQueryItem[]; }
export interface SavedQueryResponse extends JsonObject { savedQuery: SavedQueryItem; }

export interface CollectionResponse extends JsonObject { collection: Collection; }
export interface DeleteCollectionResponse extends JsonObject {
  collectionId: string;
  removedImageCount: number;
  deletedSavedQueryCount: number;
  deletedImageCount: number;
}
export interface RemoveCollectionImagesResponse extends JsonObject {
  collectionId: string;
  requestedImageCount: number;
  removedImageCount: number;
  deletedImageCount: number;
}
export interface AddCollectionImagesResponse extends JsonObject {
  collectionId: string;
  requestedImageCount: number;
  addedImageCount: number;
}
export interface DeleteOriginalImagesResponse extends JsonObject {
  requestedImageCount: number;
  deletedFileCount: number;
  deletedImageCount: number;
  failedImageCount: number;
  complete: boolean;
  failures: Array<{ imageId: string; code: string }>;
}
export interface CopyOriginalImagesResponse extends JsonObject {
  requestedImageCount: number;
  copiedFileCount: number;
  failedImageCount: number;
  complete: boolean;
}
export type ImageSummary = GalleryImage;

export interface NativePreviewSession {
  viewerId: string;
  navigationImages: ImageSummary[];
  queue: ImageSummary[] | null;
  commonTagIds: Set<string> | null;
  collectionId: string | null;
  filters: AppliedFilters;
  nextCursor: string | null;
}

export interface ImageQueryResponse extends JsonObject {
  items: ImageSummary[];
  nextCursor: string | null;
  totalCount?: number;
}

export interface ImageAvailabilityCheckResponse extends JsonObject {
  items: Array<{
    imageId: string;
    availability: string;
  }>;
}

export interface ImportResponse extends JsonObject {
  imported: number;
  reused: number;
  failed: number;
  items: Array<{
    status: "imported" | "reused" | "failed";
    imageId?: string;
    displayName: string;
    code?: string;
    message?: string;
  }>;
}

export interface ImportFailure {
  displayName: string;
  code: string;
  recordNumber?: number;
  stage?: DataExchangeFailure["stage"];
  message?: string;
}

export type ImportFailureReport =
  | { message: string }
  | { items: ImportFailure[]; failedCount: number; importedCount?: number };

export interface TaggerpackImportReview {
  source: string;
  collectionId: string | null;
  preview: ImportPreview;
  overwriteHashes: Set<string>;
  conflictPolicy: TagConflictPolicy;
}

export type JobStatus = "queued" | "running" | "paused" | "succeeded" | "failed" | "cancelled";

export interface Job {
  id: string;
  type: string;
  status: JobStatus;
  completed: number;
  total: number;
  errorCode: string | null;
  errorMessage: string | null;
  payload: {
    imageCount?: number;
    standard?: "strict" | "variants";
    modelId?: string;
    revision?: string;
    selectedBackend?: string | null;
    unavailableBackends?: string[];
    batchSize?: number | null;
    timing?: {
      initializationMilliseconds: number | null;
      preprocessingMilliseconds: number;
      inferenceMilliseconds: number;
      persistenceMilliseconds: number;
      processedImages: number;
    };
    sourceName?: string;
    requiresRestart?: boolean;
  };
  updatedAt: number;
}

export interface JobsResponse extends JsonObject {
  jobs: Job[];
}

export interface JobResponse extends JsonObject {
  job: Job;
}

export interface InstalledModel {
  modelId: string;
  revision: string;
  tagCount: number;
  backendPreference: string[];
}

export interface ModelsResponse extends JsonObject {
  models: InstalledModel[];
}

export interface ModelInstallResponse extends JsonObject { job: Job; }

export interface ThumbnailItem {
  imageId: string;
  ready: boolean;
  mimeType: string | null;
  base64: string | null;
}

export interface ThumbnailsResponse extends JsonObject {
  items: ThumbnailItem[];
}

export interface StatisticsTagItem {
  imageId: string;
  effectiveTags: Array<{
    tagId: string;
    name: string;
    category: number;
  }>;
}

export interface StatisticsTagsResponse extends JsonObject {
  items: StatisticsTagItem[];
}

export type OrientationFilter = "" | "landscape" | "portrait" | "square";
export type BooleanFilter = "" | "true" | "false";
export type GeneratorFilter = "" | "a1111" | "comfyui" | "novelai" | "other";
export type AvailabilityFilter = "available" | "missing" | "permission_denied" | "corrupt";
export type DuplicateStatusFilter = "candidate" | "confirmed" | "ignored";
export type TagFilterKind = "required" | "any" | "excluded";
export type CollectionImportSource = "files" | "directories";
export type ColorScheme = "light" | "dark";
export type AccentPalette = NativePreviewAccentPalette;
export type ThumbnailProfile = "economy" | "balanced" | "quality";
export type DuplicateDetectionStandard = "strict" | "variants";

export interface LocalImportProgress {
  completed: number;
  total: number;
  imported: number;
  reused: number;
  failed: number;
  cancelling: boolean;
}

export interface UserStatisticsTagEntry {
  name: string;
  count: number;
  tagId?: string;
  category?: number;
}

export interface UserStatistics {
  schemaVersion: 2;
  imageCount: number;
  collectionCount: number;
  membershipCount: number;
  totalBytes: number;
  availableCount: number;
  unavailableCount: number;
  landscapeCount: number;
  portraitCount: number;
  squareCount: number;
  favoriteCount?: number;
  ratedCount?: number;
  highRatedCount?: number;
  notedCount?: number;
  aigcCount?: number;
  taggedCount?: number;
  untaggedCount?: number;
  recentImportsCount?: number;
  tagAssignmentCount: number;
  uniqueTagCount: number;
  tagSampledImageCount: number;
  formatDistribution: Array<{ name: string; count: number }>;
  ratingDistribution?: Array<{ name: string; count: number }>;
  characterDistribution: UserStatisticsTagEntry[];
  tagCloud: UserStatisticsTagEntry[];
  earliestImportedAt: number | null;
  latestImportedAt: number | null;
  updatedAt: number;
}

export interface UiMessage {
  id: number;
  kind: "notice" | "warning" | "error";
  text: string;
  values?: (string | number)[];
}

export interface ImageContextMenu {
  image: ImageSummary;
  x: number;
  y: number;
}
export interface RemoveFromIndexResponse extends JsonObject {
  requestedImageCount: number;
  removedImageCount: number;
  originalFilesPreserved: boolean;
}

export interface PhysicalDeleteConfirmation {
  imageIds: string[];
  scopeLabel: string;
  sampleNames: string[];
}

export type CollectionTransferAction = "copy" | "move";
export type CollectionTransferMode = "existing" | "new";
export type CollectionSort = "createdAt" | "name" | "imageCount" | "custom";

export interface SelectedTag {
  tagId: string;
  name: string;
  category: number;
}

export interface ImageGenerationMetadata {
  generator: "a1111" | "comfyui" | "novelai" | "other";
  positivePrompt: string;
  negativePrompt: string;
  modelName: string;
  sampler: string;
  seed: string;
  steps: number | null;
  cfgScale: number | null;
  rawJson: string;
  updatedAt: number;
}

export interface FilterDraft {
  filename: string;
  minimumWidth: string;
  maximumWidth: string;
  minimumHeight: string;
  maximumHeight: string;
  sortField: SortField;
  sortDirection: SortDirection;
  orientation: OrientationFilter;
  hasAlpha: BooleanFilter;
  animated: BooleanFilter;
  favorite: BooleanFilter;
  minimumRating: string;
  hasNote: BooleanFilter;
  hasGenerationMetadata: BooleanFilter;
  generator: GeneratorFilter;
  modifiedFrom: string;
  modifiedThrough: string;
  colorBuckets: number[];
  colors?: ColorFilter;
  minimumLightness: string;
  customColor: string;
  colorTolerance: string;
  maximumLightness: string;
  minimumSaturation: string;
  maximumSaturation: string;
  minimumTransparentRatio: string;
  availability: AvailabilityFilter[];
  duplicateStatuses: DuplicateStatusFilter[];
  requiredTags: SelectedTag[];
  anyTags: SelectedTag[];
  excludedTags: SelectedTag[];
}

export interface AppliedFilters {
  filename: string;
  minimumWidth?: number;
  maximumWidth?: number;
  minimumHeight?: number;
  maximumHeight?: number;
  sortField: SortField;
  sortDirection: SortDirection;
  orientation?: Exclude<OrientationFilter, "">;
  hasAlpha?: boolean;
  animated?: boolean;
  favorite?: boolean;
  minimumRating?: number;
  maximumRating?: number;
  hasNote?: boolean;
  hasGenerationMetadata?: boolean;
  generator?: Exclude<GeneratorFilter, "">;
  modifiedAfter?: number;
  modifiedBefore?: number;
  colorBuckets: number[];
  colors?: ColorFilter;
  minimumLightness?: number;
  colorSimilarity?: { rgb: number; tolerance: number };
  maximumLightness?: number;
  minimumSaturation?: number;
  maximumSaturation?: number;
  minimumTransparentRatio?: number;
  availability: AvailabilityFilter[];
  duplicateStatuses: DuplicateStatusFilter[];
  requiredTagIds: string[];
  anyTagIds: string[];
  excludedTagIds: string[];
}

export interface BrowserSession {
  draft: FilterDraft;
  appliedDraft: FilterDraft;
  applied: AppliedFilters;
  images: ImageSummary[];
  totalCount: number | null;
  nextCursor: string | null;
  firstPageLoaded: boolean;
  selectedImage: ImageSummary | null;
  selectedImageIds: Set<string>;
  selectedImageDetails: Record<string, ImageSummary>;
  galleryMode: GalleryMode;
  galleryScale: number;
  gridColumns: 6 | 10 | 16;
  scrollTop: number;
}

export type GalleryRoute =
  | { kind: "collections" }
  | { kind: "browser"; collectionId: string };
