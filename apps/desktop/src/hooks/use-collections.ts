import { useUiText } from "../ui-text";
import { startTransition, useCallback, useEffect, useMemo, useRef, useState, type MutableRefObject } from "react";
import { invoke } from "@tauri-apps/api/core";
import { open } from "@tauri-apps/plugin-dialog";
import { callBackend, createUuidV7, watchDirectory } from "../backend";
import { getDesktopPreferences } from "../preferences";
import { reorderCustomCollectionOrder, sortCollections } from "../collection-order";
import type { PrimaryView } from "../sidebar";
import type { SortDirection } from "../view-menu";
import type {
  AddCollectionImagesResponse,
  BrowserSession,
  Collection,
  CollectionResponse,
  CollectionsResponse,
  CollectionSort,
  DeleteCollectionResponse,
  GalleryRoute,
  ImageQueryResponse,
  ImageSummary,
  ImportChoice,
  ImportResponse,
  JobResponse,
} from "../app-types";
import { batchesOf, defaultFilters, imageQuery } from "../filter-model";

interface UseCollectionsOptions {
  selectedCollectionRef: MutableRefObject<string | null>;
  selectedImageIds: Set<string>;
  browserSessionsRef: MutableRefObject<Map<string, BrowserSession>>;
  lastGalleryRouteRef: MutableRefObject<GalleryRoute>;
  setBusy: (busy: boolean) => void;
  setError: (message: string | null, ...values: (string | number)[]) => void;
  setNotice: (message: string, ...values: (string | number)[]) => void;
  setSelectedSavedQueryId: (id: string) => void;
  setView: (view: PrimaryView) => void;
  chooseCollection: (id: string | null) => Promise<void>;
  refreshSavedQueries: () => Promise<void>;
  refreshJobs: () => Promise<void>;
  importImages: (collectionId: string | null, presetPaths?: string[]) => Promise<boolean>;
}

function saveCover(id: string, imageId: string | null) {
  return callBackend<CollectionResponse>("collections.cover.set", {
    schemaVersion: 1, id, imageId, updatedAt: Date.now(),
  });
}

export function useCollections({
  selectedCollectionRef,
  selectedImageIds,
  browserSessionsRef,
  lastGalleryRouteRef,
  setBusy,
  setError,
  setNotice,
  setSelectedSavedQueryId,
  setView,
  chooseCollection,
  refreshSavedQueries,
  refreshJobs,
  importImages,
}: UseCollectionsOptions) {
  const t = useUiText();
  const [collections, setCollections] = useState<Collection[]>([]);
  const [loadingCollections, setLoadingCollections] = useState(true);
  const [collectionDialog, setCollectionDialog] = useState<{ mode: "create" | "edit"; id: string | null } | null>(null);
  const [collectionDialogName, setCollectionDialogName] = useState("");
  const [collectionImportChoice, setCollectionImportChoice] = useState<ImportChoice>("none");
  const [collectionPendingSelection, setCollectionPendingSelection] = useState<string[]>([]);
  const [collectionCoverChoice, setCollectionCoverChoice] = useState("");
  const [collectionCoverCandidates, setCollectionCoverCandidates] = useState<ImageSummary[]>([]);
  const [localCover, setLocalCover] = useState<{ path: string; preview: string } | null>(null);
  const dialogGeneration = useRef(0);
  const [newCollectionReceivesSelection, setNewCollectionReceivesSelection] = useState(false);

  const [collectionSort, setCollectionSort] = useState<CollectionSort>(() => {
    const stored = window.localStorage.getItem("tagger-collection-sort");
    return stored === "name" || stored === "imageCount" || stored === "custom" ? stored : "createdAt";
  });
  const [collectionSortDirection, setCollectionSortDirection] = useState<SortDirection>(() =>
    window.localStorage.getItem("tagger-collection-sort-direction") === "asc" ? "asc" : "desc");
  const [collectionCustomOrder, setCollectionCustomOrder] = useState<string[]>(() => {
    try {
      const stored = JSON.parse(window.localStorage.getItem("tagger-collection-custom-order") ?? "[]");
      return Array.isArray(stored)
        ? [...new Set(stored.filter((id): id is string => typeof id === "string"))]
        : [];
    } catch {
      return [];
    }
  });

  useEffect(() => {
    window.localStorage.setItem("tagger-collection-sort", collectionSort);
    window.localStorage.setItem("tagger-collection-sort-direction", collectionSortDirection);
  }, [collectionSort, collectionSortDirection]);

  useEffect(() => {
    const available = new Set(collections.map((collection) => collection.id));
    setCollectionCustomOrder((current) => {
      const next = [
        ...current.filter((id) => available.has(id)),
        ...collections.map((collection) => collection.id).filter((id) => !current.includes(id)),
      ];
      if (next.length === current.length && next.every((id, index) => id === current[index])) {
        return current;
      }
      window.localStorage.setItem("tagger-collection-custom-order", JSON.stringify(next));
      return next;
    });
  }, [collections]);

  const refreshCollections = useCallback(async () => {
    setLoadingCollections(true);
    try {
      const response = await callBackend<CollectionsResponse>("collections.list");
      startTransition(() => setCollections(response.collections));
    } finally {
      setLoadingCollections(false);
    }
  }, []);

  const openCreateCollection = (receiveSelection = false) => {
    dialogGeneration.current++;
    setCollectionDialog({ mode: "create", id: null });
    setCollectionDialogName("");
    setCollectionImportChoice("none");
    setCollectionCoverChoice("");
    setCollectionCoverCandidates([]);
    setLocalCover(null);
    setNewCollectionReceivesSelection(receiveSelection);
  };

  const openEditCollection = async (id: string) => {
    const collection = collections.find((item) => item.id === id);
    if (!collection) return;
    const generation = ++dialogGeneration.current;
    setCollectionDialog({ mode: "edit", id });
    setCollectionDialogName(collection.name);
    setCollectionImportChoice("none");
    setCollectionCoverChoice(collection.hasExplicitCover === false ? "" : collection.coverImageId ?? "");
    setCollectionCoverCandidates([]);
    setLocalCover(null);
    setNewCollectionReceivesSelection(false);
    try {
      const candidates: ImageSummary[] = [];
      let cursor: string | null = null;
      do {
        const response: ImageQueryResponse = await callBackend<ImageQueryResponse>(
          "images.query",
          imageQuery(id, defaultFilters, cursor ?? undefined),
        );
        if (generation !== dialogGeneration.current) return;
        candidates.push(...response.items);
        cursor = response.nextCursor;
      } while (cursor);
      setCollectionCoverCandidates(candidates);
    } catch (reason) {
      setError(reason instanceof Error ? reason.message : String(reason));
    }
  };

  const chooseLocalCollectionCover = async () => {
    const generation = dialogGeneration.current;
    try {
      const chosen = await invoke<[string, string] | null>("choose_collection_cover");
      if (!chosen || generation !== dialogGeneration.current) return;
      setLocalCover({ path: chosen[0], preview: chosen[1] });
      setCollectionCoverChoice("");
    } catch (reason) {
      if (generation === dialogGeneration.current) setError(String(reason));
    }
  };

  const setImageAsCover = async (id: string, imageId: string) => {
    setBusy(true);
    try {
      await saveCover(id, imageId);
      await refreshCollections();
      const name = collections.find((item) => item.id === id)?.name;
      if (name) setNotice("已设为「{0}」的封面", name);
      else setNotice("已设为图库封面");
    } catch {
      setError("设置封面失败，请确认图片仍属于该图库后重试。");
    } finally {
      setBusy(false);
    }
  };

  const chooseCollectionContent = async (choice: ImportChoice) => {
    if (choice === "none") {
      setCollectionImportChoice("none");
      setCollectionPendingSelection([]);
      return;
    }
    const selected = await open({
      multiple: choice === "files",
      directory: choice === "directory",
      filters: choice === "files"
        ? [{ name: t("图片"), extensions: ["avif", "bmp", "gif", "heic", "heif", "jpg", "jpeg", "png", "tif", "tiff", "webp"] }]
        : undefined,
    });
    if (!selected) return;
    const paths = Array.isArray(selected) ? selected : [selected];
    if (paths.length === 0) return;
    setCollectionImportChoice(choice);
    setCollectionPendingSelection(paths);
  };

  const submitCollectionDialog = async () => {
    const dialog = collectionDialog;
    const name = collectionDialogName.trim();
    if (!dialog || !name) return;
    const autoWatchDirectories = getDesktopPreferences().autoWatchDirectories;
    let collectionId = dialog.id;
    setBusy(true);
    setError(null);
    try {
      if (dialog.mode === "create" && !dialog.id) {
        const response = await callBackend<CollectionResponse>("collections.create", {
          schemaVersion: 1,
          id: await createUuidV7(),
          name,
          createdAt: Date.now(),
        });
        collectionId = response.collection.id;
        // Keep the newly created record attached to the form while the native
        // picker is open. A cancelled picker can then be retried safely.
        setCollectionDialog({ mode: "create", id: collectionId });
        if (newCollectionReceivesSelection && selectedImageIds.size > 0) {
          for (const imageIds of batchesOf([...selectedImageIds], 500)) {
            await callBackend<AddCollectionImagesResponse>("collections.images.add", {
              schemaVersion: 1,
              collectionId,
              imageIds,
              addedAt: Date.now(),
            });
          }
        }
        setNotice("已创建图库“{0}”。", name);
      } else if (dialog.id) {
        await callBackend<CollectionResponse>("collections.rename", {
          schemaVersion: 1,
          id: dialog.id,
          name,
          updatedAt: Date.now(),
        });
        let coverImageId = collectionCoverChoice || null;
        if (localCover) {
          const importedCover = await callBackend<ImportResponse>("images.importFiles", {
            schemaVersion: 1,
            collectionId: dialog.id,
            paths: [localCover.path],
            importedAt: Date.now(),
          });
          coverImageId = importedCover.items[0]?.imageId ?? null;
          if (!coverImageId) throw new Error(t("所选本地封面图片导入异常，请重新选择。"));
        }
        const previous = collections.find((item) => item.id === dialog.id);
        const pinned = previous?.hasExplicitCover === false ? null : previous?.coverImageId ?? null;
        if (coverImageId !== pinned) await saveCover(dialog.id, coverImageId);
        setNotice("图库已更新为“{0}”。", name);
      }
      await refreshCollections();
    } catch (reason) {
      setError(String(reason));
      setBusy(false);
      return;
    }
    setBusy(false);
    if (collectionId && collectionImportChoice === "files" && collectionPendingSelection.length > 0) {
      await importImages(collectionId, collectionPendingSelection);
    } else if (collectionId && collectionImportChoice === "directory" && collectionPendingSelection.length === 1) {
      const selected = collectionPendingSelection[0];
      await callBackend<JobResponse>("directories.scan", {
        schemaVersion: 1, id: await createUuidV7(), root: selected, collectionId, createdAt: Date.now(),
      });
      if (autoWatchDirectories) await watchDirectory(selected, collectionId);
      await refreshJobs();
    }
    setCollectionPendingSelection([]);
    setCollectionDialog(null);
  };

  const deleteCollection = async (collectionId: string | null = selectedCollectionRef.current) => {
    const collection = collections.find((item) => item.id === collectionId);
    if (!collection || !window.confirm(
      t("删除图库“{0}”？只属于该图库的图片将从应用总览移除，但原文件仍保留在本地。", collection.name),
    )) return;
    setBusy(true);
    setError(null);
    try {
      const response = await callBackend<DeleteCollectionResponse>("collections.delete", {
        schemaVersion: 1,
        id: collection.id,
      });
      setSelectedSavedQueryId("");
      setCollectionDialog(null);
      browserSessionsRef.current.delete(`collection:${collection.id}`);
      browserSessionsRef.current.delete("overview");
      await chooseCollection(null);
      lastGalleryRouteRef.current = { kind: "collections" };
      setView("collections");
      await Promise.all([refreshCollections(), refreshSavedQueries()]);
      setNotice(
        "已移除图库、{0} 项成员关系和 {1} 个关联保存查询；清理 {2} 条孤立图片记录，原文件继续保留。",
        response.removedImageCount, response.deletedSavedQueryCount, response.deletedImageCount,
      );
    } catch (reason) {
      setError(String(reason));
    } finally {
      setBusy(false);
    }
  };

  const sortedCollections = useMemo(
    () => sortCollections(collections, collectionCustomOrder, collectionSort, collectionSortDirection),
    [collectionCustomOrder, collectionSort, collectionSortDirection, collections],
  );

  const reorderCollection = useCallback((draggedId: string, targetId: string) => {
    setCollectionCustomOrder((current) => reorderCustomCollectionOrder(
      current,
      collections,
      draggedId,
      targetId,
      (next) => window.localStorage.setItem("tagger-collection-custom-order", JSON.stringify(next)),
    ));
  }, [collections]);

  return {
    collections,
    loadingCollections,
    setLoadingCollections,
    collectionSort,
    setCollectionSort,
    collectionSortDirection,
    setCollectionSortDirection,
    sortedCollections,
    reorderCollection,
    collectionDialog,
    setCollectionDialog,
    collectionDialogName,
    setCollectionDialogName,
    collectionImportChoice,
    collectionPendingSelection,
    collectionCoverChoice,
    setCollectionCoverChoice,
    collectionCoverCandidates,
    localCover,
    setLocalCover,
    setImageAsCover,
    refreshCollections,
    openCreateCollection,
    openEditCollection,
    chooseLocalCollectionCover,
    chooseCollectionContent,
    submitCollectionDialog,
    deleteCollection,
  };
}
