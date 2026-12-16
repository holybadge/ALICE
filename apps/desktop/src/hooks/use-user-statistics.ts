import { useState } from "react";
import { callBackend } from "../backend";
import type {
  Collection,
  ImageQueryResponse,
  StatisticsTagsResponse,
  UserStatistics,
} from "../app-types";
import { batchesOf, defaultFilters, imageQuery, loadUserStatistics } from "../filter-model";

interface UseUserStatisticsOptions {
  collections: Collection[];
  setError: (message: string | null) => void;
  setNotice: (message: string) => void;
}

export function useUserStatistics({
  collections,
  setError,
  setNotice,
}: UseUserStatisticsOptions) {
  const [userStatistics, setUserStatistics] = useState<UserStatistics | null>(loadUserStatistics);
  const [statisticsBusy, setStatisticsBusy] = useState(false);

  const refreshUserStatistics = async () => {
    setStatisticsBusy(true);
    setError(null);
    try {
      let cursor: string | undefined;
      let imageCount = 0;
      let totalBytes = 0;
      let availableCount = 0;
      let unavailableCount = 0;
      let landscapeCount = 0;
      let portraitCount = 0;
      let squareCount = 0;
      let earliestImportedAt: number | null = null;
      let latestImportedAt: number | null = null;
      const formatCounts = new Map<string, number>();
      const tagSampleImageIds: string[] = [];
      const tagSampleLimit = 10000;
      let pages = 0;
      do {
        const response = await callBackend<ImageQueryResponse>(
          "images.query",
          imageQuery(null, defaultFilters, cursor, 500),
        );
        imageCount += response.items.length;
        for (const image of response.items) {
          totalBytes += image.fileSize ?? 0;
          if (image.availability === "available") availableCount += 1;
          else unavailableCount += 1;
          if (image.width && image.height) {
            if (image.width === image.height) squareCount += 1;
            else if (image.width > image.height) landscapeCount += 1;
            else portraitCount += 1;
          }
          const format = image.mimeType ?? "unknown";
          formatCounts.set(format, (formatCounts.get(format) ?? 0) + 1);
          earliestImportedAt = earliestImportedAt === null
            ? image.importedAt : Math.min(earliestImportedAt, image.importedAt);
          latestImportedAt = latestImportedAt === null
            ? image.importedAt : Math.max(latestImportedAt, image.importedAt);
          if (tagSampleImageIds.length < tagSampleLimit) tagSampleImageIds.push(image.imageId);
        }
        cursor = response.nextCursor ?? undefined;
        pages += 1;
        if (pages > 1000) throw new Error("统计分页超过安全上限");
      } while (cursor);

      const uniqueTags = new Set<string>();
      const characterCounts = new Map<string, number>();
      const generalTagCounts = new Map<string, number>();
      let tagAssignmentCount = 0;
      const tagBatches = batchesOf(tagSampleImageIds, 100);
      for (let offset = 0; offset < tagBatches.length; offset += 4) {
        const responses = await Promise.all(tagBatches.slice(offset, offset + 4).map((imageIds) =>
          callBackend<StatisticsTagsResponse>("images.tags.batchGet", { schemaVersion: 1, imageIds })));
        for (const response of responses) {
          for (const item of response.items) {
            tagAssignmentCount += item.effectiveTags.length;
            for (const tag of item.effectiveTags) {
              uniqueTags.add(tag.tagId);
              if (tag.category === 4) {
                characterCounts.set(tag.name, (characterCounts.get(tag.name) ?? 0) + 1);
              } else if (tag.category !== 9) {
                generalTagCounts.set(tag.name, (generalTagCounts.get(tag.name) ?? 0) + 1);
              }
            }
          }
        }
      }
      const topDistribution = (counts: Map<string, number>, limit: number) =>
        [...counts].map(([name, count]) => ({ name, count }))
          .sort((left, right) => right.count - left.count || left.name.localeCompare(right.name))
          .slice(0, limit);
      const statistics: UserStatistics = {
        schemaVersion: 2,
        imageCount,
        collectionCount: collections.length,
        membershipCount: collections.reduce((sum, collection) => sum + collection.imageCount, 0),
        totalBytes,
        availableCount,
        unavailableCount,
        landscapeCount,
        portraitCount,
        squareCount,
        tagAssignmentCount,
        uniqueTagCount: uniqueTags.size,
        tagSampledImageCount: tagSampleImageIds.length,
        formatDistribution: topDistribution(formatCounts, 8),
        characterDistribution: topDistribution(characterCounts, 12),
        tagCloud: topDistribution(generalTagCounts, 36),
        earliestImportedAt,
        latestImportedAt,
        updatedAt: Date.now(),
      };
      window.localStorage.setItem("tagger-user-statistics-v2", JSON.stringify(statistics));
      setUserStatistics(statistics);
      setNotice("本地图库统计已更新。");
    } catch (reason) {
      setError(reason instanceof Error ? reason.message : String(reason));
    } finally {
      setStatisticsBusy(false);
    }
  };

  return { userStatistics, statisticsBusy, refreshUserStatistics };
}
