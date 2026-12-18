import {
  useCallback,
  useEffect,
  useLayoutEffect,
  useRef,
  useState,
  type Dispatch,
  type SetStateAction,
} from "react";
import { createPortal } from "react-dom";
import {
  ArrowLeft,
  ArrowUp,
  Brain,
  CheckCheck,
  Copy,
  Filter,
  FolderInput,
  FolderOutput,
  FolderPlus,
  Database,
  FolderSearch,
  Image as ImageIcon,
  ImagePlus,
  Library,
  LocateFixed,
  Maximize2,
  Minimize2,
  Minus,
  MoreHorizontal,
  PackagePlus,
  PanelRightClose,
  PanelRightOpen,
  Pencil,
  Plus,
  RefreshCw,
  RotateCcw,
  ScanSearch,
  Search,
  Shield,
  Shuffle,
  SlidersHorizontal,
  Trash2,
  Wrench,
  X,
} from "lucide-react";
import type { PrimaryView } from "./sidebar";
import type {
  AppliedFilters,
  Collection,
  FilterDraft,
  Health,
  ImageContextMenu,
  ImageSummary,
  SavedQueryItem,
  TagFilterKind,
} from "./app-types";
import type { GalleryMode } from "./virtual-gallery";
import type { SortDirection, SortField } from "./view-menu";
import type { ImageTagsResponse, ImageUserAttributes, InspectorQueryKind, InspectorTag } from "./tag-editor";
import type { TagSearchItem } from "./tag-types";
import { colorGroups } from "./color-query";
import { draftColors, formatBytes, hasPositiveColors, isColorSort } from "./filter-model";
import ChoiceMenu from "./choice-menu";
import ColorQuery from "./color-query";
import DateFilter from "./date-filter";
import SelectionInspector from "./selection-inspector";
import TagEditor from "./tag-editor";
import SearchModes, { type SearchMode } from "./search-modes";
import SearchResultBanner from "./search-result-banner";
import type { useUnifiedSearch } from "./hooks/use-unified-search";
import TagSearch from "./tag-search";
import { useTagTranslations } from "./tag-translations";
import ToolbarMenu from "./toolbar-menu";
import ViewMenu from "./view-menu";
import VirtualGallery from "./virtual-gallery";
import { useUiText } from "./ui-text";

export interface BrowserPageProps {
  galleryTransition: "open" | "back";
  view: PrimaryView;
  selectedCollection: string | null;
  activeCollection: Collection | null;
  health: Health | null;
  busy: boolean;
  batchBusy: boolean;
  modelsCount: number;
  indexingActive: boolean;
  filtersExpanded: boolean;
  filterDraftIsDirty: boolean;
  appliedFilterCount: number;
  filterDraft: FilterDraft;
  appliedFilters: AppliedFilters;
  appliedFilterSummaries: Array<{ key: string; label: string }>;
  savedQueries: SavedQueryItem[];
  selectedSavedQueryId: string;
  selectedImage: ImageSummary | null;
  selectedImageIds: Set<string>;
  selectedImages: ImageSummary[];
  images: ImageSummary[];
  totalCount: number | null;
  nextCursor: string | null;
  loadingImages: boolean;
  galleryKey: number;
  galleryMode: GalleryMode;
  galleryScale: number;
  gridColumns: 6 | 10 | 16;
  selectionActionsExpanded: boolean;
  galleryAtTop: boolean;
  locateImageAvailable: boolean;
  inspectorExpanded: boolean;
  inspectorContentMounted: boolean;
  browserFullscreen: boolean;
  onToggleBrowserFullscreen: () => void;
  tagEditorRefreshToken: number;
  imageContextMenu: ImageContextMenu | null;
  contextImageCatalogDetails: ImageTagsResponse | null;
  initialScrollTop: number;
  scrollToTopToken: number;
  locateRequest: { imageId: string; token: number } | null;
  onFilterDraftChange: Dispatch<SetStateAction<FilterDraft>>;
  onSavedQuerySelectionChange: (id: string) => void;
  onShowCollections: () => void;
  onCreateCollection: () => void;
  onToggleFilters: () => void;
  onOpenEditCollection: (id: string) => void;
  onOpenDuplicateReview: () => void;
  semanticSearchAvailable: boolean;
  fingerprintsAvailable: boolean;
  unifiedSearch: ReturnType<typeof useUnifiedSearch>;
  onOpenInference: () => void;
  onOpenShareExport: () => void;
  onExportData: (format: "json" | "csv" | "taggerpack", includeOriginals?: boolean) => Promise<void>;
  onImportData: () => Promise<void>;
  onExportTagSidecars: () => Promise<void>;
  onImportTagSidecars: () => Promise<void>;
  onGalleryModeChange: (mode: GalleryMode) => void;
  onGalleryScaleChange: (scale: number) => void;
  onGridColumnsChange: (columns: 6 | 10 | 16) => void;
  onApplySort: (field: SortField, direction: SortDirection) => void;
  onToggleInspector: () => void;
  onRemoveAppliedFilter: (key: string) => void;
  onResetFilters: () => void;
  onApplyFilters: () => void;
  onCancelFilterDraft: () => void;
  onWarning: (message: string) => void;
  onAddTagFilter: (tag: TagSearchItem, kind: TagFilterKind) => void;
  onApplyTagFilterImmediate: (tag: TagSearchItem, kind: TagFilterKind) => void;
  onRemoveTagFilter: (tagId: string, kind: TagFilterKind) => void;
  onToggleSetFilter: (field: "availability" | "duplicateStatuses", value: string) => void;
  onLoadSavedQuery: () => Promise<void>;
  onOpenSaveQueryDialog: () => void;
  onOpenRenameSavedQuery: (id: string) => void;
  onOpenDeleteSavedQuery: (id: string) => void;
  onSelectAllQuery: () => Promise<void>;
  onInvertQuerySelection: () => Promise<void>;
  onClearImageSelection: () => void;
  onToggleSelectionActions: () => void;
  onOpenCollectionTransfer: (action: "copy" | "move") => void;
  onOpenCollectionTransferForImage: (imageId: string, action: "copy" | "move") => void;
  onCloseImageContextMenu: () => void;
  onCopySelectedToFolder: () => Promise<void>;
  onOpenDuplicateDetection: () => void;
  onRemoveSelectedFromCollection: () => Promise<void>;
  onRemoveImagesFromIndex: (ids: string[]) => Promise<void>;
  onDeleteSelectedOriginals: () => void;
  onVisibleImages: (visible: ImageSummary[], prefetched: ImageSummary[]) => void;
  onActivateImage: (image: ImageSummary) => void;
  onToggleImageSelection: (image: ImageSummary) => void;
  onSelectImages: (images: ImageSummary[]) => void;
  onOpenImageContextMenu: (image: ImageSummary, x: number, y: number) => void;
  onOpenPreview: (image: ImageSummary) => void;
  onLoadMore: () => void;
  onScrollPositionChanged: (scrollTop: number) => void;
  onSingleImageTagsChanged: () => void;
  onImageAttributesChanged: (imageId: string, attributes: ImageUserAttributes) => void;
  onAddInspectorTagsToQuery: (tags: InspectorTag[], kind: InspectorQueryKind) => void;
  onCacheImageCatalogDetails: (details: ImageTagsResponse) => void;
  onScrollToTop: () => void;
  onScrollToTopHandled: (token: number) => void;
  onLocateSelected: () => Promise<void>;
  onLocateRequestHandled: (token: number) => void;
  onRunImageContextAction: (action: "copyName" | "copyPath" | "copyImage" | "reveal") => Promise<void>;
  onSetImageAsCover: (id: string, imageId: string) => Promise<void>;
  onOpenCollection: (id: string) => void;
  onCopyImagesToFolder: (ids: string[]) => Promise<void>;
  onRemoveImagesFromCollection: (ids: string[]) => Promise<void>;
  onDeleteOriginals: (ids: string[]) => void;
  onCheckImageAvailability: (ids: string[], quiet?: boolean) => Promise<void>;
}

export default function BrowserPage(props: BrowserPageProps) {
  const t = useUiText();
  const {
    galleryTransition,
    view,
    selectedCollection,
    activeCollection,
    health,
    busy,
    batchBusy,
    modelsCount,
    indexingActive,
    filtersExpanded,
    filterDraftIsDirty,
    appliedFilterCount,
    filterDraft,
    appliedFilters,
    appliedFilterSummaries,
    savedQueries,
    selectedSavedQueryId,
    selectedImage,
    selectedImageIds,
    selectedImages,
    images,
    totalCount,
    nextCursor,
    loadingImages,
    galleryKey,
    galleryMode,
    galleryScale,
    gridColumns,
    selectionActionsExpanded,
    galleryAtTop,
    locateImageAvailable,
    inspectorExpanded,
    inspectorContentMounted,
    browserFullscreen,
    onToggleBrowserFullscreen,
    tagEditorRefreshToken,
    imageContextMenu,
    contextImageCatalogDetails,
    initialScrollTop,
    scrollToTopToken,
    locateRequest,
    onFilterDraftChange,
    onSavedQuerySelectionChange,
    onShowCollections,
    onCreateCollection,
    onToggleFilters,
    onOpenEditCollection,
    onOpenDuplicateReview,
    semanticSearchAvailable,
    fingerprintsAvailable,
    unifiedSearch,
    onOpenInference,
    onOpenShareExport,
    onExportData,
    onImportData,
    onExportTagSidecars,
    onImportTagSidecars,
    onGalleryModeChange,
    onGalleryScaleChange,
    onGridColumnsChange,
    onApplySort,
    onToggleInspector,
    onRemoveAppliedFilter,
    onResetFilters,
    onApplyFilters,
    onCancelFilterDraft,
    onWarning,
    onAddTagFilter,
    onApplyTagFilterImmediate,
    onRemoveTagFilter,
    onToggleSetFilter,
    onLoadSavedQuery,
    onOpenSaveQueryDialog,
    onOpenRenameSavedQuery,
    onOpenDeleteSavedQuery,
    onSelectAllQuery,
    onInvertQuerySelection,
    onClearImageSelection,
    onToggleSelectionActions,
    onOpenCollectionTransfer,
    onOpenCollectionTransferForImage,
    onCloseImageContextMenu,
    onCopySelectedToFolder,
    onOpenDuplicateDetection,
    onRemoveSelectedFromCollection,
    onRemoveImagesFromIndex,
    onDeleteSelectedOriginals,
    onVisibleImages,
    onActivateImage,
    onToggleImageSelection,
    onSelectImages,
    onOpenImageContextMenu,
    onOpenPreview,
    onLoadMore,
    onScrollPositionChanged,
    onSingleImageTagsChanged,
    onImageAttributesChanged,
    onAddInspectorTagsToQuery,
    onCacheImageCatalogDetails,
    onScrollToTop,
    onScrollToTopHandled,
    onLocateSelected,
    onLocateRequestHandled,
    onRunImageContextAction,
    onOpenCollection,
    onSetImageAsCover,
    onCopyImagesToFolder,
    onRemoveImagesFromCollection,
    onDeleteOriginals,
    onCheckImageAvailability,
  } = props;
  const { formatTag, formatTagTitle } = useTagTranslations();
  const imageMenuRef = useRef<HTMLDivElement>(null);
  const browserChromeRef = useRef<HTMLDivElement>(null);
  const fullscreenHideTimerRef = useRef<number | null>(null);
  const [imageMenuPosition, setImageMenuPosition] = useState<{ left: number; top: number } | null>(null);
  const [fullscreenChromeVisible, setFullscreenChromeVisible] = useState(false);
  const [fullscreenChromeFocused, setFullscreenChromeFocused] = useState(false);

  const clearFullscreenHideTimer = useCallback(() => {
    if (fullscreenHideTimerRef.current !== null) {
      window.clearTimeout(fullscreenHideTimerRef.current);
      fullscreenHideTimerRef.current = null;
    }
  }, []);

  const revealFullscreenChrome = useCallback(() => {
    clearFullscreenHideTimer();
    setFullscreenChromeVisible(true);
  }, [clearFullscreenHideTimer]);

  const scheduleHideFullscreenChrome = useCallback(() => {
    clearFullscreenHideTimer();
    fullscreenHideTimerRef.current = window.setTimeout(() => {
      fullscreenHideTimerRef.current = null;
      if (document.querySelector(".toolbar-menu-popover, .view-menu-popover, .choice-menu-popover")) {
        return;
      }
      setFullscreenChromeVisible(false);
    }, 240);
  }, [clearFullscreenHideTimer]);

  useEffect(() => {
    clearFullscreenHideTimer();
    setFullscreenChromeVisible(false);
    setFullscreenChromeFocused(false);
    if (browserFullscreen && document.activeElement instanceof HTMLElement) {
      if (browserChromeRef.current?.contains(document.activeElement)) {
        document.activeElement.blur();
      }
    }
  }, [browserFullscreen, clearFullscreenHideTimer]);

  useEffect(() => {
    if (!browserFullscreen || !fullscreenChromeVisible) return;
    const handlePointerMove = (event: MouseEvent) => {
      const chrome = browserChromeRef.current;
      if (!chrome) return;
      const bounds = chrome.getBoundingClientRect();
      const target = event.target instanceof Element ? event.target : null;
      const insideChromeOrMenu =
        event.clientY <= bounds.bottom + 12 ||
        Boolean(target?.closest(".browser-chrome, .fullscreen-top-hotspot, .toolbar-menu-popover, .view-menu-popover, .choice-menu-popover"));
      if (insideChromeOrMenu) {
        clearFullscreenHideTimer();
      } else if (fullscreenHideTimerRef.current === null) {
        scheduleHideFullscreenChrome();
      }
    };
    window.addEventListener("mousemove", handlePointerMove, { passive: true });
    return () => window.removeEventListener("mousemove", handlePointerMove);
  }, [browserFullscreen, clearFullscreenHideTimer, fullscreenChromeVisible, scheduleHideFullscreenChrome]);

  useEffect(() => () => clearFullscreenHideTimer(), [clearFullscreenHideTimer]);

  const fullscreenChromeShown =
    !browserFullscreen || fullscreenChromeVisible || fullscreenChromeFocused || filtersExpanded;

  useLayoutEffect(() => {
    if (!imageContextMenu) {
      setImageMenuPosition(null);
      return;
    }
    const element = imageMenuRef.current;
    const width = element?.offsetWidth || 256;
    const height = element?.offsetHeight || 360;
    const left = Math.max(8, Math.min(imageContextMenu.x, window.innerWidth - width - 8));
    const top = Math.max(40, Math.min(imageContextMenu.y, window.innerHeight - height - 8));
    setImageMenuPosition({ left, top });
  }, [imageContextMenu, contextImageCatalogDetails?.collections.length]);

  const omniSearchRef = useRef<HTMLDivElement>(null);
  const inResultView = unifiedSearch.resultView !== "none";

  const handleSearchModeChange = useCallback((mode: SearchMode) => {
    unifiedSearch.setSearchMode(mode);
    window.requestAnimationFrame(() => {
      omniSearchRef.current?.querySelector<HTMLInputElement>("input:not([disabled])")?.focus({ preventScroll: true });
    });
  }, [unifiedSearch]);

  const galleryEmptyState = (() => {
    if (unifiedSearch.resultView === "semantic") {
      if (unifiedSearch.semanticSearching || unifiedSearch.loadingModels) {
        return { title: t("正在进行语义检索…") };
      }
      if (!unifiedSearch.loadingModels && unifiedSearch.models.length === 0) {
        return {
          title: t("尚未导入语义模型"),
          description: t("点击上方「导入语义模型」或在「设置 → 本地模型」中导入 SigLIP / CLIP 模型后建立索引。"),
        };
      }
      if (unifiedSearch.activeModel && unifiedSearch.activeModel.imageCount === 0) {
        return {
          title: t("当前语义模型尚未建立索引"),
          description: t("请点击上方「建立索引」，完成后即可按自然语言或参考图搜图。"),
        };
      }
      if (unifiedSearch.semanticError === "seed_not_indexed") {
        return {
          title: t("参考图尚未建立语义索引"),
          description: unifiedSearch.activeModel?.installed
            ? t("请补齐索引，或移除未索引的参考图后重试。")
            : t("请先导入对应的语义模型并补齐索引，或改用已有索引的参考图。"),
        };
      }
      if (unifiedSearch.semanticError) {
        return { title: t("语义检索失败"), description: t("请检查所选模型和参考图是否可用，然后刷新检索结果。") };
      }
      return {
        title: t("没有匹配的图片"),
        description: t("尝试调整描述词、降低最低相似度阈值，或取消勾选「叠加筛选」扩大范围。"),
      };
    }
    if (unifiedSearch.resultView === "fingerprint") {
      if (unifiedSearch.fingerprintLoading) {
        return { title: t("正在比较传统指纹…") };
      }
      if (unifiedSearch.fingerprintError) {
        return { title: t("传统指纹比较失败"), description: unifiedSearch.fingerprintError };
      }
      if (unifiedSearch.fingerprintResult && !unifiedSearch.fingerprintResult.referenceIndexed) {
        return {
          title: t("参考图暂无有效指纹"),
          description: t("在画廊中勾选参考图和待比较图片，点击上方「检测勾选图片」生成指纹后再查找，无需安装模型。"),
        };
      }
      return {
        title: t("暂无可比较的相似图片"),
        description: t("勾选待比较图片并运行指纹检测，或点击上方「语义相似」切换至语义检索。"),
      };
    }
    if (appliedFilterCount > 0) {
      return {
        title: t("当前筛选结果为空"),
        description: t("可以尝试放宽或清除筛选条件以查看更多图片。"),
        action: (
          <button type="button" className="secondary" onClick={onResetFilters}>
            {t("清除全部筛选")}
          </button>
        ),
      };
    }
    return {
      title: activeCollection ? t("当前图库还没有图片") : t("还没有导入任何图片"),
      description: t("ALICE 原地索引本地目录，不会复制或移动你的原文件。先添加一个目录开始浏览，AI 模型可按需在设置中导入。"),
      action: (
        <>
          <button
            type="button"
            onClick={() => (activeCollection ? onOpenEditCollection(activeCollection.id) : onCreateCollection())}
            disabled={busy}
          >
            <FolderPlus size={15} aria-hidden="true" />
            <span>{activeCollection ? t("向当前图库扫描目录") : t("新建图库并扫描目录")}</span>
          </button>
          <button type="button" className="secondary" onClick={() => void onImportData()} disabled={busy}>
            <FolderInput size={15} aria-hidden="true" />
            <span>{t("导入数据或图库包")}</span>
          </button>
        </>
      ),
    };
  })();

  return (
    <main className={`browser-main gallery-route-${galleryTransition}${browserFullscreen ? " in-app-fullscreen" : ""}`}>
      {browserFullscreen ? (
        <div
          className="fullscreen-top-hotspot"
          onPointerEnter={revealFullscreenChrome}
          onMouseEnter={revealFullscreenChrome}
          onPointerLeave={scheduleHideFullscreenChrome}
          onMouseLeave={scheduleHideFullscreenChrome}
        >
          <button
            type="button"
            className="fullscreen-reveal-hint"
            title={t("悬停或点击顶部边缘显示工具栏")}
            aria-label={t("显示全屏悬浮工具栏")}
            onClick={revealFullscreenChrome}
            onFocus={revealFullscreenChrome}
          />
        </div>
      ) : null}
      <div
        ref={browserChromeRef}
        className={`browser-chrome${browserFullscreen ? " floating" : ""}${fullscreenChromeShown ? " visible" : ""}`}
        aria-hidden={browserFullscreen && !fullscreenChromeShown ? true : undefined}
        onPointerEnter={browserFullscreen ? revealFullscreenChrome : undefined}
        onMouseEnter={browserFullscreen ? revealFullscreenChrome : undefined}
        onPointerLeave={browserFullscreen ? scheduleHideFullscreenChrome : undefined}
        onMouseLeave={browserFullscreen ? scheduleHideFullscreenChrome : undefined}
        onFocusCapture={browserFullscreen ? () => setFullscreenChromeFocused(true) : undefined}
        onBlurCapture={browserFullscreen ? (event) => {
          if (!event.currentTarget.contains(event.relatedTarget as Node | null)) {
            setFullscreenChromeFocused(false);
          }
        } : undefined}
      >
        <header className="browser-header">
          <div className="browser-title">
            {view === "browser" && selectedCollection && <button type="button" className="icon-button secondary collection-back" title={t("返回所有图库")} aria-label={t("返回所有图库")} onClick={onShowCollections}><ArrowLeft size={18} /></button>}
            <h1 title={view === "overview" ? t("全部图片") : activeCollection?.name}>{view === "overview" ? t("全部图片") : activeCollection?.name ?? t("图库")}</h1>
            {totalCount !== null && (
              <span
                className={`browser-count-pill${appliedFilterCount > 0 ? " filtered" : ""}`}
                aria-label={appliedFilterCount > 0 ? t("筛选结果 {0} 张", totalCount.toLocaleString()) : t("共 {0} 张", totalCount.toLocaleString())}
                title={appliedFilterCount > 0 ? t("当前筛选条件匹配的图片数量") : t("当前视图的图片总数")}
              >
                {appliedFilterCount > 0 ? <Filter size={11} aria-hidden="true" /> : null}
                <span>{t("{0} 张", totalCount.toLocaleString())}</span>
              </span>
            )}
          </div>
          <div className={`omni-search mode-${unifiedSearch.searchMode}`} ref={omniSearchRef} role="search" aria-label={t("统一搜索栏")}>
            <SearchModes
              mode={unifiedSearch.searchMode}
              semanticAvailable={semanticSearchAvailable}
              onChange={handleSearchModeChange}
            />
            <div className="omni-search-field">
              {unifiedSearch.searchMode === "filename" ? (
                <div className="omni-text-input">
                  <Search size={14} className="omni-input-icon" aria-hidden="true" />
                  <input
                    type="search"
                    name="filter-filename"
                    autoComplete="off"
                    value={filterDraft.filename}
                    placeholder={t("搜索文件名或备注，按 Enter 应用…")}
                    aria-label={t("文件名搜索")}
                    onChange={(event) => onFilterDraftChange((current) => ({ ...current, filename: event.target.value }))}
                    onKeyDown={(event) => {
                      if (event.key === "Enter" && !event.nativeEvent.isComposing) {
                        if (unifiedSearch.resultView !== "none") unifiedSearch.clearResultView();
                        onApplyFilters();
                      }
                    }}
                  />
                  {filterDraft.filename ? (
                    <button
                      type="button"
                      className="query-input-clear"
                      title={t("清空文件名")}
                      aria-label={t("清空文件名")}
                      onClick={() => onFilterDraftChange((current) => ({ ...current, filename: "" }))}
                    >
                      <X size={13} aria-hidden="true" />
                    </button>
                  ) : null}
                </div>
              ) : unifiedSearch.searchMode === "tags" ? (
                <div className="omni-tag-input">
                  <Search size={14} className="omni-input-icon" aria-hidden="true" />
                  <TagSearch
                    ariaLabel={t("筛选标签搜索")}
                    placeholder={t("输入中英文标签，点击或按 Enter 立即筛选…")}
                    inline
                    floatingResults
                    disabled={!health}
                    closeOnAction={false}
                    onWarning={onWarning}
                    onPrimarySelect={(tag) => onApplyTagFilterImmediate(tag, "required")}
                    renderActions={(tag) => (
                      <div className="tag-actions">
                        <button
                          type="button"
                          className="tag-action-required"
                          disabled={appliedFilters.requiredTagIds.includes(tag.tagId)}
                          onClick={() => onApplyTagFilterImmediate(tag, "required")}
                        >
                          {t("包含")}
                        </button>
                        <button
                          type="button"
                          className="secondary tag-action-any"
                          disabled={appliedFilters.anyTagIds.includes(tag.tagId)}
                          onClick={() => onApplyTagFilterImmediate(tag, "any")}
                        >
                          {t("任一")}
                        </button>
                        <button
                          type="button"
                          className="secondary tag-action-excluded"
                          disabled={appliedFilters.excludedTagIds.includes(tag.tagId)}
                          onClick={() => onApplyTagFilterImmediate(tag, "excluded")}
                        >
                          {t("排除")}
                        </button>
                      </div>
                    )}
                  />
                </div>
              ) : (
                <form
                  className="omni-text-input semantic"
                  onSubmit={(event) => {
                    event.preventDefault();
                    unifiedSearch.submitSemanticText();
                    if (filtersExpanded) onToggleFilters();
                  }}
                >
                  <Search size={14} className="omni-input-icon" aria-hidden="true" />
                  <input
                    type="search"
                    name="semantic-query"
                    className="semantic-text-input"
                    autoComplete="off"
                    aria-label={t("自然语言语义搜索")}
                    disabled={Boolean(unifiedSearch.activeModel && !unifiedSearch.activeModel.supportsTextSearch)}
                    placeholder={
                      unifiedSearch.activeModel && !unifiedSearch.activeModel.supportsTextSearch
                        ? t("当前模型仅支持以图搜图，请点击右侧选择参考图")
                        : t("描述想找的画面，如：夕阳下的海边少女（Enter 检索）")
                    }
                    value={unifiedSearch.semanticQueryDraft}
                    onChange={(event) => unifiedSearch.setSemanticQueryDraft(event.target.value)}
                  />
                  {unifiedSearch.semanticQueryDraft ? (
                    <button
                      type="button"
                      className="query-input-clear"
                      title={t("清空语义查询")}
                      aria-label={t("清空语义文本查询")}
                      onClick={() => {
                        unifiedSearch.setSemanticQueryDraft("");
                        unifiedSearch.setSubmittedSemanticQuery("");
                      }}
                    >
                      <X size={13} aria-hidden="true" />
                    </button>
                  ) : null}
                  {unifiedSearch.activeModel?.installed !== false ? (
                    <button
                      type="button"
                      className="omni-icon-action"
                      title={t("选择外部参考图进行以图搜图")}
                      aria-label={t("选择外部参考图")}
                      onClick={() => void unifiedSearch.pickExternalReferenceImage()}
                    >
                      <ImagePlus size={14} aria-hidden="true" />
                    </button>
                  ) : null}
                </form>
              )}
            </div>
            <button
              type="button"
              className={`query-console-trigger${filtersExpanded ? " active" : ""}${filterDraftIsDirty ? " dirty" : ""}`}
              aria-expanded={filtersExpanded}
              aria-controls="gallery-filters"
              title={t("展开更多筛选与条件面板")}
              onClick={onToggleFilters}
            >
              <SlidersHorizontal size={14} aria-hidden="true" />
              <span>{t("筛选")}</span>
              {appliedFilterCount > 0 ? <b>{appliedFilterCount}</b> : null}
              {filterDraftIsDirty ? <i aria-label={t("有待应用的修改")} /> : null}
            </button>
          </div>
          <div className="browser-actions" aria-label={t("图库工具栏")}>
            {view === "browser" && selectedCollection ? <button type="button" className="secondary toolbar-direct-action" disabled={busy} onClick={() => onOpenEditCollection(selectedCollection)}><Pencil size={15} aria-hidden="true" />{t("编辑")}</button> : null}
            <ToolbarMenu label={t("工具")} icon={Wrench} disabled={!health} popoverWidth={248}>
              {(close) => <div className="toolbar-menu-list">
                <div className="menu-section-label" role="presentation">{t("智能与整理")}</div>
                <button type="button" role="menuitem" disabled={busy || modelsCount === 0 || (selectedImageIds.size === 0 && !selectedImage)} onClick={() => { close(); onOpenInference(); }}><Brain size={15} aria-hidden="true" />{t("运行推理")}</button>
                <button type="button" role="menuitem" disabled={!health} onClick={() => {
                  close();
                  onOpenDuplicateReview();
                }}><ScanSearch size={15} aria-hidden="true" />{t("重复与相似整理")}</button>
                <div className="context-menu-separator" role="separator" />
                <div className="menu-section-label" role="presentation">{t("导出")}</div>
                <button type="button" role="menuitem" disabled={busy} onClick={() => { close(); onOpenShareExport(); }}><Shield size={15} aria-hidden="true" />{t("分享包导出（隐私预设）…")}</button>
                <button type="button" role="menuitem" disabled={busy} onClick={() => { close(); void onExportData("taggerpack", true); }}><PackagePlus size={15} aria-hidden="true" />{t("导出图库包（含原图）")}</button>
                <button type="button" role="menuitem" disabled={busy} onClick={() => { close(); void onExportData("taggerpack", false); }}><PackagePlus size={15} aria-hidden="true" />{t("导出图库包（仅数据）")}</button>
                <button type="button" role="menuitem" disabled={busy} onClick={() => { close(); void onExportData("json"); }}><FolderOutput size={15} aria-hidden="true" />{t("导出 JSON")}</button>
                <button type="button" role="menuitem" disabled={busy} onClick={() => { close(); void onExportData("csv"); }}><FolderOutput size={15} aria-hidden="true" />{t("导出 CSV")}</button>
                <button type="button" role="menuitem" disabled={busy || batchBusy || (selectedImageIds.size === 0 && !selectedImage)} onClick={() => { close(); void onExportTagSidecars(); }}><FolderOutput size={15} aria-hidden="true" />{t("导出 LoRA 标签文件 (.txt)")}</button>
                <div className="context-menu-separator" role="separator" />
                <div className="menu-section-label" role="presentation">{t("导入")}</div>
                <button type="button" role="menuitem" disabled={busy} onClick={() => { close(); void onImportData(); }}><FolderInput size={15} aria-hidden="true" />{t("导入数据或图库包")}</button>
                <button type="button" role="menuitem" disabled={busy || batchBusy || (selectedImageIds.size === 0 && !selectedImage)} onClick={() => { close(); void onImportTagSidecars(); }}><FolderInput size={15} aria-hidden="true" />{t("导入同名标签文件 (.txt)")}</button>
              </div>}
            </ToolbarMenu>
            <ViewMenu
              galleryMode={galleryMode} galleryScale={galleryScale} gridColumns={gridColumns}
              sortField={appliedFilters.sortField} sortDirection={appliedFilters.sortDirection}
              hasColorFilter={hasPositiveColors(appliedFilters.colors)}
              onLayoutChange={onGalleryModeChange} onScaleChange={onGalleryScaleChange} onColumnsChange={onGridColumnsChange}
              onSortChange={onApplySort}
            />
            <button type="button" className="icon-button secondary sidebar-toggle" title={inspectorExpanded ? t("折叠详情侧栏") : t("展开详情侧栏")} aria-label={inspectorExpanded ? t("折叠详情侧栏") : t("展开详情侧栏")} aria-pressed={inspectorExpanded} onClick={onToggleInspector}>{inspectorExpanded ? <PanelRightClose size={17} /> : <PanelRightOpen size={17} />}</button>
            <button
              type="button"
              className={`icon-button secondary fullscreen-toggle${browserFullscreen ? " active" : ""}`}
              title={browserFullscreen ? t("退出应用内全屏 (F11 / Esc)") : t("应用内全屏浏览 (F11)")}
              aria-label={browserFullscreen ? t("退出应用内全屏") : t("进入应用内全屏")}
              aria-pressed={browserFullscreen}
              onClick={onToggleBrowserFullscreen}
            >
              {browserFullscreen ? <Minimize2 size={16} /> : <Maximize2 size={16} />}
            </button>
          </div>
        </header>

        {appliedFilterSummaries.length > 0 || filterDraftIsDirty ? (
          <div className="applied-filter-summary" aria-label={t("当前筛选状态")}>
            <strong>{t("已应用")}</strong>
            {appliedFilterSummaries.map((summary) => (
              <button type="button" key={summary.key} title={t("取消条件：{0}", summary.label)} onClick={() => onRemoveAppliedFilter(summary.key)}>
                <span>{summary.label}</span><X size={12} aria-hidden="true" />
              </button>
            ))}
            {appliedFilterSummaries.length > 0 ? <button type="button" className="clear-all-filters" onClick={onResetFilters}>{t("全部取消")}</button> : null}
            {filterDraftIsDirty ? (
              <div className="draft-filter-preview">
                {!filtersExpanded && [...filterDraft.requiredTags.map((tag) => ({ tag, kind: "required" as const, label: t("全部") })),
                  ...filterDraft.anyTags.map((tag) => ({ tag, kind: "any" as const, label: t("任一") })),
                  ...filterDraft.excludedTags.map((tag) => ({ tag, kind: "excluded" as const, label: t("排除") }))].map(({ tag, kind, label }) => (
                    <button key={`draft-${kind}:${tag.tagId}`} type="button" className={`tag-chip ${kind}`} title={t("移除待应用标签：{0}", formatTagTitle(tag.name))} onClick={() => onRemoveTagFilter(tag.tagId, kind)}>
                      <span>{label}</span>{formatTag(tag.name)}<X size={11} aria-hidden="true" />
                    </button>
                  ))}
                <em>{t("修改待应用")}</em>
                <button type="button" className="compact inline-apply-filters" disabled={!health || loadingImages} onClick={onApplyFilters}>{t("应用")}</button>
              </div>
            ) : null}
          </div>
        ) : null}
        <SearchResultBanner
          unifiedSearch={unifiedSearch}
          activeCollection={activeCollection}
          appliedFilterCount={appliedFilterCount}
          selectedImages={selectedImages}
          selectedCount={selectedImageIds.size}
          batchBusy={batchBusy}
          indexingActive={indexingActive}
          onOpenDuplicateDetection={onOpenDuplicateDetection}
          onOpenDuplicateReview={onOpenDuplicateReview}
        />
      </div>

      <section id="gallery-filters" data-overlay-id="gallery-filters" className={`filters${filtersExpanded ? " expanded" : ""}`} aria-label={t("图库筛选")} tabIndex={-1}>
        <header className="query-panel-header">
          <div className="query-panel-heading">
            <span className="query-panel-icon" aria-hidden="true"><SlidersHorizontal size={15} /></span>
            <strong>{t("筛选与条件")}</strong>
          </div>
          <button type="button" className="icon-button secondary" title={t("收起筛选面板 (Esc)")} aria-label={t("关闭筛选面板")} onClick={onToggleFilters}><X size={15} aria-hidden="true" /></button>
        </header>
        {(filterDraft.filename || filterDraft.requiredTags.length > 0 || filterDraft.anyTags.length > 0 || filterDraft.excludedTags.length > 0) ? (
          <div className="selected-filter-tags">
            {filterDraft.filename ? (
              <button type="button" className="tag-chip" title={t("移除文件名条件")} onClick={() => onFilterDraftChange((current) => ({ ...current, filename: "" }))}>
                {t("文件名：{0}", filterDraft.filename)}<X size={12} aria-hidden="true" />
              </button>
            ) : null}
            {[...filterDraft.requiredTags.map((tag) => ({ tag, kind: "required" as const, label: t("全部") })),
              ...filterDraft.anyTags.map((tag) => ({ tag, kind: "any" as const, label: t("任一") })),
              ...filterDraft.excludedTags.map((tag) => ({ tag, kind: "excluded" as const, label: t("排除") }))].map(({ tag, kind, label }) => (
                <button key={`${kind}:${tag.tagId}`} type="button" className={`tag-chip ${kind}`} title={formatTagTitle(tag.name)} onClick={() => onRemoveTagFilter(tag.tagId, kind)}>
                  <span>{label}</span>{formatTag(tag.name)}<X size={12} aria-hidden="true" />
                </button>
              ))}
          </div>
        ) : null}
        {semanticSearchAvailable && (unifiedSearch.searchMode === "semantic" || unifiedSearch.resultView === "semantic") ? (
          <section className="filter-semantic-section" aria-label={t("语义检索参数")}>
            <div className="filter-semantic-row">
              <strong>{t("语义检索设置")}</strong>
              {unifiedSearch.models.length > 0 ? (
                <div className="semantic-model-select">
                  <ChoiceMenu
                    ariaLabel={t("语义向量模型")}
                    value={unifiedSearch.selectedModelKey}
                    menuWidth={340}
                    options={unifiedSearch.models.map((model) => ({
                      value: `${model.modelId}@${model.modelRevision}`,
                      label: `${model.displayName || model.modelId}${model.dimension > 0 ? ` (${model.dimension}D)` : ""}`,
                    }))}
                    onChange={unifiedSearch.setSelectedModelKey}
                  />
                </div>
              ) : null}
              {unifiedSearch.activeModel ? (
                <span className="semantic-model-stat">
                  {unifiedSearch.activeModelTotal > 0
                    ? t("已索引 {0} / {1} 张", unifiedSearch.activeModel.imageCount, unifiedSearch.activeModelTotal)
                    : t("已索引 {0} 张", unifiedSearch.activeModel.imageCount)}
                </span>
              ) : null}
              {unifiedSearch.activeModel?.installed && (unifiedSearch.missingIndexCount > 0 || unifiedSearch.activeModel.imageCount === 0) ? (
                <button
                  type="button"
                  className="secondary compact"
                  disabled={unifiedSearch.startingIndex || indexingActive}
                  onClick={() => void unifiedSearch.startBackgroundIndex()}
                >
                  <Database size={13} aria-hidden="true" />
                  {indexingActive ? t("正在索引…") : t("补齐索引 (+{0})", unifiedSearch.missingIndexCount || unifiedSearch.activeModelTotal)}
                </button>
              ) : null}
            </div>
            <div className="filter-semantic-row">
              <label className="semantic-control-check">
                <input
                  type="checkbox"
                  checked={unifiedSearch.applyDeterministicFilters}
                  onChange={(event) => unifiedSearch.setApplyDeterministicFilters(event.target.checked)}
                />
                <span>{t("叠加已应用筛选条件")}</span>
              </label>
              <label className="semantic-control-slider">
                <span>{t("反向权重 {0}", unifiedSearch.negativeWeight.toFixed(2))}</span>
                <input
                  type="range"
                  min="0"
                  max="1.5"
                  step="0.05"
                  aria-label={t("反向排除权重")}
                  value={unifiedSearch.negativeWeight}
                  onChange={(event) => unifiedSearch.setNegativeWeight(Number(event.target.value))}
                />
              </label>
              <label className="semantic-control-slider">
                <span>{t("最低相似度 {0}%", Math.round(unifiedSearch.minimumScore * 100))}</span>
                <input
                  type="range"
                  min="0"
                  max="0.95"
                  step="0.05"
                  aria-label={t("最低相似度阈值")}
                  value={unifiedSearch.minimumScore}
                  onChange={(event) => unifiedSearch.setMinimumScore(Number(event.target.value))}
                />
              </label>
            </div>
          </section>
        ) : null}
        <details className="advanced-filters">
          <summary><SlidersHorizontal size={15} aria-hidden="true" /><span>{t("更多筛选条件")}</span></summary>
          <div className="filter-criteria-grid">
            <label className="filter-field">
              <span>{t("宽度范围")}</span>
              <div className="range-inputs">
                <input
                  inputMode="numeric"
                  aria-label={t("最小宽度（像素）")} name="minimumWidth" value={filterDraft.minimumWidth}
                  onChange={(event) => onFilterDraftChange((current) => ({ ...current, minimumWidth: event.target.value }))}
                  placeholder={t("最小")}
                />
                <span>–</span>
                <input
                  inputMode="numeric"
                  aria-label={t("最大宽度（像素）")} name="maximumWidth" value={filterDraft.maximumWidth}
                  onChange={(event) => onFilterDraftChange((current) => ({ ...current, maximumWidth: event.target.value }))}
                  placeholder={t("最大")}
                />
              </div>
            </label>
            <label className="filter-field">
              <span>{t("高度范围")}</span>
              <div className="range-inputs">
                <input
                  inputMode="numeric"
                  aria-label={t("最小高度（像素）")} name="minimumHeight" value={filterDraft.minimumHeight}
                  onChange={(event) => onFilterDraftChange((current) => ({ ...current, minimumHeight: event.target.value }))}
                  placeholder={t("最小")}
                />
                <span>–</span>
                <input
                  inputMode="numeric"
                  aria-label={t("最大高度（像素）")} name="maximumHeight" value={filterDraft.maximumHeight}
                  onChange={(event) => onFilterDraftChange((current) => ({ ...current, maximumHeight: event.target.value }))}
                  placeholder={t("最大")}
                />
              </div>
            </label>
            <div className="filter-field">
              <span>{t("画面比例")}</span>
              <ChoiceMenu
                ariaLabel={t("画面比例")}
                value={filterDraft.orientation}
                options={[{ value: "", label: t("不限") }, { value: "landscape", label: t("横向画面") }, { value: "portrait", label: t("纵向画面") }, { value: "square", label: t("方形画面") }] as const}
                onChange={(orientation) => onFilterDraftChange((current) => ({ ...current, orientation }))}
              />
            </div>
            <div className="filter-field">
              <span>{t("透明通道")}</span>
              <ChoiceMenu
                ariaLabel={t("透明通道")}
                value={filterDraft.hasAlpha}
                options={[{ value: "", label: t("不限") }, { value: "true", label: t("包含透明区域") }, { value: "false", label: t("透明区域：无") }] as const}
                onChange={(hasAlpha) => onFilterDraftChange((current) => ({ ...current, hasAlpha }))}
              />
            </div>
            <div className="filter-field">
              <span>{t("动态图")}</span>
              <ChoiceMenu
                ariaLabel={t("动态图")}
                value={filterDraft.animated}
                options={[{ value: "", label: t("不限") }, { value: "true", label: t("动态图片") }, { value: "false", label: t("静态图片") }] as const}
                onChange={(animated) => onFilterDraftChange((current) => ({ ...current, animated }))}
              />
            </div>
            <div className="filter-field">
              <span>{t("收藏状态")}</span>
              <ChoiceMenu
                ariaLabel={t("收藏状态")}
                value={filterDraft.favorite}
                options={[{ value: "", label: t("不限") }, { value: "true", label: t("仅已收藏") }, { value: "false", label: t("未收藏") }] as const}
                onChange={(favorite) => onFilterDraftChange((current) => ({ ...current, favorite }))}
              />
            </div>
            <div className="filter-field">
              <span>{t("最低评分")}</span>
              <ChoiceMenu
                ariaLabel={t("最低评分")}
                value={filterDraft.minimumRating}
                options={[
                  { value: "", label: t("不限") },
                  { value: "1", label: t("1★ 及以上") },
                  { value: "2", label: t("2★ 及以上") },
                  { value: "3", label: t("3★ 及以上") },
                  { value: "4", label: t("4★ 及以上") },
                  { value: "5", label: t("仅 5★") },
                ] as const}
                onChange={(minimumRating) => onFilterDraftChange((current) => ({ ...current, minimumRating }))}
              />
            </div>
            <div className="filter-field">
              <span>{t("备注")}</span>
              <ChoiceMenu
                ariaLabel={t("备注")}
                value={filterDraft.hasNote}
                options={[{ value: "", label: t("不限") }, { value: "true", label: t("含备注") }, { value: "false", label: t("无备注") }] as const}
                onChange={(hasNote) => onFilterDraftChange((current) => ({ ...current, hasNote }))}
              />
            </div>
            <div className="filter-field">
              <span>{t("生成参数")}</span>
              <ChoiceMenu
                ariaLabel={t("生成参数")}
                value={filterDraft.hasGenerationMetadata}
                options={[{ value: "", label: t("不限") }, { value: "true", label: t("含生成参数") }, { value: "false", label: t("无生成参数") }] as const}
                onChange={(hasGenerationMetadata) => onFilterDraftChange((current) => ({ ...current, hasGenerationMetadata }))}
              />
            </div>
            <div className="filter-field">
              <span>{t("生成器")}</span>
              <ChoiceMenu
                ariaLabel={t("生成器")}
                value={filterDraft.generator}
                options={[
                  { value: "", label: t("不限") },
                  { value: "a1111", label: "A1111 / Forge" },
                  { value: "comfyui", label: "ComfyUI" },
                  { value: "novelai", label: "NovelAI" },
                  { value: "other", label: t("其他") },
                ] as const}
                onChange={(generator) => onFilterDraftChange((current) => ({ ...current, generator }))}
              />
            </div>
            <label className="filter-field">
              <span>{t("修改日期起点")}</span>
              <DateFilter ariaLabel={t("修改日期起点")} value={filterDraft.modifiedFrom} onChange={(value) => onFilterDraftChange((current) => ({ ...current, modifiedFrom: value }))} />
            </label>
            <label className="filter-field">
              <span>{t("修改日期终点（含当天）")}</span>
              <DateFilter ariaLabel={t("修改日期终点")} value={filterDraft.modifiedThrough} onChange={(value) => onFilterDraftChange((current) => ({ ...current, modifiedThrough: value }))} />
            </label>
            <fieldset className="filter-checks">
              <legend>{t("重复组状态")}</legend>
              {([
                ["candidate", t("待审核")],
                ["confirmed", t("已确认")],
                ["ignored", t("已忽略")],
              ] as const).map(([value, label]) => (
                <label key={value}>
                  <input
                    type="checkbox"
                    checked={filterDraft.duplicateStatuses.includes(value)}
                    onChange={() => onToggleSetFilter("duplicateStatuses", value)}
                  />
                  {label}
                </label>
              ))}
            </fieldset>
            <section className="color-filter-field" aria-label={t("颜色筛选")}>
              <div className="color-filter-heading"><strong>{t("主导色")}</strong><span>{t("多选全部包含，按匹配占比排序")}</span></div>
              <ColorQuery value={draftColors(filterDraft)} onChange={(colors) => onFilterDraftChange((current) => ({ ...current, colors, colorBuckets: [], customColor: "", colorTolerance: "10", sortField: hasPositiveColors(colors) && !isColorSort(current.sortField) ? "colorWeight" : isColorSort(current.sortField) && !hasPositiveColors(colors) ? "importedAt" : current.sortField }))} />
              <div className="color-filter-presets">
                <button type="button" className="secondary compact" onClick={() => onFilterDraftChange((current) => ({ ...current, minimumLightness: "", maximumLightness: "35" }))}>{t("暗色")}</button>
                <button type="button" className="secondary compact" onClick={() => onFilterDraftChange((current) => ({ ...current, minimumLightness: "75", maximumLightness: "" }))}>{t("亮色")}</button>
                <button type="button" className="secondary compact" disabled={colorGroups.reduce((n, [group]) => n + (filterDraft.colors?.[group].length ?? 0), 0) >= 24} onClick={() => onFilterDraftChange((current) => {
                  let baseColors = current.colors ?? { all: [], any: [], none: [] };
                  try {
                    baseColors = draftColors(current);
                  } catch {
                    baseColors = { all: [...(current.colors?.all ?? [])], any: [], none: [] };
                  }
                  const nextColors = {
                    ...baseColors,
                    all: [...baseColors.all.filter((term) => !("bucket" in term && term.bucket === 12)), { bucket: 12 }],
                    any: [],
                    none: [],
                  };
                  return {
                    ...current,
                    minimumSaturation: "",
                    maximumSaturation: "12",
                    colors: nextColors,
                    colorBuckets: [],
                    customColor: "",
                    sortField: hasPositiveColors(nextColors) && !isColorSort(current.sortField) ? "colorWeight" : current.sortField,
                  };
                })}>{t("黑白")}</button>
                <button type="button" className="secondary compact" onClick={() => onFilterDraftChange((current) => ({ ...current, minimumTransparentRatio: "1" }))}>{t("透明背景")}</button>
              </div>
              <div className="color-filter-ranges">
                <label><span>{t("明度 %")}</span><input inputMode="decimal" aria-label={t("最低明度（百分比）")} name="minimumLightness" value={filterDraft.minimumLightness} placeholder={t("最低")} onChange={(event) => onFilterDraftChange((current) => ({ ...current, minimumLightness: event.target.value }))} /><input inputMode="decimal" aria-label={t("最高明度（百分比）")} name="maximumLightness" value={filterDraft.maximumLightness} placeholder={t("最高")} onChange={(event) => onFilterDraftChange((current) => ({ ...current, maximumLightness: event.target.value }))} /></label>
                <label><span>{t("饱和 %")}</span><input inputMode="decimal" aria-label={t("最低饱和度（百分比）")} name="minimumSaturation" value={filterDraft.minimumSaturation} placeholder={t("最低")} onChange={(event) => onFilterDraftChange((current) => ({ ...current, minimumSaturation: event.target.value }))} /><input inputMode="decimal" aria-label={t("最高饱和度（百分比）")} name="maximumSaturation" value={filterDraft.maximumSaturation} placeholder={t("最高")} onChange={(event) => onFilterDraftChange((current) => ({ ...current, maximumSaturation: event.target.value }))} /></label>
              </div>
            </section>
          </div>
        </details>
        <details className="saved-query-panel">
          <summary><Library size={15} aria-hidden="true" /><span>{t("保存的查询")}</span>{savedQueries.length > 0 ? <em className="summary-count">{savedQueries.length}</em> : null}</summary>
          <div className="saved-query-controls">
            <ChoiceMenu ariaLabel={t("保存查询")} value={selectedSavedQueryId} disabled={busy || savedQueries.length === 0} options={[{ value: "", label: savedQueries.length === 0 ? t("保存查询列表为空") : t("选择保存查询") }, ...savedQueries.map((item) => ({ value: item.id, label: item.name }))]} onChange={onSavedQuerySelectionChange} />
            <button type="button" className="secondary compact" disabled={busy || !selectedSavedQueryId} onClick={() => void onLoadSavedQuery()}>{t("载入")}</button>
            <button type="button" className="secondary compact" title={filterDraftIsDirty ? t("先应用修改，再保存查询") : t("保存已应用的查询条件")} disabled={busy || filterDraftIsDirty} onClick={onOpenSaveQueryDialog}>{t("保存当前")}</button>
            <button type="button" className="secondary compact" disabled={busy || !selectedSavedQueryId} onClick={() => onOpenRenameSavedQuery(selectedSavedQueryId)}>{t("重命名")}</button>
            <button type="button" className="danger compact" disabled={busy || !selectedSavedQueryId} onClick={() => onOpenDeleteSavedQuery(selectedSavedQueryId)}>{t("删除")}</button>
          </div>
        </details>
        <footer className="filter-footer">
          <span className={`query-draft-status${filterDraftIsDirty ? " dirty" : appliedFilterCount > 0 ? " active" : ""}`} role="status">{filterDraftIsDirty ? t("修改待应用") : appliedFilterCount > 0 ? t("{0} 项条件已应用", appliedFilterCount) : t("当前查询条件为空")}</span>
          <div className="filter-actions">
            {appliedFilterCount > 0 && !filterDraftIsDirty ? <button type="button" className="secondary compact" onClick={onResetFilters}><RotateCcw size={13} aria-hidden="true" />{t("重置条件")}</button> : null}
            <button type="button" className="secondary compact" onClick={filterDraftIsDirty ? onCancelFilterDraft : onToggleFilters}>{filterDraftIsDirty ? t("放弃修改") : t("收起")}</button>
            <button type="button" className="compact" disabled={!health || loadingImages || !filterDraftIsDirty} onClick={onApplyFilters}><Search size={14} />{t("应用查询")}</button>
          </div>
        </footer>
      </section>

      <div className={inspectorExpanded ? "gallery-workspace details-open" : "gallery-workspace"}>
        <div className="gallery-layout">
          <div className="selection-toolbar" aria-label={t("图片选择操作")}>
            {selectedImageIds.size === 0 ? (
              <button type="button" className="secondary icon-text" disabled={batchBusy || images.length === 0} onClick={() => void onSelectAllQuery()}><CheckCheck size={16} />{t("全选")}</button>
            ) : <>
              <span className="selection-count-badge">{t("{0} 张", selectedImageIds.size)}</span>
              <button type="button" className="icon-button secondary" title={t("全选")} aria-label={t("全选")} disabled={batchBusy} onClick={() => void onSelectAllQuery()}><CheckCheck size={16} /></button>
              <button type="button" className="icon-button secondary" title={t("反选")} aria-label={t("反选")} disabled={batchBusy} onClick={() => void onInvertQuerySelection()}><Shuffle size={16} /></button>
              <button type="button" className="icon-button secondary" title={t("清空选择")} aria-label={t("清空选择")} disabled={batchBusy} onClick={onClearImageSelection}><X size={16} /></button>
              <button type="button" className={`icon-button secondary${selectionActionsExpanded ? " active" : ""}`} title={t("更多批量操作")} aria-label={t("更多批量操作")} aria-expanded={selectionActionsExpanded} disabled={batchBusy} onClick={onToggleSelectionActions}><MoreHorizontal size={17} /></button>
            </>}
            {selectionActionsExpanded && selectedImageIds.size > 0 && <div className="selection-actions-menu">
              <header className="context-menu-header"><strong>{t("批量处理")}</strong><span>{t("{0} 张图片", selectedImageIds.size)}</span></header>
              <div className="selection-action-list" role="menu">
                <div className="menu-section-label" role="presentation">{t("整理与导出")}</div>
                <button type="button" role="menuitem" disabled={batchBusy} onClick={() => onOpenCollectionTransfer("copy")}><Copy size={15} />{t("复制到图库")}</button>
                <button type="button" role="menuitem" disabled={batchBusy || !selectedCollection} onClick={() => onOpenCollectionTransfer("move")}><FolderInput size={15} />{t("移动到图库")}</button>
                <button type="button" role="menuitem" disabled={batchBusy} onClick={() => void onCopySelectedToFolder()}><FolderOutput size={15} />{t("复制到文件夹")}</button>
                <div className="context-menu-separator" role="separator" />
                <div className="menu-section-label" role="presentation">{t("智能分析")}</div>
                <button type="button" role="menuitem" disabled={batchBusy || busy || modelsCount === 0} onClick={() => { onToggleSelectionActions(); onOpenInference(); }}><Brain size={15} />{t("运行推理")}</button>
                <button type="button" role="menuitem" disabled={batchBusy || selectedImageIds.size < 2 || selectedImageIds.size > 10000} onClick={onOpenDuplicateDetection}><ScanSearch size={15} />{t("查找重复图片")}</button>
                <div className="context-menu-separator" role="separator" />
                <button type="button" role="menuitem" disabled={batchBusy || !selectedCollection} onClick={() => void onRemoveSelectedFromCollection()}><X size={15} />{t("从当前图库删除")}</button>
                <button type="button" role="menuitem" className="context-danger" disabled={batchBusy} onClick={() => void onRemoveImagesFromIndex([...selectedImageIds])}><Trash2 size={15} />{t("从索引删除")}</button>
                <button type="button" role="menuitem" className="context-danger" disabled={batchBusy || selectedImageIds.size > 100} onClick={onDeleteSelectedOriginals}><Trash2 size={15} />{t("删除本地文件")}</button>
              </div>
            </div>}
          </div>
          <VirtualGallery
            key={galleryKey}
            images={images}
            totalCount={totalCount}
            hasMore={nextCursor !== null}
            loadingMore={loadingImages}
            selectionDisabled={batchBusy}
            mode={galleryMode}
            sortField={appliedFilters.sortField}
            sortDirection={appliedFilters.sortDirection}
            onSortChange={onApplySort}
            scale={galleryScale}
            gridColumns={gridColumns}
            initialScrollTop={initialScrollTop}
            scrollToTopToken={scrollToTopToken}
            locateRequest={locateRequest}
            formatBytes={formatBytes}
            activeImageId={selectedImage?.imageId ?? null}
            selectedImageIds={selectedImageIds}
            onVisibleImages={onVisibleImages}
            onActivateImage={onActivateImage}
            onToggleSelection={onToggleImageSelection}
            onSelectImages={onSelectImages}
            onSelectAll={() => void onSelectAllQuery()}
            onClearSelection={onClearImageSelection}
            onContextMenu={onOpenImageContextMenu}
            onPreviewImage={onOpenPreview}
            onLoadMore={onLoadMore}
            onScrollPositionChanged={onScrollPositionChanged}
            onScrollToTopHandled={onScrollToTopHandled}
            onLocateRequestHandled={onLocateRequestHandled}
            resultBadges={unifiedSearch.resultBadges}
            onAddSemanticSeed={unifiedSearch.resultView === "semantic" ? unifiedSearch.addSemanticSeed : undefined}
            emptyTitle={galleryEmptyState.title}
            emptyDescription={galleryEmptyState.description}
            emptyAction={"action" in galleryEmptyState ? galleryEmptyState.action : undefined}
          />
        </div>
        <div className="inspector-stack" aria-label={t("图片选择与详情")} aria-hidden={!inspectorExpanded} inert={!inspectorExpanded ? true : undefined}>
          {inspectorContentMounted && (selectedImage ? (
            <TagEditor
              key={selectedImage.imageId}
              image={selectedImage}
              refreshToken={tagEditorRefreshToken}
              formatBytes={formatBytes}
              onTagsChanged={onSingleImageTagsChanged}
              onAttributesChanged={onImageAttributesChanged}
              onAddTagsToQuery={onAddInspectorTagsToQuery}
              onDetailsLoaded={onCacheImageCatalogDetails}
              onCheckAvailability={(imageId) => onCheckImageAvailability([imageId])}
              onRemoveFromIndex={(imageId) => onRemoveImagesFromIndex([imageId])}
            />
          ) : selectedImageIds.size > 0 ? (
            <SelectionInspector images={selectedImages} formatBytes={formatBytes} />
          ) : activeCollection ? <section className="selection-inspector collection-inspector" aria-label={t("当前图库信息")}><p className="eyebrow">{t("当前图库")}</p><h2 title={activeCollection.name}>{activeCollection.name}</h2><p className="collection-inspector-hint">{t("单击图片查看详情；使用复选框或框选建立多选队列。")}</p><dl><div><dt>{t("图片总数")}</dt><dd>{activeCollection.imageCount}</dd></div>{appliedFilterCount > 0 && totalCount !== null ? <div><dt>{t("符合筛选")}</dt><dd>{totalCount}</dd></div> : null}<div><dt>{t("当前已加载")}</dt><dd>{images.length}</dd></div><div><dt>{t("创建时间")}</dt><dd>{new Date(activeCollection.createdAt).toLocaleString()}</dd></div><div><dt>{t("更新时间")}</dt><dd>{new Date(activeCollection.updatedAt).toLocaleString()}</dd></div></dl></section> : <section className="selection-inspector inspector-empty"><ImageIcon size={28} aria-hidden="true" /><strong>{t("选择一张图片")}</strong><p>{t("单击查看详情；勾选或框选图片，开始批量整理。")}</p></section>)}
        </div>
      </div>
      <div className="floating-actions">
        {!galleryAtTop ? <button type="button" title={t("滚动至顶部")} aria-label={t("滚动至顶部")} onClick={onScrollToTop}><ArrowUp size={20} /></button> : null}
        {locateImageAvailable ? <button type="button" title={t("定位到聚焦或所选图片")} aria-label={t("定位到聚焦或所选图片")} onClick={() => void onLocateSelected()}><LocateFixed size={20} /></button> : null}
      </div>
      {imageContextMenu && createPortal((
        <div
          ref={imageMenuRef}
          className="image-context-menu"
          role="menu"
          aria-label={t("图片操作：{0}", imageContextMenu.image.displayName)}
          style={imageMenuPosition ?? { left: imageContextMenu.x, top: imageContextMenu.y }}
          onContextMenu={(event) => event.preventDefault()}
        >
          <div className="context-menu-header" role="presentation">
            <strong title={imageContextMenu.image.displayName}>{imageContextMenu.image.displayName}</strong>
            {imageContextMenu.image.width && imageContextMenu.image.height ? <span>{imageContextMenu.image.width}×{imageContextMenu.image.height}</span> : null}
          </div>
          <div className="menu-section-label" role="presentation">{t("文件")}</div>
          <button type="button" role="menuitem" onClick={() => void onRunImageContextAction("copyName")}><Copy size={15} /><span>{t("复制文件名")}</span></button>
          <button type="button" role="menuitem" onClick={() => void onRunImageContextAction("copyPath")}><Copy size={15} /><span>{t("复制路径")}</span></button>
          <button type="button" role="menuitem" disabled={imageContextMenu.image.availability === "missing"} title={imageContextMenu.image.availability === "missing" ? t("原文件不存在") : undefined} onClick={() => void onRunImageContextAction("copyImage")}><ImageIcon size={15} /><span>{t("复制图片")}</span></button>
          <button type="button" role="menuitem" disabled={imageContextMenu.image.availability === "missing"} title={imageContextMenu.image.availability === "missing" ? t("原文件不存在") : undefined} onClick={() => void onRunImageContextAction("reveal")}><FolderSearch size={15} /><span>{t("在文件管理器中显示")}</span></button>
          {imageContextMenu.image.availability !== "available" ? (
            <button type="button" role="menuitem" onClick={() => { const id = imageContextMenu.image.imageId; onCloseImageContextMenu(); void onCheckImageAvailability([id]); }}><RefreshCw size={15} /><span>{t("重新检测原文件")}</span></button>
          ) : null}
          <div className="context-menu-separator" role="separator" />
          <div className="menu-section-label" role="presentation">{t("所在图集")}</div>
          {!contextImageCatalogDetails ? (
            <button type="button" role="menuitem" disabled><Library size={15} /><span>{t("正在读取所在图集…")}</span></button>
          ) : contextImageCatalogDetails.collections.length === 0 ? (
            <button type="button" role="menuitem" disabled><Library size={15} /><span>{t("当前图片归属待设置")}</span></button>
          ) : contextImageCatalogDetails.collections.map((collection) => (
            <button type="button" role="menuitem" key={collection.id} onClick={() => { onCloseImageContextMenu(); onOpenCollection(collection.id); }}><Library size={15} /><span>{contextImageCatalogDetails.collections.length === 1 ? t("打开所在图集") : t("打开图集「{0}」", collection.name)}</span></button>
          ))}
          <div className="context-menu-separator" role="separator" />
          {contextImageCatalogDetails?.collections.map((collection) => (
            <button type="button" role="menuitem" key={`cover-${collection.id}`} disabled={busy || batchBusy}
              onClick={() => {
                onCloseImageContextMenu();
                void onSetImageAsCover(collection.id, imageContextMenu.image.imageId);
              }}>
              <ImageIcon size={15} />
              <span>{contextImageCatalogDetails.collections.length === 1 || collection.id === selectedCollection
                ? t("设为图库封面") : t("设为「{0}」的封面", collection.name)}</span>
            </button>
          ))}
          {fingerprintsAvailable || semanticSearchAvailable ? (
            <>
              <div className="menu-section-label" role="presentation">{t("相似检索")}</div>
              <button type="button" role="menuitem" onClick={() => { const img = imageContextMenu.image; onCloseImageContextMenu(); unifiedSearch.findSimilarImage(img); }}><ScanSearch size={15} /><span>{t("找相似图片")}</span></button>
              {semanticSearchAvailable && (
                <>
                  <button type="button" role="menuitem" onClick={() => { const img = imageContextMenu.image; onCloseImageContextMenu(); unifiedSearch.addSemanticSeed(img, "positive"); }}><Plus size={15} /><span>{t("加入正向参考 (+)")}</span></button>
                  <button type="button" role="menuitem" onClick={() => { const img = imageContextMenu.image; onCloseImageContextMenu(); unifiedSearch.addSemanticSeed(img, "negative"); }}><Minus size={15} /><span>{t("加入反向排除 (−)")}</span></button>
                </>
              )}
              <div className="context-menu-separator" role="separator" />
            </>
          ) : null}
          <div className="menu-section-label" role="presentation">{t("整理")}</div>
          <button type="button" role="menuitem" disabled={batchBusy} onClick={() => { const id = imageContextMenu.image.imageId; onCloseImageContextMenu(); onOpenCollectionTransferForImage(id, "copy"); }}><Copy size={15} /><span>{t("复制到图库")}</span></button>
          <button type="button" role="menuitem" disabled={batchBusy || !selectedCollection} onClick={() => { const id = imageContextMenu.image.imageId; onCloseImageContextMenu(); onOpenCollectionTransferForImage(id, "move"); }}><FolderInput size={15} /><span>{t("移动到图库")}</span></button>
          <button type="button" role="menuitem" disabled={batchBusy || imageContextMenu.image.availability === "missing"} title={imageContextMenu.image.availability === "missing" ? t("原文件不存在") : undefined} onClick={() => { const id = imageContextMenu.image.imageId; onCloseImageContextMenu(); void onCopyImagesToFolder([id]); }}><FolderOutput size={15} /><span>{t("复制到文件夹")}</span></button>
          <div className="context-menu-separator" role="separator" />
          <button type="button" role="menuitem" disabled={batchBusy || !selectedCollection} onClick={() => { const id = imageContextMenu.image.imageId; onCloseImageContextMenu(); void onRemoveImagesFromCollection([id]); }}><X size={15} /><span>{t("从当前图库删除")}</span></button>
          <button type="button" role="menuitem" className="context-danger" disabled={batchBusy} onClick={() => { const id = imageContextMenu.image.imageId; onCloseImageContextMenu(); void onRemoveImagesFromIndex([id]); }}><Trash2 size={15} /><span>{t("从索引删除")}</span></button>
          <button type="button" role="menuitem" className="context-danger" disabled={batchBusy || imageContextMenu.image.availability === "missing"} title={imageContextMenu.image.availability === "missing" ? t("原文件不存在") : undefined} onClick={() => { const id = imageContextMenu.image.imageId; onCloseImageContextMenu(); onDeleteOriginals([id]); }}><Trash2 size={15} /><span>{t("删除本地文件")}</span></button>
        </div>
      ), document.body)}
    </main>
  );
}
