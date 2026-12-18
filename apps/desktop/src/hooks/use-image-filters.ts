import { useCallback, useMemo, useRef, useState } from "react";
import type { Dispatch, MutableRefObject, SetStateAction } from "react";
import { callBackend, createUuidV7 } from "../backend";
import {
  cloneAppliedFilters,
  cloneFilterDraft,
  defaultDraft,
  defaultFilters,
  hasPositiveColors,
  isColorSort,
  isFilterDraft,
  isRecord,
  normalizeFilters,
} from "../filter-model";
import { countAppliedFilters, useAppliedFilterSummaries } from "../filter-summary";
import { useTagTranslations } from "../tag-translations";
import { cloneColors, colorTermKey, emptyColors, type ColorGroup } from "../color-query";
import type { InspectorQueryKind, InspectorTag } from "../tag-editor";
import type { TagSearchItem } from "../tag-types";
import type { PrimaryView } from "../sidebar";
import type { SortDirection, SortField } from "../view-menu";
import type {
  AppliedFilters,
  Collection,
  FilterDraft,
  GalleryRoute,
  SavedQueriesResponse,
  SavedQueryItem,
  SavedQueryResponse,
  SelectedTag,
  TagFilterKind,
} from "../app-types";

export type SavedQueryDialogState =
  | { mode: "create" }
  | { mode: "rename" | "delete"; id: string };

export interface UseImageFiltersParams {
  collections: Collection[];
  selectedCollectionRef: MutableRefObject<string | null>;
  currentBrowserScopeRef: MutableRefObject<string>;
  lastGalleryRouteRef: MutableRefObject<GalleryRoute>;
  setSelectedCollection: Dispatch<SetStateAction<string | null>>;
  setView: Dispatch<SetStateAction<PrimaryView>>;
  setFiltersExpanded: Dispatch<SetStateAction<boolean>>;
  setBusy: Dispatch<SetStateAction<boolean>>;
  saveCurrentBrowserSession: () => void;
  resetImages: (collectionId: string | null, filters?: AppliedFilters) => Promise<void>;
  setError: (message: string | null, ...values: (string | number)[]) => void;
  setNotice: (message: string, ...values: (string | number)[]) => void;
}

export function useImageFilters({
  collections,
  selectedCollectionRef,
  currentBrowserScopeRef,
  lastGalleryRouteRef,
  setSelectedCollection,
  setView,
  setFiltersExpanded,
  setBusy,
  saveCurrentBrowserSession,
  resetImages,
  setError,
  setNotice,
}: UseImageFiltersParams) {
  const [filterDraft, setFilterDraft] = useState<FilterDraft>(defaultDraft);
  const appliedFilterDraftRef = useRef<FilterDraft>(defaultDraft);
  const appliedFiltersRef = useRef<AppliedFilters>(defaultFilters);
  const [savedQueries, setSavedQueries] = useState<SavedQueryItem[]>([]);
  const [selectedSavedQueryId, setSelectedSavedQueryId] = useState("");
  const [savedQueryDialog, setSavedQueryDialog] = useState<SavedQueryDialogState | null>(null);
  const [savedQueryDialogName, setSavedQueryDialogName] = useState("");

  const refreshSavedQueries = useCallback(async () => {
    const response = await callBackend<SavedQueriesResponse>("savedQueries.list");
    setSavedQueries(response.savedQueries);
    setSelectedSavedQueryId((current) =>
      response.savedQueries.some((item) => item.id === current) ? current : "");
  }, []);

  const applyFilters = () => {
    setError(null);
    try {
      const filters = normalizeFilters(filterDraft);
      if (JSON.stringify(filters) === JSON.stringify(appliedFiltersRef.current)) return;
      appliedFiltersRef.current = filters;
      appliedFilterDraftRef.current = cloneFilterDraft(filterDraft);
      void resetImages(selectedCollectionRef.current, filters);
    } catch (reason) {
      setError(reason instanceof Error ? reason.message : String(reason));
    }
  };

  const applySort = (sortField: SortField, sortDirection: SortDirection) => {
    const resolvedSortField = sortField;
    if (isColorSort(resolvedSortField) && !hasPositiveColors(appliedFiltersRef.current.colors)) return;
    const filters = {
      ...cloneAppliedFilters(appliedFiltersRef.current),
      sortField: resolvedSortField,
      sortDirection,
    };
    setFilterDraft((current) => ({ ...current, sortField: resolvedSortField, sortDirection }));
    appliedFilterDraftRef.current = {
      ...appliedFilterDraftRef.current,
      sortField: resolvedSortField,
      sortDirection,
    };
    setError(null);
    appliedFiltersRef.current = filters;
    void resetImages(selectedCollectionRef.current, filters);
  };

  const clearFiltersState = useCallback(() => {
    setFilterDraft(cloneFilterDraft(defaultDraft));
    appliedFilterDraftRef.current = cloneFilterDraft(defaultDraft);
    appliedFiltersRef.current = defaultFilters;
    setSelectedSavedQueryId("");
  }, []);

  const resetFilters = () => {
    clearFiltersState();
    setError(null);
    void resetImages(selectedCollectionRef.current, defaultFilters);
  };

  const cancelFilterDraft = () => {
    setError(null);
    setFilterDraft(cloneFilterDraft(appliedFilterDraftRef.current));
    setFiltersExpanded(false);
  };

  const addTagFilter = (tag: TagSearchItem, kind: TagFilterKind) => {
    const selected: SelectedTag = {
      tagId: tag.tagId,
      name: tag.name,
      category: tag.category,
    };
    setFilterDraft((current) => ({
      ...current,
      requiredTags: kind === "required"
        ? [...current.requiredTags.filter((item) => item.tagId !== tag.tagId), selected]
        : current.requiredTags.filter((item) => item.tagId !== tag.tagId),
      anyTags: kind === "any"
        ? [...current.anyTags.filter((item) => item.tagId !== tag.tagId), selected]
        : current.anyTags.filter((item) => item.tagId !== tag.tagId),
      excludedTags: kind === "excluded"
        ? [...current.excludedTags.filter((item) => item.tagId !== tag.tagId), selected]
        : current.excludedTags.filter((item) => item.tagId !== tag.tagId),
    }));
  };

  const applyTagFilterImmediate = (tag: TagSearchItem, kind: TagFilterKind) => {
    const selected: SelectedTag = {
      tagId: tag.tagId,
      name: tag.name,
      category: tag.category,
    };
    const base = appliedFilterDraftRef.current;
    const nextDraft: FilterDraft = {
      ...cloneFilterDraft(base),
      requiredTags: kind === "required"
        ? [...base.requiredTags.filter((item) => item.tagId !== tag.tagId), selected]
        : base.requiredTags.filter((item) => item.tagId !== tag.tagId),
      anyTags: kind === "any"
        ? [...base.anyTags.filter((item) => item.tagId !== tag.tagId), selected]
        : base.anyTags.filter((item) => item.tagId !== tag.tagId),
      excludedTags: kind === "excluded"
        ? [...base.excludedTags.filter((item) => item.tagId !== tag.tagId), selected]
        : base.excludedTags.filter((item) => item.tagId !== tag.tagId),
    };
    setError(null);
    setFilterDraft(nextDraft);
    try {
      const normalized = normalizeFilters(nextDraft);
      appliedFilterDraftRef.current = cloneFilterDraft(nextDraft);
      appliedFiltersRef.current = normalized;
      void resetImages(selectedCollectionRef.current, normalized);
    } catch (reason) {
      setError(reason instanceof Error ? reason.message : String(reason));
    }
  };

  const addInspectorTagsToQuery = (tags: InspectorTag[], kind: InspectorQueryKind) => {
    if (tags.length === 0) return;
    const selected = tags.map((tag): SelectedTag => ({ ...tag }));
    const selectedIds = new Set(selected.map((tag) => tag.tagId));
    setFilterDraft((current) => ({
      ...current,
      requiredTags: kind === "required"
        ? [...current.requiredTags.filter((tag) => !selectedIds.has(tag.tagId)), ...selected]
        : current.requiredTags.filter((tag) => !selectedIds.has(tag.tagId)),
      anyTags: kind === "any"
        ? [...current.anyTags.filter((tag) => !selectedIds.has(tag.tagId)), ...selected]
        : current.anyTags.filter((tag) => !selectedIds.has(tag.tagId)),
      excludedTags: kind === "excluded"
        ? [...current.excludedTags.filter((tag) => !selectedIds.has(tag.tagId)), ...selected]
        : current.excludedTags.filter((tag) => !selectedIds.has(tag.tagId)),
    }));
    setFiltersExpanded(true);
    setNotice("已将 {0} 个标签加入当前筛选草稿；应用筛选后生效。", tags.length);
  };

  const toggleSetFilter = <T extends string>(
    field: "availability" | "duplicateStatuses",
    value: T,
  ) => {
    setFilterDraft((current) => {
      const values = current[field] as string[];
      return {
        ...current,
        [field]: values.includes(value)
          ? values.filter((item) => item !== value)
          : [...values, value],
      } as FilterDraft;
    });
  };

  const removeTagFilter = (tagId: string, kind: TagFilterKind) => {
    setFilterDraft((current) => ({
      ...current,
      requiredTags: kind === "required"
        ? current.requiredTags.filter((tag) => tag.tagId !== tagId)
        : current.requiredTags,
      anyTags: kind === "any"
        ? current.anyTags.filter((tag) => tag.tagId !== tagId)
        : current.anyTags,
      excludedTags: kind === "excluded"
        ? current.excludedTags.filter((tag) => tag.tagId !== tagId)
        : current.excludedTags,
    }));
  };

  const normalizedDraftFingerprint = useMemo(() => {
    try {
      return JSON.stringify(normalizeFilters(filterDraft));
    } catch {
      return null;
    }
  }, [filterDraft]);
  const filterDraftIsDirty = normalizedDraftFingerprint === null
    || normalizedDraftFingerprint !== JSON.stringify(appliedFiltersRef.current);
  const { formatTag } = useTagTranslations();
  const appliedFilterCount = countAppliedFilters(appliedFiltersRef.current);
  const appliedFilterSummaries = useAppliedFilterSummaries(
    appliedFiltersRef.current,
    appliedFilterDraftRef.current,
    formatTag,
  );

  const removeAppliedFilter = (key: string) => {
    const nextFilters: AppliedFilters = {
      ...appliedFiltersRef.current,
      colorBuckets: [...appliedFiltersRef.current.colorBuckets],
      availability: [...appliedFiltersRef.current.availability],
      duplicateStatuses: [...appliedFiltersRef.current.duplicateStatuses],
      requiredTagIds: [...appliedFiltersRef.current.requiredTagIds],
      anyTagIds: [...appliedFiltersRef.current.anyTagIds],
      excludedTagIds: [...appliedFiltersRef.current.excludedTagIds],
    };
    const nextDraft = cloneFilterDraft(filterDraft);
    const nextAppliedDraft = cloneFilterDraft(appliedFilterDraftRef.current);
    const [kind, value] = key.split(":", 2);
    if (kind === "required" || kind === "any" || kind === "excluded") {
      const appliedField = kind === "required" ? "requiredTagIds"
        : kind === "any" ? "anyTagIds" : "excludedTagIds";
      const draftField = kind === "required" ? "requiredTags"
        : kind === "any" ? "anyTags" : "excludedTags";
      nextFilters[appliedField] = nextFilters[appliedField].filter((id) => id !== value);
      nextDraft[draftField] = nextDraft[draftField].filter((tag) => tag.tagId !== value);
      nextAppliedDraft[draftField] = nextAppliedDraft[draftField].filter((tag) => tag.tagId !== value);
    } else if (kind === "availability") {
      nextFilters.availability = nextFilters.availability.filter((item) => item !== value);
      nextDraft.availability = nextDraft.availability.filter((item) => item !== value);
      nextAppliedDraft.availability = nextAppliedDraft.availability.filter((item) => item !== value);
    } else if (kind === "duplicate") {
      nextFilters.duplicateStatuses = nextFilters.duplicateStatuses.filter((item) => item !== value);
      nextDraft.duplicateStatuses = nextDraft.duplicateStatuses.filter((item) => item !== value);
      nextAppliedDraft.duplicateStatuses = nextAppliedDraft.duplicateStatuses.filter((item) => item !== value);
    } else if (kind === "colors") {
      const [group, index] = value.split("/") as [ColorGroup, string];
      const term = nextFilters.colors?.[group][Number(index)];
      if (!term) return;
      for (const target of [nextFilters, nextDraft, nextAppliedDraft]) {
        const colors = cloneColors(target.colors ?? emptyColors());
        colors[group] = colors[group].filter((item) => colorTermKey(item) !== colorTermKey(term));
        target.colors = colors;
        target.sortField = hasPositiveColors(colors)
          ? (isColorSort(target.sortField) ? target.sortField : "colorWeight")
          : isColorSort(target.sortField) ? "importedAt" : target.sortField;
      }
    } else if (kind === "color") {
      nextFilters.colorBuckets = nextFilters.colorBuckets.filter((item) => item !== Number(value));
      nextDraft.colorBuckets = nextDraft.colorBuckets.filter((item) => item !== Number(value));
      nextAppliedDraft.colorBuckets = nextAppliedDraft.colorBuckets.filter((item) => item !== Number(value));
    } else if (kind === "colorSimilarity") {
      delete nextFilters.colorSimilarity;
      nextDraft.customColor = "";
      nextDraft.colorTolerance = "";
      nextAppliedDraft.customColor = "";
      nextAppliedDraft.colorTolerance = "";
    } else {
      const fields: Record<string, [keyof AppliedFilters, keyof FilterDraft, string]> = {
        filename: ["filename", "filename", ""],
        minimumWidth: ["minimumWidth", "minimumWidth", ""],
        maximumWidth: ["maximumWidth", "maximumWidth", ""],
        minimumHeight: ["minimumHeight", "minimumHeight", ""],
        maximumHeight: ["maximumHeight", "maximumHeight", ""],
        orientation: ["orientation", "orientation", ""],
        modifiedAfter: ["modifiedAfter", "modifiedFrom", ""],
        modifiedBefore: ["modifiedBefore", "modifiedThrough", ""],
        hasAlpha: ["hasAlpha", "hasAlpha", ""],
        animated: ["animated", "animated", ""],
        favorite: ["favorite", "favorite", ""],
        minimumRating: ["minimumRating", "minimumRating", ""],
        maximumRating: ["maximumRating", "minimumRating", ""],
        hasNote: ["hasNote", "hasNote", ""],
        hasGenerationMetadata: ["hasGenerationMetadata", "hasGenerationMetadata", ""],
        generator: ["generator", "generator", ""],
        minimumLightness: ["minimumLightness", "minimumLightness", ""],
        maximumLightness: ["maximumLightness", "maximumLightness", ""],
        minimumSaturation: ["minimumSaturation", "minimumSaturation", ""],
        maximumSaturation: ["maximumSaturation", "maximumSaturation", ""],
        minimumTransparentRatio: ["minimumTransparentRatio", "minimumTransparentRatio", ""],
      };
      const field = fields[key];
      if (!field) return;
      const mutableFilters = nextFilters as unknown as Record<string, unknown>;
      if (key === "filename") mutableFilters.filename = "";
      else delete mutableFilters[field[0]];
      (nextDraft as unknown as Record<string, string>)[field[1]] = field[2];
      (nextAppliedDraft as unknown as Record<string, string>)[field[1]] = field[2];
    }
    appliedFiltersRef.current = nextFilters;
    appliedFilterDraftRef.current = nextAppliedDraft;
    setFilterDraft(nextDraft);
    void resetImages(selectedCollectionRef.current, nextFilters);
  };

  const saveCurrentQuery = async (nameValue: string) => {
    if (filterDraftIsDirty) return;
    const name = nameValue.trim();
    if (!name) return;
    setBusy(true);
    setError(null);
    try {
      const response = await callBackend<SavedQueryResponse>("savedQueries.create", {
        schemaVersion: 1,
        id: await createUuidV7(),
        name,
        queryVersion: 1,
        query: {
          collectionId: selectedCollectionRef.current,
          draft: cloneFilterDraft(filterDraft),
        },
        createdAt: Date.now(),
      });
      await refreshSavedQueries();
      setSelectedSavedQueryId(response.savedQuery.id);
      setSavedQueryDialog(null);
      setNotice("已保存查询“{0}”。", response.savedQuery.name);
    } catch (reason) {
      setError(reason instanceof Error ? reason.message : String(reason));
    } finally {
      setBusy(false);
    }
  };

  const loadSavedQueryById = async (id: string) => {
    const saved = savedQueries.find((item) => item.id === id);
    if (!saved) return;
    setSelectedSavedQueryId(id);
    setError(null);
    try {
      if (saved.queryVersion !== 1 || !isRecord(saved.query) ||
          !(saved.query.collectionId === null || typeof saved.query.collectionId === "string") ||
          !isFilterDraft(saved.query.draft)) {
        throw new Error("保存查询格式需要更新，请重新保存");
      }
      if (saved.query.collectionId &&
          !collections.some((collection) => collection.id === saved.query.collectionId)) {
        throw new Error("保存查询关联的图库已移除，请重新选择图库");
      }
      const draft = cloneFilterDraft(saved.query.draft);
      const filters = normalizeFilters(draft);
      saveCurrentBrowserSession();
      currentBrowserScopeRef.current = saved.query.collectionId === null
        ? "overview"
        : `collection:${saved.query.collectionId}`;
      selectedCollectionRef.current = saved.query.collectionId;
      setSelectedCollection(saved.query.collectionId);
      if (saved.query.collectionId !== null) {
        lastGalleryRouteRef.current = { kind: "browser", collectionId: saved.query.collectionId };
      }
      setView(saved.query.collectionId === null ? "overview" : "browser");
      setFilterDraft(draft);
      appliedFiltersRef.current = filters;
      appliedFilterDraftRef.current = cloneFilterDraft(draft);
      await resetImages(saved.query.collectionId, filters);
      setNotice("已载入查询“{0}”。", saved.name);
    } catch (reason) {
      setError(reason instanceof Error ? reason.message : String(reason));
    }
  };

  const loadSavedQuery = async () => loadSavedQueryById(selectedSavedQueryId);

  const applySmartPreset = async (
    override: Partial<FilterDraft>,
    label?: string,
  ) => {
    setError(null);
    try {
      const draft = cloneFilterDraft({ ...defaultDraft, ...override });
      const filters = normalizeFilters(draft);
      saveCurrentBrowserSession();
      currentBrowserScopeRef.current = "overview";
      selectedCollectionRef.current = null;
      setSelectedCollection(null);
      setView("overview");
      setFilterDraft(draft);
      appliedFiltersRef.current = filters;
      appliedFilterDraftRef.current = cloneFilterDraft(draft);
      await resetImages(null, filters);
      if (label) setNotice("已切换到智能合集“{0}”。", label);
    } catch (reason) {
      setError(reason instanceof Error ? reason.message : String(reason));
    }
  };

  const renameSavedQuery = async (id: string, nameValue: string) => {
    const saved = savedQueries.find((item) => item.id === id);
    if (!saved) return;
    const name = nameValue.trim();
    if (!name || name === saved.name) return;
    setBusy(true);
    setError(null);
    try {
      await callBackend<SavedQueryResponse>("savedQueries.rename", {
        schemaVersion: 1,
        id: saved.id,
        name,
        updatedAt: Date.now(),
      });
      await refreshSavedQueries();
      setSelectedSavedQueryId(saved.id);
      setSavedQueryDialog(null);
      setNotice("保存查询已重命名为“{0}”。", name);
    } catch (reason) {
      setError(reason instanceof Error ? reason.message : String(reason));
    } finally {
      setBusy(false);
    }
  };

  const deleteSavedQuery = async (id: string) => {
    const saved = savedQueries.find((item) => item.id === id);
    if (!saved) return;
    setBusy(true);
    setError(null);
    try {
      await callBackend("savedQueries.delete", { schemaVersion: 1, id: saved.id });
      setSelectedSavedQueryId("");
      await refreshSavedQueries();
      setSavedQueryDialog(null);
      setNotice("已删除保存查询“{0}”。", saved.name);
    } catch (reason) {
      setError(reason instanceof Error ? reason.message : String(reason));
    } finally {
      setBusy(false);
    }
  };

  return {
    filterDraft,
    setFilterDraft,
    appliedFilterDraftRef,
    appliedFiltersRef,
    savedQueries,
    selectedSavedQueryId,
    setSelectedSavedQueryId,
    savedQueryDialog,
    setSavedQueryDialog,
    savedQueryDialogName,
    setSavedQueryDialogName,
    filterDraftIsDirty,
    appliedFilterSummaries,
    appliedFilterCount,
    refreshSavedQueries,
    applyFilters,
    applySort,
    clearFiltersState,
    resetFilters,
    cancelFilterDraft,
    addTagFilter,
    applyTagFilterImmediate,
    addInspectorTagsToQuery,
    toggleSetFilter,
    removeTagFilter,
    removeAppliedFilter,
    saveCurrentQuery,
    loadSavedQuery,
    loadSavedQueryById,
    applySmartPreset,
    renameSavedQuery,
    deleteSavedQuery,
  };
}
