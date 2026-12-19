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
import { taggerpackExportName } from "../data-exchange";
import { getDesktopPreferences } from "../preferences";
import type { ImageTagsResponse } from "../tag-editor";
import type {
  BrowserSession,
  Collection,
  ImportFailure,
  ImportFailureReport,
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
  const [importFailureReport, setImportFailureReport] = useState<ImportFailureReport | null>(null);
  const [taggerpackImportReview, setTaggerpackImportReview] = useState<TaggerpackImportReview | null>(null);
  const [shareExportOpen, setShareExportOpen] = useState(false);
  const cancelLocalImport = useRef(false);

  const importImages = async (
    collectionId: string | null = selectedCollectionRef.current,
    presetPaths?: string[],
  ): Promise<boolean> => {
    let selected: string | string[] | null;
    try {
      selected = presetPaths ?? await open({
        multiple: true,
        directory: false,
        filters: [{ name: t("图片"), extensions: ["avif", "bmp", "gif", "heic", "heif", "jpg", "jpeg", "png", "tif", "tiff", "webp"] }],
      });
    } catch (reason) {
      setImportFailureReport({ message: t("选择导入来源失败：{0}", String(reason)) });
      return false;
    }
    if (!selected) return false;
    const paths = Array.isArray(selected) ? selected : [selected];
    if (paths.length === 0) return false;
    cancelLocalImport.current = false;
    let imported = 0;
    let reused = 0;
    let failed = 0;
    let completed = 0;
    const failures: ImportFailure[] = [];
    setLocalImport({ completed, total: paths.length, imported, reused, failed, cancelling: false });
    setImportFailureReport(null);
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
        for (const item of result.items) {
          if (failures.length >= 100) break;
          if (item.status === "failed") failures.push({
            displayName: item.displayName,
            code: item.code ?? "image_import_failed",
            message: item.message,
          });
        }
        completed += batch.length;
        setLocalImport({ completed, total: paths.length, imported, reused, failed, cancelling: false });
      }
      const cancelled = completed < paths.length;
      if (cancelled) {
        setNotice("导入已取消：完成 {0}/{1}，新增 {2}，复用 {3}，失败 {4}。", completed, paths.length, imported, reused, failed);
      } else {
        setNotice("导入完成：新增 {0}，复用 {1}，失败 {2}。", imported, reused, failed);
      }
      try {
        await Promise.all([refreshCollections(), resetImages(selectedCollectionRef.current)]);
      } catch (reason) {
        setError("导入结束后刷新图库异常：{0}", String(reason));
      }
    } catch (reason) {
      if (failed > 0) setError("数据导入异常：{0}", String(reason));
      else setImportFailureReport({ message: String(reason) });
    } finally {
      if (failed > 0) setImportFailureReport({ items: failures, failedCount: failed });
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
        defaultPath: format === "taggerpack" ? taggerpackExportName(scope, includeOriginals) : `alice-export.${extension}`,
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
    setImportFailureReport(null);
    try {
      const result = await importCatalogData(source, collectionId, overwriteHashes, conflictPolicy);
      if (result.failedCount > 0) {
        setImportFailureReport({ items: result.failures, failedCount: result.failedCount, importedCount: result.importedCount });
      } else {
        setNotice("已完成 {0} 项图片数据导入。", result.importedCount);
      }
    } catch (reason) {
      setImportFailureReport({ message: String(reason) });
      setDataExchangeActivity(null);
      setBusy(false);
      return;
    }
    try {
      for (const session of browserSessionsRef.current.values()) session.firstPageLoaded = false;
      imageCatalogDetailsRef.current = {};
      imageCatalogDetailRequests.current.clear();
      setImageCatalogDetails({});
      await Promise.all([refreshCollections(), resetImages(selectedCollectionRef.current)]);
    } catch (reason) {
      setError("导入结束后刷新图库异常：{0}", String(reason));
    } finally {
      setDataExchangeActivity(null);
      setBusy(false);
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
      setImportFailureReport({ message: t("数据包选择异常：{0}", String(reason)) });
      return;
    }
    if (!source || Array.isArray(source)) {
      setBusy(false);
      return;
    }
    const isTaggerpack = source.toLowerCase().endsWith(".taggerpack");
    const defaultAction = getDesktopPreferences().tagImportConflictAction;
    if (!isTaggerpack || defaultAction !== "manual") {
      // The import command evaluates conflicts against the current local state.
      // Automatic rules don't need to extract or inspect the package twice.
      await runCatalogImport(source, collectionId, [], scope, isTaggerpack && defaultAction !== "manual" ? defaultAction : "skip");
      return;
    }
    setImportFailureReport(null);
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
      setImportFailureReport({ message: t("数据包检查异常：{0}", String(reason)) });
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
    importFailureReport,
    setImportFailureReport,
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
