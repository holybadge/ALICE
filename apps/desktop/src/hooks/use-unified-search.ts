import { useCallback, useEffect, useMemo, useRef, useState } from "react";
import { open } from "@tauri-apps/plugin-dialog";
import { callBackend, type JsonObject } from "../backend";
import type { AppliedFilters, ImageSummary } from "../app-types";
import { imageQuery } from "../filter-model";
import { isColorFilter } from "../color-query";
import { useUiText } from "../ui-text";
import { buildSemanticIndex, importSemanticModel } from "../semantic-models";
import type { SearchMode } from "../search-modes";

export interface EmbeddingModelSummary {
  modelId: string;
  modelRevision: string;
  displayName?: string;
  dimension: number;
  dtype: string;
  imageCount: number;
  totalCatalogImages?: number;
  installed?: boolean;
  supportsTextSearch?: boolean;
  supportsImageSearch?: boolean;
}

interface EmbeddingModelsResponse extends JsonObject {
  totalCatalogImages?: number;
  models: EmbeddingModelSummary[];
}

export interface SemanticSearchHit {
  score: number;
  image: ImageSummary;
}

export interface SemanticSearchResponse extends JsonObject {
  modelId: string;
  modelRevision: string;
  dimension: number;
  candidateCount: number;
  totalIndexedCount: number;
  elapsedMs: number;
  hits: SemanticSearchHit[];
}

export interface FingerprintMatchesResponse extends JsonObject {
  referenceIndexed: boolean;
  compared: number;
  hits: Array<{
    image: ImageSummary;
    sameContentHash: boolean;
    differingBits: number;
  }>;
}

export type ActiveResultView = "none" | "semantic" | "fingerprint";

const SEMANTIC_RESULT_STEP = 80;
const SEMANTIC_RESULT_MAX = 500;

export interface ResultBadge {
  label: string;
  title?: string;
}

function buildSemanticFilterPayload(
  collectionId: string | null,
  filters: AppliedFilters,
): JsonObject {
  const raw = (imageQuery(collectionId, filters).query ?? {}) as JsonObject;
  const payload: JsonObject = {};
  for (const [key, value] of Object.entries(raw)) {
    if (key === "sort" || key === "limit") continue;
    if (key === "colors" && !isColorFilter(value)) continue;
    if (
      key === "colors" &&
      typeof value === "object" &&
      value !== null &&
      "all" in value &&
      "any" in value &&
      "none" in value
    ) {
      const c = value as { all: unknown[]; any: unknown[]; none: unknown[] };
      if (c.all.length === 0 && c.any.length === 0 && c.none.length === 0) continue;
    }
    payload[key] = value;
  }
  return payload;
}

interface UseUnifiedSearchArgs {
  semanticAvailable: boolean;
  fingerprintsAvailable: boolean;
  selectedCollection: string | null;
  appliedFilters: AppliedFilters;
  appliedFilterCount: number;
  inferenceBackend: string;
  indexingActive: boolean;
  onJobCreated: () => void;
  onError: (message: string | null) => void;
  onNotice: (message: string) => void;
}

export function useUnifiedSearch({
  semanticAvailable,
  fingerprintsAvailable,
  selectedCollection,
  appliedFilters,
  appliedFilterCount,
  inferenceBackend,
  indexingActive,
  onJobCreated,
  onError,
  onNotice,
}: UseUnifiedSearchArgs) {
  const t = useUiText();
  const [searchMode, setSearchMode] = useState<SearchMode>("filename");
  const [resultView, setResultView] = useState<ActiveResultView>("none");

  // Semantic models state
  const [models, setModels] = useState<EmbeddingModelSummary[]>([]);
  const [modelsLoaded, setModelsLoaded] = useState(false);
  const [loadingModels, setLoadingModels] = useState(false);
  const [totalCatalogImages, setTotalCatalogImages] = useState(0);
  const [selectedModelKey, setSelectedModelKey] = useState("");
  const [startingIndex, setStartingIndex] = useState(false);
  const [installingModel, setInstallingModel] = useState(false);

  // Semantic query state
  const [semanticQueryDraft, setSemanticQueryDraft] = useState("");
  const [submittedSemanticQuery, setSubmittedSemanticQuery] = useState("");
  const [referenceImagePath, setReferenceImagePath] = useState<string | null>(null);
  const [positiveSeeds, setPositiveSeeds] = useState<ImageSummary[]>([]);
  const [negativeSeeds, setNegativeSeeds] = useState<ImageSummary[]>([]);
  const [applyDeterministicFilters, setApplyDeterministicFilters] = useState(false);
  const [negativeWeight, setNegativeWeight] = useState(0.75);
  const [minimumScore, setMinimumScore] = useState(0);
  const [semanticSearching, setSemanticSearching] = useState(false);
  const [semanticResult, setSemanticResult] = useState<SemanticSearchResponse | null>(null);
  const [semanticError, setSemanticError] = useState<"seed_not_indexed" | "search_failed" | null>(null);
  const [semanticLimit, setSemanticLimit] = useState(SEMANTIC_RESULT_STEP);
  const [semanticShowingMore, setSemanticShowingMore] = useState(false);
  const [semanticShowMoreFailed, setSemanticShowMoreFailed] = useState(false);

  // Fingerprint similar state
  const [fingerprintReference, setFingerprintReference] = useState<ImageSummary | null>(null);
  const [fingerprintLoading, setFingerprintLoading] = useState(false);
  const [fingerprintResult, setFingerprintResult] = useState<FingerprintMatchesResponse | null>(null);
  const [fingerprintError, setFingerprintError] = useState<string | null>(null);
  const [fingerprintRevision, setFingerprintRevision] = useState(0);

  const wasIndexingRef = useRef(indexingActive);
  const semanticRequestId = useRef(0);
  const fingerprintRequestId = useRef(0);

  // Sync default deterministic filter toggle when entering semantic view with active scope
  const hasFilterScope = Boolean(selectedCollection || appliedFilterCount > 0);
  const prevResultViewRef = useRef<ActiveResultView>("none");
  useEffect(() => {
    if (prevResultViewRef.current === "none" && resultView === "semantic") {
      setApplyDeterministicFilters(hasFilterScope);
    }
    prevResultViewRef.current = resultView;
  }, [hasFilterScope, resultView]);

  const loadModels = useCallback(async () => {
    if (!semanticAvailable) return;
    setLoadingModels(true);
    try {
      const response = await callBackend<EmbeddingModelsResponse>("embeddings.models.list", {});
      const list = Array.isArray(response.models) ? response.models : [];
      setModels(list);
      setModelsLoaded(true);
      if (typeof response.totalCatalogImages === "number") {
        setTotalCatalogImages(response.totalCatalogImages);
      }
      setSelectedModelKey((current) => {
        if (current && list.some((m) => `${m.modelId}@${m.modelRevision}` === current)) {
          return current;
        }
        return list[0] ? `${list[0].modelId}@${list[0].modelRevision}` : "";
      });
    } catch {
      setModelsLoaded(true);
      onError("加载语义模型列表失败，请稍后刷新。");
    } finally {
      setLoadingModels(false);
    }
  }, [onError, semanticAvailable]);

  // Lazy-load semantic models when user enters semantic mode or result view
  useEffect(() => {
    if (semanticAvailable && !modelsLoaded && !loadingModels && (searchMode === "semantic" || resultView === "semantic")) {
      void loadModels();
    }
  }, [loadModels, loadingModels, modelsLoaded, resultView, searchMode, semanticAvailable]);

  // Refresh indexed counts when background indexing finishes
  useEffect(() => {
    if (wasIndexingRef.current && !indexingActive && semanticAvailable && modelsLoaded) {
      void loadModels();
    }
    wasIndexingRef.current = indexingActive;
  }, [indexingActive, loadModels, modelsLoaded, semanticAvailable]);

  // If semantic becomes unavailable, fall back cleanly
  useEffect(() => {
    if (!semanticAvailable && searchMode === "semantic") {
      setSearchMode("filename");
    }
    if (!semanticAvailable && resultView === "semantic") {
      setResultView("none");
    }
  }, [resultView, searchMode, semanticAvailable]);

  const activeModel = useMemo(
    () => models.find((m) => `${m.modelId}@${m.modelRevision}` === selectedModelKey) ?? models[0] ?? null,
    [models, selectedModelKey],
  );

  const activeModelTotal = activeModel?.totalCatalogImages ?? totalCatalogImages;
  const missingIndexCount = activeModel ? Math.max(0, activeModelTotal - activeModel.imageCount) : 0;

  const hasSemanticQuery =
    positiveSeeds.length > 0 ||
    submittedSemanticQuery.trim().length > 0 ||
    referenceImagePath !== null;

  const runSemanticSearch = useCallback(async (expandedLimit?: number) => {
    const expanding = expandedLimit !== undefined;
    const limit = expandedLimit ?? SEMANTIC_RESULT_STEP;
    const effectiveText = submittedSemanticQuery.trim();
    const reqId = ++semanticRequestId.current;
    setSemanticShowingMore(expanding);
    setSemanticShowMoreFailed(false);
    if (!expanding) {
      setSemanticResult(null);
      setSemanticError(null);
      setSemanticLimit(limit);
    }
    if (!activeModel || activeModel.imageCount === 0 || (positiveSeeds.length === 0 && effectiveText.length === 0 && !referenceImagePath)) {
      setSemanticSearching(false);
      setSemanticShowingMore(false);
      return;
    }
    setSemanticSearching(!expanding);
    try {
      const params: JsonObject = {
        schemaVersion: 1,
        modelId: activeModel.modelId,
        modelRevision: activeModel.modelRevision,
        negativeWeight,
        excludeSeeds: positiveSeeds.length > 0,
        limit,
      };
      if (effectiveText.length > 0) params.queryText = effectiveText;
      if (referenceImagePath) params.referenceImagePath = referenceImagePath;
      if (positiveSeeds.length > 0) params.positiveImageIds = positiveSeeds.map((img) => img.imageId);
      if (negativeSeeds.length > 0) params.negativeImageIds = negativeSeeds.map((img) => img.imageId);
      if (minimumScore > 0) params.minimumScore = minimumScore;
      if (applyDeterministicFilters) {
        const filter = buildSemanticFilterPayload(selectedCollection, appliedFilters);
        if (Object.keys(filter).length > 0) params.filter = filter;
      }
      const response = await callBackend<SemanticSearchResponse>("embeddings.search", params);
      if (reqId !== semanticRequestId.current) return;
      setSemanticResult(response);
      setSemanticLimit(limit);
    } catch (reason) {
      if (reqId !== semanticRequestId.current) return;
      if (expanding) {
        setSemanticShowMoreFailed(true);
      } else {
        setSemanticError(String(reason).includes("seed_not_indexed") ? "seed_not_indexed" : "search_failed");
      }
    } finally {
      if (reqId === semanticRequestId.current) {
        setSemanticSearching(false);
        setSemanticShowingMore(false);
      }
    }
  }, [
    activeModel,
    appliedFilters,
    applyDeterministicFilters,
    minimumScore,
    negativeSeeds,
    negativeWeight,
    positiveSeeds,
    referenceImagePath,
    selectedCollection,
    submittedSemanticQuery,
  ]);

  // Auto-run semantic search when in semantic result view and inputs change
  useEffect(() => {
    if (resultView !== "semantic") return;
    void runSemanticSearch();
    return () => { semanticRequestId.current++; };
  }, [resultView, runSemanticSearch]);

  const semanticResultAtLimit = semanticResult !== null &&
    semanticResult.hits.length === semanticLimit &&
    semanticResult.candidateCount > semanticLimit;
  const canShowMoreSemanticResults = semanticResultAtLimit && semanticLimit < SEMANTIC_RESULT_MAX;

  const showMoreSemanticResults = () => {
    if (resultView !== "semantic" || !canShowMoreSemanticResults || semanticSearching || semanticShowingMore) return;
    void runSemanticSearch(Math.min(semanticLimit + SEMANTIC_RESULT_STEP, SEMANTIC_RESULT_MAX));
  };

  // Auto-run fingerprint search when in fingerprint result view
  useEffect(() => {
    if (resultView !== "fingerprint" || !fingerprintReference) {
      return;
    }
    const reqId = ++fingerprintRequestId.current;
    setFingerprintLoading(true);
    setFingerprintResult(null);
    setFingerprintError(null);
    void callBackend<FingerprintMatchesResponse>("duplicates.similar", {
      schemaVersion: 1,
      imageId: fingerprintReference.imageId,
      limit: 80,
    })
      .then((matches) => {
        if (reqId === fingerprintRequestId.current) {
          setFingerprintResult(matches);
        }
      })
      .catch(() => {
        if (reqId === fingerprintRequestId.current) {
          setFingerprintError("请检查指纹检测任务是否完成，然后刷新检索结果。");
        }
      })
      .finally(() => {
        if (reqId === fingerprintRequestId.current) {
          setFingerprintLoading(false);
        }
      });
  }, [fingerprintReference, fingerprintRevision, resultView]);

  const submitSemanticText = useCallback(
    (overrideText?: string) => {
      const text = (overrideText ?? semanticQueryDraft).trim();
      if (overrideText !== undefined) {
        setSemanticQueryDraft(overrideText);
      }
      setSubmittedSemanticQuery(text);
      if (text.length === 0 && positiveSeeds.length === 0 && !referenceImagePath) {
        setSemanticResult(null);
        if (resultView === "semantic") setResultView("none");
        return;
      }
      setSearchMode("semantic");
      setResultView("semantic");
      if (resultView === "semantic" && text === submittedSemanticQuery && activeModel) {
        void runSemanticSearch();
      }
    },
    [activeModel, positiveSeeds.length, referenceImagePath, resultView, runSemanticSearch, semanticQueryDraft, submittedSemanticQuery],
  );

  const pickExternalReferenceImage = useCallback(async () => {
    try {
      const selected = await open({
        multiple: false,
        directory: false,
        title: t("选择外部参考图片进行语义搜图"),
        filters: [{ name: t("图片文件"), extensions: ["png", "jpg", "jpeg", "webp", "gif"] }],
      });
      if (typeof selected === "string" && selected.trim().length > 0) {
        setReferenceImagePath(selected);
        setSearchMode("semantic");
        setResultView("semantic");
      }
    } catch (reason) {
      onError(reason instanceof Error ? reason.message : String(reason));
    }
  }, [onError, t]);

  const clearExternalReferenceImage = useCallback(() => {
    setReferenceImagePath(null);
  }, []);

  const findSemanticImage = useCallback((image: ImageSummary) => {
    setPositiveSeeds([image]);
    setNegativeSeeds([]);
    setFingerprintReference(image);
    setSearchMode("semantic");
    setResultView("semantic");
  }, []);

  const openFingerprintSimilar = useCallback((image: ImageSummary) => {
    setFingerprintReference(image);
    setResultView("fingerprint");
  }, []);

  const findSimilarImage = useCallback(
    (image: ImageSummary) => {
      // If fingerprints are available and semantic is not available (or has no model), use fingerprints.
      // If semantic is available and models are loaded with indexed images, prefer semantic; otherwise fingerprints if available.
      if (fingerprintsAvailable && (!semanticAvailable || (modelsLoaded && (!activeModel || activeModel.imageCount === 0)))) {
        openFingerprintSimilar(image);
      } else if (semanticAvailable) {
        findSemanticImage(image);
      } else if (fingerprintsAvailable) {
        openFingerprintSimilar(image);
      }
    },
    [activeModel, findSemanticImage, fingerprintsAvailable, modelsLoaded, openFingerprintSimilar, semanticAvailable],
  );

  const switchResultAlgorithm = useCallback(
    (target: "semantic" | "fingerprint") => {
      if (target === "fingerprint") {
        if (!fingerprintsAvailable) return;
        const ref = fingerprintReference ?? positiveSeeds[0] ?? null;
        if (ref) {
          setFingerprintReference(ref);
          setResultView("fingerprint");
        }
      } else {
        if (!semanticAvailable) return;
        if (positiveSeeds.length === 0 && fingerprintReference) {
          setPositiveSeeds([fingerprintReference]);
          setNegativeSeeds([]);
        }
        setSearchMode("semantic");
        setResultView("semantic");
      }
    },
    [fingerprintReference, fingerprintsAvailable, positiveSeeds, semanticAvailable],
  );

  const addSemanticSeed = useCallback((image: ImageSummary, polarity: "positive" | "negative") => {
    if (polarity === "positive") {
      setNegativeSeeds((current) => current.filter((item) => item.imageId !== image.imageId));
      setPositiveSeeds((current) =>
        current.some((item) => item.imageId === image.imageId) ? current : [...current, image],
      );
    } else {
      setPositiveSeeds((current) => current.filter((item) => item.imageId !== image.imageId));
      setNegativeSeeds((current) =>
        current.some((item) => item.imageId === image.imageId) ? current : [...current, image],
      );
    }
    setSearchMode("semantic");
    setResultView("semantic");
  }, []);

  const removeSemanticSeed = useCallback((imageId: string, polarity: "positive" | "negative") => {
    if (polarity === "positive") {
      setPositiveSeeds((current) => current.filter((item) => item.imageId !== imageId));
    } else {
      setNegativeSeeds((current) => current.filter((item) => item.imageId !== imageId));
    }
  }, []);

  const addSelectedAsSeed = useCallback((selectedImages: ImageSummary[], polarity: "positive" | "negative") => {
    if (selectedImages.length === 0) return;
    if (polarity === "positive") {
      setPositiveSeeds((current) => {
        const existing = new Set(current.map((item) => item.imageId));
        const added = selectedImages.filter((item) => !existing.has(item.imageId));
        return [...current, ...added];
      });
      const addedIds = new Set(selectedImages.map((item) => item.imageId));
      setNegativeSeeds((current) => current.filter((item) => !addedIds.has(item.imageId)));
    } else {
      setNegativeSeeds((current) => {
        const existing = new Set(current.map((item) => item.imageId));
        const added = selectedImages.filter((item) => !existing.has(item.imageId));
        return [...current, ...added];
      });
      const addedIds = new Set(selectedImages.map((item) => item.imageId));
      setPositiveSeeds((current) => current.filter((item) => !addedIds.has(item.imageId)));
    }
    setSearchMode("semantic");
    setResultView("semantic");
  }, []);

  const clearResultView = useCallback(() => {
    setResultView("none");
    setSemanticQueryDraft("");
    setSubmittedSemanticQuery("");
    setReferenceImagePath(null);
    setPositiveSeeds([]);
    setNegativeSeeds([]);
    setSemanticResult(null);
    setSemanticError(null);
    setFingerprintReference(null);
    setFingerprintResult(null);
    setFingerprintError(null);
  }, []);

  const refreshActiveResult = useCallback(() => {
    if (resultView === "semantic") {
      void loadModels();
    } else if (resultView === "fingerprint") {
      setFingerprintRevision((n) => n + 1);
    }
  }, [resultView, loadModels]);

  const startBackgroundIndex = useCallback(async () => {
    if (!activeModel || startingIndex || indexingActive) return;
    setStartingIndex(true);
    try {
      const response = await buildSemanticIndex(activeModel, inferenceBackend);
      if (response.alreadyIndexed) {
        onNotice(t("当前图库所有可用图片均已建立语义向量索引。"));
        await loadModels();
      } else {
        onNotice(t("已开始在后台为 {0} 张图片建立语义向量索引。", response.missingCount));
        onJobCreated();
      }
    } catch (reason) {
      onError(reason instanceof Error ? reason.message : String(reason));
    } finally {
      setStartingIndex(false);
    }
  }, [activeModel, indexingActive, inferenceBackend, loadModels, onError, onJobCreated, onNotice, startingIndex, t]);

  const handleImportModelDirectory = useCallback(async () => {
    setInstallingModel(true);
    try {
      const installed = await importSemanticModel("auto", t("选择语义模型目录（SigLIP 2 / SigLIP / CLIP）"));
      if (!installed) return;
      onNotice(t("已导入 {0}，请建立语义索引。", installed.displayName));
      await loadModels();
    } catch (reason) {
      onError(reason instanceof Error ? reason.message : String(reason));
    } finally {
      setInstallingModel(false);
    }
  }, [loadModels, onError, onNotice, t]);

  // Derived images and badges for VirtualGallery
  const resultImages = useMemo<ImageSummary[]>(() => {
    if (resultView === "semantic") {
      return hasSemanticQuery ? (semanticResult?.hits.map((hit) => hit.image) ?? []) : [];
    }
    if (resultView === "fingerprint") {
      return fingerprintResult?.hits.map((hit) => hit.image) ?? [];
    }
    return [];
  }, [fingerprintResult, hasSemanticQuery, resultView, semanticResult]);

  const resultBadges = useMemo<Map<string, ResultBadge> | undefined>(() => {
    if (resultView === "semantic" && semanticResult) {
      const map = new Map<string, ResultBadge>();
      for (const hit of semanticResult.hits) {
        const pct = Math.round(Math.max(0, Math.min(1, hit.score)) * 100);
        map.set(hit.image.imageId, {
          label: `${pct}%`,
          title: t("语义相似度 {0}%", pct),
        });
      }
      return map;
    }
    if (resultView === "fingerprint" && fingerprintResult) {
      const map = new Map<string, ResultBadge>();
      for (const hit of fingerprintResult.hits) {
        map.set(hit.image.imageId, {
          label: hit.sameContentHash ? t("文件哈希相同") : t("差 {0} 位", hit.differingBits),
          title: hit.sameContentHash
            ? t("SHA-256 文件哈希完全相同")
            : t("三组指纹共 192 位，差 {0} 位（差异越少越相近，不代表确认重复）", hit.differingBits),
        });
      }
      return map;
    }
    return undefined;
  }, [fingerprintResult, resultView, semanticResult, t]);

  const canSwitchToFingerprint = Boolean(
    fingerprintsAvailable &&
    resultView === "semantic" &&
    (fingerprintReference || positiveSeeds.length === 1),
  );
  const canSwitchToSemantic = Boolean(semanticAvailable && resultView === "fingerprint");

  return {
    searchMode,
    setSearchMode,
    resultView,
    setResultView,
    models,
    modelsLoaded,
    loadingModels,
    activeModel,
    activeModelTotal,
    missingIndexCount,
    selectedModelKey,
    setSelectedModelKey,
    startingIndex,
    installingModel,
    loadModels,
    startBackgroundIndex,
    handleImportModelDirectory,
    semanticQueryDraft,
    setSemanticQueryDraft,
    submittedSemanticQuery,
    setSubmittedSemanticQuery,
    referenceImagePath,
    pickExternalReferenceImage,
    clearExternalReferenceImage,
    positiveSeeds,
    negativeSeeds,
    applyDeterministicFilters,
    setApplyDeterministicFilters,
    negativeWeight,
    setNegativeWeight,
    minimumScore,
    setMinimumScore,
    semanticSearching,
    semanticResult,
    semanticError,
    semanticResultAtLimit,
    canShowMoreSemanticResults,
    semanticShowingMore,
    semanticShowMoreFailed,
    showMoreSemanticResults,
    hasSemanticQuery,
    submitSemanticText,
    findSemanticImage,
    addSemanticSeed,
    removeSemanticSeed,
    addSelectedAsSeed,
    fingerprintReference,
    fingerprintLoading,
    fingerprintResult,
    fingerprintError,
    openFingerprintSimilar,
    findSimilarImage,
    switchResultAlgorithm,
    canSwitchToFingerprint,
    canSwitchToSemantic,
    clearResultView,
    refreshActiveResult,
    resultImages,
    resultBadges,
  };
}
