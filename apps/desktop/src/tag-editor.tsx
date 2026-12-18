import { useCallback, useEffect, useLayoutEffect, useMemo, useRef, useState } from "react";
import { createPortal } from "react-dom";
import { writeText } from "@tauri-apps/plugin-clipboard-manager";
import { callBackend, type JsonObject } from "./backend";
import TagSearch, { tagCategoryLabel } from "./tag-search";
import { useUiText } from "./ui-text";

import {
  type ManualOperation,
  type ManualTagResponse,
} from "./tag-types";
import type { ImageGenerationMetadata } from "./app-types";
import type { GalleryImage } from "./virtual-gallery";
import { AlertTriangle, Check, Copy, Filter, Heart, Plus, RefreshCw, Save, Sparkles, Star, Trash2, X } from "lucide-react";
import { setDesktopPreferences, useDesktopPreferences } from "./preferences";
import { useTagTranslations } from "./tag-translations";

interface EffectiveTag {
  tagId: string;
  name: string;
  category: number;
  confidence: number | null;
  source: string;
}

export interface InspectorTag {
  tagId: string;
  name: string;
  category: number;
}

export type InspectorQueryKind = "required" | "any" | "excluded";

interface ManualDecision {
  tagId: string;
  name: string;
  category: number;
  state: "accepted" | "rejected";
}

export interface ImageCollectionReference {
  id: string;
  name: string;
}

export interface ImageTagsResponse extends JsonObject {
  imageId: string;
  pixelFormat: string;
  collections: ImageCollectionReference[];
  effectiveTags: EffectiveTag[];
  manualDecisions: ManualDecision[];
  generationMetadata?: ImageGenerationMetadata | null;
}

interface GenerationMetadataResponse extends JsonObject {
  imageId: string;
  generationMetadata: ImageGenerationMetadata | null;
}

export type ImageUserAttributes = Pick<GalleryImage, "favorite" | "rating" | "note">;
type ImageAttributesResponse = JsonObject & ImageUserAttributes & { imageId: string };

interface Props {
  image: GalleryImage;
  refreshToken: number;
  formatBytes: (bytes: number | null) => string;
  onTagsChanged: (imageId: string) => void;
  onAttributesChanged: (imageId: string, attributes: ImageUserAttributes) => void;
  onAddTagsToQuery: (tags: InspectorTag[], kind: InspectorQueryKind) => void;
  onDetailsLoaded?: (details: ImageTagsResponse) => void;
  onCheckAvailability?: (imageId: string) => Promise<void>;
  onRemoveFromIndex?: (imageId: string) => Promise<void>;
  commonTagIds?: ReadonlySet<string> | null;
}

interface TagContextMenu {
  tag: EffectiveTag;
  x: number;
  y: number;
}

type UiText = ReturnType<typeof useUiText>;

const sourceName = (source: string, t: UiText): string => {
  if (source === "manual") return t("人工");
  if (source === "model") return t("模型");
  if (source === "imported") return t("导入");
  return source;
};

const formatDateTime = (value: number | null, t: UiText): string =>
  value === null ? t("记录列表为空") : new Date(value).toLocaleString();

const formatImageType = (mimeType: string | null, t: UiText): string => {
  const known: Record<string, string> = {
    "image/jpeg": "JPEG",
    "image/png": "PNG",
    "image/gif": "GIF",
    "image/webp": "WebP",
  };
  return mimeType ? known[mimeType] ?? mimeType : t("信息待提供");
};

const availabilityName = (availability: GalleryImage["availability"]): string => ({
  available: "可用",
  missing: "文件缺失",
  permission_denied: "读取权限待确认",
  corrupt: "文件损坏",
})[availability] ?? availability;

// A text drag ends with a click on a tag button. Preserve the selection instead
// of focusing the tag or undoing a manual decision after that drag.
const hasSelectedText = (element: HTMLElement): boolean => {
  const selection = window.getSelection();
  return Boolean(selection && !selection.isCollapsed && selection.containsNode(element, true));
};

function CopyAllTags({ tags, busy }: { tags: EffectiveTag[]; busy: boolean }) {
  const t = useUiText();
  const [status, setStatus] = useState<"idle" | "writing" | "copied" | "failed">("idle");
  useEffect(() => {
    if (status !== "copied" && status !== "failed") return;
    const timeout = window.setTimeout(() => setStatus("idle"), 2500);
    return () => window.clearTimeout(timeout);
  }, [status]);

  const copy = async () => {
    setStatus("writing");
    try {
      await writeText(tags.map((tag) => tag.name).join(", "));
      setStatus("copied");
    } catch {
      setStatus("failed");
    }
  };
  const Icon = status === "copied" ? Check : status === "failed" ? AlertTriangle : Copy;
  return (
    <button type="button" className="secondary compact" aria-label={t("复制全部标签")}
      title={t("复制全部有效标签的原名，用英文逗号分隔")}
      disabled={busy || !tags.length || status === "writing"} onClick={() => void copy()}>
      <Icon size={14} aria-hidden="true" />
      <span role="status">{status === "copied" ? t("已复制 {0} 个", tags.length) : status === "failed" ? t("复制失败，重试") : t("复制全部")}</span>
    </button>
  );
}

export default function TagEditor({
  image,
  refreshToken,
  formatBytes,
  onTagsChanged,
  onAttributesChanged,
  onAddTagsToQuery,
  onDetailsLoaded,
  onCheckAvailability,
  onRemoveFromIndex,
  commonTagIds = null,
}: Props) {
  const t = useUiText();
  const preferences = useDesktopPreferences();
  const { formatTag, formatTagTitle, getPrimary } = useTagTranslations();
  const [details, setDetails] = useState<ImageTagsResponse | null>(null);
  const requestGeneration = useRef(0);
  const [busy, setBusy] = useState(false);
  const [error, setError] = useState<string | null>(null);
  const [focusedTagId, setFocusedTagId] = useState<string | null>(null);
  const showAllTags = preferences.showAllSidebarTags;
  const [tagSearchOpen, setTagSearchOpen] = useState(false);
  const [tagContextMenu, setTagContextMenu] = useState<TagContextMenu | null>(null);
  const tagMenuRef = useRef<HTMLDivElement>(null);
  const [tagMenuPosition, setTagMenuPosition] = useState<{ left: number; top: number } | null>(null);
  const [favorite, setFavorite] = useState(image.favorite);
  const [rating, setRating] = useState<number | null>(image.rating);
  const [note, setNote] = useState(image.note);
  const persistedNoteRef = useRef(image.note);
  const latestAttributesRef = useRef({
    imageId: image.imageId,
    favorite: image.favorite,
    rating: image.rating,
    note: image.note,
  });
  const onAttributesChangedRef = useRef(onAttributesChanged);
  onAttributesChangedRef.current = onAttributesChanged;
  latestAttributesRef.current = {
    imageId: image.imageId,
    favorite,
    rating,
    note,
  };
  const [attributesBusy, setAttributesBusy] = useState(false);
  const [genMetaBusy, setGenMetaBusy] = useState(false);
  const [genMetaNotice, setGenMetaNotice] = useState<string | null>(null);

  const refreshGenerationMetadata = async () => {
    setGenMetaBusy(true);
    setGenMetaNotice(null);
    setError(null);
    try {
      const response = await callBackend<GenerationMetadataResponse>(
        "images.generationMetadata.get",
        { schemaVersion: 1, imageId: image.imageId, refresh: true },
      );
      setDetails((current) =>
        current && current.imageId === response.imageId
          ? { ...current, generationMetadata: response.generationMetadata }
          : current,
      );
      setGenMetaNotice(
        response.generationMetadata
          ? t("已从原图重新解析生成参数。")
          : t("原图中未检测到 A1111 / ComfyUI / NovelAI 生成参数。"),
      );
    } catch (reason) {
      setError(reason instanceof Error ? reason.message : String(reason));
    } finally {
      setGenMetaBusy(false);
    }
  };

  const copyGenerationText = async (label: string, text: string) => {
    try {
      await writeText(text);
      setGenMetaNotice(t("已复制{0}。", label));
    } catch (reason) {
      setError(reason instanceof Error ? reason.message : String(reason));
    }
  };

  const refresh = useCallback(async () => {
    const generation = ++requestGeneration.current;
    const imageId = image.imageId;
    const response = await callBackend<ImageTagsResponse>("images.tags.get", {
      schemaVersion: 1,
      imageId,
    });
    if (generation === requestGeneration.current && response.imageId === imageId) {
      setDetails(response);
      onDetailsLoaded?.(response);
    }
  }, [image.imageId, onDetailsLoaded]);

  useEffect(() => {
    const generation = requestGeneration.current + 1;
    setDetails(null);
    setError(null);
    void refresh().catch((reason: unknown) => {
      if (generation === requestGeneration.current) {
        setError(reason instanceof Error ? reason.message : String(reason));
      }
    });
    return () => {
      requestGeneration.current += 1;
    };
  }, [refresh, refreshToken]);

  useEffect(() => {
    setFocusedTagId(null);
    setTagSearchOpen(false);
    setTagContextMenu(null);
    setGenMetaNotice(null);
  }, [image.imageId]);

  useLayoutEffect(() => {
    if (!tagContextMenu) {
      setTagMenuPosition(null);
      return;
    }
    const element = tagMenuRef.current;
    const width = element?.offsetWidth || 236;
    const height = element?.offsetHeight || 260;
    const left = Math.max(8, Math.min(tagContextMenu.x, window.innerWidth - width - 8));
    const top = Math.max(40, Math.min(tagContextMenu.y, window.innerHeight - height - 8));
    setTagMenuPosition({ left, top });
  }, [tagContextMenu]);

  useEffect(() => {
    setFavorite(image.favorite);
    setRating(image.rating);
  }, [image.favorite, image.imageId, image.rating]);

  useEffect(() => {
    const previousNote = persistedNoteRef.current;
    persistedNoteRef.current = image.note;
    setNote((current) => current === previousNote ? image.note : current);
  }, [image.note]);

  useEffect(() => () => {
    const latest = latestAttributesRef.current;
    if (latest.note === persistedNoteRef.current) return;
    persistedNoteRef.current = latest.note;
    void callBackend<ImageAttributesResponse>("images.attributes.update", {
      schemaVersion: 1,
      imageId: latest.imageId,
      favorite: latest.favorite,
      rating: latest.rating,
      note: latest.note,
      updatedAt: Date.now(),
    }).then((saved) => {
      onAttributesChangedRef.current(latest.imageId, {
        favorite: saved.favorite,
        rating: saved.rating,
        note: saved.note,
      });
    }).catch(() => undefined);
  }, []);

  useEffect(() => {
    if (!tagContextMenu) return;
    const close = (event: Event) => {
      if (event instanceof KeyboardEvent && event.key !== "Escape") return;
      const target = event.target instanceof Element ? event.target : null;
      if (event instanceof PointerEvent && target?.closest(".tag-context-menu")) return;
      setTagContextMenu(null);
    };
    window.addEventListener("pointerdown", close, true);
    window.addEventListener("keydown", close);
    window.addEventListener("scroll", close, true);
    return () => {
      window.removeEventListener("pointerdown", close, true);
      window.removeEventListener("keydown", close);
      window.removeEventListener("scroll", close, true);
    };
  }, [tagContextMenu]);

  const apply = async (tagId: string, operation: ManualOperation) => {
    if (!details || details.imageId !== image.imageId) return;
    const imageId = image.imageId;
    setBusy(true);
    setError(null);
    try {
      await callBackend<ManualTagResponse>("images.tags.manual", {
        schemaVersion: 1,
        imageIds: [imageId],
        tagIds: [tagId],
        operation,
        updatedAt: Date.now(),
      });
      await refresh();
      onTagsChanged(imageId);
    } catch (reason) {
      setError(reason instanceof Error ? reason.message : String(reason));
    } finally {
      setBusy(false);
    }
  };

  const saveAttributes = async (
    nextFavorite = favorite,
    nextRating = rating,
    nextNote = note,
  ) => {
    if (attributesBusy) return;
    setAttributesBusy(true);
    setError(null);
    try {
      const saved = await callBackend<ImageAttributesResponse>("images.attributes.update", {
        schemaVersion: 1,
        imageId: image.imageId,
        favorite: nextFavorite,
        rating: nextRating,
        note: nextNote,
        updatedAt: Date.now(),
      });
      const attributes = { favorite: saved.favorite, rating: saved.rating, note: saved.note };
      persistedNoteRef.current = attributes.note;
      setFavorite(attributes.favorite);
      setRating(attributes.rating);
      setNote((current) => current === nextNote ? attributes.note : current);
      onAttributesChanged(image.imageId, attributes);
    } catch (reason) {
      setError(reason instanceof Error ? reason.message : String(reason));
    } finally {
      setAttributesBusy(false);
    }
  };



  const rejected = useMemo(() => (details?.manualDecisions ?? []).filter(
    (decision) => decision.state === "rejected",
  ), [details?.manualDecisions]);
  const categoryPriority = (category: number) => category === 9 ? 0 : category === 4 ? 1 : 2;
  const effectiveTags = useMemo(() => [...(details?.effectiveTags ?? [])].sort((left, right) =>
    categoryPriority(left.category) - categoryPriority(right.category) || left.name.localeCompare(right.name)),
  [details?.effectiveTags]);

  const generalTags = effectiveTags.filter((tag) => tag.category === 0);
  const characterTags = effectiveTags.filter((tag) => tag.category === 4);
  const ratingTags = effectiveTags.filter((tag) => tag.category === 9);
  const otherTags = effectiveTags.filter((tag) => tag.category !== 0 && tag.category !== 4 && tag.category !== 9);
  const openTagContextMenu = (tag: EffectiveTag, x: number, y: number) => {
    setFocusedTagId(tag.tagId);
    setTagContextMenu({
      tag,
      x: Math.max(8, Math.min(x, window.innerWidth - 230)),
      y: Math.max(40, Math.min(y, window.innerHeight - 260)),
    });
  };
  const copyTagText = async (text: string) => {
    setTagContextMenu(null);
    try {
      await writeText(text);
    } catch (reason) {
      setError(reason instanceof Error ? reason.message : String(reason));
    }
  };
  const addContextTagToQuery = (tag: EffectiveTag, kind: InspectorQueryKind) => {
    setTagContextMenu(null);
    onAddTagsToQuery([{ tagId: tag.tagId, name: tag.name, category: tag.category }], kind);
  };

  return (
    <aside className="tag-editor" aria-label={t("图片详情")}>
      <header className="detail-header">
        <div>
          <h2 title={image.displayName}>{image.displayName}</h2>
        </div>
      </header>

      <div className="detail-badges" aria-label={t("图片摘要")}>
        <span>{image.width && image.height ? `${image.width} × ${image.height}` : t("尺寸信息待提供")}</span>
        <span>{formatBytes(image.fileSize)}</span>
        <span>{formatImageType(image.mimeType, t)}</span>
        {details?.pixelFormat ? <span>{details.pixelFormat}</span> : null}
      </div>

      {image.availability !== "available" && (
        <section className="missing-file-callout" role="status" aria-label={t("原文件状态异常")}>
          <div className="missing-file-callout-copy">
            <AlertTriangle size={16} aria-hidden="true" />
            <div>
              <strong>{image.availability === "permission_denied" ? t("原文件暂无读取权限") : t("原文件不存在或已被移动")}</strong>
              <span>{t("索引与标签仍保留；恢复文件后可重新检测，或从索引移除。")}</span>
            </div>
          </div>
          <div className="missing-file-callout-actions">
            {onCheckAvailability ? (
              <button type="button" className="secondary compact" disabled={busy} onClick={() => void onCheckAvailability(image.imageId)}>
                <RefreshCw size={13} aria-hidden="true" />{t("重新检测")}
              </button>
            ) : null}
            {onRemoveFromIndex ? (
              <button type="button" className="danger compact" disabled={busy} onClick={() => void onRemoveFromIndex(image.imageId)}>
                <Trash2 size={13} aria-hidden="true" />{t("从索引移除")}
              </button>
            ) : null}
          </div>
        </section>
      )}

      <section className="detail-section user-attributes" aria-label={t("用户图片属性")}>
        <div className="attribute-actions">
          <button type="button" className={favorite ? "active" : ""} aria-pressed={favorite} disabled={attributesBusy} onClick={() => void saveAttributes(!favorite, rating, note)}><Heart size={16} fill={favorite ? "currentColor" : "none"} />{t("收藏")}</button>
          <div className="rating-control" aria-label={t("图片评分")}>{[1, 2, 3, 4, 5].map((value) => <button type="button" key={value} className={(rating ?? 0) >= value ? "active" : ""} title={t("{0} 星", value)} aria-label={t("{0} 星", value)} disabled={attributesBusy} onClick={() => void saveAttributes(favorite, rating === value ? null : value, note)}><Star size={15} fill={(rating ?? 0) >= value ? "currentColor" : "none"} /></button>)}</div>
        </div>
      </section>

      {error && <p className="detail-error" role="alert">{error}</p>}

      <section className="detail-section tag-section">
        <header className="tag-section-header">
          <h3>{t("标签结果")} <span>{effectiveTags.length}</span></h3>
          <CopyAllTags tags={effectiveTags} busy={busy} />
        </header>
        {!details ? <p className="detail-muted">{t("正在读取标签…")}</p> : effectiveTags.length === 0 ? <p className="detail-muted">{t("暂无标签")}</p> : <div className="tag-category-groups">
          {([{ category: "character", label: "角色", tags: characterTags, limit: 8 }, { category: "general", label: "常规", tags: generalTags, limit: 8 }, { category: "rating", label: "分级", tags: ratingTags, limit: ratingTags.length }, { category: "general", label: "其他", tags: otherTags, limit: otherTags.length }] as const).filter((group) => group.tags.length > 0).map((group) => { const limit = showAllTags ? group.tags.length : group.limit; return <section key={group.label} className="tag-category-group">
            <header><strong>{t(group.label)}</strong><span>{Math.min(limit, group.tags.length)}/{group.tags.length}</span></header>
            <div className="tag-flow">{group.tags.slice(0, limit).map((tag) => <button type="button" key={tag.tagId} className={`display-tag tag-focus-target ${group.category}${focusedTagId === tag.tagId ? " focused" : ""}${commonTagIds && !commonTagIds.has(tag.tagId) ? " tag-non-common" : ""}`} title={`${formatTagTitle(tag.name)} | ${tagCategoryLabel(tag.category, t)} | ${sourceName(tag.source, t)}${tag.confidence === null ? "" : ` | ${(tag.confidence * 100).toFixed(1)}%`}`} onClick={(event) => {
              if (event.detail !== 0 && hasSelectedText(event.currentTarget)) return;
              setFocusedTagId((current) => current === tag.tagId ? null : tag.tagId);
            }} onContextMenu={(event) => { event.preventDefault(); openTagContextMenu(tag, event.clientX, event.clientY); }}>{formatTag(tag.name)}</button>)}</div>
          </section>; })}
        </div>}
        {(characterTags.length > 8 || generalTags.length > 8) && <button type="button" className="sidebar-all-tags" aria-expanded={showAllTags} onClick={() => setDesktopPreferences({ showAllSidebarTags: !showAllTags })}>{showAllTags ? t("收起标签") : t("查看全部标签（{0}）", effectiveTags.length)}</button>}
        <div className={`sidebar-tag-add${tagSearchOpen ? " open" : ""}`}>
          {tagSearchOpen ? <TagSearch
            ariaLabel={t("为当前图片添加标签")}
            disabled={busy || !details}
            placeholder={t("输入中文或英文标签")}
            onWarning={setError}
            renderActions={(tag) => (
              <button
                type="button"
                className="secondary compact"
                disabled={effectiveTags.some((item) => item.tagId === tag.tagId)}
                onClick={() => void apply(tag.tagId, "accept")}
              >
                <Plus size={14} />
                {effectiveTags.some((item) => item.tagId === tag.tagId) ? t("已添加") : t("添加")}
              </button>
            )}
          /> : null}
          <button type="button" className="sidebar-add-tag-button" aria-expanded={tagSearchOpen} onClick={() => setTagSearchOpen((current) => !current)}><Plus size={14} />{tagSearchOpen ? t("收起") : t("添加标签")}</button>
        </div>
      </section>

      <details className="detail-more" open>
        <summary>{t("更多信息")}</summary>
        <dl>
          <div><dt>{t("创建")}</dt><dd>{formatDateTime(image.createdAt, t)}</dd></div>
          <div><dt>{t("修改")}</dt><dd>{formatDateTime(image.modifiedAt, t)}</dd></div>
          <div><dt>{t("导入")}</dt><dd>{formatDateTime(image.importedAt, t)}</dd></div>
          <div><dt>{t("状态")}</dt><dd>{t(availabilityName(image.availability))}</dd></div>
          <div><dt>{t("像素格式")}</dt><dd>{details?.pixelFormat ?? t("正在读取…")}</dd></div>
          <div><dt>{t("所在图集")}</dt><dd>{details ? (details.collections.length > 0 ? details.collections.map((collection) => collection.name).join(t("、")) : t("图集归属待设置")) : t("正在读取…")}</dd></div>
          <div className="detail-path"><dt>{t("路径")}</dt><dd title={image.path}>{image.path}</dd></div>
        </dl>
      </details>

      {rejected.length > 0 ? <details className="detail-more rejected-tags"><summary>{t("人工排除")} <span>{rejected.length}</span></summary><div className="rejected-tag-flow">{rejected.map((tag) => <button type="button" key={tag.tagId} className="display-tag general rejected-tag-chip" title={t("{0}（点击撤销人工排除）", formatTagTitle(tag.name))} onClick={(event) => {
        if (event.detail !== 0 && hasSelectedText(event.currentTarget)) return;
        void apply(tag.tagId, "removeManualDecision");
      }}><span>{formatTag(tag.name)}</span><X size={11} aria-hidden="true" /></button>)}</div></details> : null}

      <details
        className="generation-meta-panel detail-bottom-panel"
        aria-label={t("生成参数")}
        open={Boolean(details?.generationMetadata)}
      >
        <summary>
          {t("生成参数")}
          <span>
            {details?.generationMetadata
              ? ({
                  a1111: "A1111 / Forge",
                  comfyui: "ComfyUI",
                  novelai: "NovelAI",
                  other: t("其他"),
                }[details.generationMetadata.generator])
              : t("未检测到")}
          </span>
        </summary>
        {details?.generationMetadata ? (
          <div className="generation-meta-body">
            <dl className="generation-meta-grid">
              {details.generationMetadata.modelName ? (
                <div><dt>{t("模型")}</dt><dd title={details.generationMetadata.modelName}>{details.generationMetadata.modelName}</dd></div>
              ) : null}
              {details.generationMetadata.sampler ? (
                <div><dt>{t("采样器")}</dt><dd>{details.generationMetadata.sampler}</dd></div>
              ) : null}
              {details.generationMetadata.steps !== null ? (
                <div><dt>{t("步数")}</dt><dd>{details.generationMetadata.steps}</dd></div>
              ) : null}
              {details.generationMetadata.cfgScale !== null ? (
                <div><dt>CFG</dt><dd>{details.generationMetadata.cfgScale}</dd></div>
              ) : null}
              {details.generationMetadata.seed ? (
                <div><dt>Seed</dt><dd><code>{details.generationMetadata.seed}</code></dd></div>
              ) : null}
            </dl>
            {details.generationMetadata.positivePrompt ? (
              <div className="generation-prompt-block">
                <header>
                  <strong>{t("正向提示词")}</strong>
                  <button
                    type="button"
                    className="secondary compact"
                    onClick={() => void copyGenerationText(t("正向提示词"), details.generationMetadata!.positivePrompt)}
                  >
                    <Copy size={12} aria-hidden="true" />{t("复制")}
                  </button>
                </header>
                <p>{details.generationMetadata.positivePrompt}</p>
              </div>
            ) : null}
            {details.generationMetadata.negativePrompt ? (
              <div className="generation-prompt-block negative">
                <header>
                  <strong>{t("负向提示词")}</strong>
                  <button
                    type="button"
                    className="secondary compact"
                    onClick={() => void copyGenerationText(t("负向提示词"), details.generationMetadata!.negativePrompt)}
                  >
                    <Copy size={12} aria-hidden="true" />{t("复制")}
                  </button>
                </header>
                <p>{details.generationMetadata.negativePrompt}</p>
              </div>
            ) : null}
            <div className="generation-meta-actions">
              <button
                type="button"
                className="secondary compact"
                disabled={genMetaBusy}
                onClick={() => void refreshGenerationMetadata()}
              >
                <RefreshCw size={12} aria-hidden="true" />{genMetaBusy ? t("正在解析…") : t("重新解析")}
              </button>
            </div>
          </div>
        ) : (
          <div className="generation-meta-empty">
            <span>{t("支持自动解析 PNG / JPEG / WebP 内嵌的 A1111 / Forge、ComfyUI 与 NovelAI 生成参数。")}</span>
            <button
              type="button"
              className="secondary compact"
              disabled={genMetaBusy}
              onClick={() => void refreshGenerationMetadata()}
            >
              <Sparkles size={12} aria-hidden="true" />{genMetaBusy ? t("正在解析…") : t("从原图解析")}
            </button>
          </div>
        )}
        {genMetaNotice ? <p className="generation-meta-notice" role="status">{genMetaNotice}</p> : null}
      </details>

      {image.dominantColors.length > 0 ? <details className="dominant-color-panel detail-bottom-panel" aria-label={t("主导色")} open={preferences.colorPanelExpanded} onToggle={(event) => setDesktopPreferences({ colorPanelExpanded: event.currentTarget.open })}>
        <summary>{t("主导色")} <span>{t("按像素占比")}</span></summary>
        <div className="dominant-color-strip" aria-hidden="true">{image.dominantColors.slice(0, 6).map((color) => <i key={color.rank} style={{ backgroundColor: `#${color.rgb.toString(16).padStart(6, "0")}`, flexGrow: color.weight }} />)}</div>
        <div className="dominant-color-list">{image.dominantColors.slice(0, 6).map((color) => {
          const hex = `#${color.rgb.toString(16).padStart(6, "0")}`;
          return <div className="dominant-color-item" key={color.rank} title={`${hex.toUpperCase()} (${Math.round(color.weight * 100)}%)`}>
            <i className="dominant-color-swatch" style={{ backgroundColor: hex }} aria-hidden="true" />
            <code>{hex.toUpperCase()}</code><span className="dominant-color-weight">{Math.round(color.weight * 100)}%</span>
          </div>;
        })}</div>
      </details> : null}

      <details className="note-panel detail-bottom-panel" aria-label={t("备注")} open={preferences.notePanelExpanded} onToggle={(event) => setDesktopPreferences({ notePanelExpanded: event.currentTarget.open })}>
        <summary>{t("备注")}</summary>
        <div className="note-editor">
          <textarea
            value={note}
            maxLength={4000}
            placeholder={t("添加备注")}
            aria-label={t("图片备注")}
            onChange={(event) => setNote(event.target.value)}
            onBlur={() => {
              if (note !== persistedNoteRef.current) void saveAttributes();
            }}
          />
          <button type="button" title={t("保存备注")} aria-label={t("保存备注")} disabled={attributesBusy || note === image.note} onClick={() => void saveAttributes()}><Save size={15} /></button>
        </div>
      </details>

      {tagContextMenu && (() => {
        const translatedPrimary = getPrimary(tagContextMenu.tag.name);
        const showCopyTranslation = Boolean(
          translatedPrimary && translatedPrimary.toLowerCase() !== tagContextMenu.tag.name.toLowerCase(),
        );
        const position = tagMenuPosition ?? { left: tagContextMenu.x, top: tagContextMenu.y };
        return createPortal((
          <div ref={tagMenuRef} className="tag-context-menu image-context-menu" role="menu" aria-label={t("标签操作：{0}", formatTag(tagContextMenu.tag.name))} style={position} onContextMenu={(event) => event.preventDefault()}>
            <div className="context-menu-header" role="presentation">
              <strong title={formatTagTitle(tagContextMenu.tag.name)}>{formatTag(tagContextMenu.tag.name)}</strong>
              {showCopyTranslation ? <code>{tagContextMenu.tag.name}</code> : <span>{tagCategoryLabel(tagContextMenu.tag.category, t)}</span>}
            </div>
            <div className="menu-section-label" role="presentation">{t("复制")}</div>
            <button type="button" role="menuitem" onClick={() => void copyTagText(tagContextMenu.tag.name)}><Copy size={15} />{t("复制标签")}</button>
            {showCopyTranslation ? <button type="button" role="menuitem" onClick={() => void copyTagText(translatedPrimary!)}><Copy size={15} />{t("复制中文译名")}</button> : null}
            <div className="context-menu-separator" role="separator" />
            <div className="menu-section-label" role="presentation">{t("加入筛选查询")}</div>
            <button type="button" role="menuitem" onClick={() => addContextTagToQuery(tagContextMenu.tag, "required")}><Filter size={15} />{t("全部匹配")}</button>
            <button type="button" role="menuitem" onClick={() => addContextTagToQuery(tagContextMenu.tag, "any")}><Filter size={15} />{t("任一匹配")}</button>
            <button type="button" role="menuitem" onClick={() => addContextTagToQuery(tagContextMenu.tag, "excluded")}><Filter size={15} />{t("排除此标签")}</button>
            <div className="context-menu-separator" role="separator" />
            <button type="button" role="menuitem" className="context-danger" disabled={busy} onClick={() => { const tag = tagContextMenu.tag; setTagContextMenu(null); void apply(tag.tagId, tag.source === "manual" ? "removeManualDecision" : "reject"); }}><Trash2 size={15} />{t("移除标签")}</button>
          </div>
        ), document.body);
      })()}

    </aside>
  );
}
