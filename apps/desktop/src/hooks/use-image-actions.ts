import { useUiText } from "../ui-text";
import { useCallback, useMemo, useRef, useState } from "react";
import type { Dispatch, MutableRefObject, SetStateAction } from "react";
import { writeText } from "@tauri-apps/plugin-clipboard-manager";
import { open } from "@tauri-apps/plugin-dialog";
import { revealItemInDir } from "@tauri-apps/plugin-opener";
import { callBackend, copyImageToClipboard, createUuidV7, trashCatalogImages } from "../backend";
import { batchesOf, hasAppliedTagFilters, imageQuery } from "../filter-model";
import type { ImageTagsResponse, ImageUserAttributes } from "../tag-editor";
import type {
  AddCollectionImagesResponse,
  AppliedFilters,
  BrowserSession,
  Collection,
  CollectionResponse,
  CollectionTransferAction,
  CollectionTransferMode,
  CopyOriginalImagesResponse,
  DeleteOriginalImagesResponse,
  ImageAvailabilityCheckResponse,
  ImageContextMenu,
  ImageQueryResponse,
  ImageSummary,
  NativePreviewSession,
  PhysicalDeleteConfirmation,
  RemoveCollectionImagesResponse,
  RemoveFromIndexResponse,
} from "../app-types";
import type { GalleryImage } from "../virtual-gallery";

export interface UseImageActionsParams {
  collections: Collection[];
  images: ImageSummary[];
  inResultView: boolean;
  scopeLabel: string;
  onRefreshActiveResult?: () => void;
  setImages: Dispatch<SetStateAction<ImageSummary[]>>;
  imagesRef: MutableRefObject<ImageSummary[]>;
  nextCursorRef: MutableRefObject<string | null>;
  setNextCursor: Dispatch<SetStateAction<string | null>>;
  selectedCollectionRef: MutableRefObject<string | null>;
  currentBrowserScopeRef: MutableRefObject<string>;
  queryGeneration: MutableRefObject<number>;
  appliedFiltersRef: MutableRefObject<AppliedFilters>;
  browserSessionsRef: MutableRefObject<Map<string, BrowserSession>>;
  nativePreviewSessions: MutableRefObject<Map<string, NativePreviewSession>>;
  selectedImage: ImageSummary | null;
  setSelectedImage: Dispatch<SetStateAction<ImageSummary | null>>;
  selectedImageIds: Set<string>;
  setSelectedImageIds: Dispatch<SetStateAction<Set<string>>>;
  selectedImageDetails: Record<string, ImageSummary>;
  setSelectedImageDetails: Dispatch<SetStateAction<Record<string, ImageSummary>>>;
  batchBusy: boolean;
  setBatchBusy: Dispatch<SetStateAction<boolean>>;
  setSelectionActionsExpanded: Dispatch<SetStateAction<boolean>>;
  refreshCollections: () => Promise<void>;
  resetImages: (collectionId: string | null, filters?: AppliedFilters) => Promise<void>;
  setError: (message: string | null, ...values: (string | number)[]) => void;
  setNotice: (message: string, ...values: (string | number)[]) => void;
}

export function useImageActions({
  collections,
  images,
  inResultView,
  scopeLabel,
  onRefreshActiveResult,
  setImages,
  imagesRef,
  nextCursorRef,
  setNextCursor,
  selectedCollectionRef,
  currentBrowserScopeRef,
  queryGeneration,
  appliedFiltersRef,
  browserSessionsRef,
  nativePreviewSessions,
  selectedImage,
  setSelectedImage,
  selectedImageIds,
  setSelectedImageIds,
  selectedImageDetails,
  setSelectedImageDetails,
  batchBusy,
  setBatchBusy,
  setSelectionActionsExpanded,
  refreshCollections,
  resetImages,
  setError,
  setNotice,
}: UseImageActionsParams) {
  const t = useUiText();
  const [imageCatalogDetails, setImageCatalogDetails] = useState<Record<string, ImageTagsResponse>>({});
  const imageCatalogDetailsRef = useRef<Record<string, ImageTagsResponse>>({});
  const imageCatalogDetailRequests = useRef(new Map<string, Promise<ImageTagsResponse>>());
  const [collectionTransferAction, setCollectionTransferAction] = useState<CollectionTransferAction | null>(null);
  const collectionTransferSourceId = useRef<string | null>(null);
  const [collectionTransferImageIds, setCollectionTransferImageIds] = useState<string[]>([]);
  const [collectionTransferMode, setCollectionTransferMode] = useState<CollectionTransferMode>("existing");
  const [collectionTransferTargetId, setCollectionTransferTargetId] = useState("");
  const [collectionTransferName, setCollectionTransferName] = useState("");
  const [physicalDeleteConfirmation, setPhysicalDeleteConfirmation] = useState<PhysicalDeleteConfirmation | null>(null);
  const [imageContextMenu, setImageContextMenu] = useState<ImageContextMenu | null>(null);
  const [locateRequest, setLocateRequest] = useState<{ imageId: string; token: number } | null>(null);
  const locateSequenceRef = useRef(0);

  const clearLocateRequest = useCallback(() => {
    locateSequenceRef.current += 1;
    setLocateRequest(null);
  }, []);

  const consumeLocateRequest = useCallback((token: number) => {
    setLocateRequest((current) => (current?.token === token ? null : current));
  }, []);

  const cacheImageCatalogDetails = useCallback((details: ImageTagsResponse) => {
    if (imageCatalogDetailsRef.current[details.imageId] === details) return;
    const next = { ...imageCatalogDetailsRef.current, [details.imageId]: details };
    imageCatalogDetailsRef.current = next;
    setImageCatalogDetails(next);
  }, []);

  const clearImageCatalogDetails = useCallback(() => {
    imageCatalogDetailsRef.current = {};
    imageCatalogDetailRequests.current.clear();
    setImageCatalogDetails({});
  }, []);

  const ensureImageCatalogDetails = useCallback((imageId: string) => {
    const cached = imageCatalogDetailsRef.current[imageId];
    if (cached) return Promise.resolve(cached);
    const pending = imageCatalogDetailRequests.current.get(imageId);
    if (pending) return pending;
    const request = callBackend<ImageTagsResponse>("images.tags.get", {
      schemaVersion: 1,
      imageId,
    }).then((details) => {
      if (imageCatalogDetailRequests.current.get(imageId) === request) cacheImageCatalogDetails(details);
      return details;
    }).finally(() => {
      if (imageCatalogDetailRequests.current.get(imageId) === request) imageCatalogDetailRequests.current.delete(imageId);
    });
    imageCatalogDetailRequests.current.set(imageId, request);
    return request;
  }, [cacheImageCatalogDetails]);

  const activateImage = useCallback((image: GalleryImage) => {
    setSelectedImage((current) => current?.imageId === image.imageId ? null : image);
  }, [setSelectedImage]);

  const toggleImageSelection = useCallback((image: GalleryImage) => {
    setSelectedImageIds((current) => {
      const next = new Set(current);
      if (next.has(image.imageId)) {
        next.delete(image.imageId);
        setSelectedImageDetails((details) => {
          const updated = { ...details };
          delete updated[image.imageId];
          return updated;
        });
      } else {
        next.add(image.imageId);
        setSelectedImageDetails((details) => ({ ...details, [image.imageId]: image }));
      }
      return next;
    });
  }, [setSelectedImageDetails, setSelectedImageIds]);

  const selectImages = useCallback((items: GalleryImage[]) => {
    setSelectedImageIds((current) => {
      const next = new Set(current);
      setSelectedImageDetails((details) => {
        const updated = { ...details };
        for (const image of items) {
          if (current.has(image.imageId)) {
            next.delete(image.imageId);
            delete updated[image.imageId];
          } else {
            next.add(image.imageId);
            updated[image.imageId] = image;
          }
        }
        return updated;
      });
      return next;
    });
  }, [setSelectedImageDetails, setSelectedImageIds]);

  const clearImageSelection = useCallback(() => {
    setSelectedImageIds(new Set());
    setSelectedImageDetails({});
    setSelectionActionsExpanded(false);
  }, [setSelectedImageDetails, setSelectedImageIds, setSelectionActionsExpanded]);

  const loadAllQueryImages = useCallback(async () => {
    const all = [...images];
    const known = new Set(all.map((image) => image.imageId));
    const scope = currentBrowserScopeRef.current;
    const generation = queryGeneration.current;
    let cursor = nextCursorRef.current;
    while (cursor) {
      const response = await callBackend<ImageQueryResponse>(
        "images.query",
        imageQuery(selectedCollectionRef.current, appliedFiltersRef.current, cursor),
      );
      if (scope !== currentBrowserScopeRef.current || generation !== queryGeneration.current) return [];
      for (const image of response.items) {
        if (!known.has(image.imageId)) {
          known.add(image.imageId);
          all.push(image);
        }
      }
      cursor = response.nextCursor;
    }
    return all;
  }, [appliedFiltersRef, currentBrowserScopeRef, images, nextCursorRef, queryGeneration, selectedCollectionRef]);

  const selectAllQuery = useCallback(async () => {
    if (batchBusy) return;
    if (inResultView) {
      const known = new Set(images.map((image) => image.imageId));
      setSelectedImageIds(known);
      setSelectedImageDetails(Object.fromEntries(images.map((image) => [image.imageId, image])));
      return;
    }
    const scope = currentBrowserScopeRef.current;
    const generation = queryGeneration.current;
    setBatchBusy(true);
    try {
      const all = await loadAllQueryImages();
      if (scope !== currentBrowserScopeRef.current || generation !== queryGeneration.current) return;
      const known = new Set(all.map((image) => image.imageId));
      setSelectedImageIds(known);
      setSelectedImageDetails(Object.fromEntries(all.map((image) => [image.imageId, image])));
    } catch (reason) {
      setError(reason instanceof Error ? reason.message : String(reason));
    } finally {
      setBatchBusy(false);
    }
  }, [batchBusy, currentBrowserScopeRef, images, inResultView, loadAllQueryImages, queryGeneration, setBatchBusy, setError, setSelectedImageDetails, setSelectedImageIds]);

  const invertQuerySelection = useCallback(async () => {
    if (batchBusy) return;
    if (inResultView) {
      const inverted = images.filter((image) => !selectedImageIds.has(image.imageId));
      setSelectedImageIds(new Set(inverted.map((image) => image.imageId)));
      setSelectedImageDetails(Object.fromEntries(inverted.map((image) => [image.imageId, image])));
      return;
    }
    const scope = currentBrowserScopeRef.current;
    const generation = queryGeneration.current;
    setBatchBusy(true);
    try {
      const all = await loadAllQueryImages();
      if (scope !== currentBrowserScopeRef.current || generation !== queryGeneration.current) return;
      const inverted = all.filter((image) => !selectedImageIds.has(image.imageId));
      setSelectedImageIds(new Set(inverted.map((image) => image.imageId)));
      setSelectedImageDetails(Object.fromEntries(inverted.map((image) => [image.imageId, image])));
    } catch (reason) {
      setError(reason instanceof Error ? reason.message : String(reason));
    } finally {
      setBatchBusy(false);
    }
  }, [batchBusy, currentBrowserScopeRef, images, inResultView, loadAllQueryImages, queryGeneration, selectedImageIds, setBatchBusy, setError, setSelectedImageDetails, setSelectedImageIds]);

  const locateFocusedOrSelectedImage = useCallback(async () => {
    const target = selectedImage
      ?? [...selectedImageIds].flatMap((id) => selectedImageDetails[id] ? [selectedImageDetails[id]] : [])[0];
    if (!target) return;
    const token = ++locateSequenceRef.current;
    if (!images.some((image) => image.imageId === target.imageId)) {
      if (inResultView) return;
      const scope = currentBrowserScopeRef.current;
      const generation = queryGeneration.current;
      const all = await loadAllQueryImages();
      if (
        token !== locateSequenceRef.current ||
        scope !== currentBrowserScopeRef.current ||
        generation !== queryGeneration.current
      ) return;
      setImages(all);
      nextCursorRef.current = null;
      setNextCursor(null);
    }
    setLocateRequest({ imageId: target.imageId, token });
  }, [currentBrowserScopeRef, images, inResultView, loadAllQueryImages, nextCursorRef, queryGeneration, selectedImage, selectedImageDetails, selectedImageIds, setImages, setNextCursor]);

  const removeImagesFromCollection = async (submittedIds: string[]) => {
    const collectionId = selectedCollectionRef.current;
    if (!collectionId || submittedIds.length === 0 || batchBusy) return;
    setSelectionActionsExpanded(false);
    setBatchBusy(true);
    setError(null);
    try {
      let removedImageCount = 0;
      for (const imageIds of batchesOf(submittedIds, 500)) {
        const response = await callBackend<RemoveCollectionImagesResponse>(
          "collections.images.remove",
          { schemaVersion: 1, collectionId, imageIds },
        );
        removedImageCount += response.removedImageCount;
      }
      const saved = browserSessionsRef.current.get(`collection:${collectionId}`);
      if (saved) saved.firstPageLoaded = false;
      await Promise.all([
        refreshCollections(),
        selectedCollectionRef.current === collectionId ? resetImages(collectionId) : Promise.resolve(),
      ]);
      setNotice("已移出 {0} 项图库成员关系；原图片继续保留。", removedImageCount);
    } catch (reason) {
      setError(reason instanceof Error ? reason.message : String(reason));
    } finally {
      setBatchBusy(false);
    }
  };

  const removeSelectedFromCollection = () =>
    removeImagesFromCollection([...selectedImageIds]);

  const idsAreInScope = (ids: string[]) => {
    if (!inResultView) return true;
    const visible = new Set(images.map((image) => image.imageId));
    return ids.every((id) => visible.has(id));
  };

  const deleteOriginals = (submittedIds: string[]) => {
    if (submittedIds.length === 0 || batchBusy || !idsAreInScope(submittedIds)) return;
    if (submittedIds.length > 100) {
      setError("物理删除单批最多处理 100 张图片，请缩小选择范围。");
      return;
    }
    const nameLookup = new Map<string, string>();
    for (const [id, detail] of Object.entries(selectedImageDetails)) {
      nameLookup.set(id, detail.displayName);
    }
    for (const image of images) {
      if (!nameLookup.has(image.imageId)) nameLookup.set(image.imageId, image.displayName);
    }
    for (const image of imagesRef.current) {
      if (!nameLookup.has(image.imageId)) nameLookup.set(image.imageId, image.displayName);
    }
    if (selectedImage && !nameLookup.has(selectedImage.imageId)) {
      nameLookup.set(selectedImage.imageId, selectedImage.displayName);
    }
    const sampleNames = submittedIds
      .slice(0, 5)
      .map((id) => nameLookup.get(id) ?? id);
    setPhysicalDeleteConfirmation({
      imageIds: submittedIds,
      scopeLabel,
      sampleNames,
    });
  };

  const deleteSelectedOriginals = () => deleteOriginals([...selectedImageIds]);

  const removeImagesFromIndex = async (submittedIds: string[]) => {
    if (submittedIds.length === 0 || batchBusy || !idsAreInScope(submittedIds)) return;
    if (!window.confirm(
      t("将 {0} 张图片从 ALICE 索引中删除？图库关系、标签和用户属性会被移除，原文件将保留在磁盘。", submittedIds.length),
    )) return;
    setSelectionActionsExpanded(false);
    setBatchBusy(true);
    setError(null);
    try {
      let removed = 0;
      for (const imageIds of batchesOf(submittedIds, 500)) {
        const response = await callBackend<RemoveFromIndexResponse>(
          "images.removeFromIndex",
          {
            schemaVersion: 1,
            imageIds,
            confirmation: "removeFromIndexKeepFiles",
          },
        );
        removed += response.removedImageCount;
      }
      browserSessionsRef.current.clear();
      setSelectedImage(null);
      setSelectedImageIds(new Set());
      setSelectedImageDetails({});
      await Promise.all([refreshCollections(), resetImages(selectedCollectionRef.current)]);
      if (inResultView) onRefreshActiveResult?.();
      setNotice("已从索引删除 {0} 张图片；原文件保留原状。", removed);
    } catch (reason) {
      setError(reason instanceof Error ? reason.message : String(reason));
    } finally {
      setBatchBusy(false);
    }
  };

  const executeTrashDelete = async (submittedIds: string[]) => {
    if (submittedIds.length === 0 || batchBusy || !idsAreInScope(submittedIds)) return;
    setBatchBusy(true);
    setError(null);
    try {
      const response = await trashCatalogImages(submittedIds);
      await Promise.all([
        refreshCollections(),
        resetImages(selectedCollectionRef.current),
      ]);
      browserSessionsRef.current.clear();
      if (inResultView) onRefreshActiveResult?.();
      if (response.complete) {
        setNotice("已将 {0} 个原文件移至系统回收站并移除索引记录。", response.trashedFileCount);
      } else {
        setError(
          "已移至回收站 {0} 个文件，另有 {1} 个文件失败：{2}",
          response.trashedFileCount,
          response.failedImageCount,
          response.failures[0]?.message ?? "未知原因",
        );
      }
    } catch (reason) {
      setError(reason instanceof Error ? reason.message : String(reason));
    } finally {
      setBatchBusy(false);
    }
  };

  const executePhysicalDelete = async (submittedIds: string[]) => {
    if (submittedIds.length === 0 || batchBusy || !idsAreInScope(submittedIds)) return;
    setBatchBusy(true);
    setError(null);
    try {
      const response = await callBackend<DeleteOriginalImagesResponse>(
        "images.deleteOriginals",
        {
          schemaVersion: 1,
          imageIds: submittedIds,
          confirmation: "deleteOriginalFiles",
        },
      );
      await Promise.all([
        refreshCollections(),
        resetImages(selectedCollectionRef.current),
      ]);
      browserSessionsRef.current.clear();
      if (inResultView) onRefreshActiveResult?.();
      if (response.complete) {
        setNotice("已永久删除 {0} 个原文件及其 catalog 记录。", response.deletedFileCount);
      } else {
        setError(
          "已删除 {0} 个原文件，清理 {1} 项 catalog 记录；{2} 项处理异常，请查看任务详情。",
        response.deletedFileCount, response.deletedImageCount, response.failedImageCount,
        );
      }
    } catch (reason) {
      setError(reason instanceof Error ? reason.message : String(reason));
    } finally {
      setPhysicalDeleteConfirmation(null);
      setBatchBusy(false);
    }
  };

  const exportTagSidecars = async (explicitIds?: string[]) => {
    const targetIds = explicitIds ?? (selectedImageIds.size > 0
      ? [...selectedImageIds]
      : selectedImage ? [selectedImage.imageId] : []);
    if (targetIds.length === 0 || batchBusy) return;
    if (targetIds.length > 500) {
      setError("导出 .txt 标签文件单批最多处理 500 张图片，请缩小选择范围。");
      return;
    }
    setBatchBusy(true);
    setError(null);
    try {
      // A single request lets the sidecar detect caption path conflicts across the whole selection.
      const { exportedCount, skippedCount, failedCount } = await callBackend<{
        exportedCount: number;
        skippedCount: number;
        failedCount: number;
      }>("tags.sidecar.export", {
        schemaVersion: 1,
        imageIds: targetIds,
        separator: ", ",
        replaceUnderscores: true,
        escapeParentheses: false,
        includeRating: false,
        overwrite: false,
      });
      if (failedCount === 0 && skippedCount === 0) {
        setNotice("已为 {0} 张图片导出同名 .txt 标签文件。", exportedCount);
      } else if (failedCount === 0) {
        setNotice("已导出 {0} 个 .txt 标签文件（跳过 {1}：文件已存在或没有可导出的标签）。", exportedCount, skippedCount);
      } else {
        setError(
          "已导出 {0} 个 .txt 标签文件（跳过 {1}，失败 {2}）。",
          exportedCount,
          skippedCount,
          failedCount,
        );
      }
    } catch (reason) {
      setError(reason instanceof Error ? reason.message : String(reason));
    } finally {
      setBatchBusy(false);
    }
  };

  const importTagSidecars = async (explicitIds?: string[]) => {
    const targetIds = explicitIds ?? (selectedImageIds.size > 0
      ? [...selectedImageIds]
      : selectedImage ? [selectedImage.imageId] : []);
    if (targetIds.length === 0 || batchBusy) return;
    setBatchBusy(true);
    setError(null);
    try {
      let importedImageCount = 0;
      let skippedCount = 0;
      let tagAssignmentCount = 0;
      let createdTagCount = 0;
      let failedCount = 0;
      const updatedAt = Date.now();
      for (const imageIds of batchesOf(targetIds, 500)) {
        const response = await callBackend<{
          importedImageCount: number;
          skippedCount: number;
          tagAssignmentCount: number;
          createdTagCount: number;
          failedCount: number;
        }>("tags.sidecar.import", {
          schemaVersion: 1,
          imageIds,
          createMissingTags: true,
          updatedAt,
        });
        importedImageCount += response.importedImageCount;
        skippedCount += response.skippedCount;
        tagAssignmentCount += response.tagAssignmentCount;
        createdTagCount += response.createdTagCount;
        failedCount += response.failedCount;
      }
      clearImageCatalogDetails();
      if (importedImageCount > 0) {
        await resetImages(selectedCollectionRef.current);
      }
      if (failedCount === 0) {
        setNotice(
          "已从同名 .txt 导入 {0} 张图片的标签（共写入 {1} 条标签，新建 {2} 个自定义标签，跳过 {3} 张）。",
          importedImageCount,
          tagAssignmentCount,
          createdTagCount,
          skippedCount,
        );
      } else {
        setError(
          "已导入 {0} 张图片的 .txt 标签，另有 {1} 张读取失败。",
          importedImageCount,
          failedCount,
        );
      }
    } catch (reason) {
      setError(reason instanceof Error ? reason.message : String(reason));
    } finally {
      setBatchBusy(false);
    }
  };

  const openCollectionTransfer = (
    action: CollectionTransferAction,
    imageIds: string[] = [...selectedImageIds],
  ) => {
    if (imageIds.length === 0) return;
    const existingTargets = collections.filter((collection) => collection.id !== selectedCollectionRef.current);
    setSelectionActionsExpanded(false);
    setCollectionTransferAction(action);
    collectionTransferSourceId.current = selectedCollectionRef.current;
    setCollectionTransferImageIds(imageIds);
    setCollectionTransferMode(existingTargets.length > 0 ? "existing" : "new");
    setCollectionTransferTargetId(existingTargets[0]?.id ?? "");
    setCollectionTransferName("");
  };

  const submitCollectionTransfer = async () => {
    const action = collectionTransferAction;
    const sourceCollectionId = collectionTransferSourceId.current;
    const submittedIds = collectionTransferImageIds;
    const newName = collectionTransferName.trim();
    if (!action || submittedIds.length === 0 || batchBusy) return;
    if (action === "move" && !sourceCollectionId) {
      setError("只有在具体图库中才能移动 membership。");
      return;
    }
    if (collectionTransferMode === "existing" && !collectionTransferTargetId) return;
    if (collectionTransferMode === "new" && !newName) return;

    setBatchBusy(true);
    setError(null);
    try {
      let targetId = collectionTransferTargetId;
      let targetName = collections.find((collection) => collection.id === targetId)?.name ?? t("目标图库");
      if (collectionTransferMode === "new") {
        const response = await callBackend<CollectionResponse>("collections.create", {
          schemaVersion: 1,
          id: await createUuidV7(),
          name: newName,
          createdAt: Date.now(),
        });
        targetId = response.collection.id;
        targetName = response.collection.name;
      }

      let addedImageCount = 0;
      for (const imageIds of batchesOf(submittedIds, 500)) {
        const response = await callBackend<AddCollectionImagesResponse>("collections.images.add", {
          schemaVersion: 1,
          collectionId: targetId,
          imageIds,
          addedAt: Date.now(),
        });
        addedImageCount += response.addedImageCount;
        if (action === "move" && sourceCollectionId) {
          await callBackend<RemoveCollectionImagesResponse>("collections.images.remove", {
            schemaVersion: 1,
            collectionId: sourceCollectionId,
            imageIds,
          });
        }
      }
      const affectedCollections = action === "move" && sourceCollectionId
        ? [sourceCollectionId, targetId]
        : [targetId];
      for (const id of affectedCollections) {
        const saved = browserSessionsRef.current.get(`collection:${id}`);
        if (saved) saved.firstPageLoaded = false;
      }

      setCollectionTransferAction(null);
      setCollectionTransferImageIds([]);
      const currentCollectionId = selectedCollectionRef.current;
      await Promise.all([
        refreshCollections(),
        currentCollectionId && affectedCollections.includes(currentCollectionId)
          ? resetImages(currentCollectionId)
          : Promise.resolve(),
      ]);
      if (action === "move" && sourceCollectionId) {
        setNotice("已将 {0} 项 membership 移动到“{1}”；原文件保留原状。", submittedIds.length, targetName);
      } else {
        setNotice("已向“{0}”新增 {1} 项 membership。", targetName, addedImageCount);
      }
    } catch (reason) {
      setError(reason instanceof Error ? reason.message : String(reason));
    } finally {
      setBatchBusy(false);
    }
  };

  const copyImagesToFolder = async (submittedIds: string[]) => {
    if (submittedIds.length === 0 || batchBusy) return;
    setSelectionActionsExpanded(false);
    const destination = await open({ multiple: false, directory: true });
    if (!destination || Array.isArray(destination)) return;
    setBatchBusy(true);
    setError(null);
    try {
      let copied = 0;
      let failed = 0;
      for (const imageIds of batchesOf(submittedIds, 500)) {
        const response = await callBackend<CopyOriginalImagesResponse>("images.files.copy", {
          schemaVersion: 1,
          imageIds,
          destination,
        });
        copied += response.copiedFileCount;
        failed += response.failedImageCount;
      }
      if (failed === 0) setNotice("已复制 {0} 个原文件到所选文件夹；同名文件保持原版本。", copied);
      else setError("已复制 {0} 个原文件，{1} 个文件复制失败。", copied, failed);
    } catch (reason) {
      setError(reason instanceof Error ? reason.message : String(reason));
    } finally {
      setBatchBusy(false);
    }
  };

  const copySelectedToFolder = () => copyImagesToFolder([...selectedImageIds]);

  const handleSingleImageTagsChanged = () => {
    if (hasAppliedTagFilters(appliedFiltersRef.current)) {
      void resetImages(selectedCollectionRef.current);
    }
  };

  const handleImageAttributesChanged = useCallback((imageId: string, attributes: ImageUserAttributes) => {
    const patchImage = (image: ImageSummary): ImageSummary =>
      image.imageId === imageId ? { ...image, ...attributes } : image;
    const patchDetails = (details: Record<string, ImageSummary>) => details[imageId]
      ? { ...details, [imageId]: patchImage(details[imageId]) }
      : details;
    imagesRef.current = imagesRef.current.map(patchImage);
    setImages((current) => current.map(patchImage));
    setSelectedImage((current) => current ? patchImage(current) : null);
    setSelectedImageDetails(patchDetails);
    for (const session of browserSessionsRef.current.values()) {
      session.images = session.images.map(patchImage);
      if (session.selectedImage) session.selectedImage = patchImage(session.selectedImage);
      session.selectedImageDetails = patchDetails(session.selectedImageDetails);
    }
    for (const session of nativePreviewSessions.current.values()) {
      session.navigationImages = session.navigationImages.map(patchImage);
      if (session.queue) session.queue = session.queue.map(patchImage);
    }
  }, [browserSessionsRef, imagesRef, nativePreviewSessions, setImages, setSelectedImage, setSelectedImageDetails]);

  const patchImageAvailability = useCallback((imageId: string, availability: string) => {
    const patchImage = (image: ImageSummary): ImageSummary =>
      image.imageId === imageId ? { ...image, availability } : image;
    const patchDetails = (details: Record<string, ImageSummary>) => details[imageId]
      ? { ...details, [imageId]: patchImage(details[imageId]) }
      : details;
    imagesRef.current = imagesRef.current.map(patchImage);
    setImages((current) => current.map(patchImage));
    setSelectedImage((current) => current ? patchImage(current) : null);
    setSelectedImageDetails(patchDetails);
    for (const session of browserSessionsRef.current.values()) {
      session.images = session.images.map(patchImage);
      if (session.selectedImage) session.selectedImage = patchImage(session.selectedImage);
      session.selectedImageDetails = patchDetails(session.selectedImageDetails);
    }
    for (const session of nativePreviewSessions.current.values()) {
      session.navigationImages = session.navigationImages.map(patchImage);
      if (session.queue) session.queue = session.queue.map(patchImage);
    }
  }, [browserSessionsRef, imagesRef, nativePreviewSessions, setImages, setSelectedImage, setSelectedImageDetails]);

  const checkImageAvailability = useCallback(async (imageIds: string[], quiet = false) => {
    const uniqueIds = [...new Set(imageIds)].slice(0, 100);
    if (uniqueIds.length === 0) return;
    try {
      const response = await callBackend<ImageAvailabilityCheckResponse>("images.availability.check", {
        schemaVersion: 1,
        imageIds: uniqueIds,
      });
      let availableCount = 0;
      let missingCount = 0;
      let deniedCount = 0;
      for (const item of response.items) {
        patchImageAvailability(item.imageId, item.availability);
        if (item.availability === "available") availableCount += 1;
        else if (item.availability === "permission_denied") deniedCount += 1;
        else missingCount += 1;
      }
      if (!quiet) {
        if (response.items.length === 1) {
          if (availableCount === 1) setNotice("原文件已恢复可用。");
          else if (deniedCount === 1) setError("原文件访问权限不足，请检查目录权限。");
          else setError("原文件仍不存在或已被移动，可在右侧详情栏或菜单中从索引移除。");
        } else if (missingCount === 0 && deniedCount === 0) {
          setNotice("已检测 {0} 张图片，原文件均可用。", availableCount);
        } else {
          setNotice(deniedCount > 0 ? "检测完成：{0} 张可用，{1} 张缺失，{2} 张无权限。" : "检测完成：{0} 张可用，{1} 张缺失。",
            availableCount, missingCount, deniedCount);
        }
      }
    } catch (reason) {
      if (!quiet) setError(reason instanceof Error ? reason.message : String(reason));
    }
  }, [patchImageAvailability, setError, setNotice]);

  const openImageContextMenu = useCallback((image: ImageSummary, x: number, y: number) => {
    setSelectedImage(image);
    setImageContextMenu({
      image,
      x: Math.min(x, window.innerWidth - 270),
      y: Math.max(40, Math.min(y, window.innerHeight - 430)),
    });
    void ensureImageCatalogDetails(image.imageId).catch((reason) => {
      setError(reason instanceof Error ? reason.message : String(reason));
    });
  }, [ensureImageCatalogDetails, setError, setSelectedImage]);

  const runImageContextAction = async (action: "copyName" | "copyPath" | "copyImage" | "reveal") => {
    const image = imageContextMenu?.image;
    if (!image) return;
    setImageContextMenu(null);
    try {
      if (action === "copyName") {
        await writeText(image.displayName);
        setNotice("文件名已复制。");
      } else if (action === "copyPath") {
        await writeText(image.path);
        setNotice("图片路径已复制。");
      } else if (action === "copyImage") {
        if (image.availability === "missing") {
          setError("原文件不存在或已被移动，无法复制图片到剪贴板。");
          return;
        }
        await copyImageToClipboard(image.path);
        setNotice("图片已复制到剪贴板。");
      } else {
        if (image.availability === "missing") {
          setError("原文件不存在或已被移动，无法在文件管理器中定位。");
          return;
        }
        try {
          await revealItemInDir(image.path);
        } catch {
          await checkImageAvailability([image.imageId], true);
          setError("无法在文件管理器中定位该文件，原文件可能已移动或被删除。");
        }
      }
    } catch (reason) {
      setError(reason instanceof Error ? reason.message : String(reason));
    }
  };

  const selectedImages = useMemo(
    () => [...selectedImageIds].flatMap((id) => selectedImageDetails[id] ? [selectedImageDetails[id]] : []),
    [selectedImageDetails, selectedImageIds],
  );
  const contextImageCatalogDetails = imageContextMenu
    ? imageCatalogDetails[imageContextMenu.image.imageId] ?? null
    : null;

  return {
    imageCatalogDetails,
    imageCatalogDetailsRef,
    imageCatalogDetailRequests,
    setImageCatalogDetails,
    cacheImageCatalogDetails,
    clearImageCatalogDetails,
    collectionTransferAction,
    setCollectionTransferAction,
    collectionTransferImageIds,
    setCollectionTransferImageIds,
    collectionTransferMode,
    setCollectionTransferMode,
    collectionTransferTargetId,
    setCollectionTransferTargetId,
    collectionTransferName,
    setCollectionTransferName,
    physicalDeleteConfirmation,
    setPhysicalDeleteConfirmation,
    imageContextMenu,
    setImageContextMenu,
    locateRequest,
    clearLocateRequest,
    consumeLocateRequest,
    selectedImages,
    contextImageCatalogDetails,
    activateImage,
    toggleImageSelection,
    selectImages,
    clearImageSelection,
    selectAllQuery,
    invertQuerySelection,
    locateFocusedOrSelectedImage,
    removeImagesFromCollection,
    removeSelectedFromCollection,
    deleteOriginals,
    deleteSelectedOriginals,
    removeImagesFromIndex,
    executeTrashDelete,
    executePhysicalDelete,
    exportTagSidecars,
    importTagSidecars,
    openCollectionTransfer,
    submitCollectionTransfer,
    copyImagesToFolder,
    copySelectedToFolder,
    handleSingleImageTagsChanged,
    handleImageAttributesChanged,
    patchImageAvailability,
    checkImageAvailability,
    openImageContextMenu,
    runImageContextAction,
  };
}
