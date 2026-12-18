import { cloneColors, colorTermKey, emptyColors, isColorFilter, type ColorFilter } from "./color-query";
import type {
  AppliedFilters,
  FilterDraft,
  JobStatus,
  SelectedTag,
  UserStatistics,
} from "./app-types";
import type { JsonObject } from "./backend";
import type { SortField } from "./view-menu";

export const pageSize = 60;
// A 16-column grid can render and prefetch several hundred cards at once.
export const thumbnailCacheLimit = 1536;
export const colorBucketOptions = [
  [0, "红", "#d65353"], [1, "橙", "#d77d43"], [2, "黄", "#c5a83c"],
  [3, "黄绿", "#88a842"], [4, "绿", "#43a160"], [5, "青绿", "#3e9b86"],
  [6, "青", "#3c9da8"], [7, "天蓝", "#448bb7"], [8, "蓝", "#526fc0"],
  [9, "紫", "#765dba"], [10, "洋红", "#a653a8"], [11, "粉红", "#c9527c"],
  [12, "中性", "#8c9093"],
] as const;

export const defaultDraft: FilterDraft = {
  filename: "",
  minimumWidth: "",
  maximumWidth: "",
  minimumHeight: "",
  maximumHeight: "",
  sortField: "importedAt",
  sortDirection: "desc",
  orientation: "",
  hasAlpha: "",
  animated: "",
  favorite: "",
  minimumRating: "",
  hasNote: "",
  hasGenerationMetadata: "",
  generator: "",
  modifiedFrom: "",
  modifiedThrough: "",
  colorBuckets: [],
  colors: emptyColors(),
  minimumLightness: "",
  customColor: "",
  colorTolerance: "10",
  maximumLightness: "",
  minimumSaturation: "",
  maximumSaturation: "",
  minimumTransparentRatio: "",
  availability: [],
  duplicateStatuses: [],
  requiredTags: [],
  anyTags: [],
  excludedTags: [],
};

export const defaultFilters: AppliedFilters = {
  filename: "",
  sortField: "importedAt",
  sortDirection: "desc",
  colorBuckets: [],
  colors: emptyColors(),
  availability: [],
  duplicateStatuses: [],
  requiredTagIds: [],
  anyTagIds: [],
  excludedTagIds: [],
};

export const isRecord = (value: unknown): value is Record<string, unknown> =>
  typeof value === "object" && value !== null && !Array.isArray(value);

const isDistribution = (value: unknown): value is Array<{ name: string; count: number }> =>
  Array.isArray(value) && value.every((item) => isRecord(item) &&
    typeof item.name === "string" && typeof item.count === "number" &&
    Number.isSafeInteger(item.count) && item.count >= 0);

export const loadUserStatistics = (): UserStatistics | null => {
  try {
    const value: unknown = JSON.parse(window.localStorage.getItem("tagger-user-statistics-v2") ?? "null");
    if (!isRecord(value) || value.schemaVersion !== 2) return null;
    const counts = ["imageCount", "collectionCount", "membershipCount", "totalBytes",
      "availableCount", "unavailableCount", "landscapeCount", "portraitCount", "squareCount",
      "tagAssignmentCount", "uniqueTagCount", "tagSampledImageCount"];
    if (!counts.every((key) => Number.isSafeInteger(value[key]) && (value[key] as number) >= 0)) return null;
    if (!isDistribution(value.formatDistribution) || !isDistribution(value.characterDistribution) ||
        !isDistribution(value.tagCloud) || typeof value.updatedAt !== "number" ||
        !(value.earliestImportedAt === null || typeof value.earliestImportedAt === "number") ||
        !(value.latestImportedAt === null || typeof value.latestImportedAt === "number")) return null;
    return value as unknown as UserStatistics;
  } catch {
    return null;
  }
};

const isStringArray = (value: unknown): value is string[] =>
  Array.isArray(value) && value.every((item) => typeof item === "string");

const isSelectedTagArray = (value: unknown): value is SelectedTag[] =>
  Array.isArray(value) && value.every((item) => isRecord(item) &&
    typeof item.tagId === "string" && typeof item.name === "string" &&
    typeof item.category === "number" && Number.isInteger(item.category));

export const isFilterDraft = (value: unknown): value is FilterDraft => {
  if (!isRecord(value)) return false;
  const stringFields = ["filename", "minimumWidth", "maximumWidth", "minimumHeight",
    "maximumHeight", "sortField", "sortDirection", "orientation", "hasAlpha",
    "animated", "modifiedFrom", "modifiedThrough", "minimumLightness",
    "maximumLightness", "minimumSaturation", "maximumSaturation",
    "minimumTransparentRatio"];
  if (!stringFields.every((field) => typeof value[field] === "string")) return false;
  if (value.customColor !== undefined && typeof value.customColor !== "string") return false;
  if (value.colorTolerance !== undefined && typeof value.colorTolerance !== "string") return false;
  if (value.colors !== undefined && !isColorFilter(value.colors)) return false;
  if (value.favorite !== undefined && !["", "true", "false"].includes(value.favorite as string)) return false;
  if (value.hasNote !== undefined && !["", "true", "false"].includes(value.hasNote as string)) return false;
  if (value.minimumRating !== undefined && !["", "1", "2", "3", "4", "5"].includes(value.minimumRating as string)) return false;
  if (value.hasGenerationMetadata !== undefined && !["", "true", "false"].includes(value.hasGenerationMetadata as string)) return false;
  if (value.generator !== undefined && !["", "a1111", "comfyui", "novelai", "other"].includes(value.generator as string)) return false;
  const sortFields = ["importedAt", "modifiedAt", "filename", "width", "height", "fileSize", "hue", "lightness", "random", "colorSimilarity", "colorWeight"];
  const orientations = ["", "landscape", "portrait", "square"];
  const booleans = ["", "true", "false"];
  const availability = ["available", "missing", "permission_denied", "corrupt"];
  const duplicateStatuses = ["candidate", "confirmed", "ignored"];
  return sortFields.includes(value.sortField as string) &&
    ["asc", "desc"].includes(value.sortDirection as string) &&
    orientations.includes(value.orientation as string) &&
    booleans.includes(value.hasAlpha as string) && booleans.includes(value.animated as string) &&
    Array.isArray(value.colorBuckets) && value.colorBuckets.every((item) => Number.isInteger(item) && (item as number) >= 0 && (item as number) <= 12) &&
    isStringArray(value.availability) && value.availability.every((item) => availability.includes(item)) &&
    isStringArray(value.duplicateStatuses) && value.duplicateStatuses.every((item) => duplicateStatuses.includes(item)) &&
    isSelectedTagArray(value.requiredTags) && isSelectedTagArray(value.anyTags) &&
    isSelectedTagArray(value.excludedTags);
};

export const cloneFilterDraft = (draft: FilterDraft): FilterDraft => ({
  ...draft,
  favorite: draft.favorite ?? "",
  minimumRating: draft.minimumRating ?? "",
  hasNote: draft.hasNote ?? "",
  hasGenerationMetadata: draft.hasGenerationMetadata ?? "",
  generator: draft.generator ?? "",
  customColor: "",
  colorTolerance: "10",
  colorBuckets: [],
  colors: draftColors(draft),
  sortField: hasPositiveColors(draftColors(draft)) && !isColorSort(draft.sortField) ? "colorWeight" : isColorSort(draft.sortField) && !hasPositiveColors(draftColors(draft)) ? "importedAt" : draft.sortField,
  availability: [...draft.availability],
  duplicateStatuses: [...draft.duplicateStatuses],
  requiredTags: draft.requiredTags.map((tag) => ({ ...tag })),
  anyTags: draft.anyTags.map((tag) => ({ ...tag })),
  excludedTags: draft.excludedTags.map((tag) => ({ ...tag })),
});

export const cloneAppliedFilters = (filters: AppliedFilters): AppliedFilters => ({
  ...filters,
  colorSimilarity: filters.colorSimilarity ? { ...filters.colorSimilarity } : undefined,
  colors: cloneColors(filters.colors ?? emptyColors()),
  colorBuckets: [...filters.colorBuckets],
  availability: [...filters.availability],
  duplicateStatuses: [...filters.duplicateStatuses],
  requiredTagIds: [...filters.requiredTagIds],
  anyTagIds: [...filters.anyTagIds],
  excludedTagIds: [...filters.excludedTagIds],
});

const parseDimension = (value: string, label: string): number | undefined => {
  const trimmed = value.trim();
  if (trimmed === "") return undefined;
  const parsed = Number(trimmed);
  if (!Number.isSafeInteger(parsed) || parsed <= 0) {
    throw new Error(`${label}必须是正整数`);
  }
  return parsed;
};

const parseLocalDate = (value: string, label: string): number | undefined => {
  if (!value) return undefined;
  const timestamp = new Date(`${value}T00:00:00`).getTime();
  if (!Number.isFinite(timestamp)) throw new Error(`${label}格式需要使用有效日期`);
  return timestamp;
};

const parsePercent = (value: string, label: string): number | undefined => {
  const trimmed = value.trim();
  if (trimmed === "") return undefined;
  const parsed = Number(trimmed);
  if (!Number.isFinite(parsed) || parsed < 0 || parsed > 100) {
    throw new Error(`${label}必须在 0 到 100 之间`);
  }
  return parsed / 100;
};

const parseHexColor = (value: string): number | undefined => {
  const trimmed = value.trim();
  if (!trimmed) return undefined;
  if (!/^#?[0-9a-f]{6}$/i.test(trimmed)) throw new Error("自定义颜色需要使用 6 位十六进制值");
  return Number.parseInt(trimmed.replace(/^#/, ""), 16);
};

export const draftColors = (draft: FilterDraft): ColorFilter => {
  const colors = cloneColors(draft.colors ?? emptyColors());
  // Upgrade saved legacy queries to the current conjunctive color model.
  // Legacy excluded colors ("none") are dropped rather than inverted into
  // required ("all") matches.
  colors.all.push(...colors.any);
  colors.any = [];
  colors.none = [];
  colors.all.push(...draft.colorBuckets.map((bucket) => ({ bucket })));
  const rgb = parseHexColor(draft.customColor ?? "");
  if (rgb !== undefined) colors.all.push({ rgb, tolerance: parsePercent(draft.colorTolerance ?? "10", "颜色容差") ?? 0.1 });
  colors.all = [...new Map(colors.all.map((term) => [colorTermKey(term), term])).values()];
  if (!isColorFilter(colors)) throw new Error("颜色条件无效，最多允许 24 项");
  return colors;
};

export const hasPositiveColors = (colors?: ColorFilter) => Boolean(colors && (colors.all.length || colors.any.length));
export const isColorSort = (field: SortField) => field === "colorSimilarity" || field === "colorWeight";

export const normalizeFilters = (draft: FilterDraft): AppliedFilters => {
  const modifiedFrom = parseLocalDate(draft.modifiedFrom, "修改日期起点");
  const modifiedThrough = parseLocalDate(draft.modifiedThrough, "修改日期终点");
  const modifiedBefore = modifiedThrough === undefined
    ? undefined
    : new Date(`${draft.modifiedThrough}T00:00:00`).setDate(
        new Date(`${draft.modifiedThrough}T00:00:00`).getDate() + 1,
      );
  const colors = draftColors(draft);
  const filters: AppliedFilters = {
    filename: draft.filename.trim().toLocaleLowerCase(),
    minimumWidth: parseDimension(draft.minimumWidth, "最小宽度"),
    maximumWidth: parseDimension(draft.maximumWidth, "最大宽度"),
    minimumHeight: parseDimension(draft.minimumHeight, "最小高度"),
    maximumHeight: parseDimension(draft.maximumHeight, "最大高度"),
    sortField: hasPositiveColors(colors) && !isColorSort(draft.sortField) ? "colorWeight" : isColorSort(draft.sortField) && !hasPositiveColors(colors) ? "importedAt" : draft.sortField,
    sortDirection: draft.sortDirection,
    orientation: draft.orientation || undefined,
    hasAlpha: draft.hasAlpha === "" ? undefined : draft.hasAlpha === "true",
    animated: draft.animated === "" ? undefined : draft.animated === "true",
    favorite: (draft.favorite ?? "") === "" ? undefined : draft.favorite === "true",
    minimumRating: (draft.minimumRating ?? "") === "" ? undefined : Number(draft.minimumRating),
    hasNote: (draft.hasNote ?? "") === "" ? undefined : draft.hasNote === "true",
    hasGenerationMetadata: (draft.hasGenerationMetadata ?? "") === "" ? undefined : draft.hasGenerationMetadata === "true",
    generator: draft.generator || undefined,
    modifiedAfter: modifiedFrom === undefined ? undefined : modifiedFrom - 1,
    modifiedBefore,
    colorBuckets: [],
    colors,
    minimumLightness: parsePercent(draft.minimumLightness, "最低明度"),
    maximumLightness: parsePercent(draft.maximumLightness, "最高明度"),
    minimumSaturation: parsePercent(draft.minimumSaturation, "最低饱和度"),
    maximumSaturation: parsePercent(draft.maximumSaturation, "最高饱和度"),
    minimumTransparentRatio: parsePercent(draft.minimumTransparentRatio, "最低透明比例"),
    availability: [...draft.availability].sort(),
    duplicateStatuses: [...draft.duplicateStatuses].sort(),
    requiredTagIds: draft.requiredTags.map((tag) => tag.tagId),
    anyTagIds: draft.anyTags.map((tag) => tag.tagId),
    excludedTagIds: draft.excludedTags.map((tag) => tag.tagId),
  };
  if (
    modifiedFrom !== undefined &&
    modifiedBefore !== undefined &&
    modifiedFrom >= modifiedBefore
  ) {
    throw new Error("请将修改日期起点调整至终点之前");
  }
  if (filters.minimumLightness !== undefined && filters.maximumLightness !== undefined &&
      filters.minimumLightness > filters.maximumLightness) throw new Error("请将最低明度调整至最高明度范围内");
  if (filters.minimumSaturation !== undefined && filters.maximumSaturation !== undefined &&
      filters.minimumSaturation > filters.maximumSaturation) throw new Error("请将最低饱和度调整至最高饱和度范围内");
  if (
    filters.minimumWidth !== undefined &&
    filters.maximumWidth !== undefined &&
    filters.minimumWidth > filters.maximumWidth
  ) {
    throw new Error("请将最小宽度调整至最大宽度范围内");
  }
  if (
    filters.minimumHeight !== undefined &&
    filters.maximumHeight !== undefined &&
    filters.minimumHeight > filters.maximumHeight
  ) {
    throw new Error("请将最小高度调整至最大高度范围内");
  }
  return filters;
};

export const imageQuery = (
  collectionId: string | null,
  filters: AppliedFilters,
  cursor?: string,
  limit = pageSize,
): JsonObject => ({
  schemaVersion: 1,
  query: {
    ...(collectionId ? { collectionId } : {}),
    ...(filters.filename
      ? {
          filename: {
            match: "substring",
            value: filters.filename,
            extensions: [],
          },
        }
      : {}),
    ...(filters.minimumWidth !== undefined ? { minimumWidth: filters.minimumWidth } : {}),
    ...(filters.maximumWidth !== undefined ? { maximumWidth: filters.maximumWidth } : {}),
    ...(filters.minimumHeight !== undefined ? { minimumHeight: filters.minimumHeight } : {}),
    ...(filters.maximumHeight !== undefined ? { maximumHeight: filters.maximumHeight } : {}),
    ...(filters.orientation ? { orientation: filters.orientation } : {}),
    ...(filters.hasAlpha !== undefined ? { hasAlpha: filters.hasAlpha } : {}),
    ...(filters.animated !== undefined ? { animated: filters.animated } : {}),
    ...(filters.favorite !== undefined ? { favorite: filters.favorite } : {}),
    ...(filters.minimumRating !== undefined ? { minimumRating: filters.minimumRating } : {}),
    ...(filters.maximumRating !== undefined ? { maximumRating: filters.maximumRating } : {}),
    ...(filters.hasNote !== undefined ? { hasNote: filters.hasNote } : {}),
    ...(filters.hasGenerationMetadata !== undefined ? { hasGenerationMetadata: filters.hasGenerationMetadata } : {}),
    ...(filters.generator ? { generator: filters.generator } : {}),
    ...(filters.modifiedAfter !== undefined ? { modifiedAfter: filters.modifiedAfter } : {}),
    ...(filters.modifiedBefore !== undefined ? { modifiedBefore: filters.modifiedBefore } : {}),
    ...(filters.colorBuckets.length > 0 ? { colorBuckets: filters.colorBuckets } : {}),
    ...(filters.colorSimilarity ? { colorSimilarity: filters.colorSimilarity } : {}),
    ...(filters.colors ? { colors: filters.colors } : {}),
    ...(filters.minimumLightness !== undefined ? { minimumLightness: filters.minimumLightness } : {}),
    ...(filters.maximumLightness !== undefined ? { maximumLightness: filters.maximumLightness } : {}),
    ...(filters.minimumSaturation !== undefined ? { minimumSaturation: filters.minimumSaturation } : {}),
    ...(filters.maximumSaturation !== undefined ? { maximumSaturation: filters.maximumSaturation } : {}),
    ...(filters.minimumTransparentRatio !== undefined ? { minimumTransparentRatio: filters.minimumTransparentRatio } : {}),
    ...(filters.availability.length > 0 ? { availability: filters.availability } : {}),
    ...(filters.duplicateStatuses.length > 0
      ? { duplicateStatuses: filters.duplicateStatuses }
      : {}),
    ...(filters.requiredTagIds.length > 0 || filters.anyTagIds.length > 0 || filters.excludedTagIds.length > 0
      ? {
          tags: {
            all: filters.requiredTagIds,
            any: filters.anyTagIds,
            none: filters.excludedTagIds,
            sources: [],
          },
        }
      : {}),
    sort: { field: filters.sortField, direction: filters.sortDirection },
    limit,
  },
  ...(cursor ? { cursor } : {}),
});

export const hasAppliedTagFilters = (filters: AppliedFilters): boolean =>
  filters.requiredTagIds.length > 0 ||
  filters.anyTagIds.length > 0 ||
  filters.excludedTagIds.length > 0;

export const formatBytes = (bytes: number | null): string => {
  if (bytes === null) return "—";
  const units = ["B", "KiB", "MiB", "GiB", "TiB"];
  let value = bytes;
  let unit = 0;
  while (value >= 1024 && unit < units.length - 1) {
    value /= 1024;
    unit += 1;
  }
  return `${unit === 0 ? value.toFixed(0) : value.toFixed(value >= 100 ? 0 : 1)} ${units[unit]}`;
};

export const batchesOf = <T,>(items: T[], size: number): T[][] =>
  Array.from({ length: Math.ceil(items.length / size) }, (_, index) =>
    items.slice(index * size, (index + 1) * size));

export const statusText: Record<JobStatus, string> = {
  queued: "等待中",
  running: "运行中",
  paused: "已暂停",
  succeeded: "已完成",
  failed: "失败",
  cancelled: "已取消",
};
