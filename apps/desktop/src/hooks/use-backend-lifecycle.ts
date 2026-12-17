import { useEffect, type Dispatch, type MutableRefObject, type SetStateAction } from "react";
import { callBackend, onBackendEvent, restartApplication } from "../backend";
import type { AppliedFilters, Health } from "../app-types";
import { hasAppliedTagFilters } from "../filter-model";

interface UseBackendLifecycleArgs {
  selectedCollectionRef: MutableRefObject<string | null>;
  appliedFiltersRef: MutableRefObject<AppliedFilters>;
  pendingModelRepositoryJob: MutableRefObject<string | null>;
  setHealth: Dispatch<SetStateAction<Health | null>>;
  setConnectionError: Dispatch<SetStateAction<string | null>>;
  setLoadingCollections: Dispatch<SetStateAction<boolean>>;
  setTagEditorRefreshToken: Dispatch<SetStateAction<number>>;
  refreshCollections: () => Promise<unknown>;
  refreshHealth: () => Promise<unknown>;
  refreshModels: () => Promise<unknown>;
  refreshSavedQueries: () => Promise<unknown>;
  refreshJobs: () => Promise<unknown>;
  refreshPendingThumbnails: () => void;
  resetImages: (collectionId: string | null, filters?: AppliedFilters) => Promise<void>;
  onCatalogRestored?: () => Promise<void>;
  onImageAvailabilityChanged?: (imageId: string, availability: string) => void;
  setError: (message: string | null) => void;
  setNotice: (message: string) => void;
}

export function useBackendLifecycle({
  selectedCollectionRef,
  appliedFiltersRef,
  pendingModelRepositoryJob,
  setHealth,
  setConnectionError,
  setLoadingCollections,
  setTagEditorRefreshToken,
  refreshCollections,
  refreshHealth,
  refreshModels,
  refreshSavedQueries,
  refreshJobs,
  refreshPendingThumbnails,
  resetImages,
  onCatalogRestored,
  onImageAvailabilityChanged,
  setError,
  setNotice,
}: UseBackendLifecycleArgs) {
  useEffect(() => {
    let active = true;
    void callBackend<Health>("health").then(
      (value) => {
        if (!active) return;
        setConnectionError(null);
        setHealth(value);
        void Promise.all([
          refreshCollections(),
          refreshModels(),
          refreshSavedQueries(),
          resetImages(null),
          refreshJobs(),
        ]).catch((reason: unknown) => {
          if (active) setError(reason instanceof Error ? reason.message : String(reason));
        });
      },
      (reason: unknown) => {
        if (!active) return;
        const message = reason instanceof Error ? reason.message : String(reason);
        setHealth(null);
        setLoadingCollections(false);
        setConnectionError(message);
        setError(message);
      },
    );
    return () => {
      active = false;
    };
  }, [
    refreshCollections,
    refreshJobs,
    refreshModels,
    refreshSavedQueries,
    resetImages,
    setConnectionError,
    setError,
    setHealth,
    setLoadingCollections,
  ]);

  useEffect(() => {
    let active = true;
    let unlisten: (() => void) | undefined;
    void onBackendEvent((event) => {
      if (!active) return;
      if (event.event === "directoryWatch.restoreFailed") {
        setError(String(event.data.message));
        return;
      }
      if (event.event === "backend.unavailable") {
        const message =
          typeof event.data.message === "string"
            ? event.data.message
            : "本地后端已退出，请修复错误后重启应用。";
        setHealth(null);
        setConnectionError(message);
        setError(message);
        return;
      }
      if (event.event === "backend.restarted") {
        const tasks: Array<Promise<unknown>> = [refreshHealth(), refreshModels(), refreshJobs()];
        if (event.data.reason === "catalog.restored") {
          if (onCatalogRestored) {
            tasks.push(onCatalogRestored());
          } else {
            tasks.push(refreshCollections(), refreshSavedQueries(), resetImages(null));
          }
        }
        void Promise.all(tasks).catch(() => undefined);
        return;
      }
      if (event.event === "image.availability.changed") {
        const imageId = typeof event.data.imageId === "string" ? event.data.imageId : null;
        const availability = typeof event.data.availability === "string" ? event.data.availability : null;
        if (imageId && availability) onImageAvailabilityChanged?.(imageId, availability);
        return;
      }
      if (event.event !== "job.updated") return;
      if (event.data.type === "thumbnail") {
        if (typeof event.data.completed === "number" && event.data.completed > 0) {
          refreshPendingThumbnails();
        }
      } else {
        void refreshJobs();
      }
      if (event.data.type !== "thumbnail" && event.data.status === "failed") {
        void refreshJobs();
        setError(
          event.data.type === "inference"
            ? "本地推理失败；请查看底部任务详情并重试。"
            : event.data.type === "embeddings.index"
              ? "语义向量索引构建失败；请查看底部任务详情。"
              : "后台任务失败；请查看底部任务详情。",
        );
      }
      if (event.data.type !== "thumbnail" && event.data.status === "succeeded") {
        if (event.data.type === "directoryScan") {
          void refreshCollections();
          void resetImages(selectedCollectionRef.current);
          setNotice("目录导入已完成。");
        } else if (event.data.type === "inference") {
          setTagEditorRefreshToken((current) => current + 1);
          setNotice("本地推理已完成。");
          if (hasAppliedTagFilters(appliedFiltersRef.current)) {
            void resetImages(selectedCollectionRef.current);
          }
        } else if (event.data.type === "modelInstall") {
          const payload =
            typeof event.data.payload === "object" && event.data.payload !== null
              ? (event.data.payload as Record<string, unknown>)
              : null;
          const requiresRestart = payload?.requiresRestart === true;
          if (event.data.id === pendingModelRepositoryJob.current) {
            pendingModelRepositoryJob.current = null;
          }
          if (requiresRestart) {
            setNotice("模型仓库导入完成，正在重启 ALICE 并加载模型…");
            void restartApplication();
          } else {
            void Promise.all([refreshHealth(), refreshModels()]).catch(() => undefined);
            setNotice("模型仓库导入完成，已自动加载并可直接用于自动打标。");
          }
        } else if (event.data.type === "embeddings.index") {
          setNotice("语义向量索引构建已完成。");
        } else if (event.data.type === "duplicateDetection") {
          setNotice("重复图片候选已生成；结果仍需人工审核。");
          if (appliedFiltersRef.current.duplicateStatuses.length > 0) {
            void resetImages(selectedCollectionRef.current);
          }
        }
      }
    }).then((stop) => {
      if (active) unlisten = stop;
      else stop();
    });
    return () => {
      active = false;
      unlisten?.();
    };
  }, [
    appliedFiltersRef,
    onCatalogRestored,
    onImageAvailabilityChanged,
    pendingModelRepositoryJob,
    refreshCollections,
    refreshHealth,
    refreshJobs,
    refreshModels,
    refreshPendingThumbnails,
    resetImages,
    selectedCollectionRef,
    setConnectionError,
    setError,
    setHealth,
    setNotice,
    setTagEditorRefreshToken,
  ]);
}
