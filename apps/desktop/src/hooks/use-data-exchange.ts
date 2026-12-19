import { useUiText } from "../ui-text";
import { useRef, useState, type MutableRefObject } from "react";
import { open, save } from "@tauri-apps/plugin-dialog";
import {
  callBackend,
  exportCatalogData,
  importCatalogData,
  previewCatalogImport,
  type ExportPrivacyOptions,
  type TagConflictPolicy,
} from "../backend";
import type { ImageTagsResponse } from "../tag-editor";
import type {
  BrowserSession,
  Collection,
  ImportFailure,
  ImportResponse,
  LocalImportProgress,
  TaggerpackImportReview,
} from "../app-types";

interface UseDataExchangeOptions {
  busy: boolean;
  setBusy: (busy: boolean) => void;
  collections: Collection[];
  selectedCollectionRef: MutableRefObject<string | null>;
  browserSessionsRef: MutableRefObject<Map<string, BrowserSession>>;
  imageCatalogDetailsRef: MutableRefObject<Record<string, ImageTagsResponse>>;
  imageCatalogDetailRequests: MutableRefObject<Map<string, Promise<ImageTagsResponse>>>;
  setImageCatalogDetails: (details: Record<string, ImageTagsResponse>) => void;
  refreshCollections: () => Promise<void>;
  resetImages: (collectionId: string | null) => Promise<void>;
  setError: (message: string | null, ...values: (string | number)[]) => void;
  setNotice: (message: string, ...values: (string | number)[]) => void;
}

export function useDataExchange({
  busy,
  setBusy,
  collections,
  selectedCollectionRef,
  browserSessionsRef,
  imageCatalogDetailsRef,
  imageCatalogDetailRequests,
  setImageCatalogDetails,
  refreshCollections,
  resetImages,
  setError,
  setNotice,
}: UseDataExchangeOptions) {
  const t = useUiText();
  const [localImport, setLocalImport] = useState<LocalImportProgress | null>(null);
  const [dataExchangeActivity, setDataExchangeActivity] = useState<{ label: string; scope: string } | null>(null);
  const [importFailures, setImportFailures] = useState<ImportFailure[]>([]);
  const [exchangeFailureCount, setExchangeFailureCount] = useState<number | null>(null);
  const [taggerpackImportReview, setTaggerpackImportReview] = useState<TaggerpackImportReview | null>(null);
  const [shareExportOpen, setShareExportOpen] = useState(false);
  const cancelLocalImport = useRef(false);

  const importImages = async (
    collectionId: string | null = selectedCollectionRef.current,
    presetPaths?: string[],
  ): Promise<boolean> => {
    const selected = presetPaths ?? (await open({
      multiple: true,
      directory: false,
      filters: [{ name: t("图片"), extensions: ["avif", "bmp", "gif", "heic", "heif", "jpg", "jpeg", "png", "tif", "tiff", "webp"] }],
    }));
    if (!selected) return false;
    const paths = Array.isArray(selected) ? selected : [selected];
    if (paths.length === 0) return false;
    cancelLocalImport.current = false;
    let imported = 0;
    let reused = 0;
    let failed = 0;
    let completed = 0;
    setLocalImport({ completed, total: paths.length, imported, reused, failed, cancelling: false });
    setImportFailures([]);
    setExchangeFailureCount(null);
    setBusy(true);
    setError(null);
    try {
      for (let offset = 0; offset < paths.length; offset += 8) {
        if (cancelLocalImport.current) break;
        const batch = paths.slice(offset, offset + 8);
        const result = await callBackend<ImportResponse>("images.importFiles", {
          schemaVersion: 1,
          collectionId,
          paths: batch,
          importedAt: Date.now(),
        });
        imported += result.imported;
        reused += result.reused;
        failed += result.failed;
        setImportFailures((current) => [
          ...current,
          ...result.items.filter((item) => item.status === "failed").map((item) => ({
            displayName: item.displayName,
            code: item.code ?? "image_import_failed",
          })),
        ]);
        completed += batch.length;
        setLocalImport({ completed, total: paths.length, imported, reused, failed, cancelling: false });
      }
      const cancelled = completed < paths.length;
      if (cancelled) {
        setNotice("导入已取消：完成 {0}/{1}，新增 {2}，复用 {3}，失败 {4}。", completed, paths.length, imported, reused, failed);
      } else {
        setNotice("导入完成：新增 {0}，复用 {1}，失败 {2}。", imported, reused, failed);
      }
      await Promise.all([refreshCollections(), resetImages(selectedCollectionRef.current)]);
    } catch (reason) {
      setError(String(reason));
    } finally {
      setBusy(false);
      setLocalImport(null);
    }
    return true;
  };

  const exportData = async (
    format: "json" | "csv" | "taggerpack",
    includeOriginals = false,
    privacy?: ExportPrivacyOptions,
  ) => {
    if (busy) return;
    const collectionId = selectedCollectionRef.current;
    const scope = collections.find((collection) => collection.id === collectionId)?.name ?? t("全部图片");
    const extension = format === "taggerpack" ? "taggerpack" : format;
    setBusy(true);
    setError(null);
    try {
      const destination = await save({
        defaultPath: `alice-export.${extension}`,
        filters: [{ name: format === "taggerpack" ? t("ALICE 图库包") : t("{0} 数据", format.toUpperCase()), extensions: [extension] }],
      });
      if (!destination) return;
      setDataExchangeActivity({ label: "正在导出数据", scope });
      const result = await exportCatalogData(destination, format, collectionId, includeOriginals, privacy);
      const filteredSuffix = result.filteredCount && result.filteredCount > 0
        ? t("（已按分级过滤 {0} 张）", result.filteredCount)
        : "";
      if (result.failedCount > 0) {
        setNotice("已导出 {0} 张图片的数据{1}。另有 {2} 张因原图无法读取而跳过；恢复或重新关联原图后可重试。", result.imageCount, filteredSuffix, result.failedCount);
      } else {
        setNotice(includeOriginals ? "已导出 {0} 张图片的图库包与原图{1}。" : "已导出 {0} 张图片的数据{1}。", result.imageCount, filteredSuffix);
      }
    } catch (reason) {
      setError("数据导出异常：{0}", reason instanceof Error ? reason.message : String(reason));
    } finally {
      setBusy(false);
      setDataExchangeActivity(null);
    }
  };

  const runCatalogImport = async (
    source: string,
    collectionId: string | null,
    overwriteHashes: string[] = [],
    scope = t("全部图片"),
    conflictPolicy: TagConflictPolicy = "skip",
  ) => {
    setBusy(true);
    setError(null);
    setDataExchangeActivity({ label: "正在导入数据", scope });
    setImportFailures([]);
    setExchangeFailureCount(null);
    try {
      const result = await importCatalogData(source, collectionId, overwriteHashes, conflictPolicy);
      setImportFailures(result.failures);
      setExchangeFailureCount(result.failedCount);
      for (const session of browserSessionsRef.current.values()) session.firstPageLoaded = false;
      imageCatalogDetailsRef.current = {};
      imageCatalogDetailRequests.current.clear();
      setImageCatalogDetails({});
      await Promise.all([refreshCollections(), resetImages(selectedCollectionRef.current)]);
      if (result.failedCount > 0) setError("导入已结束：成功 {0} 项，失败 {1} 项。请展开失败明细查看原因。", result.importedCount, result.failedCount);
      else setNotice("已完成 {0} 项图片数据导入。", result.importedCount);
    } catch (reason) {
      setError("数据导入异常：{0}", reason instanceof Error ? reason.message : String(reason));
    } finally {
      setBusy(false);
      setDataExchangeActivity(null);
    }
  };

  const importData = async () => {
    if (busy) return;
    const collectionId = selectedCollectionRef.current;
    const scope = collections.find((collection) => collection.id === collectionId)?.name ?? t("全部图片");
    setBusy(true);
    setError(null);
    let source: string | string[] | null;
    try {
      source = await open({
        multiple: false,
        directory: false,
        filters: [{ name: t("ALICE 数据交换"), extensions: ["taggerpack", "json", "csv"] }],
      });
    } catch (reason) {
      setBusy(false);
      setError("数据包选择异常：{0}", reason instanceof Error ? reason.message : String(reason));
      return;
    }
    if (!source || Array.isArray(source)) {
      setBusy(false);
      return;
    }
    const isTaggerpack = source.toLowerCase().endsWith(".taggerpack");
    if (!isTaggerpack) {
      setBusy(false);
      await runCatalogImport(source, collectionId, [], scope);
      return;
    }
    setDataExchangeActivity({ label: "正在检查图库包", scope });
    try {
      const preview = await previewCatalogImport(source);
      if (preview.conflicts.length > 0) {
        setTaggerpackImportReview({
          source,
          collectionId,
          preview,
          overwriteHashes: new Set(),
          conflictPolicy: "skip",
        });
        return;
      }
    } catch (reason) {
      setError("数据包检查异常：{0}", reason instanceof Error ? reason.message : String(reason));
      return;
    } finally {
      setBusy(false);
      setDataExchangeActivity(null);
    }
    await runCatalogImport(source, collectionId, [], scope);
  };

  const setTaggerpackConflictDecision = (hash: string, overwrite: boolean) => {
    setTaggerpackImportReview((current) => {
      if (!current) return current;
      const overwriteHashes = new Set(current.overwriteHashes);
      if (overwrite) overwriteHashes.add(hash);
      else overwriteHashes.delete(hash);
      return { ...current, conflictPolicy: "skip", overwriteHashes };
    });
  };

  const setTaggerpackConflictPolicy = (policy: TagConflictPolicy) => {
    setTaggerpackImportReview((current) => {
      if (!current) return current;
      const overwriteHashes = policy === "overwrite"
        ? new Set(current.preview.conflicts.map((conflict) => conflict.contentSha256))
        : new Set<string>();
      return { ...current, conflictPolicy: policy, overwriteHashes };
    });
  };

  const overwriteAllTaggerpackConflicts = () => {
    setTaggerpackConflictPolicy("overwrite");
  };

  const continueTaggerpackImport = async () => {
    const review = taggerpackImportReview;
    if (!review || busy) return;
    setTaggerpackImportReview(null);
    await runCatalogImport(
      review.source,
      review.collectionId,
      [...review.overwriteHashes],
      collections.find((collection) => collection.id === review.collectionId)?.name ?? t("全部图片"),
      review.conflictPolicy,
    );
  };

  return {
    localImport,
    setLocalImport,
    dataExchangeActivity,
    importFailures,
    setImportFailures,
    exchangeFailureCount,
    setExchangeFailureCount,
    taggerpackImportReview,
    setTaggerpackImportReview,
    shareExportOpen,
    setShareExportOpen,
    cancelLocalImport,
    importImages,
    exportData,
    importData,
    setTaggerpackConflictDecision,
    setTaggerpackConflictPolicy,
    overwriteAllTaggerpackConflicts,
    continueTaggerpackImport,
  };
}
