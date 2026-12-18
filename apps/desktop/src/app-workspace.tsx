import { Suspense, lazy, useEffect, type Dispatch, type SetStateAction } from "react";
import BrowserPage from "./browser-page";
import type { AccentPalette, ColorScheme } from "./app-types";
import type { useBrowserSession } from "./hooks/use-browser-session";
import type { useCollections } from "./hooks/use-collections";
import type { useDataExchange } from "./hooks/use-data-exchange";
import type { useImageActions } from "./hooks/use-image-actions";
import type { useImageFilters } from "./hooks/use-image-filters";
import type { useInferenceRuntime } from "./hooks/use-inference-runtime";
import type { useNativePreview } from "./hooks/use-native-preview";
import type { useThumbnails } from "./hooks/use-thumbnails";
import type { useUnifiedSearch } from "./hooks/use-unified-search";
import type { useUserStatistics } from "./hooks/use-user-statistics";

const CollectionsPage = lazy(() => import("./collections-page"));
const SettingsPage = lazy(() => import("./settings-page"));
const UserPage = lazy(() => import("./user-page"));

interface AppWorkspaceProps {
  session: ReturnType<typeof useBrowserSession>;
  collectionsState: ReturnType<typeof useCollections>;
  filters: ReturnType<typeof useImageFilters>;
  unifiedSearch: ReturnType<typeof useUnifiedSearch>;
  semanticSearchAvailable: boolean;
  fingerprintsAvailable: boolean;
  actions: ReturnType<typeof useImageActions>;
  inference: ReturnType<typeof useInferenceRuntime>;
  exchange: ReturnType<typeof useDataExchange>;
  thumbnails: ReturnType<typeof useThumbnails>;
  stats: ReturnType<typeof useUserStatistics>;
  preview: ReturnType<typeof useNativePreview>;
  colorScheme: ColorScheme;
  accentPalette: AccentPalette;
  onColorSchemeChange: Dispatch<SetStateAction<ColorScheme>>;
  onAccentPaletteChange: Dispatch<SetStateAction<AccentPalette>>;
  busy: boolean;
  batchBusy: boolean;
  filtersExpanded: boolean;
  setFiltersExpanded: Dispatch<SetStateAction<boolean>>;
  selectionActionsExpanded: boolean;
  setSelectionActionsExpanded: Dispatch<SetStateAction<boolean>>;
  inspectorExpanded: boolean;
  setInspectorExpanded: Dispatch<SetStateAction<boolean>>;
  inspectorContentMounted: boolean;
  browserFullscreen: boolean;
  onToggleBrowserFullscreen: () => void;
  tagEditorRefreshToken: number;
  onOpenDuplicateReview: () => void;
  onLocateSelected: () => Promise<void>;
  onError: (message: string | null) => void;
  onNotice: (message: string) => void;
  onWarning: (message: string) => void;
}

export default function AppWorkspace({
  session,
  collectionsState,
  filters,
  unifiedSearch,
  semanticSearchAvailable,
  fingerprintsAvailable,
  actions,
  inference,
  exchange,
  thumbnails,
  stats,
  preview,
  colorScheme,
  accentPalette,
  onColorSchemeChange,
  onAccentPaletteChange,
  busy,
  batchBusy,
  filtersExpanded,
  setFiltersExpanded,
  selectionActionsExpanded,
  setSelectionActionsExpanded,
  inspectorExpanded,
  setInspectorExpanded,
  inspectorContentMounted,
  browserFullscreen,
  onToggleBrowserFullscreen,
  tagEditorRefreshToken,
  onOpenDuplicateReview,
  onLocateSelected,
  onWarning,
}: AppWorkspaceProps) {
  const activeCollection = session.selectedCollection
    ? collectionsState.collections.find((collection) => collection.id === session.selectedCollection) ?? null
    : null;
  const locateImageAvailable = session.selectedImage !== null || session.selectedImageIds.size > 0;
  const inResultView = unifiedSearch.resultView !== "none";

  useEffect(() => {
    if (!inResultView) return;
    const ids = [
      ...unifiedSearch.positiveSeeds.map((img) => img.imageId),
      ...unifiedSearch.negativeSeeds.map((img) => img.imageId),
      ...(unifiedSearch.fingerprintReference ? [unifiedSearch.fingerprintReference.imageId] : []),
      ...unifiedSearch.resultImages.map((img) => img.imageId),
    ];
    if (ids.length === 0) return;
    return thumbnails.watchSemanticThumbnails(ids, () => undefined);
  }, [
    inResultView,
    thumbnails.watchSemanticThumbnails,
    unifiedSearch.fingerprintReference,
    unifiedSearch.negativeSeeds,
    unifiedSearch.positiveSeeds,
    unifiedSearch.resultImages,
  ]);
  const displayedImages = inResultView ? unifiedSearch.resultImages : session.images;
  const displayedTotalCount = inResultView
    ? unifiedSearch.resultImages.length
    : session.totalCount;
  const displayedLoading = inResultView
    ? (unifiedSearch.resultView === "semantic" ? unifiedSearch.semanticSearching : unifiedSearch.fingerprintLoading)
    : session.loadingImages;

  return (
    <section className="workspace">
      {session.view === "collections" ? (
        <Suspense fallback={<div className="route-loading" role="status" aria-live="polite" />}>
          <CollectionsPage
            galleryTransition={session.galleryTransition}
            collections={collectionsState.collections}
            loadingCollections={collectionsState.loadingCollections}
            collectionSort={collectionsState.collectionSort}
            collectionSortDirection={collectionsState.collectionSortDirection}
            sortedCollections={collectionsState.sortedCollections}
            busy={busy}
            health={inference.health}
            selectedCollectionCardIds={session.selectedCollectionCardIds}
            onCollectionSortChange={collectionsState.setCollectionSort}
            onToggleSortDirection={() =>
              collectionsState.setCollectionSortDirection((current) => (current === "asc" ? "desc" : "asc"))
            }
            onCreate={() => collectionsState.openCreateCollection()}
            onOpen={(id) => {
              unifiedSearch.clearResultView();
              session.openCollection(id);
            }}
            onEdit={(id) => void collectionsState.openEditCollection(id)}
            onReorder={collectionsState.reorderCollection}
          />
        </Suspense>
      ) : session.view === "user" ? (
        <Suspense fallback={<div className="route-loading" role="status" aria-live="polite" />}>
          <UserPage
            statisticsBusy={stats.statisticsBusy}
            health={inference.health}
            connectionError={inference.connectionError}
            backendWarning={inference.backendWarning}
            userStatistics={stats.userStatistics}
            collectionsCount={collectionsState.collections.length}
            onRefreshStatistics={stats.refreshUserStatistics}
            onApplySmartPreset={(override, label) => {
              unifiedSearch.clearResultView();
              void filters.applySmartPreset(override, label);
            }}
            onOpenSettings={() => session.navigate("settings")}
            onImportDirectory={() => void exchange.importImages("directory")}
            onOpenShareExport={() => exchange.setShareExportOpen(true)}
            onOpenDuplicateReview={onOpenDuplicateReview}
          />
        </Suspense>
      ) : session.view === "settings" ? (
        <Suspense fallback={<div className="route-loading" role="status" aria-live="polite" />}>
          <SettingsPage
            colorScheme={colorScheme}
            accentPalette={accentPalette}
            thumbnailProfile={thumbnails.thumbnailProfile}
            health={inference.health}
            connectionError={inference.connectionError}
            backendWarning={inference.backendWarning}
            backendReport={inference.backendReport}
            inferenceOptions={inference.inferenceOptions}
            availableInferenceBackends={inference.availableInferenceBackends}
            unavailableHardwareBackends={inference.unavailableHardwareBackends}
            hardwareAccelerationAvailable={inference.hardwareAccelerationAvailable}
            inferenceBackend={inference.inferenceBackend}
            selectedModel={inference.selectedModel}
            inferenceRuntime={inference.inferenceRuntime}
            windowsMlStatus={inference.windowsMlStatus}
            configuringRuntime={inference.configuringRuntime}
            installingWindowsMl={inference.installingWindowsMl}
            busy={busy}
            models={inference.models}
            collections={collectionsState.collections}
            diagnosticsReport={inference.diagnosticsReport}
            onColorSchemeChange={onColorSchemeChange}
            onAccentPaletteChange={onAccentPaletteChange}
            onThumbnailProfileChange={thumbnails.setThumbnailProfile}
            onInferenceBackendChange={inference.setInferenceBackendPreference}
            onConfigureCudaRuntime={inference.configureCudaRuntime}
            onRestartBackend={inference.handleRestartBackend}
            onInstallWindowsMlProviders={inference.installWindowsMlProviders}
            onInstallModel={inference.installModel}
            indexingActive={Boolean(inference.activeEmbeddingJob)}
            onIndexCreated={() => void inference.refreshJobs()}
            onSemanticModelsChanged={() => void unifiedSearch.loadModels()}
          />
        </Suspense>
      ) : (
        <BrowserPage
          galleryTransition={session.galleryTransition}
          view={session.view}
          selectedCollection={session.selectedCollection}
          activeCollection={activeCollection}
          health={inference.health}
          busy={busy}
          batchBusy={batchBusy}
          modelsCount={inference.models.length}
          indexingActive={Boolean(inference.activeEmbeddingJob)}
          filtersExpanded={filtersExpanded}
          filterDraftIsDirty={filters.filterDraftIsDirty}
          appliedFilterCount={filters.appliedFilterCount}
          filterDraft={filters.filterDraft}
          appliedFilters={filters.appliedFiltersRef.current}
          appliedFilterSummaries={filters.appliedFilterSummaries}
          savedQueries={filters.savedQueries}
          selectedSavedQueryId={filters.selectedSavedQueryId}
          selectedImage={session.selectedImage}
          selectedImageIds={session.selectedImageIds}
          selectedImages={actions.selectedImages}
          images={displayedImages}
          totalCount={displayedTotalCount}
          nextCursor={inResultView ? null : session.nextCursor}
          loadingImages={displayedLoading}
          galleryKey={inResultView ? -1 : session.galleryKey}
          galleryMode={session.galleryMode}
          galleryScale={session.galleryScale}
          gridColumns={session.gridColumns}
          selectionActionsExpanded={selectionActionsExpanded}
          galleryAtTop={session.galleryAtTop}
          locateImageAvailable={locateImageAvailable}
          inspectorExpanded={inspectorExpanded}
          inspectorContentMounted={inspectorContentMounted}
          browserFullscreen={browserFullscreen}
          onToggleBrowserFullscreen={onToggleBrowserFullscreen}
          tagEditorRefreshToken={tagEditorRefreshToken}
          imageContextMenu={actions.imageContextMenu}
          contextImageCatalogDetails={actions.contextImageCatalogDetails}
          initialScrollTop={inResultView ? 0 : session.galleryScrollTopRef.current}
          scrollToTopToken={session.scrollToTopToken}
          locateRequest={actions.locateRequest}
          onFilterDraftChange={filters.setFilterDraft}
          onSavedQuerySelectionChange={filters.setSelectedSavedQueryId}
          onShowCollections={() => {
            unifiedSearch.clearResultView();
            session.showCollections();
          }}
          onCreateCollection={() => collectionsState.openCreateCollection()}
          onToggleFilters={() => setFiltersExpanded((current) => !current)}
          onOpenEditCollection={(id) => void collectionsState.openEditCollection(id)}
          onOpenDuplicateReview={onOpenDuplicateReview}
          semanticSearchAvailable={semanticSearchAvailable}
          fingerprintsAvailable={fingerprintsAvailable}
          unifiedSearch={unifiedSearch}
          onOpenInference={() => inference.setInferenceConfirmOpen(true)}
          onOpenShareExport={() => exchange.setShareExportOpen(true)}
          onExportData={exchange.exportData}
          onImportData={exchange.importData}
          onExportTagSidecars={() => actions.exportTagSidecars()}
          onImportTagSidecars={() => actions.importTagSidecars()}
          onGalleryModeChange={session.setGalleryMode}
          onGalleryScaleChange={session.setGalleryScale}
          onGridColumnsChange={session.setGridColumns}
          onApplySort={filters.applySort}
          onToggleInspector={() => setInspectorExpanded((value) => !value)}
          onRemoveAppliedFilter={filters.removeAppliedFilter}
          onResetFilters={filters.resetFilters}
          onApplyFilters={() => {
            if (unifiedSearch.resultView === "fingerprint") {
              unifiedSearch.clearResultView();
            }
            filters.applyFilters();
          }}
          onCancelFilterDraft={filters.cancelFilterDraft}
          onWarning={onWarning}
          onAddTagFilter={filters.addTagFilter}
          onApplyTagFilterImmediate={(tag, kind) => {
            if (unifiedSearch.resultView !== "none") {
              unifiedSearch.clearResultView();
            }
            filters.applyTagFilterImmediate(tag, kind);
          }}
          onRemoveTagFilter={filters.removeTagFilter}
          onToggleSetFilter={filters.toggleSetFilter}
          onLoadSavedQuery={async () => {
            unifiedSearch.clearResultView();
            await filters.loadSavedQuery();
          }}
          onOpenSaveQueryDialog={() => {
            filters.setSavedQueryDialogName("");
            filters.setSavedQueryDialog({ mode: "create" });
          }}
          onOpenRenameSavedQuery={(id) => {
            const saved = filters.savedQueries.find((item) => item.id === id);
            if (!saved) return;
            filters.setSavedQueryDialogName(saved.name);
            filters.setSavedQueryDialog({ mode: "rename", id: saved.id });
          }}
          onOpenDeleteSavedQuery={(id) => {
            if (id) filters.setSavedQueryDialog({ mode: "delete", id });
          }}
          onSelectAllQuery={actions.selectAllQuery}
          onInvertQuerySelection={actions.invertQuerySelection}
          onClearImageSelection={actions.clearImageSelection}
          onToggleSelectionActions={() => setSelectionActionsExpanded((value) => !value)}
          onOpenCollectionTransfer={(action) => actions.openCollectionTransfer(action)}
          onOpenCollectionTransferForImage={(id, action) => actions.openCollectionTransfer(action, [id])}
          onCloseImageContextMenu={() => actions.setImageContextMenu(null)}
          onCopySelectedToFolder={actions.copySelectedToFolder}
          onOpenDuplicateDetection={() => {
            setSelectionActionsExpanded(false);
            inference.setDuplicateDetectionConfirmOpen(true);
          }}
          onRemoveSelectedFromCollection={actions.removeSelectedFromCollection}
          onRemoveImagesFromIndex={actions.removeImagesFromIndex}
          onDeleteSelectedOriginals={actions.deleteSelectedOriginals}
          onVisibleImages={thumbnails.handleVisibleImages}
          onActivateImage={actions.activateImage}
          onToggleImageSelection={actions.toggleImageSelection}
          onSelectImages={actions.selectImages}
          onOpenImageContextMenu={actions.openImageContextMenu}
          onOpenPreview={(image) =>
            void preview.openPreview(image, inResultView ? displayedImages : undefined)
          }
          onLoadMore={() => {
            if (!inResultView) void session.loadMoreImages();
          }}
          onScrollPositionChanged={(scrollTop) => {
            if (!inResultView) session.handleGalleryScrollPosition(scrollTop);
          }}
          onSingleImageTagsChanged={actions.handleSingleImageTagsChanged}
          onImageAttributesChanged={actions.handleImageAttributesChanged}
          onAddInspectorTagsToQuery={filters.addInspectorTagsToQuery}
          onCacheImageCatalogDetails={actions.cacheImageCatalogDetails}
          onScrollToTop={session.handleScrollToTop}
          onScrollToTopHandled={session.handleScrollToTopHandled}
          onLocateSelected={onLocateSelected}
          onLocateRequestHandled={actions.consumeLocateRequest}
          onRunImageContextAction={actions.runImageContextAction}
          onSetImageAsCover={collectionsState.setImageAsCover}
          onOpenCollection={(id) => {
            unifiedSearch.clearResultView();
            session.openCollection(id);
          }}
          onCopyImagesToFolder={actions.copyImagesToFolder}
          onRemoveImagesFromCollection={actions.removeImagesFromCollection}
          onDeleteOriginals={actions.deleteOriginals}
          onCheckImageAvailability={actions.checkImageAvailability}
        />
      )}
    </section>
  );
}
