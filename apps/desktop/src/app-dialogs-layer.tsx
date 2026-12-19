import { useUiText } from "./ui-text";
import { Suspense, lazy } from "react";
import {
  CollectionDialog,
  CollectionTransferDialog,
  DuplicateDetectionDialog,
  InferenceDialog,
  PhysicalDeleteDialog,
  SavedQueryDialog,
  ShareExportDialog,
  TaggerpackConflictDialog,
} from "./app-dialogs";
import type { ImageSummary } from "./app-types";
import type { useCollections } from "./hooks/use-collections";
import type { useDataExchange } from "./hooks/use-data-exchange";
import type { useImageActions } from "./hooks/use-image-actions";
import type { useImageFilters } from "./hooks/use-image-filters";
import type { useInferenceRuntime } from "./hooks/use-inference-runtime";
import type { useNativePreview } from "./hooks/use-native-preview";
import type { useThumbnails } from "./hooks/use-thumbnails";

const DuplicateReview = lazy(() => import("./duplicate-review"));

interface AppDialogsLayerProps {
  collectionsState: ReturnType<typeof useCollections>;
  filters: ReturnType<typeof useImageFilters>;
  actions: ReturnType<typeof useImageActions>;
  inference: ReturnType<typeof useInferenceRuntime>;
  exchange: ReturnType<typeof useDataExchange>;
  thumbnails: ReturnType<typeof useThumbnails>;
  preview: ReturnType<typeof useNativePreview>;
  selectedCollection: string | null;
  selectedImageCount: number;
  inferenceImageCount: number;
  semanticSearchAvailable: boolean;
  onFindSimilarInGallery: (image: ImageSummary) => void;
  busy: boolean;
  batchBusy: boolean;
  duplicateReviewOpen: boolean;
  onCloseDuplicateReview: () => void;
  onError: (message: string | null) => void;
  onNotice: (message: string) => void;
}

export default function AppDialogsLayer({
  collectionsState,
  filters,
  actions,
  inference,
  exchange,
  thumbnails,
  preview,
  selectedCollection,
  selectedImageCount,
  inferenceImageCount,
  semanticSearchAvailable,
  onFindSimilarInGallery,
  busy,
  batchBusy,
  duplicateReviewOpen,
  onCloseDuplicateReview,
  onError,
  onNotice,
}: AppDialogsLayerProps) {
  const t = useUiText();
  const activeCollectionName = selectedCollection
    ? collectionsState.collections.find((item) => item.id === selectedCollection)?.name ?? null
    : null;

  return (
    <>
      {collectionsState.collectionDialog && (
        <CollectionDialog
          state={collectionsState.collectionDialog}
          name={collectionsState.collectionDialogName}
          busy={busy}
          coverChoice={collectionsState.collectionCoverChoice}
          coverCandidates={collectionsState.collectionCoverCandidates}
          automaticCoverImageId={collectionsState.collections.find((item) => item.id === collectionsState.collectionDialog?.id)?.automaticCoverImageId}
          localCover={collectionsState.localCover}
          importSources={collectionsState.collectionImportSources}
          pickerOpen={collectionsState.collectionPickerOpen}
          onNameChange={collectionsState.setCollectionDialogName}
          onCoverChoiceChange={(imageId) => {
            collectionsState.setLocalCover(null);
            collectionsState.setCollectionCoverChoice(imageId);
          }}
          onChooseLocalCover={collectionsState.chooseLocalCollectionCover}
          onChooseContent={collectionsState.chooseCollectionContent}
          onClearContent={collectionsState.clearCollectionContent}
          onRemoveContent={collectionsState.removeCollectionContent}
          watchCoverThumbnail={thumbnails.watchCoverThumbnail}
          onClose={collectionsState.closeCollectionDialog}
          onDelete={(id) => void collectionsState.deleteCollection(id)}
          onSubmit={collectionsState.submitCollectionDialog}
        />
      )}
      {filters.savedQueryDialog && (
        <SavedQueryDialog
          state={filters.savedQueryDialog}
          savedQueries={filters.savedQueries}
          name={filters.savedQueryDialogName}
          busy={busy}
          onNameChange={filters.setSavedQueryDialogName}
          onClose={() => filters.setSavedQueryDialog(null)}
          onDelete={(id) => void filters.deleteSavedQuery(id)}
          onSubmit={() => {
            if (filters.savedQueryDialog?.mode === "create") {
              void filters.saveCurrentQuery(filters.savedQueryDialogName);
            } else if (filters.savedQueryDialog?.mode === "rename") {
              void filters.renameSavedQuery(filters.savedQueryDialog.id, filters.savedQueryDialogName);
            }
          }}
        />
      )}
      {actions.collectionTransferAction && (
        <CollectionTransferDialog
          action={actions.collectionTransferAction}
          imageIds={actions.collectionTransferImageIds}
          collections={collectionsState.collections}
          selectedCollection={selectedCollection}
          mode={actions.collectionTransferMode}
          targetId={actions.collectionTransferTargetId}
          name={actions.collectionTransferName}
          busy={batchBusy}
          onModeChange={actions.setCollectionTransferMode}
          onTargetIdChange={actions.setCollectionTransferTargetId}
          onNameChange={actions.setCollectionTransferName}
          onClose={() => {
            actions.setCollectionTransferAction(null);
            actions.setCollectionTransferImageIds([]);
          }}
          onSubmit={actions.submitCollectionTransfer}
        />
      )}
      {actions.physicalDeleteConfirmation && (
        <PhysicalDeleteDialog
          confirmation={actions.physicalDeleteConfirmation}
          busy={batchBusy}
          onClose={() => actions.setPhysicalDeleteConfirmation(null)}
          onTrash={(imageIds) => void actions.executeTrashDelete(imageIds)}
          onConfirm={(imageIds) => void actions.executePhysicalDelete(imageIds)}
        />
      )}
      <InferenceDialog
        open={inference.inferenceConfirmOpen}
        busy={busy}
        imageCount={inferenceImageCount}
        models={inference.models}
        selectedModelKey={inference.selectedModelKey}
        selectedModel={inference.selectedModel}
        onModelChange={inference.setSelectedModelKey}
        onClose={() => inference.setInferenceConfirmOpen(false)}
        onSubmit={() => void inference.createInference()}
      />
      <DuplicateDetectionDialog
        open={inference.duplicateDetectionConfirmOpen}
        busy={batchBusy}
        standard={inference.duplicateDetectionStandard}
        selectedCount={selectedImageCount}
        onStandardChange={inference.setDuplicateDetectionStandard}
        onClose={() => inference.setDuplicateDetectionConfirmOpen(false)}
        onSubmit={() => void inference.createDuplicateDetection()}
      />
      <ShareExportDialog
        open={exchange.shareExportOpen}
        busy={busy}
        scopeLabel={activeCollectionName ?? t("全部图片")}
        onClose={() => exchange.setShareExportOpen(false)}
        onSubmit={(includeOriginals, privacy) => {
          exchange.setShareExportOpen(false);
          void exchange.exportData("taggerpack", includeOriginals, privacy);
        }}
      />
      <TaggerpackConflictDialog
        review={exchange.taggerpackImportReview}
        busy={busy}
        onClose={() => exchange.setTaggerpackImportReview(null)}
        onSetDecision={exchange.setTaggerpackConflictDecision}
        onSetConflictPolicy={exchange.setTaggerpackConflictPolicy}
        onOverwriteAll={exchange.overwriteAllTaggerpackConflicts}
        onContinue={() => void exchange.continueTaggerpackImport()}
      />
      {duplicateReviewOpen && (
        <Suspense fallback={null}>
          <DuplicateReview
            requestThumbnails={thumbnails.fetchThumbnails}
            watchSemanticThumbnails={thumbnails.watchSemanticThumbnails}
            semanticAvailable={semanticSearchAvailable}
            selectedCollection={selectedCollection}
            activeCollectionName={activeCollectionName}
            selectedCount={selectedImageCount}
            detectBusy={batchBusy || Boolean(inference.activeDuplicateJob)}
            onDetectSelected={() => {
              onCloseDuplicateReview();
              inference.setDuplicateDetectionConfirmOpen(true);
            }}
            onFindSimilarInGallery={onFindSimilarInGallery}
            onClose={onCloseDuplicateReview}
            onError={onError}
            onReviewed={onNotice}
            onContextMenu={actions.openImageContextMenu}
            onPreview={(image, queue, commonTagIds) => void preview.openPreview(image, queue, commonTagIds)}
          />
        </Suspense>
      )}
    </>
  );
}
