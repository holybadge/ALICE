import { colorBuckets, colorGroups } from "./color-query";
import { useUiText } from "./ui-text";
import { colorBucketOptions } from "./filter-model";
import type { AppliedFilters, FilterDraft } from "./app-types";

export function countAppliedFilters(filters: AppliedFilters): number {
  return [filters.filename, filters.minimumWidth, filters.maximumWidth, filters.minimumHeight,
    filters.maximumHeight, filters.orientation, filters.hasAlpha, filters.animated,
    filters.favorite, filters.minimumRating, filters.maximumRating, filters.hasNote,
    filters.hasGenerationMetadata, filters.generator,
    filters.modifiedAfter, filters.modifiedBefore, filters.minimumLightness, filters.maximumLightness,
    filters.minimumSaturation, filters.maximumSaturation, filters.minimumTransparentRatio]
    .filter((value) => value !== undefined && value !== "").length + filters.colorBuckets.length +
    (filters.colorSimilarity ? 1 : 0) +
    colorGroups.reduce((count, [group]) => count + (filters.colors?.[group].length ?? 0), 0) +
    filters.availability.length + filters.duplicateStatuses.length + filters.requiredTagIds.length +
    filters.anyTagIds.length + filters.excludedTagIds.length;
}

export function useAppliedFilterSummaries(
  filters: AppliedFilters,
  appliedDraft: FilterDraft,
  formatTagName: (name: string) => string = (name) => name,
): Array<{ key: string; label: string }> {
  const t = useUiText();
  const tagNames = new Map([...appliedDraft.requiredTags, ...appliedDraft.anyTags, ...appliedDraft.excludedTags]
    .map((tag) => [tag.tagId, formatTagName(tag.name)]));
  const summaries: Array<{ key: string; label: string }> = [];
  filters.requiredTagIds.forEach((id) => summaries.push({ key: `required:${id}`, label: t("标签 {0}", tagNames.get(id) ?? id) }));
  filters.anyTagIds.forEach((id) => summaries.push({ key: `any:${id}`, label: t("任一 {0}", tagNames.get(id) ?? id) }));
  filters.excludedTagIds.forEach((id) => summaries.push({ key: `excluded:${id}`, label: t("排除 {0}", tagNames.get(id) ?? id) }));
  if (filters.filename) summaries.push({ key: "filename", label: t("文件名 {0}", filters.filename) });
  if (filters.orientation) summaries.push({ key: "orientation", label: t({ landscape: "横向", portrait: "纵向", square: "方形" }[filters.orientation]) });
  if (filters.minimumWidth) summaries.push({ key: "minimumWidth", label: t("宽 ≥{0}px", filters.minimumWidth) });
  if (filters.maximumWidth) summaries.push({ key: "maximumWidth", label: t("宽 ≤{0}px", filters.maximumWidth) });
  if (filters.minimumHeight) summaries.push({ key: "minimumHeight", label: t("高 ≥{0}px", filters.minimumHeight) });
  if (filters.maximumHeight) summaries.push({ key: "maximumHeight", label: t("高 ≤{0}px", filters.maximumHeight) });
  if (filters.modifiedAfter) summaries.push({ key: "modifiedAfter", label: t("修改于 {0} 后", new Date(filters.modifiedAfter).toLocaleDateString()) });
  if (filters.modifiedBefore) summaries.push({ key: "modifiedBefore", label: t("修改于 {0} 前", new Date(filters.modifiedBefore).toLocaleDateString()) });
  filters.availability.forEach((value) => summaries.push({ key: `availability:${value}`, label: t({ available: "可用", missing: "文件缺失", permission_denied: "权限待确认", corrupt: "文件损坏" }[value]) }));
  filters.duplicateStatuses.forEach((value) => summaries.push({ key: `duplicate:${value}`, label: t({ candidate: "重复待审核", confirmed: "重复已确认", ignored: "重复已忽略" }[value]) }));
  if (filters.hasAlpha !== undefined) summaries.push({ key: "hasAlpha", label: filters.hasAlpha ? t("含透明") : t("无透明") });
  if (filters.animated !== undefined) summaries.push({ key: "animated", label: filters.animated ? t("动态图") : t("静态图") });
  if (filters.favorite !== undefined) summaries.push({ key: "favorite", label: filters.favorite ? t("已收藏") : t("未收藏") });
  if (filters.minimumRating !== undefined) summaries.push({ key: "minimumRating", label: t("评分 ≥{0}★", filters.minimumRating) });
  if (filters.maximumRating !== undefined) summaries.push({ key: "maximumRating", label: t("评分 ≤{0}★", filters.maximumRating) });
  if (filters.hasNote !== undefined) summaries.push({ key: "hasNote", label: filters.hasNote ? t("含备注") : t("无备注") });
  if (filters.hasGenerationMetadata !== undefined) summaries.push({ key: "hasGenerationMetadata", label: filters.hasGenerationMetadata ? t("含生成参数") : t("无生成参数") });
  if (filters.generator) summaries.push({ key: "generator", label: t("生成器 {0}", { a1111: "A1111 / Forge", comfyui: "ComfyUI", novelai: "NovelAI", other: t("其他") }[filters.generator]) });
  filters.colorBuckets.forEach((value) => {
    const label = colorBucketOptions.find(([bucket]) => bucket === value)?.[1];
    summaries.push({ key: `color:${value}`, label: label ? t(label) : t("颜色 {0}", value) });
  });
  if (filters.colorSimilarity) summaries.push({ key: "colorSimilarity", label: t("近似 #{0}（容差 {1}%）", filters.colorSimilarity.rgb.toString(16).padStart(6, "0").toUpperCase(), Math.round(filters.colorSimilarity.tolerance * 100)) });
  if (filters.minimumLightness !== undefined) summaries.push({ key: "minimumLightness", label: t("明度 ≥{0}%", Math.round(filters.minimumLightness * 100)) });
  if (filters.maximumLightness !== undefined) summaries.push({ key: "maximumLightness", label: t("明度 ≤{0}%", Math.round(filters.maximumLightness * 100)) });
  if (filters.minimumSaturation !== undefined) summaries.push({ key: "minimumSaturation", label: t("饱和 ≥{0}%", Math.round(filters.minimumSaturation * 100)) });
  if (filters.maximumSaturation !== undefined) summaries.push({ key: "maximumSaturation", label: t("饱和 ≤{0}%", Math.round(filters.maximumSaturation * 100)) });
  if (filters.minimumTransparentRatio !== undefined) summaries.push({ key: "minimumTransparentRatio", label: t("透明 ≥{0}%", Math.round(filters.minimumTransparentRatio * 100)) });
  colorGroups.forEach(([group, label]) => filters.colors?.[group].forEach((term, index) => {
    const color = "bucket" in term
      ? t("{0}色系", t(colorBuckets[term.bucket][0]))
      : t("#{0}（容差 {1}%）", term.rgb.toString(16).padStart(6, "0").toUpperCase(), Math.round(term.tolerance * 100));
    summaries.push({ key: `colors:${group}/${index}`, label: `${t(label)} ${color}` });
  }));
  return summaries;
}
