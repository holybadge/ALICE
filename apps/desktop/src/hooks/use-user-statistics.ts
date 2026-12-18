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
      let favoriteCount = 0;
      let ratedCount = 0;
      let highRatedCount = 0;
      let notedCount = 0;
      let recentImportsCount = 0;
      const sevenDaysAgo = Date.now() - 7 * 24 * 60 * 60 * 1000;
      let earliestImportedAt: number | null = null;
      let latestImportedAt: number | null = null;
      const formatCounts = new Map<string, number>();
      const ratingCounts = new Map<number, number>();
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
          if (image.favorite) favoriteCount += 1;
          if (typeof image.rating === "number" && image.rating >= 1 && image.rating <= 5) {
            ratedCount += 1;
            if (image.rating >= 4) highRatedCount += 1;
            ratingCounts.set(image.rating, (ratingCounts.get(image.rating) ?? 0) + 1);
          }
          if (image.note && image.note.trim().length > 0) notedCount += 1;
          if (image.importedAt >= sevenDaysAgo) recentImportsCount += 1;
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

      let aigcCount = 0;
      try {
        const aigcResponse = await callBackend<ImageQueryResponse>(
          "images.query",
          imageQuery(null, { ...defaultFilters, hasGenerationMetadata: true }, undefined, 1),
        );
        aigcCount = aigcResponse.totalCount ?? aigcResponse.items.length;
      } catch {
        aigcCount = 0;
      }

      const uniqueTags = new Set<string>();
      const characterCounts = new Map<string, { count: number; tagId: string; category: number }>();
      const generalTagCounts = new Map<string, { count: number; tagId: string; category: number }>();
      let tagAssignmentCount = 0;
      let taggedCount = 0;
      let untaggedCount = 0;
      const tagBatches = batchesOf(tagSampleImageIds, 100);
      for (let offset = 0; offset < tagBatches.length; offset += 4) {
        const responses = await Promise.all(tagBatches.slice(offset, offset + 4).map((imageIds) =>
          callBackend<StatisticsTagsResponse>("images.tags.batchGet", { schemaVersion: 1, imageIds })));
        for (const response of responses) {
          for (const item of response.items) {
            if (item.effectiveTags.length > 0) taggedCount += 1;
            else untaggedCount += 1;
            tagAssignmentCount += item.effectiveTags.length;
            for (const tag of item.effectiveTags) {
              uniqueTags.add(tag.tagId);
              if (tag.category === 4) {
                const entry = characterCounts.get(tag.name);
                if (entry) entry.count += 1;
                else characterCounts.set(tag.name, { count: 1, tagId: tag.tagId, category: tag.category });
              } else if (tag.category !== 9) {
                const entry = generalTagCounts.get(tag.name);
                if (entry) entry.count += 1;
                else generalTagCounts.set(tag.name, { count: 1, tagId: tag.tagId, category: tag.category });
              }
            }
          }
        }
      }
      const topDistribution = (counts: Map<string, number>, limit: number) =>
        [...counts].map(([name, count]) => ({ name, count }))
          .sort((left, right) => right.count - left.count || left.name.localeCompare(right.name))
          .slice(0, limit);
      const topTagDistribution = (
        counts: Map<string, { count: number; tagId: string; category: number }>,
        limit: number,
      ) =>
        [...counts]
          .map(([name, entry]) => ({ name, count: entry.count, tagId: entry.tagId, category: entry.category }))
          .sort((left, right) => right.count - left.count || left.name.localeCompare(right.name))
          .slice(0, limit);
      const ratingDistribution = [5, 4, 3, 2, 1]
        .map((stars) => ({ name: `${stars}★`, count: ratingCounts.get(stars) ?? 0 }))
        .filter((item) => item.count > 0);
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
        favoriteCount,
        ratedCount,
        highRatedCount,
        notedCount,
        aigcCount,
        taggedCount,
        untaggedCount,
        recentImportsCount,
        tagAssignmentCount,
        uniqueTagCount: uniqueTags.size,
        tagSampledImageCount: tagSampleImageIds.length,
        formatDistribution: topDistribution(formatCounts, 8),
        ratingDistribution,
        characterDistribution: topTagDistribution(characterCounts, 12),
        tagCloud: topTagDistribution(generalTagCounts, 36),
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
