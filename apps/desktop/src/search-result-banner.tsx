import {
  ArrowLeft,
  Database,
  ImagePlus,
  Minus,
  PackagePlus,
  Plus,
  RefreshCw,
  ScanSearch,
  Sparkles,
  X,
} from "lucide-react";
import type { Collection, ImageSummary } from "./app-types";
import type { useUnifiedSearch } from "./hooks/use-unified-search";
import { useThumbnailUrl } from "./thumbnail-store";
import { useUiText } from "./ui-text";
import ChoiceMenu from "./choice-menu";

function MiniThumb({ imageId }: { imageId: string }) {
  const url = useThumbnailUrl(imageId);
  return url ? (
    <img className="semantic-seed-thumb" src={url} alt="" draggable={false} />
  ) : (
    <span className="semantic-seed-thumb" aria-hidden="true" />
  );
}

function fileBaseName(filePath: string): string {
  const normalized = filePath.replace(/\\/g, "/");
  const idx = normalized.lastIndexOf("/");
  return idx >= 0 ? normalized.slice(idx + 1) : normalized;
}

interface SearchResultBannerProps {
  unifiedSearch: ReturnType<typeof useUnifiedSearch>;
  activeCollection: Collection | null;
  appliedFilterCount: number;
  selectedImages: ImageSummary[];
  selectedCount: number;
  batchBusy: boolean;
  indexingActive: boolean;
  onOpenDuplicateDetection: () => void;
  onOpenDuplicateReview: () => void;
}

export default function SearchResultBanner({
  unifiedSearch,
  activeCollection,
  appliedFilterCount,
  selectedImages,
  selectedCount,
  batchBusy,
  indexingActive,
  onOpenDuplicateDetection,
  onOpenDuplicateReview,
}: SearchResultBannerProps) {
  const t = useUiText();
  const {
    resultView,
    models,
    loadingModels,
    activeModel,
    activeModelTotal,
    missingIndexCount,
    selectedModelKey,
    setSelectedModelKey,
    startingIndex,
    installingModel,
    startBackgroundIndex,
    handleImportModelDirectory,
    submittedSemanticQuery,
    setSemanticQueryDraft,
    setSubmittedSemanticQuery,
    referenceImagePath,
    clearExternalReferenceImage,
    positiveSeeds,
    negativeSeeds,
    removeSemanticSeed,
    addSelectedAsSeed,
    applyDeterministicFilters,
    setApplyDeterministicFilters,
    minimumScore,
    setMinimumScore,
    semanticSearching,
    semanticResult,
    semanticResultAtLimit,
    canShowMoreSemanticResults,
    semanticShowingMore,
    semanticShowMoreFailed,
    showMoreSemanticResults,
    fingerprintReference,
    fingerprintLoading,
    fingerprintResult,
    canSwitchToFingerprint,
    canSwitchToSemantic,
    switchResultAlgorithm,
    refreshActiveResult,
    clearResultView,
  } = unifiedSearch;

  if (resultView === "none") return null;

  const canDetect = selectedCount >= 2 && selectedCount <= 10000;
  const scopeLabel = activeCollection
    ? appliedFilterCount > 0
      ? t("图库「{0}」 + {1} 项筛选", activeCollection.name, appliedFilterCount)
      : t("图库「{0}」", activeCollection.name)
    : appliedFilterCount > 0
      ? t("{0} 项筛选", appliedFilterCount)
      : t("全部图库");

  return (
    <section className="search-result-banner" aria-label={resultView === "semantic" ? t("语义检索结果") : t("传统指纹相似结果")}>
      <div className="search-result-banner-main">
        <div className="search-result-identity">
          {canSwitchToFingerprint || canSwitchToSemantic ? (
            <div className="search-modes result-algorithm-switch" role="group" aria-label={t("相似算法切换")}>
              <button
                type="button"
                aria-pressed={resultView === "semantic"}
                onClick={() => switchResultAlgorithm("semantic")}
              >
                <Sparkles size={14} aria-hidden="true" />
                <span>{t("语义相似")}</span>
              </button>
              <button
                type="button"
                aria-pressed={resultView === "fingerprint"}
                onClick={() => switchResultAlgorithm("fingerprint")}
              >
                <ScanSearch size={14} aria-hidden="true" />
                <span>{t("传统指纹")}</span>
              </button>
            </div>
          ) : (
            <span className="search-result-kind-badge">
              {resultView === "semantic" ? (
                <><Sparkles size={14} aria-hidden="true" />{t("语义检索")}</>
              ) : (
                <><ScanSearch size={14} aria-hidden="true" />{t("传统指纹")}</>
              )}
            </span>
          )}

          {resultView === "semantic" ? (
            <div className="search-result-chips">
              {submittedSemanticQuery ? (
                <span className="semantic-seed-chip query">
                  <span className="semantic-seed-name" title={submittedSemanticQuery}>
                    “{submittedSemanticQuery}”
                  </span>
                  <button
                    type="button"
                    className="semantic-seed-remove"
                    aria-label={t("清除语义文本")}
                    onClick={() => {
                      setSemanticQueryDraft("");
                      setSubmittedSemanticQuery("");
                    }}
                  >
                    <X size={12} />
                  </button>
                </span>
              ) : null}
              {referenceImagePath ? (
                <span className="semantic-seed-chip external">
                  <ImagePlus size={13} aria-hidden="true" />
                  <span className="semantic-seed-name" title={referenceImagePath}>
                    {t("外部：{0}", fileBaseName(referenceImagePath))}
                  </span>
                  <button
                    type="button"
                    className="semantic-seed-remove"
                    aria-label={t("移除外部参考图片")}
                    onClick={clearExternalReferenceImage}
                  >
                    <X size={12} />
                  </button>
                </span>
              ) : null}
              {positiveSeeds.map((img) => (
                <span className="semantic-seed-chip positive" key={`pos-${img.imageId}`}>
                  <MiniThumb imageId={img.imageId} />
                  <span className="semantic-seed-name" title={t("正向参考：{0}", img.displayName)}>
                    +{img.displayName}
                  </span>
                  <button
                    type="button"
                    className="semantic-seed-remove"
                    aria-label={t("移除正向参考 {0}", img.displayName)}
                    onClick={() => removeSemanticSeed(img.imageId, "positive")}
                  >
                    <X size={12} />
                  </button>
                </span>
              ))}
              {negativeSeeds.map((img) => (
                <span className="semantic-seed-chip negative" key={`neg-${img.imageId}`}>
                  <MiniThumb imageId={img.imageId} />
                  <span className="semantic-seed-name" title={t("反向排除：{0}", img.displayName)}>
                    −{img.displayName}
                  </span>
                  <button
                    type="button"
                    className="semantic-seed-remove"
                    aria-label={t("移除反向排除 {0}", img.displayName)}
                    onClick={() => removeSemanticSeed(img.imageId, "negative")}
                  >
                    <X size={12} />
                  </button>
                </span>
              ))}
              {selectedImages.length > 0 ? (
                <span className="search-result-seed-from-selection">
                  <button
                    type="button"
                    className="secondary compact"
                    onClick={() => addSelectedAsSeed(selectedImages, "positive")}
                  >
                    <Plus size={12} aria-hidden="true" />{t("正向 ({0})", selectedImages.length)}
                  </button>
                  <button
                    type="button"
                    className="secondary compact"
                    onClick={() => addSelectedAsSeed(selectedImages, "negative")}
                  >
                    <Minus size={12} aria-hidden="true" />{t("排除 ({0})", selectedImages.length)}
                  </button>
                </span>
              ) : null}
            </div>
          ) : fingerprintReference ? (
            <div className="search-result-chips">
              <span className="semantic-seed-chip positive">
                <MiniThumb imageId={fingerprintReference.imageId} />
                <span className="semantic-seed-name" title={fingerprintReference.displayName}>
                  {fingerprintReference.displayName}
                </span>
              </span>
              {fingerprintResult?.referenceIndexed ? (
                <span className="search-result-meta-text">
                  {t("全库比较 {0} 张，按指纹差异排序", fingerprintResult.compared)}
                </span>
              ) : null}
            </div>
          ) : null}
        </div>

        <div className="search-result-controls">
          {resultView === "semantic" ? (
            <>
              {!loadingModels && models.length === 0 ? (
                <button
                  type="button"
                  className="primary compact"
                  disabled={installingModel}
                  onClick={() => void handleImportModelDirectory()}
                >
                  <PackagePlus size={13} aria-hidden="true" />
                  {installingModel ? t("正在导入…") : t("导入语义模型")}
                </button>
              ) : (
                <>
                  {models.length > 1 ? (
                    <div className="result-banner-model-select">
                      <ChoiceMenu
                        ariaLabel={t("语义向量模型")}
                        value={selectedModelKey}
                        menuWidth={320}
                        options={models.map((model) => ({
                          value: `${model.modelId}@${model.modelRevision}`,
                          label: `${model.displayName || model.modelId}${model.dimension > 0 ? ` (${model.dimension}D)` : ""}`,
                        }))}
                        onChange={setSelectedModelKey}
                      />
                    </div>
                  ) : null}
                  {activeModel?.installed && (missingIndexCount > 0 || activeModel.imageCount === 0) ? (
                    <button
                      type="button"
                      className="secondary compact semantic-index-btn"
                      disabled={startingIndex || indexingActive}
                      onClick={() => void startBackgroundIndex()}
                    >
                      <Database size={13} aria-hidden="true" />
                      {indexingActive
                        ? t("正在索引…")
                        : activeModel.imageCount === 0
                          ? t("建立索引 ({0})", activeModelTotal)
                          : t("补齐索引 (+{0})", missingIndexCount)}
                    </button>
                  ) : null}
                  <label className="semantic-control-check">
                    <input
                      type="checkbox"
                      checked={applyDeterministicFilters}
                      onChange={(event) => setApplyDeterministicFilters(event.target.checked)}
                    />
                    <span>{t("叠加筛选（{0}）", scopeLabel)}</span>
                  </label>
                  <label className="semantic-control-slider">
                    <span>{t("最低 {0}%", Math.round(minimumScore * 100))}</span>
                    <input
                      type="range"
                      min="0"
                      max="0.95"
                      step="0.05"
                      aria-label={t("最低相似度阈值")}
                      value={minimumScore}
                      onChange={(event) => setMinimumScore(Number(event.target.value))}
                    />
                  </label>
                  {semanticResult ? (
                    <div className="semantic-result-expansion">
                      <span className="search-result-meta-text" role="status">
                        {t(
                          semanticResultAtLimit
                            ? "已显示 {0} 张（当前上限），耗时 {1} ms"
                            : "已显示 {0} 张，耗时 {1} ms",
                          semanticResult.hits.length,
                          semanticResult.elapsedMs.toFixed(0),
                        )}
                      </span>
                      {canShowMoreSemanticResults ? (
                        <button type="button" className="secondary compact semantic-show-more"
                          disabled={semanticShowingMore}
                          onClick={showMoreSemanticResults}
                        >
                          {semanticShowingMore ? t("正在加载更多…") : t("显示更多")}
                        </button>
                      ) : null}
                      {semanticShowMoreFailed ? (
                        <span className="search-result-meta-text" role="status">{t("加载更多失败，请重试。")}</span>
                      ) : null}
                    </div>
                  ) : null}
                </>
              )}
            </>
          ) : (
            <>
              <button
                type="button"
                className="secondary compact"
                disabled={!canDetect || batchBusy}
                title={canDetect ? t("为已勾选的 {0} 张图片生成指纹并检测重复", selectedCount) : t("勾选 2 至 10,000 张图片可生成指纹和重复候选")}
                onClick={onOpenDuplicateDetection}
              >
                {canDetect ? t("检测勾选 ({0})", selectedCount) : t("检测勾选图片")}
              </button>
              <button
                type="button"
                className="secondary compact"
                onClick={onOpenDuplicateReview}
              >
                {t("重复整理")}
              </button>
            </>
          )}

          <button
            type="button"
            className="icon-button secondary"
            title={t("刷新检索结果")}
            aria-label={t("刷新检索结果")}
            disabled={resultView === "semantic" ? semanticSearching || semanticShowingMore : fingerprintLoading}
            onClick={refreshActiveResult}
          >
            <RefreshCw size={14} />
          </button>
          <button
            type="button"
            className="secondary compact search-result-exit"
            onClick={clearResultView}
          >
            <ArrowLeft size={13} aria-hidden="true" />
            {t("返回图库")}
          </button>
        </div>
      </div>
    </section>
  );
}
