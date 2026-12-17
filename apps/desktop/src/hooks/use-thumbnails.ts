import { useCallback, useEffect, useRef, useState } from "react";
import {
  buildTaggerAssetThumbnailUrl,
  callBackend,
  canStreamBinaryThumbnails,
  createUuidV7,
} from "../backend";
import type { GalleryImage, GalleryMode } from "../virtual-gallery";
import type { PrimaryView } from "../sidebar";
import type { Collection, JobResponse, ThumbnailProfile, ThumbnailsResponse } from "../app-types";
import { batchesOf, thumbnailCacheLimit } from "../filter-model";
import { thumbnailStore } from "../thumbnail-store";

interface UseThumbnailsOptions {
  view: PrimaryView;
  collections: Collection[];
  galleryMode: GalleryMode;
  gridColumns: 6 | 10 | 16;
  setError: (message: string | null) => void;
}

export function useThumbnails({
  view,
  collections,
  galleryMode,
  gridColumns,
  setError,
}: UseThumbnailsOptions) {
  const [thumbnailProfile, setThumbnailProfile] = useState<ThumbnailProfile>(() => {
    const stored = window.localStorage.getItem("tagger-thumbnail-profile");
    return stored === "economy" || stored === "quality" ? stored : "balanced";
  });
  const thumbnailReads = useRef(new Set<string>());
  const thumbnailRequests = useRef(new Map<string, number>());
  const thumbnailProfileGeneration = useRef(0);
  const visibleImageIds = useRef<string[]>([]);
  const semanticImageIds = useRef<string[]>([]);
  const collectionCoverImageIds = useRef<string[]>([]);

  const effectiveThumbnailProfile: ThumbnailProfile =
    (view === "overview" || view === "browser") && galleryMode === "grid"
      ? gridColumns === 6 ? "quality" : gridColumns === 10 ? "balanced" : "economy"
      : galleryMode === "masonry"
        ? thumbnailProfile === "economy" ? "balanced" : "quality"
        : thumbnailProfile;

  const fetchThumbnails = useCallback(async (imageIds: string[], priority = 0, allowCreate = true) => {
    const generation = thumbnailProfileGeneration.current;
    const requestedProfile = effectiveThumbnailProfile;
    const streamBinary = canStreamBinaryThumbnails();
    const unread = imageIds.filter((id) => !thumbnailReads.current.has(id));
    if (unread.length === 0) return;
    for (const id of unread) thumbnailReads.current.add(id);
    try {
      for (let offset = 0; offset < unread.length; offset += 24) {
        const response = await callBackend<ThumbnailsResponse>("thumbnails.fetch", {
          schemaVersion: 1,
          imageIds: unread.slice(offset, offset + 24),
          profile: requestedProfile,
          encoding: streamBinary ? "none" : "base64",
        });
        if (generation !== thumbnailProfileGeneration.current) return;
        const ready: Record<string, string> = {};
        const missing: string[] = [];
        for (const item of response.items) {
          if (item.ready) {
            if (item.mimeType && item.base64) {
              ready[item.imageId] = `data:${item.mimeType};base64,${item.base64}`;
              thumbnailRequests.current.delete(item.imageId);
            } else if (streamBinary) {
              const binaryUrl = buildTaggerAssetThumbnailUrl(item.imageId, requestedProfile);
              if (binaryUrl) {
                ready[item.imageId] = binaryUrl;
                thumbnailRequests.current.delete(item.imageId);
              } else {
                missing.push(item.imageId);
              }
            } else {
              missing.push(item.imageId);
            }
          } else {
            missing.push(item.imageId);
          }
        }
        // Publish each IPC batch before waiting for generation jobs or later reads.
        if (Object.keys(ready).length > 0) {
          thumbnailStore.setBatch(ready, thumbnailCacheLimit, new Set([
            ...visibleImageIds.current,
            ...collectionCoverImageIds.current,
            ...semanticImageIds.current,
          ]));
        }
        const pending = allowCreate
          ? missing.filter((id) => (thumbnailRequests.current.get(id) ?? -1) < priority)
          : [];
        for (const batchIds of batchesOf(pending, 32)) {
          for (const id of batchIds) thumbnailRequests.current.set(id, priority);
          try {
            await callBackend<JobResponse>("thumbnails.create", {
              schemaVersion: 1,
              id: await createUuidV7(),
              imageIds: batchIds,
              priority,
              profile: requestedProfile,
              createdAt: Date.now(),
            });
          } catch (reason) {
            for (const id of batchIds) {
              if (thumbnailRequests.current.get(id) === priority) {
                thumbnailRequests.current.delete(id);
              }
            }
            throw reason;
          }
        }
      }
    } finally {
      if (generation === thumbnailProfileGeneration.current) {
        for (const id of unread) thumbnailReads.current.delete(id);
      }
    }
  }, [effectiveThumbnailProfile]);

  useEffect(() => {
    window.localStorage.setItem("tagger-thumbnail-profile", thumbnailProfile);
    thumbnailProfileGeneration.current += 1;
    thumbnailStore.clear();
    thumbnailReads.current.clear();
    thumbnailRequests.current.clear();
    const ids = [...new Set([
      ...visibleImageIds.current,
      ...collectionCoverImageIds.current,
    ])];
    if (ids.length > 0) {
      void fetchThumbnails(ids, 10).catch((reason: unknown) => {
        setError(reason instanceof Error ? reason.message : String(reason));
      });
    }
  }, [fetchThumbnails, setError, thumbnailProfile]);

  const handleVisibleImages = useCallback(
    (visible: GalleryImage[], prefetched: GalleryImage[]) => {
      const visibleIds = visible.map((image) => image.imageId);
      const prefetchIds = prefetched.map((image) => image.imageId);
      const ids = [...visibleIds, ...prefetchIds];
      visibleImageIds.current = ids;
      thumbnailStore.touch(ids);
      const uncachedAvailableVisible = visible
        .filter((image) => image.availability !== "missing" && !thumbnailStore.has(image.imageId))
        .map((image) => image.imageId);
      const uncachedMissingVisible = visible
        .filter((image) => image.availability === "missing" && !thumbnailStore.has(image.imageId))
        .map((image) => image.imageId);
      const uncachedAvailablePrefetch = prefetched
        .filter((image) => image.availability !== "missing" && !thumbnailStore.has(image.imageId))
        .map((image) => image.imageId);
      if (uncachedAvailableVisible.length > 0) {
        void fetchThumbnails(uncachedAvailableVisible, 10, true).catch((reason: unknown) => {
          setError(reason instanceof Error ? reason.message : String(reason));
        });
      }
      if (uncachedMissingVisible.length > 0) {
        void fetchThumbnails(uncachedMissingVisible, 10, false).catch(() => undefined);
      }
      if (uncachedAvailablePrefetch.length > 0) {
        void fetchThumbnails(uncachedAvailablePrefetch, 0, true).catch((reason: unknown) => {
          setError(reason instanceof Error ? reason.message : String(reason));
        });
      }
    },
    [fetchThumbnails, setError],
  );

  useEffect(() => {
    const ids = [...new Set(collections.flatMap((collection) =>
      collection.coverImageId ? [collection.coverImageId] : []))];
    collectionCoverImageIds.current = ids;
    const uncached = ids.filter((id) => !thumbnailStore.has(id));
    if (uncached.length > 0) {
      void fetchThumbnails(uncached).catch((reason: unknown) => {
        setError(reason instanceof Error ? reason.message : String(reason));
      });
    }
  }, [collections, fetchThumbnails, setError]);

  useEffect(() => {
    if (collectionCoverImageIds.current.length === 0) return;
    let cancelled = false;
    const timers: number[] = [];
    const retryMissingCovers = () => {
      if (cancelled) return;
      const missing = collectionCoverImageIds.current.filter((id) => !thumbnailStore.has(id));
      if (missing.length > 0) {
        void fetchThumbnails(missing).catch((reason: unknown) => {
          setError(reason instanceof Error ? reason.message : String(reason));
        });
      }
    };
    retryMissingCovers();
    for (const delay of [300, 900, 2000, 4000]) {
      timers.push(window.setTimeout(retryMissingCovers, delay));
    }
    return () => {
      cancelled = true;
      for (const timer of timers) window.clearTimeout(timer);
    };
  }, [collections, fetchThumbnails, setError]);

  // Retry cold thumbnails outside the virtual gallery, including cover previews.
  const watchThumbnails = useCallback((imageIds: string[], onTimeout: () => void) => {
    const ids = [...new Set(imageIds)];
    let cancelled = false;
    let timer: number | undefined;
    const missing = () => ids.filter((id) => !thumbnailStore.has(id));
    // A fast worker can finish while thumbnailReads still owns the batch.
    // Retry only uncached IDs, without queuing duplicate jobs at the same priority.
    const delays = [250, 600, 1200, 2500, 5000, 10000, 10000];
    const load = async (attempt: number) => {
      const pending = missing();
      if (cancelled || pending.length === 0) return;
      try {
        await fetchThumbnails(pending, 2);
      } catch (reason) {
        if (!cancelled && attempt === delays.length) setError(reason instanceof Error ? reason.message : String(reason));
      }
      if (cancelled || missing().length === 0) return;
      if (attempt < delays.length) {
        timer = window.setTimeout(() => void load(attempt + 1), delays[attempt]);
      } else {
        // Permit an explicit result refresh to resubmit failed jobs.
        for (const id of missing()) {
          if (thumbnailRequests.current.get(id) === 2) thumbnailRequests.current.delete(id);
        }
        onTimeout();
      }
    };
    void load(0);
    return () => {
      cancelled = true;
      window.clearTimeout(timer);
    };
  }, [fetchThumbnails, setError]);

  const watchSemanticThumbnails = useCallback((ids: string[], onTimeout: () => void) => {
    semanticImageIds.current = ids;
    const stop = watchThumbnails(ids, onTimeout);
    return () => {
      stop();
      if (semanticImageIds.current === ids) semanticImageIds.current = [];
    };
  }, [watchThumbnails]);
  const watchCoverThumbnail = useCallback((imageId: string) =>
    watchThumbnails([imageId], () => setError("无法加载封面预览，请检查原文件。")), [setError, watchThumbnails]);

  const refreshPendingThumbnails = useCallback(() => {
    const ids = [...new Set([
      ...visibleImageIds.current,
      ...collectionCoverImageIds.current,
      ...semanticImageIds.current,
    ])].filter((id) => !thumbnailStore.has(id));
    if (ids.length > 0) void fetchThumbnails(ids, 0, false).catch((reason: unknown) => {
      setError(reason instanceof Error ? reason.message : String(reason));
    });
  }, [fetchThumbnails, setError]);

  const resetThumbnails = useCallback(() => {
    thumbnailProfileGeneration.current += 1;
    thumbnailReads.current.clear();
    thumbnailRequests.current.clear();
    visibleImageIds.current = [];
    semanticImageIds.current = [];
    collectionCoverImageIds.current = [];
    thumbnailStore.clear();
  }, []);

  return {
    thumbnailProfile,
    setThumbnailProfile,
    fetchThumbnails,
    watchSemanticThumbnails,
    watchCoverThumbnail,
    handleVisibleImages,
    refreshPendingThumbnails,
    resetThumbnails,
  };
}
