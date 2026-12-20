import { useCallback, useEffect, useMemo, useState } from "react";
import { Check, Layers, RefreshCw, ScanSearch, ShieldX, X } from "lucide-react";
import { callBackend, type JsonObject } from "./backend";
import type { GalleryImage } from "./virtual-gallery";
import { thumbnailStore, useThumbnailUrl } from "./thumbnail-store";
import { useUiText } from "./ui-text";
import ChoiceMenu from "./choice-menu";
import HitThumb from "./hit-thumb";
import type { EmbeddingModelSummary } from "./hooks/use-unified-search";

function DuplicateMemberThumb({ imageId }: { imageId: string }) {
  const t = useUiText();
  const thumbnail = useThumbnailUrl(imageId);
  return thumbnail ? <img src={thumbnail} alt="" draggable={false} /> : <span>{t("生成缩略图中…")}</span>;
}

type ReviewSection = "duplicates" | "clusters";
type DuplicateStatus = "candidate" | "confirmed" | "ignored";

interface DuplicateMember {
  imageId: string;
  distance: number | null;
}

interface DuplicateGroup {
  id: string;
  algorithm: string;
  algorithmVersion: number;
  status: DuplicateStatus;
  canonicalImageId: string | null;
  members: DuplicateMember[];
  createdAt: number;
  updatedAt: number;
}

interface DuplicateGroupsResponse extends JsonObject {
  duplicateGroups: DuplicateGroup[];
}

interface ImageSummariesResponse extends JsonObject { items: GalleryImage[]; }
interface ImageTagsResponse extends JsonObject {
  imageId: string;
  effectiveTags: Array<{ tagId: string }>;
}
interface ImageTagsBatchResponse extends JsonObject { items: ImageTagsResponse[]; }

interface DuplicateGroupResponse extends JsonObject {
  duplicateGroup: DuplicateGroup;
}

interface EmbeddingModelsResponse extends JsonObject {
  totalCatalogImages?: number;
  models: EmbeddingModelSummary[];
}

interface SemanticClusterItem {
  averageSimilarity: number;
  images: GalleryImage[];
}

interface SemanticClustersResponse extends JsonObject {
  modelId: string;
  modelRevision: string;
  minimumSimilarity: number;
  clusters: SemanticClusterItem[];
}

interface DuplicateReviewProps {
  requestThumbnails: (imageIds: string[], priority?: number) => Promise<void>;
  watchSemanticThumbnails?: (imageIds: string[], onTimeout: () => void) => () => void;
  semanticAvailable?: boolean;
  selectedCollection?: string | null;
  activeCollectionName?: string | null;
  selectedCount?: number;
  detectBusy?: boolean;
  onDetectSelected?: () => void;
  onFindSimilarInGallery?: (image: GalleryImage) => void;
  onClose: () => void;
  onError: (message: string) => void;
  onReviewed: (message: string) => void;
  onContextMenu: (image: GalleryImage, x: number, y: number) => void;
  onPreview: (image: GalleryImage, queue: GalleryImage[], commonTagIds: Set<string>) => void;
}

const statusLabels: Record<DuplicateStatus, string> = {
  candidate: "待审核",
  confirmed: "已确认",
  ignored: "已忽略",
};

const algorithmLabel = (algorithm: string): string =>
  algorithm === "sha256-exact" ? "文件完全相同"
    : algorithm.endsWith("-variants") ? "相似变体" : "严格视觉重复";

export default function DuplicateReview({
  requestThumbnails,
  watchSemanticThumbnails,
  semanticAvailable = false,
  selectedCollection = null,
  activeCollectionName = null,
  selectedCount = 0,
  detectBusy = false,
  onDetectSelected,
  onFindSimilarInGallery,
  onClose,
  onError,
  onReviewed,
  onContextMenu,
  onPreview,
}: DuplicateReviewProps) {
  const t = useUiText();
  const [section, setSection] = useState<ReviewSection>("duplicates");
  const [status, setStatus] = useState<DuplicateStatus>("candidate");
  const [groups, setGroups] = useState<DuplicateGroup[]>([]);
  const [activeGroupId, setActiveGroupId] = useState<string | null>(null);
  const [canonicalImageId, setCanonicalImageId] = useState<string | null>(null);
  const [excludedPair, setExcludedPair] = useState<Set<string>>(new Set());
  const [loading, setLoading] = useState(true);
  const [busy, setBusy] = useState(false);
  const [imagesById, setImagesById] = useState<Record<string, GalleryImage>>({});
  const [commonTagIds, setCommonTagIds] = useState<Set<string>>(new Set());

  // Semantic clusters state
  const [models, setModels] = useState<EmbeddingModelSummary[]>([]);
  const [selectedModelKey, setSelectedModelKey] = useState("");
  const [loadingModels, setLoadingModels] = useState(false);
  const [clusterMinSimilarity, setClusterMinSimilarity] = useState(0.9);
  const [clusterScopeCollectionOnly, setClusterScopeCollectionOnly] = useState(Boolean(selectedCollection));
  const [loadingClusters, setLoadingClusters] = useState(false);
  const [clusters, setClusters] = useState<SemanticClusterItem[] | null>(null);
  const [clusterScopeTooLarge, setClusterScopeTooLarge] = useState(false);
  const [clusterThumbsTimedOut, setClusterThumbsTimedOut] = useState(false);

  const canDetect = selectedCount >= 2 && selectedCount <= 10000;

  const activeGroup = useMemo(
    () => groups.find((group) => group.id === activeGroupId) ?? groups[0] ?? null,
    [activeGroupId, groups],
  );

  const activeModel = useMemo(
    () => models.find((m) => `${m.modelId}@${m.modelRevision}` === selectedModelKey) ?? models[0] ?? null,
    [models, selectedModelKey],
  );

  const loadGroups = useCallback(async (nextStatus: DuplicateStatus) => {
    setLoading(true);
    try {
      const response = await callBackend<DuplicateGroupsResponse>("duplicates.list", {
        schemaVersion: 1,
        status: nextStatus,
        limit: 200,
      });
      const validGroups = response.duplicateGroups.filter((group) => group.members.length >= 2);
      setGroups(validGroups);
      setActiveGroupId(validGroups[0]?.id ?? null);
    } catch (reason) {
      onError(reason instanceof Error ? reason.message : String(reason));
    } finally {
      setLoading(false);
    }
  }, [onError]);

  useEffect(() => { void loadGroups(status); }, [loadGroups, status]);

  const loadModels = useCallback(async () => {
    if (!semanticAvailable) return;
    setLoadingModels(true);
    try {
      const response = await callBackend<EmbeddingModelsResponse>("embeddings.models.list", {});
      const list = Array.isArray(response.models) ? response.models : [];
      setModels(list);
      setSelectedModelKey((current) => {
        if (current && list.some((m) => `${m.modelId}@${m.modelRevision}` === current)) {
          return current;
        }
        return list[0] ? `${list[0].modelId}@${list[0].modelRevision}` : "";
      });
    } catch (reason) {
      onError(reason instanceof Error ? reason.message : String(reason));
    } finally {
      setLoadingModels(false);
    }
  }, [onError, semanticAvailable]);

  useEffect(() => {
    if (section === "clusters" && semanticAvailable) {
      void loadModels();
    }
  }, [loadModels, section, semanticAvailable]);

  const runClusters = useCallback(async () => {
    if (!activeModel || activeModel.imageCount === 0) {
      setClusters(null);
      setClusterScopeTooLarge(false);
      return;
    }
    setLoadingClusters(true);
    setClusterScopeTooLarge(false);
    try {
      const params: JsonObject = {
        schemaVersion: 1,
        modelId: activeModel.modelId,
        modelRevision: activeModel.modelRevision,
        minimumSimilarity: clusterMinSimilarity,
        maxGroupSize: 32,
        limit: 50,
      };
      if (clusterScopeCollectionOnly && selectedCollection) {
        params.collectionId = selectedCollection;
      }
      const response = await callBackend<SemanticClustersResponse>("embeddings.clusters", params);
      setClusters(Array.isArray(response.clusters) ? response.clusters : []);
    } catch (reason) {
      const message = reason instanceof Error ? reason.message : String(reason);
      if (message.includes("cluster_scope_too_large")) {
        setClusters(null);
        setClusterScopeTooLarge(true);
      } else {
        onError(message);
      }
    } finally {
      setLoadingClusters(false);
    }
  }, [activeModel, clusterMinSimilarity, clusterScopeCollectionOnly, onError, selectedCollection]);

  useEffect(() => {
    if (section === "clusters" && activeModel) {
      void runClusters();
    }
  }, [activeModel, runClusters, section]);

  useEffect(() => {
    if (section !== "clusters" || !clusters || !watchSemanticThumbnails) return;
    setClusterThumbsTimedOut(false);
    const ids = clusters.flatMap((cluster) => cluster.images.map((image) => image.imageId));
    return watchSemanticThumbnails(ids, () => setClusterThumbsTimedOut(true));
  }, [clusters, section, watchSemanticThumbnails]);

  useEffect(() => {
    if (!activeGroup) {
      setCanonicalImageId(null);
      setExcludedPair(new Set());
      return;
    }
    setCanonicalImageId(activeGroup.canonicalImageId ?? activeGroup.members[0]?.imageId ?? null);
    setExcludedPair(new Set());
  }, [activeGroup]);

  useEffect(() => {
    if (section !== "duplicates" || !activeGroup || activeGroup.members.length < 2) return;
    const requestMissing = () => {
      const missing = activeGroup.members
        .map((member) => member.imageId)
        .filter((imageId) => !thumbnailStore.has(imageId));
      if (missing.length > 0) {
        void requestThumbnails(missing, 10).catch((reason: unknown) =>
          onError(reason instanceof Error ? reason.message : String(reason)));
      }
    };
    requestMissing();
    const interval = window.setInterval(requestMissing, 500);
    return () => window.clearInterval(interval);
  }, [activeGroup, onError, requestThumbnails, section]);

  useEffect(() => {
    if (section !== "duplicates" || !activeGroup) {
      setImagesById({});
      setCommonTagIds(new Set());
      return;
    }
    let current = true;
    const imageIds = activeGroup.members.map((member) => member.imageId);
    void (async () => {
      try {
        const summaries = await callBackend<ImageSummariesResponse>("images.summaries", {
          schemaVersion: 1,
          imageIds,
        });
        const tagDetails = (await callBackend<ImageTagsBatchResponse>(
          "images.tags.batchGet", { schemaVersion: 1, imageIds })).items;
        if (!current) return;
        setImagesById(Object.fromEntries(summaries.items.map((image) => [image.imageId, image])));
        const intersection = new Set(tagDetails[0]?.effectiveTags.map((tag) => tag.tagId) ?? []);
        for (const details of tagDetails.slice(1)) {
          const ids = new Set(details.effectiveTags.map((tag) => tag.tagId));
          for (const tagId of intersection) {
            if (!ids.has(tagId)) intersection.delete(tagId);
          }
        }
        setCommonTagIds(intersection);
      } catch (reason) {
        if (current) onError(reason instanceof Error ? reason.message : String(reason));
      }
    })();
    return () => { current = false; };
  }, [activeGroup, onError, section]);

  useEffect(() => {
    const closeOnEscape = (event: KeyboardEvent) => {
      if (event.key === "Escape" && !event.defaultPrevented && !busy) {
        event.preventDefault();
        onClose();
      }
    };
    window.addEventListener("keydown", closeOnEscape);
    return () => window.removeEventListener("keydown", closeOnEscape);
  }, [busy, onClose]);

  const updateGroup = async (nextStatus: DuplicateStatus) => {
    if (!activeGroup || busy) return;
    if (nextStatus === "confirmed" && !canonicalImageId) return;
    setBusy(true);
    try {
      await callBackend<DuplicateGroupResponse>("duplicates.review", {
        schemaVersion: 1,
        id: activeGroup.id,
        status: nextStatus,
        ...(nextStatus === "confirmed" ? { canonicalImageId } : {}),
        updatedAt: Date.now(),
      });
      setGroups((current) => current.filter((group) => group.id !== activeGroup.id));
      setActiveGroupId(null);
      onReviewed(nextStatus === "confirmed" ? t("重复组已确认；图片继续保留。") : t("重复组已忽略；图片继续保留。"));
    } catch (reason) {
      onError(reason instanceof Error ? reason.message : String(reason));
    } finally {
      setBusy(false);
    }
  };

  const excludeSelectedPair = async () => {
    if (!activeGroup || excludedPair.size !== 2 || busy) return;
    const [imageIdA, imageIdB] = [...excludedPair];
    setBusy(true);
    try {
      await callBackend("duplicates.excludePair", {
        schemaVersion: 1,
        imageIdA,
        imageIdB,
        createdAt: Date.now(),
      });
      setExcludedPair(new Set());
      onReviewed(t("已将所选两张图片标记为独立图片；后续检测将跳过该配对。当前候选组可继续审核。"));
    } catch (reason) {
      onError(reason instanceof Error ? reason.message : String(reason));
    } finally {
      setBusy(false);
    }
  };

  const toggleExcludedMember = (imageId: string) => {
    setExcludedPair((current) => {
      const next = new Set(current);
      if (next.has(imageId)) next.delete(imageId);
      else if (next.size < 2) next.add(imageId);
      return next;
    });
  };

  return (
    <div className="modal-backdrop duplicate-review-backdrop" role="presentation" onMouseDown={(event) => { if (event.target === event.currentTarget && !busy) onClose(); }}>
      <section className="duplicate-review" role="dialog" aria-modal="true" aria-label={t("重复与相似整理")}>
        <header className="duplicate-review-header">
          <h2>{t("重复与相似整理")}</h2>
          <div className="duplicate-review-header-actions">
            {semanticAvailable && (
              <div className="search-modes" role="tablist" aria-label={t("整理视图")}>
                <button type="button" role="tab" aria-selected={section === "duplicates"} aria-pressed={section === "duplicates"} disabled={busy} onClick={() => setSection("duplicates")}>
                  <ScanSearch size={14} aria-hidden="true" /><span>{t("重复候选")}</span>
                </button>
                <button type="button" role="tab" aria-selected={section === "clusters"} aria-pressed={section === "clusters"} disabled={busy} onClick={() => setSection("clusters")}>
                  <Layers size={14} aria-hidden="true" /><span>{t("语义相似组")}</span>
                </button>
              </div>
            )}
            <button type="button" className="icon-button secondary" title={t("关闭")} aria-label={t("关闭重复与相似整理")} disabled={busy} onClick={onClose}><X size={18} /></button>
          </div>
        </header>

        {section === "duplicates" ? (
          <>
            <div className="duplicate-review-tabs" role="tablist" aria-label={t("重复组状态")}>
              {(Object.keys(statusLabels) as DuplicateStatus[]).map((value) => (
                <button key={value} type="button" role="tab" aria-selected={status === value} className={status === value ? "active" : ""} disabled={busy} onClick={() => setStatus(value)}>{t(statusLabels[value])}</button>
              ))}
              {onDetectSelected && (
                <button
                  type="button"
                  className="secondary compact duplicate-detect-btn"
                  disabled={!canDetect || detectBusy || busy}
                  title={canDetect ? t("对已勾选的 {0} 张图片运行指纹重复检测", selectedCount) : t("在主画廊勾选 2 至 10,000 张图片后可运行检测")}
                  onClick={onDetectSelected}
                >
                  {canDetect ? t("检测勾选图片 ({0})", selectedCount) : t("检测勾选图片")}
                </button>
              )}
              <button type="button" className="icon-button secondary duplicate-refresh" title={t("刷新")} aria-label={t("刷新重复候选")} disabled={busy || loading} onClick={() => void loadGroups(status)}><RefreshCw size={16} /></button>
            </div>
            <div className="duplicate-review-body">
              <aside className="duplicate-group-list" aria-label={t("{0}重复组", t(statusLabels[status]))}>
                {loading ? <p className="duplicate-empty">{t("正在读取候选...")}</p> : groups.length === 0 ? <p className="duplicate-empty">{t("{0}重复组列表为空", t(statusLabels[status]))}</p> : groups.map((group, index) => (
                  <button key={group.id} type="button" className={activeGroup?.id === group.id ? "active" : ""} onClick={() => setActiveGroupId(group.id)}>
                    <strong>{t("候选 {0}", index + 1)}</strong>
                    <span className="duplicate-group-meta"><em>{t(algorithmLabel(group.algorithm))}</em><b>{t("{0} 张", group.members.length)}</b></span>
                  </button>
                ))}
              </aside>
              <main className="duplicate-comparison">
                {activeGroup ? <>
                  <header><div className="duplicate-comparison-heading"><strong>{t(algorithmLabel(activeGroup.algorithm))}</strong><span className="duplicate-meta-tags"><span>{t("{0} 张", activeGroup.members.length)}</span><span>{t("算法 v{0}", activeGroup.algorithmVersion)}</span></span></div>{groups.length >= 200 && <span>{t("当前只显示前 200 组")}</span>}</header>
                  <div className="duplicate-member-grid">
                    {activeGroup.members.map((member) => (
                      <article key={member.imageId} className={`${canonicalImageId === member.imageId ? "canonical" : ""}${excludedPair.has(member.imageId) ? " pair-selected" : ""}`} onContextMenu={(event) => { const image = imagesById[member.imageId]; if (!image) return; event.preventDefault(); onContextMenu(image, event.clientX, event.clientY); }}>
                        <button type="button" className="duplicate-thumbnail" aria-label={t("预览 {0}", imagesById[member.imageId]?.displayName ?? t("重复候选"))} onClick={() => { const image = imagesById[member.imageId]; if (!image) return; const queue = activeGroup.members.flatMap((item) => imagesById[item.imageId] ? [imagesById[item.imageId]] : []); onPreview(image, queue, commonTagIds); }}><DuplicateMemberThumb imageId={member.imageId} /></button>
                        <label className="duplicate-canonical"><input type="radio" name="canonical-image" checked={canonicalImageId === member.imageId} disabled={busy || status !== "candidate"} onChange={() => setCanonicalImageId(member.imageId)} /><span>{t("保留此图")}</span></label>
                        <button type="button" className={`secondary compact${excludedPair.has(member.imageId) ? " active" : ""}`} disabled={busy || status !== "candidate" || (!excludedPair.has(member.imageId) && excludedPair.size >= 2)} onClick={() => toggleExcludedMember(member.imageId)}>{excludedPair.has(member.imageId) ? <Check size={13} /> : null}{t("独立图片配对")}</button>
                        <code title={imagesById[member.imageId]?.displayName ?? member.imageId}>{imagesById[member.imageId]?.displayName ?? `${member.imageId.slice(0, 8)}...${member.imageId.slice(-4)}`}</code>
                        <span>{member.distance == null ? t("距离数据待计算") : t("差异 {0}%", (member.distance * 100).toFixed(1))}</span>
                      </article>
                    ))}
                  </div>
                </> : !loading && <div className="duplicate-comparison-empty">{t("选择左侧候选组进行审核")}</div>}
              </main>
            </div>
            <footer className="duplicate-review-actions">
              <button type="button" className="secondary icon-text" disabled={busy || !activeGroup || status !== "candidate" || excludedPair.size !== 2} onClick={() => void excludeSelectedPair()}><ShieldX size={16} />{t("记录所选两张标记为独立图片")}</button>
              <span className="duplicate-confirmation-note" id="duplicate-confirmation-note">{t("不会删除原图文件")}</span>
              <button type="button" className="secondary" disabled={busy || !activeGroup || status !== "candidate"} onClick={() => void updateGroup("ignored")}>{t("忽略此组")}</button>
              <button type="button" aria-describedby="duplicate-confirmation-note" disabled={busy || !activeGroup || status !== "candidate" || !canonicalImageId} onClick={() => void updateGroup("confirmed")}>{t("确认并保留所选图")}</button>
            </footer>
          </>
        ) : (
          <div className="duplicate-clusters-view">
            <div className="semantic-controls-bar">
              <div className="semantic-control-group">
                {models.length > 0 && (
                  <div className="semantic-model-select">
                    <ChoiceMenu
                      ariaLabel={t("语义向量模型")}
                      value={selectedModelKey}
                      menuWidth={360}
                      options={models.map((model) => ({
                        value: `${model.modelId}@${model.modelRevision}`,
                        label: `${model.displayName || model.modelId}${model.dimension > 0 ? ` (${model.dimension}D)` : ""}`,
                      }))}
                      onChange={setSelectedModelKey}
                    />
                  </div>
                )}
                {selectedCollection ? (
                  <label className="semantic-control-check">
                    <input
                      type="checkbox"
                      checked={clusterScopeCollectionOnly}
                      onChange={(event) => setClusterScopeCollectionOnly(event.target.checked)}
                    />
                    <span>{t("仅限当前图库（{0}）", activeCollectionName ?? t("当前图库"))}</span>
                  </label>
                ) : null}
                <label className="semantic-control-slider">
                  <span>{t("聚合相似度阈值 {0}%", Math.round(clusterMinSimilarity * 100))}</span>
                  <input
                    type="range"
                    min="0.75"
                    max="0.99"
                    step="0.01"
                    aria-label={t("语义相似组阈值")}
                    value={clusterMinSimilarity}
                    onChange={(event) => setClusterMinSimilarity(Number(event.target.value))}
                  />
                </label>
              </div>
              <button
                type="button"
                className="secondary compact"
                disabled={loadingClusters || !activeModel?.imageCount}
                onClick={() => void runClusters()}
              >
                <RefreshCw size={14} aria-hidden="true" />
                {loadingClusters ? t("聚合中…") : t("刷新分组")}
              </button>
            </div>
            <div className="semantic-results-scroll">
              {!loadingModels && models.length === 0 ? (
                <div className="semantic-empty-state">
                  <strong>{t("尚未安装语义模型")}</strong>
                  <p>{t("请在「设置 → 本地模型」中导入语义模型并构建向量索引后再查看语义相似组。")}</p>
                </div>
              ) : activeModel?.imageCount === 0 ? (
                <div className="semantic-empty-state">
                  <strong>{t("当前语义模型尚未建立索引")}</strong>
                  <p>{t("请先在「{0} → {1}」构建语义索引。", t("设置"), t("AI 加速与模型"))}</p>
                </div>
              ) : clusterScopeTooLarge ? (
                <div className="semantic-empty-state">
                  <strong>{t("当前范围图片数量超过实时聚类上限")}</strong>
                  <p>
                    {selectedCollection && !clusterScopeCollectionOnly
                      ? t("为避免界面长时间卡顿，实时语义聚类限制单次最多扫描 8,000 张已索引图片。请勾选上方「仅限当前图库」缩小范围，或先进入目标图库再打开此窗口。")
                      : t("为避免界面长时间卡顿，实时语义聚类限制单次最多扫描 8,000 张已索引图片。请在较小的图库内运行聚类，或改用「在画廊中找相似」逐张排查。")}
                  </p>
                  {selectedCollection && !clusterScopeCollectionOnly ? (
                    <button
                      type="button"
                      className="secondary compact"
                      onClick={() => setClusterScopeCollectionOnly(true)}
                    >
                      {t("切换为仅限当前图库")}
                    </button>
                  ) : null}
                </div>
              ) : clusters && clusters.length === 0 ? (
                <div className="semantic-empty-state">
                  <strong>{t("未发现达到阈值的语义相近组")}</strong>
                  <p>{t("可降低相似度阈值（当前 {0}%）。", Math.round(clusterMinSimilarity * 100))}</p>
                </div>
              ) : clusters ? (
                <div className="semantic-clusters-list">
                  {clusters.map((cluster, index) => (
                    <section className="semantic-cluster-card" key={`cluster-${index}-${cluster.images[0]?.imageId ?? index}`}>
                      <div className="semantic-cluster-head">
                        <strong>
                          {t("相似组 #{0} ({1} 张，平均相似度 {2}%)", index + 1, cluster.images.length, Math.round(Math.max(0, Math.min(1, cluster.averageSimilarity)) * 100))}
                        </strong>
                        {cluster.images[0] && onFindSimilarInGallery ? (
                          <button
                            type="button"
                            className="secondary compact"
                            onClick={() => {
                              onClose();
                              onFindSimilarInGallery(cluster.images[0]);
                            }}
                          >
                            {t("在画廊中找相似")}
                          </button>
                        ) : null}
                      </div>
                      <div className="semantic-cluster-members">
                        {cluster.images.map((img) => (
                          <article className="semantic-hit-card" key={img.imageId}>
                            <button
                              type="button"
                              className="semantic-hit-thumb-btn"
                              title={t("预览 {0}", img.displayName)}
                              onClick={() => onPreview(img, cluster.images, new Set())}
                            >
                              <HitThumb timedOut={clusterThumbsTimedOut} imageId={img.imageId} />
                            </button>
                            <div className="semantic-hit-meta">
                              <span className="semantic-hit-name" title={img.displayName}>{img.displayName}</span>
                            </div>
                          </article>
                        ))}
                      </div>
                    </section>
                  ))}
                </div>
              ) : (
                <div className="semantic-empty-state">{t("正在计算语义相似组…")}</div>
              )}
            </div>
          </div>
        )}
      </section>
    </div>
  );
}
