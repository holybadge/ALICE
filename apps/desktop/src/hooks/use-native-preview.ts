import { useCallback, useEffect, useRef, type MutableRefObject } from "react";
import {
  callBackend,
  onNativePreviewNavigate,
  onNativePreviewOpenCollection,
  openNativePreview,
} from "../backend";
import type {
  AccentPalette,
  AppliedFilters,
  ColorScheme,
  ImageQueryResponse,
  ImageSummary,
  NativePreviewSession,
} from "../app-types";
import { cloneAppliedFilters, imageQuery } from "../filter-model";
import { thumbnailStore } from "../thumbnail-store";

interface UseNativePreviewOptions {
  colorScheme: ColorScheme;
  accentPalette: AccentPalette;
  imagesRef: MutableRefObject<ImageSummary[]>;
  selectedCollectionRef: MutableRefObject<string | null>;
  appliedFiltersRef: MutableRefObject<AppliedFilters>;
  nextCursorRef: MutableRefObject<string | null>;
  openCollectionRef: MutableRefObject<(id: string) => void>;
  onImageMissingRef?: MutableRefObject<(imageId: string) => void>;
  setError: (message: string | null, ...values: (string | number)[]) => void;
}

export function useNativePreview({
  colorScheme,
  accentPalette,
  imagesRef,
  selectedCollectionRef,
  appliedFiltersRef,
  nextCursorRef,
  openCollectionRef,
  onImageMissingRef,
  setError,
}: UseNativePreviewOptions) {
  const nativePreviewNavigationBusy = useRef(new Set<string>());
  const nativePreviewSessions = useRef(new Map<string, NativePreviewSession>());

  const openPreview = useCallback(async (
    image: ImageSummary,
    queue: ImageSummary[] | null = null,
    commonTagIds: Set<string> | null = null,
    navigationOverride: ImageSummary[] | null = null,
    nativeViewerId?: string,
  ) => {
    if (image.availability === "missing") {
      setError("原文件不存在或已被移动，无法打开原图查看器；可在右侧详情栏重新检测或从索引移除。");
      return;
    }
    const navigationImages = navigationOverride ?? queue ?? imagesRef.current;
    const existingSession = nativeViewerId ? nativePreviewSessions.current.get(nativeViewerId) : undefined;
    // A viewer keeps the query that opened it even when the browser changes scope.
    const collectionId = existingSession ? existingSession.collectionId : selectedCollectionRef.current;
    const filters = cloneAppliedFilters(existingSession?.filters ?? appliedFiltersRef.current);
    const nextCursor = queue !== null ? null : existingSession ? existingSession.nextCursor : nextCursorRef.current;
    const previewData = new Map<string, string>();
    let previewBudget = 8 * 1024 * 1024;
    const activeIndex = navigationImages.findIndex((item) => item.imageId === image.imageId);
    const previewPriority = navigationImages
      .map((item, index) => ({ item, distance: Math.abs(index - activeIndex) }))
      .sort((left, right) => left.distance - right.distance);
    for (const { item } of previewPriority) {
      const data = thumbnailStore.get(item.imageId);
      if (!data || !data.startsWith("data:") || data.length > 2 * 1024 * 1024 || data.length > previewBudget) continue;
      previewData.set(item.imageId, data);
      previewBudget -= data.length;
    }
    try {
      const viewerId = await openNativePreview(
        navigationImages.map((item) => ({
          imageId: item.imageId,
          displayName: item.displayName,
          width: item.width,
          height: item.height,
          fileSize: item.fileSize,
          createdAt: item.createdAt,
          mimeType: item.mimeType,
          modifiedAt: item.modifiedAt,
          importedAt: item.importedAt,
          availability: item.availability,
          previewDataUrl: previewData.get(item.imageId),
          dominantColors: item.dominantColors,
        })),
        image.imageId,
        colorScheme,
        accentPalette,
        nativeViewerId,
      );
      nativePreviewSessions.current.set(viewerId, {
        viewerId,
        navigationImages,
        queue,
        commonTagIds: commonTagIds ? new Set(commonTagIds) : null,
        collectionId,
        filters,
        nextCursor,
      });
    } catch (reason) {
      if (nativeViewerId) nativePreviewSessions.current.delete(nativeViewerId);
      const detail = reason instanceof Error ? reason.message : String(reason);
      if (detail.includes("image original source is unavailable")) {
        onImageMissingRef?.current(image.imageId);
        setError("原文件不存在或已被修改，无法打开原图查看器；已更新文件状态。");
      } else {
        setError("原生查看器启动失败：{0}", detail);
      }
    }
  }, [accentPalette, appliedFiltersRef, colorScheme, imagesRef, nextCursorRef, onImageMissingRef, selectedCollectionRef, setError]);

  useEffect(() => {
    let active = true;
    let unlisten: (() => void) | undefined;
    void onNativePreviewNavigate((event) => {
      const session = nativePreviewSessions.current.get(event.viewerId);
      if (!active || !session || nativePreviewNavigationBusy.current.has(event.viewerId)) return;
      const currentIndex = session.navigationImages.findIndex(
        (item) => item.imageId === event.imageId,
      );
      if (currentIndex < 0) return;
      nativePreviewNavigationBusy.current.add(event.viewerId);
      void (async () => {
        try {
          const targetIndex = currentIndex + event.direction;
          if (targetIndex >= 0 && targetIndex < session.navigationImages.length) {
            await openPreview(
              session.navigationImages[targetIndex],
              session.queue,
              session.commonTagIds,
              session.navigationImages,
              event.viewerId,
            );
            return;
          }
          if (event.direction < 0 || session.queue !== null) return;
          while (session.nextCursor) {
            const response = await callBackend<ImageQueryResponse>(
              "images.query",
              imageQuery(session.collectionId, session.filters, session.nextCursor),
            );
            if (!active || nativePreviewSessions.current.get(event.viewerId) !== session) return;
            session.nextCursor = response.nextCursor;
            const known = new Set(session.navigationImages.map((item) => item.imageId));
            session.navigationImages = [
              ...session.navigationImages,
              ...response.items.filter((item) => !known.has(item.imageId)),
            ];
            const next = session.navigationImages[currentIndex + 1];
            if (next) {
              await openPreview(next, null, session.commonTagIds, session.navigationImages, event.viewerId);
              return;
            }
          }
        } catch (reason) {
          setError(reason instanceof Error ? reason.message : String(reason));
        } finally {
          nativePreviewNavigationBusy.current.delete(event.viewerId);
        }
      })();
    }).then((stop) => {
      if (active) unlisten = stop;
      else stop();
    });
    return () => {
      active = false;
      unlisten?.();
    };
  }, [openPreview, setError]);

  useEffect(() => {
    let active = true;
    let unlisten: (() => void) | undefined;
    void onNativePreviewOpenCollection((event) => {
      if (!active || !event.collectionId) return;
      openCollectionRef.current(event.collectionId);
    }).then((stop) => {
      if (active) unlisten = stop;
      else stop();
    });
    return () => {
      active = false;
      unlisten?.();
    };
  }, [openCollectionRef]);

  return {
    nativePreviewSessions,
    openPreview,
  };
}
