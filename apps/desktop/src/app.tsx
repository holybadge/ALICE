import { useCallback, useLayoutEffect, useRef, useState } from "react";
import Sidebar from "./sidebar";
import TitleBar from "./title-bar";
import ResizeHandles from "./resize-handles";
import { useDesktopPreferences } from "./preferences";
import useButtonRipple from "./use-button-ripple";
import useMessageCenter from "./use-message-center";
import NotificationStack from "./notification-stack";
import AppWorkspace from "./app-workspace";
import AppDialogsLayer from "./app-dialogs-layer";
import { useAppOverlays } from "./hooks/use-app-overlays";
import { useBackendLifecycle } from "./hooks/use-backend-lifecycle";
import { useBrowserSession } from "./hooks/use-browser-session";
import { useCollections } from "./hooks/use-collections";
import { useDataExchange } from "./hooks/use-data-exchange";
import { useFileDropImport } from "./hooks/use-file-drop-import";
import { useImageActions } from "./hooks/use-image-actions";
import { useImageFilters } from "./hooks/use-image-filters";
import { useInferenceRuntime } from "./hooks/use-inference-runtime";
import { useNativePreview } from "./hooks/use-native-preview";
import { useThemeState } from "./hooks/use-theme-state";
import { useThumbnails } from "./hooks/use-thumbnails";
import { useUnifiedSearch } from "./hooks/use-unified-search";
import { useUserStatistics } from "./hooks/use-user-statistics";

export default function App() {
  const desktopPreferences = useDesktopPreferences();
  const [inspectorExpanded, setInspectorExpanded] = useState(true);
  const [filtersExpanded, setFiltersExpanded] = useState(false);
  const [selectionActionsExpanded, setSelectionActionsExpanded] = useState(false);
  const [duplicateReviewOpen, setDuplicateReviewOpen] = useState(false);
  const [busy, setBusy] = useState(false);
  const [batchBusy, setBatchBusy] = useState(false);
  const [tagEditorRefreshToken, setTagEditorRefreshToken] = useState(0);

  const { colorScheme, setColorScheme, accentPalette, setAccentPalette } = useThemeState();
  const { messages, dismissMessage, pushMessage, setError, setNotice } = useMessageCenter();
  const { handleRipplePointerDown, handleRippleKeyDown } = useButtonRipple();

  const session = useBrowserSession({ desktopPreferences, setError });

  const refreshSavedQueriesRef = useRef<() => Promise<void>>(async () => undefined);
  const setSelectedSavedQueryIdRef = useRef<(id: string) => void>(() => undefined);
  const importImagesRef = useRef<(collectionId: string | null, presetPaths?: string[]) => Promise<boolean>>(
    async () => false,
  );
  const openCollectionRef = useRef<(id: string) => void>(session.openCollection);
  openCollectionRef.current = session.openCollection;

  const inference = useInferenceRuntime({
    desktopPreferences,
    selectedImage: session.selectedImage,
    selectedImageIds: session.selectedImageIds,
    batchBusy,
    setBusy,
    setBatchBusy,
    setSelectionActionsExpanded,
    setError,
    setNotice,
  });

  const collectionsState = useCollections({
    selectedCollectionRef: session.selectedCollectionRef,
    selectedImageIds: session.selectedImageIds,
    browserSessionsRef: session.browserSessionsRef,
    lastGalleryRouteRef: session.lastGalleryRouteRef,
    setBusy,
    setError,
    setNotice,
    setSelectedSavedQueryId: (id) => setSelectedSavedQueryIdRef.current(id),
    setView: session.setView,
    chooseCollection: session.chooseCollection,
    refreshSavedQueries: () => refreshSavedQueriesRef.current(),
    refreshJobs: inference.refreshJobs,
    importImages: (collectionId, presetPaths) => importImagesRef.current(collectionId, presetPaths),
  });
  session.collectionsBridgeRef.current = collectionsState.collections;

  const filters = useImageFilters({
    collections: collectionsState.collections,
    selectedCollectionRef: session.selectedCollectionRef,
    currentBrowserScopeRef: session.currentBrowserScopeRef,
    lastGalleryRouteRef: session.lastGalleryRouteRef,
    setSelectedCollection: session.setSelectedCollection,
    setView: session.setView,
    setFiltersExpanded,
    setBusy,
    saveCurrentBrowserSession: session.saveCurrentBrowserSession,
    resetImages: session.resetImages,
    setError,
    setNotice,
  });
  session.filterBridgeRef.current = filters;
  session.appliedFiltersBridgeRef.current = filters.appliedFiltersRef.current;
  refreshSavedQueriesRef.current = filters.refreshSavedQueries;
  setSelectedSavedQueryIdRef.current = filters.setSelectedSavedQueryId;

  const semanticSearchAvailable = Boolean(
    inference.health?.capabilities?.includes("embeddings.semantic.v1"),
  );
  const fingerprintsAvailable = Boolean(
    inference.health?.capabilities?.includes("duplicates.similar.v1"),
  );

  const unifiedSearch = useUnifiedSearch({
    semanticAvailable: semanticSearchAvailable,
    fingerprintsAvailable,
    selectedCollection: session.selectedCollection,
    appliedFilters: filters.appliedFiltersRef.current,
    appliedFilterCount: filters.appliedFilterCount,
    inferenceBackend: inference.inferenceBackend,
    indexingActive: Boolean(inference.activeEmbeddingJob),
    onJobCreated: () => void inference.refreshJobs(),
    onError: setError,
    onNotice: setNotice,
  });

  const onImageMissingRef = useRef<(imageId: string) => void>(() => undefined);
  const onImageAttributesChangedRef = useRef<
    (imageId: string, attributes: { favorite: boolean; rating: number | null; note: string }) => void
  >(() => undefined);

  const preview = useNativePreview({
    colorScheme,
    accentPalette,
    imagesRef: session.imagesRef,
    selectedCollectionRef: session.selectedCollectionRef,
    appliedFiltersRef: filters.appliedFiltersRef,
    nextCursorRef: session.nextCursorRef,
    openCollectionRef,
    onImageMissingRef,
    onImageAttributesChangedRef,
    setError,
  });

  const inResultView = unifiedSearch.resultView !== "none";
  const activeCollectionName =
    collectionsState.collections.find((collection) => collection.id === session.selectedCollection)?.name ?? null;
  const currentScopeLabel = unifiedSearch.resultView === "semantic"
    ? "当前语义搜索结果"
    : unifiedSearch.resultView === "fingerprint"
      ? "当前相似图结果"
      : activeCollectionName
        ? `图库「${activeCollectionName}」`
        : "全部图库";

  const actions = useImageActions({
    collections: collectionsState.collections,
    images: inResultView ? unifiedSearch.resultImages : session.images,
    inResultView,
    scopeLabel: currentScopeLabel,
    onRefreshActiveResult: unifiedSearch.refreshActiveResult,
    setImages: session.setImages,
    imagesRef: session.imagesRef,
    nextCursorRef: session.nextCursorRef,
    setNextCursor: session.setNextCursor,
    selectedCollectionRef: session.selectedCollectionRef,
    currentBrowserScopeRef: session.currentBrowserScopeRef,
    queryGeneration: session.queryGeneration,
    appliedFiltersRef: filters.appliedFiltersRef,
    browserSessionsRef: session.browserSessionsRef,
    nativePreviewSessions: preview.nativePreviewSessions,
    selectedImage: session.selectedImage,
    setSelectedImage: session.setSelectedImage,
    selectedImageIds: session.selectedImageIds,
    setSelectedImageIds: session.setSelectedImageIds,
    selectedImageDetails: session.selectedImageDetails,
    setSelectedImageDetails: session.setSelectedImageDetails,
    batchBusy,
    setBatchBusy,
    setSelectionActionsExpanded,
    refreshCollections: collectionsState.refreshCollections,
    resetImages: session.resetImages,
    setError,
    setNotice,
  });
  session.clearLocateRequestRef.current = actions.clearLocateRequest;
  onImageMissingRef.current = (imageId: string) => {
    void actions.checkImageAvailability([imageId], true);
  };
  onImageAttributesChangedRef.current = actions.handleImageAttributesChanged;

  const exchange = useDataExchange({
    busy,
    setBusy,
    collections: collectionsState.collections,
    selectedCollectionRef: session.selectedCollectionRef,
    browserSessionsRef: session.browserSessionsRef,
    imageCatalogDetailsRef: actions.imageCatalogDetailsRef,
    imageCatalogDetailRequests: actions.imageCatalogDetailRequests,
    setImageCatalogDetails: actions.setImageCatalogDetails,
    refreshCollections: collectionsState.refreshCollections,
    resetImages: session.resetImages,
    setError,
    setNotice,
  });
  importImagesRef.current = exchange.importImages;

  const thumbnails = useThumbnails({
    view: session.view,
    collections: collectionsState.collections,
    galleryMode: session.galleryMode,
    gridColumns: session.gridColumns,
    setError,
  });

  const stats = useUserStatistics({
    collections: collectionsState.collections,
    setError,
    setNotice,
  });

  const { inspectorContentMounted, browserFullscreen, toggleBrowserFullscreen } = useAppOverlays({
    view: session.view,
    inspectorExpanded,
    filtersExpanded,
    setFiltersExpanded,
    imageContextMenu: actions.imageContextMenu,
    setImageContextMenu: actions.setImageContextMenu,
    selectionActionsExpanded,
    setSelectionActionsExpanded,
  });

  const resultSnapshot = unifiedSearch.resultView === "semantic"
    ? unifiedSearch.semanticResult
    : unifiedSearch.resultView === "fingerprint"
      ? unifiedSearch.fingerprintResult
      : null;
  const { clearImageSelection, setImageContextMenu, setPhysicalDeleteConfirmation } = actions;
  useLayoutEffect(() => {
    clearImageSelection();
    setImageContextMenu(null);
    setPhysicalDeleteConfirmation(null);
  }, [clearImageSelection, resultSnapshot, setImageContextMenu, setPhysicalDeleteConfirmation, unifiedSearch.resultView]);

  const handleCatalogRestored = useCallback(async () => {
    thumbnails.resetThumbnails();
    actions.clearImageCatalogDetails();
    unifiedSearch.clearResultView();
    filters.clearFiltersState();
    setFiltersExpanded(false);
    setSelectionActionsExpanded(false);
    setDuplicateReviewOpen(false);
    await Promise.all([
      collectionsState.refreshCollections(),
      filters.refreshSavedQueries(),
      session.resetAfterCatalogRestore(),
      unifiedSearch.loadModels(),
    ]);
  }, [actions, collectionsState, filters, session, thumbnails, unifiedSearch]);

  useBackendLifecycle({
    selectedCollectionRef: session.selectedCollectionRef,
    appliedFiltersRef: filters.appliedFiltersRef,
    pendingModelRepositoryJob: inference.pendingModelRepositoryJob,
    setHealth: inference.setHealth,
    setConnectionError: inference.setConnectionError,
    setLoadingCollections: collectionsState.setLoadingCollections,
    setTagEditorRefreshToken,
    refreshCollections: collectionsState.refreshCollections,
    refreshHealth: inference.refreshHealth,
    refreshModels: inference.refreshModels,
    refreshSavedQueries: filters.refreshSavedQueries,
    refreshJobs: inference.refreshJobs,
    refreshPendingThumbnails: thumbnails.refreshPendingThumbnails,
    resetImages: session.resetImages,
    onCatalogRestored: handleCatalogRestored,
    onImageAvailabilityChanged: actions.patchImageAvailability,
    setError,
    setNotice,
  });

  const { draggingFiles } = useFileDropImport({
    enabled: !busy,
    targetCollectionId: session.selectedCollection,
    autoWatchDirectories: desktopPreferences.autoWatchDirectories,
    importImages: exchange.importImages,
    refreshJobs: inference.refreshJobs,
    setNotice,
    setError,
  });

  const handleLocateSelected = useCallback(async () => {
    session.setScrollToTopToken(0);
    await actions.locateFocusedOrSelectedImage();
  }, [actions, session]);

  const inferenceImageCount =
    session.selectedImageIds.size > 0 ? session.selectedImageIds.size : session.selectedImage ? 1 : 0;

  return (
    <div
      className={browserFullscreen ? "desktop-app is-browser-fullscreen" : "desktop-app"}
      onPointerDownCapture={handleRipplePointerDown}
      onKeyDownCapture={handleRippleKeyDown}
      onDragStart={(event) => event.preventDefault()}
    >
      <TitleBar />
      <ResizeHandles />
      {draggingFiles ? (
        <div className="file-drop-overlay" role="status" aria-live="polite">
          <div className="file-drop-card">
            <strong>松开鼠标导入图片或目录</strong>
            <span>
              {session.selectedCollection
                ? `将导入到当前图库「${collectionsState.collections.find((c) => c.id === session.selectedCollection)?.name ?? ""}」`
                : "将导入到全部图片（原文件保留在原位置，不复制）"}
            </span>
          </div>
        </div>
      ) : null}
      <Sidebar
        view={session.view}
        hidden={browserFullscreen}
        savedQueries={filters.savedQueries}
        appliedFilters={filters.appliedFiltersRef.current}
        onNavigate={session.navigate}
        onApplySmartPreset={(override, label) => {
          unifiedSearch.clearResultView();
          void filters.applySmartPreset(override, label);
        }}
        onSelectSavedQuery={(id) => {
          unifiedSearch.clearResultView();
          void filters.loadSavedQueryById(id);
        }}
      />
      <AppWorkspace
        session={session}
        collectionsState={collectionsState}
        filters={filters}
        unifiedSearch={unifiedSearch}
        semanticSearchAvailable={semanticSearchAvailable}
        fingerprintsAvailable={fingerprintsAvailable}
        actions={actions}
        inference={inference}
        exchange={exchange}
        thumbnails={thumbnails}
        stats={stats}
        preview={preview}
        colorScheme={colorScheme}
        accentPalette={accentPalette}
        onColorSchemeChange={setColorScheme}
        onAccentPaletteChange={setAccentPalette}
        busy={busy}
        batchBusy={batchBusy}
        filtersExpanded={filtersExpanded}
        setFiltersExpanded={setFiltersExpanded}
        selectionActionsExpanded={selectionActionsExpanded}
        setSelectionActionsExpanded={setSelectionActionsExpanded}
        inspectorExpanded={inspectorExpanded}
        setInspectorExpanded={setInspectorExpanded}
        inspectorContentMounted={inspectorContentMounted}
        browserFullscreen={browserFullscreen}
        onToggleBrowserFullscreen={toggleBrowserFullscreen}
        tagEditorRefreshToken={tagEditorRefreshToken}
        onOpenDuplicateReview={() => setDuplicateReviewOpen(true)}
        onLocateSelected={handleLocateSelected}
        onError={setError}
        onNotice={setNotice}
        onWarning={(message) => pushMessage("warning", message)}
      />
      <NotificationStack
        messages={messages}
        dismissMessage={dismissMessage}
        importFailures={exchange.importFailures}
        exchangeFailureCount={exchange.exchangeFailureCount}
        clearImportFailures={() => {
          exchange.setImportFailures([]);
          exchange.setExchangeFailureCount(null);
        }}
        dataExchangeActivity={exchange.dataExchangeActivity}
        localImport={exchange.localImport}
        cancelLocalImport={() => {
          exchange.cancelLocalImport.current = true;
          exchange.setLocalImport((current) => (current ? { ...current, cancelling: true } : null));
        }}
        activeProgressJob={inference.activeProgressJob}
        failedProgressJob={inference.failedProgressJob}
        inferenceContext={inference}
        updateJob={inference.updateJob}
        dismissFailedJob={(id) =>
          inference.setDismissedFailedJobIds((current) => new Set(current).add(id))
        }
      />
      <AppDialogsLayer
        collectionsState={collectionsState}
        filters={filters}
        actions={actions}
        inference={inference}
        exchange={exchange}
        thumbnails={thumbnails}
        preview={preview}
        selectedCollection={session.selectedCollection}
        selectedImageCount={session.selectedImageIds.size}
        inferenceImageCount={inferenceImageCount}
        semanticSearchAvailable={semanticSearchAvailable}
        onFindSimilarInGallery={(image) => {
          if (session.view !== "overview" && session.view !== "browser") {
            session.navigate("overview");
          }
          unifiedSearch.findSemanticImage(image);
        }}
        busy={busy}
        batchBusy={batchBusy}
        duplicateReviewOpen={duplicateReviewOpen}
        onCloseDuplicateReview={() => setDuplicateReviewOpen(false)}
        onError={setError}
        onNotice={setNotice}
      />
    </div>
  );
}
