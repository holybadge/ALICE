import { useEffect, useState } from "react";
import { getCurrentWebview } from "@tauri-apps/api/webview";
import {
  callBackend,
  classifyDroppedPaths,
  createUuidV7,
  watchDirectory,
} from "../backend";
import type { JobResponse } from "../app-types";

interface UseFileDropImportArgs {
  enabled: boolean;
  targetCollectionId: string | null;
  autoWatchDirectories: boolean;
  importImages: (collectionId: string | null, presetPaths?: string[]) => Promise<boolean>;
  refreshJobs: () => Promise<void>;
  setNotice: (message: string, ...args: Array<string | number>) => void;
  setError: (message: string | null, ...args: Array<string | number>) => void;
}

export function useFileDropImport({
  enabled,
  targetCollectionId,
  autoWatchDirectories,
  importImages,
  refreshJobs,
  setNotice,
  setError,
}: UseFileDropImportArgs) {
  const [draggingFiles, setDraggingFiles] = useState(false);

  useEffect(() => {
    if (!enabled) return;
    let active = true;
    let unlisten: (() => void) | null = null;

    const handlePaths = async (paths: string[]) => {
      if (paths.length === 0) return;
      try {
        const summary = await classifyDroppedPaths(paths);
        if (summary.directories.length === 0 && summary.imageFiles.length === 0) {
          setError("拖入的内容中没有可导入的图片文件或目录。");
          return;
        }
        if (summary.imageFiles.length > 0) {
          await importImages(targetCollectionId, summary.imageFiles);
        }
        if (summary.directories.length > 0) {
          for (const directory of summary.directories) {
            await callBackend<JobResponse>("directories.scan", {
              schemaVersion: 1,
              id: await createUuidV7(),
              root: directory,
              collectionId: targetCollectionId,
              createdAt: Date.now(),
            });
            if (autoWatchDirectories) {
              await watchDirectory(directory, targetCollectionId).catch(() => {});
            }
          }
          await refreshJobs();
          setNotice("已开始扫描拖入的 {0} 个目录。", summary.directories.length);
        }
        if (summary.unsupportedCount > 0 && summary.directories.length === 0 && summary.imageFiles.length > 0) {
          setNotice("已忽略 {0} 个非图片项目。", summary.unsupportedCount);
        }
      } catch (reason) {
        setError(reason instanceof Error ? reason.message : String(reason));
      }
    };

    try {
      const webview = getCurrentWebview();
      void webview
        .onDragDropEvent((event) => {
          if (!active) return;
          if (event.payload.type === "enter" || event.payload.type === "over") {
            setDraggingFiles(true);
          } else if (event.payload.type === "leave") {
            setDraggingFiles(false);
          } else if (event.payload.type === "drop") {
            setDraggingFiles(false);
            void handlePaths(event.payload.paths);
          }
        })
        .then((fn) => {
          if (active) unlisten = fn;
          else fn();
        })
        .catch(() => {});
    } catch {
      // Non-Tauri browser harness environment — skip native drag-drop subscription.
    }

    return () => {
      active = false;
      setDraggingFiles(false);
      unlisten?.();
    };
  }, [
    autoWatchDirectories,
    enabled,
    importImages,
    refreshJobs,
    setError,
    setNotice,
    targetCollectionId,
  ]);

  return { draggingFiles };
}
