import { memo, useCallback, useEffect, useLayoutEffect, useMemo, useRef, useState, type ReactNode } from "react";
import { createPortal } from "react-dom";
import { ArrowDown, ArrowUp, ImageOff, Minus, Plus } from "lucide-react";
import { currentMonitor } from "@tauri-apps/api/window";
import { useUiText } from "./ui-text";
import { prefersReducedMotion } from "./preferences";
import { useThumbnailUrl } from "./thumbnail-store";
import type { SortDirection, SortField } from "./view-menu";

// One visually dominant color of an image, mirroring the C++ ColorSwatch.
export interface DominantColor {
  rank: number;
  weight: number;
  rgb: number;
  oklabL: number;
  oklabA: number;
  oklabB: number;
  colorBucket: number | null;
}

export interface GalleryImage {
  imageId: string;
  path: string;
  displayName: string;
  width: number | null;
  height: number | null;
  fileSize: number | null;
  createdAt: number | null;
  mimeType: string | null;
  modifiedAt: number | null;
  importedAt: number;
  availability: string;
  colorBucket: number | null;
  hue: number | null;
  saturation: number | null;
  lightness: number | null;
  transparentRatio: number | null;
  primaryRgb: number | null;
  dominantColors: DominantColor[];
  favorite: boolean;
  rating: number | null;
  note: string;
}

interface MainDisplayChanged {
  workAreaWidth: number;
  scaleFactor: number;
}

export type GalleryMode = "masonry" | "grid" | "list";

interface Props {
  images: GalleryImage[];
  totalCount?: number | null;
  hasMore: boolean;
  loadingMore: boolean;
  selectionDisabled?: boolean;
  mode: GalleryMode;
  sortField?: SortField;
  sortDirection?: SortDirection;
  onSortChange?: (field: SortField, direction: SortDirection) => void;
  scrollToTopToken: number;
  locateRequest?: { imageId: string; token: number } | null;
  scale: number;
  gridColumns: 6 | 10 | 16;
  initialScrollTop?: number;
  formatBytes: (bytes: number | null) => string;
  activeImageId: string | null;
  selectedImageIds: ReadonlySet<string>;
  onVisibleImages: (visible: GalleryImage[], prefetched: GalleryImage[]) => void;
  onActivateImage: (image: GalleryImage) => void;
  onToggleSelection: (image: GalleryImage) => void;
  onSelectImages: (images: GalleryImage[]) => void;
  onSelectAll?: () => void;
  onClearSelection?: () => void;
  onContextMenu: (image: GalleryImage, x: number, y: number) => void;
  onPreviewImage: (image: GalleryImage) => void;
  onLoadMore: () => void;
  onScrollPositionChanged?: (scrollTop: number) => void;
  onScrollToTopHandled?: (token: number) => void;
  onLocateRequestHandled?: (token: number) => void;
  resultBadges?: ReadonlyMap<string, { label: string; title?: string }>;
  onAddSemanticSeed?: (image: GalleryImage, polarity: "positive" | "negative") => void;
  emptyTitle?: string;
  emptyDescription?: string;
  emptyAction?: ReactNode;
}

interface PositionedImage {
  image: GalleryImage;
  x: number;
  y: number;
  width: number;
  height: number;
  thumbnailHeight: number;
}

interface MarqueeState {
  startX: number;
  startY: number;
  startClientX: number;
  startClientY: number;
  x: number;
  y: number;
  pointerClientX: number;
  pointerClientY: number;
  activated: boolean;
}

const maximumMasonryColumns = 5;
const cardWidth = 220;
const columnGap = 12;
const cardFooterHeight = 30;
const listRowHeight = 44;
const marqueeDragThresholdPixels = 6;
const renderOverscanPixels = 700;
const thumbnailPrefetchPixels = 1600;
const gridScreenWidthRatio = 0.75;
const compactGridRenderOverscanPixels = 460;
const compactGridThumbnailPrefetchPixels = 720;
const mediumGridThumbnailPrefetchPixels = 1100;
const galleryBottomBufferPixels = 120;

const viewportContentBounds = (element: HTMLElement) => {
  const bounds = element.getBoundingClientRect();
  const left = bounds.left + element.clientLeft;
  const top = bounds.top + element.clientTop;
  return {
    left,
    top,
    right: left + element.clientWidth,
    bottom: top + element.clientHeight,
  };
};

const clamp = (value: number, minimum: number, maximum: number) =>
  Math.min(maximum, Math.max(minimum, value));

const thumbnailRatio = (image: GalleryImage): number => {
  if (!image.width || !image.height) return 1;
  return Math.min(3, Math.max(1 / 3, image.width / image.height));
};

const formatListTimestamp = (timestamp: number | null): string => {
  if (timestamp === null) return "—";
  const date = new Date(timestamp);
  if (Number.isNaN(date.getTime())) return "—";
  const pad = (value: number) => String(value).padStart(2, "0");
  return `${date.getFullYear()}-${pad(date.getMonth() + 1)}-${pad(date.getDate())} ${pad(date.getHours())}:${pad(date.getMinutes())}`;
};

const availabilityLabels: Record<string, string> = {
  available: "可用",
  missing: "文件缺失",
  permission_denied: "权限异常",
  corrupt: "文件损坏",
};

interface GalleryCardHandlers {
  formatBytes: (bytes: number | null) => string;
  shouldSuppressClick: () => boolean;
  onActivateImage: (image: GalleryImage) => void;
  onToggleSelection: (image: GalleryImage) => void;
  onContextMenu: (image: GalleryImage, x: number, y: number) => void;
  onPreviewImage: (image: GalleryImage) => void;
  onAddSemanticSeed?: (image: GalleryImage, polarity: "positive" | "negative") => void;
}

interface GalleryCardProps extends PositionedImage {
  t: ReturnType<typeof useUiText>;
  mode: GalleryMode;
  active: boolean;
  selected: boolean;
  selectionDisabled: boolean;
  resultBadge?: { label: string; title?: string };
  showSeedActions?: boolean;
  handlers: { current: GalleryCardHandlers };
}

const GalleryCard = memo(function GalleryCard({
  image, x, y, width, height, thumbnailHeight, mode,
  t, active, selected, selectionDisabled, resultBadge, showSeedActions, handlers,
}: GalleryCardProps) {
  const thumbnail = useThumbnailUrl(image.imageId);
  const availability = availabilityLabels[image.availability];
  const missing = image.availability !== "available";
  return (
    <article
      className={`image-card${active ? " active" : ""}${selected ? " selected" : ""}${missing ? " is-missing" : ""}`}
      data-image-id={image.imageId}
      onContextMenu={(event) => {
        event.preventDefault();
        handlers.current.onContextMenu(image, event.clientX, event.clientY);
      }}
      style={mode !== "list"
        ? { transform: `translate(${x}px, ${y}px)`, width, height }
        : { transform: `translateY(${y}px)`, height }}
    >
      <label className="image-selector" title={t(selected ? "移出候选队列" : "加入候选队列")}>
        <input
          type="checkbox"
          aria-label={t(selected ? "移出候选队列：{0}" : "加入候选队列：{0}", image.displayName)}
          checked={selected}
          disabled={selectionDisabled}
          onClick={(event) => event.stopPropagation()}
          onChange={() => handlers.current.onToggleSelection(image)}
        />
      </label>
      <button
        type="button"
        className="image-card-action"
        aria-label={image.displayName}
        aria-pressed={active}
        disabled={selectionDisabled}
        onClick={() => {
          if (handlers.current.shouldSuppressClick()) return;
          handlers.current.onActivateImage(image);
        }}
        onDoubleClick={() => {
          if (handlers.current.shouldSuppressClick()) return;
          handlers.current.onPreviewImage(image);
        }}
      >
        <div className="placeholder" style={mode === "list" ? undefined : { height: thumbnailHeight }}>
          {thumbnail ? (
            <img src={thumbnail} alt="" draggable={false} decoding="async" />
          ) : missing ? (
            <span className="placeholder-missing-icon" aria-hidden="true"><ImageOff size={mode === "list" ? 15 : 24} /></span>
          ) : (
            <span aria-hidden="true">{image.displayName.slice(0, 1).toUpperCase()}</span>
          )}
          {missing && mode !== "list" && (
            <span className="card-missing-badge" title={t("原文件不存在或不可访问")}>{t("缺失")}</span>
          )}
          {resultBadge && mode !== "list" && (
            <span className="gallery-result-badge" title={resultBadge.title}>{resultBadge.label}</span>
          )}
        </div>
        {mode === "list" ? (
          <div className="image-meta list-row-columns">
            <strong className="list-col-name" title={image.displayName}>{image.displayName}</strong>
            <span className="list-col-dimensions">{image.width && image.height ? `${image.width} × ${image.height}` : "—"}</span>
            <span className="list-col-size">{handlers.current.formatBytes(image.fileSize)}</span>
            <span className="list-col-modified">{formatListTimestamp(image.modifiedAt)}</span>
            <span className="list-col-imported">{formatListTimestamp(image.importedAt)}</span>
            <span className={`list-col-status${missing ? " missing" : ""}`} title={resultBadge?.title}>{resultBadge ? resultBadge.label : availability ? t(availability) : image.availability}</span>
          </div>
        ) : mode !== "grid" ? (
          <div className="image-meta">
            <strong title={image.displayName}>{image.displayName}</strong>
          </div>
        ) : null}
      </button>
      {showSeedActions && mode !== "list" && (
        <div className="gallery-card-seed-actions">
          <button
            type="button"
            title={t("加入正向参考 (+)")}
            aria-label={t("将 {0} 加入正向参考", image.displayName)}
            onClick={(event) => {
              event.stopPropagation();
              handlers.current.onAddSemanticSeed?.(image, "positive");
            }}
          >
            <Plus size={12} aria-hidden="true" />
          </button>
          <button
            type="button"
            title={t("加入反向排除 (−)")}
            aria-label={t("将 {0} 加入反向排除", image.displayName)}
            onClick={(event) => {
              event.stopPropagation();
              handlers.current.onAddSemanticSeed?.(image, "negative");
            }}
          >
            <Minus size={12} aria-hidden="true" />
          </button>
        </div>
      )}
    </article>
  );
});

const listSortableColumns: Array<{ field: SortField; label: string; className: string; defaultDirection: SortDirection }> = [
  { field: "filename", label: "名称", className: "list-col-name", defaultDirection: "asc" },
  { field: "width", label: "尺寸", className: "list-col-dimensions", defaultDirection: "desc" },
  { field: "fileSize", label: "大小", className: "list-col-size", defaultDirection: "desc" },
  { field: "modifiedAt", label: "修改时间", className: "list-col-modified", defaultDirection: "desc" },
  { field: "importedAt", label: "导入时间", className: "list-col-imported", defaultDirection: "desc" },
];

export default function VirtualGallery({
  images,
  totalCount = null,
  hasMore,
  loadingMore,
  selectionDisabled = false,
  mode,
  sortField,
  sortDirection,
  onSortChange,
  scrollToTopToken,
  locateRequest = null,
  scale,
  gridColumns,
  initialScrollTop = 0,
  formatBytes,
  activeImageId,
  selectedImageIds,
  onVisibleImages,
  onActivateImage,
  onToggleSelection,
  onSelectImages,
  onSelectAll,
  onClearSelection,
  onContextMenu,
  onPreviewImage,
  onLoadMore,
  onScrollPositionChanged,
  onScrollToTopHandled,
  onLocateRequestHandled,
  resultBadges,
  onAddSemanticSeed,
  emptyTitle,
  emptyDescription,
  emptyAction,
}: Props) {
  const t = useUiText();
  const viewport = useRef<HTMLDivElement>(null);
  const canvas = useRef<HTMLDivElement>(null);
  const frame = useRef<number | null>(null);
  const scrollIdleTimer = useRef<number | null>(null);
  const smoothScrollFrame = useRef<number | null>(null);
  const smoothScrollTarget = useRef<number | null>(null);
  const smoothScrollExpectedTop = useRef<number | null>(null);
  const pendingInitialScrollTop = useRef<number | null>(initialScrollTop);
  const previousImageCount = useRef(images.length);
  const paginationAnchor = useRef<{ imageCount: number; scrollTop: number } | null>(null);
  const latestScrollTop = useRef(initialScrollTop);
  const committedScrollTop = useRef(initialScrollTop);
  const marqueeRef = useRef<MarqueeState | null>(null);
  const marqueeFrame = useRef<number | null>(null);
  const marqueeCleanupRef = useRef<(() => void) | null>(null);
  const suppressCardClickRef = useRef(false);
  const onLoadMoreRef = useRef(onLoadMore);
  const handledScrollToTopToken = useRef(0);
  const handledLocateToken = useRef<number | null>(null);
  const [scrollTop, setScrollTop] = useState(initialScrollTop);
  const [viewportHeight, setViewportHeight] = useState(() => Math.max(1, window.innerHeight));
  const [viewportWidth, setViewportWidth] = useState(() => Math.max(1, window.innerWidth));
  const [viewportMeasured, setViewportMeasured] = useState(false);
  const [gridReferenceWidth, setGridReferenceWidth] = useState(() =>
    Math.max(720, Math.floor(window.screen.availWidth * gridScreenWidthRatio)));
  const [marquee, setMarquee] = useState<MarqueeState | null>(null);
  const shouldSuppressClick = useCallback(() => {
    if (!suppressCardClickRef.current) return false;
    suppressCardClickRef.current = false;
    return true;
  }, []);
  const cardHandlers = useRef<GalleryCardHandlers>({
    formatBytes,
    shouldSuppressClick,
    onActivateImage,
    onToggleSelection,
    onContextMenu,
    onPreviewImage,
    onAddSemanticSeed,
  });
  cardHandlers.current = {
    formatBytes,
    shouldSuppressClick,
    onActivateImage,
    onToggleSelection,
    onContextMenu,
    onPreviewImage,
    onAddSemanticSeed,
  };
  onLoadMoreRef.current = onLoadMore;
  const hasImages = images.length > 0;

  const cancelSmoothScroll = useCallback(() => {
    if (smoothScrollFrame.current !== null) {
      window.cancelAnimationFrame(smoothScrollFrame.current);
      smoothScrollFrame.current = null;
    }
    smoothScrollTarget.current = null;
    smoothScrollExpectedTop.current = null;
  }, []);

  const animateScrollTo = useCallback((requestedTarget: number) => {
    const element = viewport.current;
    if (!element) return;
    const target = clamp(requestedTarget, 0, Math.max(0, element.scrollHeight - element.clientHeight));
    if (target === 0) paginationAnchor.current = null;
    if (prefersReducedMotion()) {
      cancelSmoothScroll();
      element.scrollTop = target;
      latestScrollTop.current = target;
      onScrollPositionChanged?.(target);
      return;
    }
    cancelSmoothScroll();
    const start = element.scrollTop;
    const distance = target - start;
    if (Math.abs(distance) < 1) return;
    const startedAt = performance.now();
    const duration = Math.min(440, Math.max(320, Math.abs(distance) * 0.12));
    smoothScrollTarget.current = target;
    smoothScrollExpectedTop.current = start;
    const tick = (now: number) => {
      if (
        smoothScrollExpectedTop.current !== null &&
        Math.abs(element.scrollTop - smoothScrollExpectedTop.current) > 2
      ) {
        cancelSmoothScroll();
        return;
      }
      const progress = Math.min(1, (now - startedAt) / duration);
      const eased = 1 - Math.pow(1 - progress, 4);
      const nextScrollTop = start + distance * eased;
      element.scrollTop = nextScrollTop;
      smoothScrollExpectedTop.current = element.scrollTop;
      latestScrollTop.current = element.scrollTop;
      onScrollPositionChanged?.(element.scrollTop);
      if (progress < 1) smoothScrollFrame.current = window.requestAnimationFrame(tick);
      else {
        smoothScrollFrame.current = null;
        smoothScrollTarget.current = null;
        smoothScrollExpectedTop.current = null;
      }
    };
    smoothScrollFrame.current = window.requestAnimationFrame(tick);
  }, [cancelSmoothScroll, onScrollPositionChanged]);

  useEffect(() => {
    let disposed = false;
    const measureCurrentMonitor = async () => {
      const monitor = await currentMonitor();
      if (disposed || !monitor) return;
      const logicalWorkAreaWidth = monitor.workArea.size.width / monitor.scaleFactor;
      setGridReferenceWidth(Math.max(720, Math.floor(logicalWorkAreaWidth * gridScreenWidthRatio)));
    };
    const handleDisplayChanged = (event: Event) => {
      const payload = (event as CustomEvent<MainDisplayChanged>).detail;
      if (!payload || payload.workAreaWidth <= 0 || payload.scaleFactor <= 0) return;
      const logicalWorkAreaWidth = payload.workAreaWidth / payload.scaleFactor;
      setGridReferenceWidth(Math.max(720, Math.floor(logicalWorkAreaWidth * gridScreenWidthRatio)));
    };
    window.addEventListener("tagger-main-display-changed", handleDisplayChanged);
    if ("__TAURI_INTERNALS__" in window) {
      void measureCurrentMonitor().catch(() => undefined);
    }
    return () => {
      disposed = true;
      window.removeEventListener("tagger-main-display-changed", handleDisplayChanged);
    };
  }, []);

  useLayoutEffect(() => {
    const element = viewport.current;
    if (!element) return;
    const measure = () => {
      if (element.clientHeight > 0) setViewportHeight(element.clientHeight);
      if (element.clientWidth > 0) {
        const style = window.getComputedStyle(element);
        const horizontalPadding = (Number.parseFloat(style.paddingLeft) || 0) +
          (Number.parseFloat(style.paddingRight) || 0);
        setViewportWidth(Math.max(1, element.clientWidth - horizontalPadding));
        setViewportMeasured(true);
      }
    };
    measure();
    const observer = new ResizeObserver(measure);
    observer.observe(element);
    window.addEventListener("resize", measure);
    return () => {
      observer.disconnect();
      window.removeEventListener("resize", measure);
      if (frame.current !== null) {
        window.cancelAnimationFrame(frame.current);
        frame.current = null;
      }
      if (marqueeFrame.current !== null) {
        window.cancelAnimationFrame(marqueeFrame.current);
        marqueeFrame.current = null;
      }
      if (scrollIdleTimer.current !== null) {
        window.clearTimeout(scrollIdleTimer.current);
        scrollIdleTimer.current = null;
      }
      cancelSmoothScroll();
    };
  }, [cancelSmoothScroll, hasImages]);

  useLayoutEffect(() => {
    const element = viewport.current;
    if (!element || !viewportMeasured || pendingInitialScrollTop.current === null) return;
    const requested = pendingInitialScrollTop.current;
    pendingInitialScrollTop.current = null;
    const restored = clamp(requested, 0, Math.max(0, element.scrollHeight - element.clientHeight));
    element.scrollTop = restored;
    latestScrollTop.current = restored;
    committedScrollTop.current = restored;
    setScrollTop(restored);
  }, [hasImages, viewportMeasured]);

  useLayoutEffect(() => {
    const previousCount = previousImageCount.current;
    previousImageCount.current = images.length;
    if (images.length <= previousCount) {
      if (images.length < previousCount) paginationAnchor.current = null;
      return;
    }
    const element = viewport.current;
    if (!element) return;
    const requestedAnchor = paginationAnchor.current;
    paginationAnchor.current = null;
    // Appending never shifts existing rows. Leave native scrolling and pending
    // animation frames alone unless WebKit transiently reset the viewport to 0.
    if (!requestedAnchor || requestedAnchor.imageCount !== previousCount ||
        requestedAnchor.scrollTop <= 0 || element.scrollTop > 0) return;
    const anchored = clamp(
      requestedAnchor.scrollTop,
      0,
      Math.max(0, element.scrollHeight - element.clientHeight),
    );
    if (frame.current !== null) {
      window.cancelAnimationFrame(frame.current);
      frame.current = null;
    }
    if (scrollIdleTimer.current !== null) {
      window.clearTimeout(scrollIdleTimer.current);
      scrollIdleTimer.current = null;
    }
    if (Math.abs(element.scrollTop - anchored) > 1) element.scrollTop = anchored;
    element.classList.remove("is-scrolling");
    latestScrollTop.current = anchored;
    committedScrollTop.current = anchored;
    setScrollTop(anchored);
    onScrollPositionChanged?.(anchored);
  }, [images.length, onScrollPositionChanged]);

  useEffect(() => {
    if (scrollToTopToken <= 0 || handledScrollToTopToken.current === scrollToTopToken) return;
    handledScrollToTopToken.current = scrollToTopToken;
    animateScrollTo(0);
    onScrollToTopHandled?.(scrollToTopToken);
  }, [animateScrollTo, onScrollToTopHandled, scrollToTopToken]);

  const previousMode = useRef(mode);
  useEffect(() => {
    if (previousMode.current === mode) return;
    previousMode.current = mode;
    cancelSmoothScroll();
    paginationAnchor.current = null;
    if (viewport.current) viewport.current.scrollTop = 0;
    latestScrollTop.current = 0;
    committedScrollTop.current = 0;
    setScrollTop(0);
    onScrollPositionChanged?.(0);
  }, [cancelSmoothScroll, mode, onScrollPositionChanged]);

  useEffect(() => () => marqueeCleanupRef.current?.(), []);

  useEffect(() => {
    const scrollWithKeyboard = (event: KeyboardEvent) => {
      if (event.defaultPrevented) return;
      const target = event.target as HTMLElement | null;
      if (target?.closest("input, select, textarea, [contenteditable='true'], [role='dialog'], [role='alertdialog'], [role='menu'], [role='listbox'], .filters.expanded")) return;
      const element = viewport.current;
      if (!element) return;
      const increments: Record<string, number> = {
        ArrowDown: 72,
        ArrowUp: -72,
        PageDown: Math.max(240, element.clientHeight - 80),
        PageUp: -Math.max(240, element.clientHeight - 80),
      };
      const base = smoothScrollTarget.current ?? element.scrollTop;
      if (event.key === "Home") animateScrollTo(0);
      else if (event.key === "End") animateScrollTo(element.scrollHeight);
      else if (event.key in increments) animateScrollTo(base + increments[event.key]);
      else return;
      event.preventDefault();
    };
    window.addEventListener("keydown", scrollWithKeyboard);
    return () => window.removeEventListener("keydown", scrollWithKeyboard);
  }, [animateScrollTo]);

  const layout = useMemo(() => {
    if (mode === "list") {
      return {
        height: images.length * listRowHeight,
        width: "100%" as const,
        columns: 1,
        items: images.map((image, index): PositionedImage => ({
          image,
          x: 0,
          y: index * listRowHeight,
          width: 0,
          height: listRowHeight,
          thumbnailHeight: 32,
        })),
      };
    }
    if (mode === "grid") {
      const gap = 6;
      // Fixed target widths per column preset keep the thumbnail size
      // consistent across viewport and detail-panel changes. The actual
      // column count adapts to the available width, capped at the preset.
      const gridTargetWidths = { 6: 220, 10: 140, 16: 92 } as const;
      const targetWidth = gridTargetWidths[gridColumns];
      const itemWidth = Math.min(viewportWidth, targetWidth);
      const columns = Math.max(1, Math.min(gridColumns, Math.floor((viewportWidth + gap) / (itemWidth + gap))));
      const items = images.map((image, index): PositionedImage => ({
        image,
        x: (index % columns) * (itemWidth + gap),
        y: Math.floor(index / columns) * (itemWidth + gap),
        width: itemWidth,
        height: itemWidth,
        thumbnailHeight: itemWidth,
      }));
      return {
        height: Math.max(0, Math.ceil(images.length / columns) * (itemWidth + gap) - gap),
        width: columns * itemWidth + (columns - 1) * gap,
        columns,
        items,
      };
    }
    // Masonry cards follow the display profile.  Their width remains stable
    // while the viewport changes (details/sidebar/window resize); only the
    // explicit in-app scale and monitor profile alter it.  A narrow viewport
    // scrolls the stable canvas horizontally instead of shrinking cards.
    const targetCardWidth = Math.round(cardWidth * scale);
    const scaledGap = Math.round(columnGap * scale);
    const columns = Math.max(1, Math.min(maximumMasonryColumns,
      Math.round((gridReferenceWidth + scaledGap) / (targetCardWidth + scaledGap))));
    const scaledCardWidth = Math.max(1, targetCardWidth);
    const columnHeights = Array<number>(columns).fill(0);
    const items = images.map((image): PositionedImage => {
      let column = 0;
      for (let index = 1; index < columns; ++index) {
        if (columnHeights[index] < columnHeights[column]) column = index;
      }
      const imageHeight = Math.round(scaledCardWidth / thumbnailRatio(image));
      const height = imageHeight + cardFooterHeight;
      const positioned = {
        image,
        x: column * (scaledCardWidth + scaledGap),
        y: columnHeights[column],
        width: scaledCardWidth,
        height,
        thumbnailHeight: imageHeight,
      };
      columnHeights[column] += height + scaledGap;
      return positioned;
    });
    return {
      height: Math.max(0, Math.max(...columnHeights) - scaledGap),
      width: columns * scaledCardWidth + (columns - 1) * scaledGap,
      columns,
      items,
    };
  }, [gridColumns, gridReferenceWidth, images, mode, scale, viewportWidth]);

  const previousLayout = useRef<{ mode: GalleryMode; measured: boolean; layout: typeof layout } | null>(null);
  useLayoutEffect(() => {
    const previous = previousLayout.current;
    previousLayout.current = { mode, measured: viewportMeasured, layout };
    const element = viewport.current;
    if (!element || !previous?.measured || !viewportMeasured || previous.mode !== mode ||
        (previous.layout.width === layout.width && previous.layout.columns === layout.columns)) return;
    // Resizing or opening details can change row placement. Keep the image at
    // the top of the viewport in view instead of jumping to a different row.
    const oldTop = latestScrollTop.current;
    if (oldTop <= 0) return;
    const anchor = previous.layout.items.find((item) => item.y + item.height > oldTop);
    if (!anchor) return;
    const nextAnchor = layout.items.find((item) => item.image.imageId === anchor.image.imageId);
    if (!nextAnchor) return;
    const offset = (oldTop - anchor.y) / anchor.height * nextAnchor.height;
    const nextTop = clamp(nextAnchor.y + offset, 0,
      Math.max(0, element.scrollHeight - element.clientHeight));
    cancelSmoothScroll();
    element.scrollTop = nextTop;
    latestScrollTop.current = nextTop;
    committedScrollTop.current = nextTop;
    if (paginationAnchor.current) paginationAnchor.current.scrollTop = nextTop;
    setScrollTop(nextTop);
    onScrollPositionChanged?.(nextTop);
  }, [cancelSmoothScroll, layout, mode, onScrollPositionChanged, viewportMeasured]);

  useEffect(() => {
    if (!locateRequest || !viewportMeasured) return;
    if (handledLocateToken.current === locateRequest.token) return;
    const item = layout.items.find((candidate) => candidate.image.imageId === locateRequest.imageId);
    if (!item) return;
    handledLocateToken.current = locateRequest.token;
    animateScrollTo(item.y + item.height / 2 - viewportHeight / 2);
    onLocateRequestHandled?.(locateRequest.token);
  }, [animateScrollTo, layout.items, locateRequest, onLocateRequestHandled, viewportHeight, viewportMeasured]);

  const marqueeBox = (() => {
    const viewportElement = viewport.current;
    const canvasElement = canvas.current;
    if (!marquee || !marquee.activated || !viewportElement || !canvasElement) return null;
    const visible = viewportContentBounds(viewportElement);
    const canvasBounds = canvasElement.getBoundingClientRect();
    const rawLeft = canvasBounds.left + Math.min(marquee.startX, marquee.x);
    const rawTop = canvasBounds.top + Math.min(marquee.startY, marquee.y);
    const rawRight = canvasBounds.left + Math.max(marquee.startX, marquee.x);
    const rawBottom = canvasBounds.top + Math.max(marquee.startY, marquee.y);
    const left = clamp(rawLeft, visible.left, visible.right);
    const top = clamp(rawTop, visible.top, visible.bottom);
    const right = clamp(rawRight, visible.left, visible.right);
    const bottom = clamp(rawBottom, visible.top, visible.bottom);
    return {
      left: Math.min(left, right),
      top: Math.min(top, bottom),
      width: Math.abs(right - left),
      height: Math.abs(bottom - top),
    };
  })();

  const pointInCanvas = useCallback((clientX: number, clientY: number) => {
    const element = canvas.current;
    if (!element) return null;
    const bounds = element.getBoundingClientRect();
    return {
      x: clientX - bounds.left,
      y: clientY - bounds.top,
    };
  }, []);

  const updateMarqueePosition = useCallback((clientX: number, clientY: number) => {
    const current = marqueeRef.current;
    const viewportElement = viewport.current;
    if (!current || !viewportElement) return;
    let activated = current.activated;
    if (!activated) {
      const distance = Math.hypot(clientX - current.startClientX, clientY - current.startClientY);
      if (distance < marqueeDragThresholdPixels) return;
      activated = true;
      window.getSelection()?.removeAllRanges();
    }
    const visible = viewportContentBounds(viewportElement);
    const constrainedX = clamp(clientX, visible.left, visible.right);
    const constrainedY = clamp(clientY, visible.top, visible.bottom);
    const point = pointInCanvas(constrainedX, constrainedY);
    if (!point) return;
    const updated = {
      ...current,
      ...point,
      pointerClientX: clientX,
      pointerClientY: clientY,
      activated,
    };
    marqueeRef.current = updated;
    // Pointer events can arrive faster than the display refresh. Keep the
    // interaction state in a ref and publish at most one React update per
    // frame, so dragging does not compete with gallery scrolling.
    if (marqueeFrame.current === null) {
      marqueeFrame.current = window.requestAnimationFrame(() => {
        marqueeFrame.current = null;
        const latest = marqueeRef.current;
        if (latest && latest.activated) setMarquee(latest);
      });
    }
  }, [pointInCanvas]);

  const itemsInVerticalRange = useCallback((start: number, end: number) => {
    if (layout.items.length === 0) return [];
    if (mode === "list") {
      const first = Math.max(0, Math.floor(start / listRowHeight));
      const last = Math.min(layout.items.length, Math.ceil(end / listRowHeight) + 1);
      return layout.items.slice(first, last);
    }
    if (mode === "grid") {
      const stride = layout.items[0].height + 6;
      const firstRow = Math.max(0, Math.floor(start / stride));
      const lastRow = Math.ceil(end / stride) + 1;
      return layout.items.slice(
        firstRow * layout.columns,
        Math.min(layout.items.length, lastRow * layout.columns),
      );
    }
    // Masonry placement is emitted in nondecreasing y order. Start close to the
    // requested window with a binary search, retaining one maximum-height card
    // of look-behind so tall cards from an earlier column are not skipped.
    const lookBehind = (layout.items[0]?.width ?? cardWidth * scale) * 3 + cardFooterHeight;
    const minimumY = Math.max(0, start - lookBehind);
    let low = 0;
    let high = layout.items.length;
    while (low < high) {
      const middle = (low + high) >>> 1;
      if (layout.items[middle].y < minimumY) low = middle + 1;
      else high = middle;
    }
    const result: PositionedImage[] = [];
    for (let index = low; index < layout.items.length; ++index) {
      const item = layout.items[index];
      if (item.y > end) break;
      if (item.y + item.height >= start) result.push(item);
    }
    return result;
  }, [layout.columns, layout.items, mode, scale]);

  const scrollCommitThreshold = mode === "list"
    ? listRowHeight
    : mode === "grid" && layout.items.length > 0
      ? (layout.items[0].height + 6) * (gridColumns === 16 ? 4 : 2)
      : Math.max(48, Math.round((layout.items[0]?.width ?? cardWidth * scale) * 0.33));

  const finishMarquee = () => {
    const current = marqueeRef.current;
    if (!current) return;
    if (marqueeFrame.current !== null) {
      window.cancelAnimationFrame(marqueeFrame.current);
      marqueeFrame.current = null;
    }
    const box = {
      left: Math.min(current.startX, current.x),
      top: Math.min(current.startY, current.y),
      width: Math.abs(current.x - current.startX),
      height: Math.abs(current.y - current.startY),
    };
    if (!current.activated || box.width < 4 || box.height < 4) {
      marqueeRef.current = null;
      setMarquee(null);
      return;
    }
    suppressCardClickRef.current = true;
    window.setTimeout(() => {
      suppressCardClickRef.current = false;
    }, 0);
    const selected = layout.items
      .filter((item) => item.x < box.left + box.width &&
        item.x + (mode === "list" ? viewportWidth : item.width) > box.left &&
        item.y < box.top + box.height && item.y + item.height > box.top)
      .map((item) => item.image);
    if (selected.length > 0) onSelectImages(selected);
    marqueeRef.current = null;
    setMarquee(null);
  };

  const visible = useMemo(() => {
    if (!viewportMeasured) return [];
    const overscan = mode === "grid" && gridColumns === 16
      ? compactGridRenderOverscanPixels
      : mode === "grid" && gridColumns === 10 ? 420 : renderOverscanPixels;
    const start = Math.max(0, scrollTop - overscan);
    const end = scrollTop + viewportHeight + overscan;
    return itemsInVerticalRange(start, end);
  }, [gridColumns, itemsInVerticalRange, mode, scrollTop, viewportHeight, viewportMeasured]);
  const thumbnailDemand = useMemo(() => {
    if (!viewportMeasured) return { visible: [], prefetched: [] };
    const prefetchPixels = mode === "grid" && gridColumns === 16
      ? compactGridThumbnailPrefetchPixels
      : mode === "grid" && gridColumns === 10
        ? mediumGridThumbnailPrefetchPixels
        : thumbnailPrefetchPixels;
    const visibleEnd = scrollTop + viewportHeight;
    const start = Math.max(0, scrollTop - prefetchPixels);
    const end = visibleEnd + prefetchPixels;
    const candidates = itemsInVerticalRange(start, end);
    const byPosition = (left: PositionedImage, right: PositionedImage) =>
      left.y - right.y || left.x - right.x;
    const visible = candidates
      .filter((item) => item.y + item.height >= scrollTop && item.y <= visibleEnd)
      .sort(byPosition);
    const visibleIds = new Set(visible.map((item) => item.image.imageId));
    const distance = (item: PositionedImage) => item.y > visibleEnd
      ? item.y - visibleEnd
      : scrollTop - (item.y + item.height);
    const prefetched = candidates
      .filter((item) => !visibleIds.has(item.image.imageId))
      .sort((left, right) => distance(left) - distance(right) || byPosition(left, right));
    return {
      visible: visible.map((item) => item.image),
      prefetched: prefetched.map((item) => item.image),
    };
  }, [gridColumns, itemsInVerticalRange, mode, scrollTop, viewportHeight, viewportMeasured]);
  const demandIdentity = (items: GalleryImage[]) =>
    `${items.length}:${items[0]?.imageId ?? ""}:${items.at(-1)?.imageId ?? ""}`;
  const visibleIdentity = `${demandIdentity(thumbnailDemand.visible)}|${demandIdentity(thumbnailDemand.prefetched)}`;

  useEffect(() => {
    if (thumbnailDemand.visible.length + thumbnailDemand.prefetched.length > 0) {
      onVisibleImages(thumbnailDemand.visible, thumbnailDemand.prefetched);
    }
  }, [onVisibleImages, visibleIdentity]); // eslint-disable-line react-hooks/exhaustive-deps

  useEffect(() => {
    // Wait for the actual column count and restored scrollTop. The initial
    // window-sized estimate can otherwise prefetch an unrelated page on return.
    if (!viewportMeasured || !hasMore || loadingMore || layout.height === 0) return;
    if (scrollTop + viewportHeight + thumbnailPrefetchPixels < layout.height) return;
    paginationAnchor.current = {
      imageCount: images.length,
      scrollTop: viewport.current?.scrollTop ?? latestScrollTop.current,
    };
    onLoadMoreRef.current();
  }, [hasMore, images.length, layout.height, loadingMore, scrollTop, viewportHeight, viewportMeasured]);

  if (images.length === 0) {
    return (
      <section className="gallery-empty" aria-label={t("图片列表")}>
        <strong>{emptyTitle ?? t("当前筛选结果为空")}</strong>
        {emptyDescription && <p>{emptyDescription}</p>}
        {emptyAction && <div className="gallery-empty-actions">{emptyAction}</div>}
      </section>
    );
  }

  const handleHeaderSort = (field: SortField, defaultDirection: SortDirection) => {
    if (!onSortChange) return;
    if (sortField === field) {
      onSortChange(field, sortDirection === "asc" ? "desc" : "asc");
    } else {
      onSortChange(field, defaultDirection);
    }
  };

  const effectiveTotal = totalCount !== null && totalCount > 0 ? totalCount : images.length;
  const allSelected = effectiveTotal > 0 && selectedImageIds.size >= effectiveTotal;
  const partiallySelected = selectedImageIds.size > 0 && !allSelected;

  const handleToggleSelectAll = () => {
    if (selectionDisabled) return;
    if (allSelected) {
      onClearSelection?.();
    } else {
      onSelectAll?.();
    }
  };

  return (
    <section className={`gallery-shell ${mode}${selectedImageIds.size > 0 ? " has-selection" : ""}`} aria-label={t("图片列表")}>
      {mode === "list" && (
        <div className="gallery-list-header" role="row" aria-label={t("列表排序栏")}>
          <label
            className="list-header-selector"
            title={t(allSelected ? "取消全选" : "全选所有图片")}
          >
            <input
              ref={(element) => {
                if (element) element.indeterminate = partiallySelected;
              }}
              type="checkbox"
              aria-label={t(allSelected ? "取消全选" : "全选所有图片")}
              checked={allSelected}
              disabled={selectionDisabled || images.length === 0 || (!onSelectAll && !onClearSelection)}
              onChange={handleToggleSelectAll}
            />
          </label>
          <span className="list-header-thumb-spacer" aria-hidden="true" />
          {listSortableColumns.map((column) => {
            const activeSort = sortField === column.field;
            const ariaSort = activeSort
              ? (sortDirection === "asc" ? "ascending" : "descending")
              : "none";
            return (
              <button
                key={column.field}
                type="button"
                role="columnheader"
                aria-sort={ariaSort}
                disabled={!onSortChange}
                className={`list-sort-header ${column.className}${activeSort ? " active" : ""}`}
                onClick={() => handleHeaderSort(column.field, column.defaultDirection)}
              >
                <span>{t(column.label)}</span>
                {activeSort ? (
                  sortDirection === "asc"
                    ? <ArrowUp size={13} aria-hidden="true" />
                    : <ArrowDown size={13} aria-hidden="true" />
                ) : null}
              </button>
            );
          })}
          <span className="list-col-status list-header-static" role="columnheader">{t("状态")}</span>
        </div>
      )}
      <div
        className="gallery-viewport"
        ref={viewport}
        tabIndex={0}
        aria-label={t("可滚动图片区域")}
        onWheel={cancelSmoothScroll}
        onPointerDown={(event) => {
          cancelSmoothScroll();
          suppressCardClickRef.current = false;
          const targetElement = event.target as Element;
          if (event.button !== 0 || selectionDisabled || targetElement.closest(".image-selector, .gallery-card-seed-actions")) return;
          const bounds = event.currentTarget.getBoundingClientRect();
          const scrollbarGuard = 18;
          if (event.clientX >= bounds.right - scrollbarGuard ||
              event.clientY >= bounds.bottom - scrollbarGuard) return;
          const point = pointInCanvas(event.clientX, event.clientY);
          if (!point) return;
          const startedOnCard = Boolean(targetElement.closest(".image-card"));
          if (!startedOnCard) event.preventDefault();
          marqueeCleanupRef.current?.();
          const pointerId = event.pointerId;
          const next: MarqueeState = {
            startX: point.x,
            startY: point.y,
            startClientX: event.clientX,
            startClientY: event.clientY,
            x: point.x,
            y: point.y,
            pointerClientX: event.clientX,
            pointerClientY: event.clientY,
            activated: !startedOnCard,
          };
          marqueeRef.current = next;
          if (next.activated) setMarquee(next);

          function removeWindowListeners() {
            window.removeEventListener("pointermove", moveMarquee, true);
            window.removeEventListener("pointerup", completeMarquee, true);
            window.removeEventListener("pointercancel", cancelMarquee, true);
            window.removeEventListener("blur", cancelMarquee);
            if (marqueeCleanupRef.current === removeWindowListeners) {
              marqueeCleanupRef.current = null;
            }
          }

          function moveMarquee(pointerEvent: PointerEvent) {
            if (pointerEvent.pointerId !== pointerId || !marqueeRef.current) return;
            if ((pointerEvent.buttons & 1) === 0) {
              completeMarquee(pointerEvent);
              return;
            }
            if (marqueeRef.current.activated) pointerEvent.preventDefault();
            updateMarqueePosition(pointerEvent.clientX, pointerEvent.clientY);
          }

          function completeMarquee(pointerEvent: PointerEvent) {
            if (pointerEvent.pointerId !== pointerId) return;
            removeWindowListeners();
            finishMarquee();
          }

          function cancelMarquee(pointerEvent: PointerEvent | Event) {
            if (pointerEvent instanceof PointerEvent && pointerEvent.pointerId !== pointerId) return;
            removeWindowListeners();
            if (marqueeFrame.current !== null) {
              window.cancelAnimationFrame(marqueeFrame.current);
              marqueeFrame.current = null;
            }
            marqueeRef.current = null;
            setMarquee(null);
          }

          marqueeCleanupRef.current = removeWindowListeners;
          window.addEventListener("pointermove", moveMarquee, true);
          window.addEventListener("pointerup", completeMarquee, true);
          window.addEventListener("pointercancel", cancelMarquee, true);
          window.addEventListener("blur", cancelMarquee);
        }}
        onScroll={(event) => {
          const element = event.currentTarget;
          latestScrollTop.current = element.scrollTop;
          // Track movement during delayed IPC. A zero is only trustworthy after
          // scroll settles: WebKit can run an animation frame before React appends.
          if (paginationAnchor.current && element.scrollTop > 0) {
            paginationAnchor.current.scrollTop = element.scrollTop;
          }
          onScrollPositionChanged?.(element.scrollTop);
          const currentMarquee = marqueeRef.current;
          if (currentMarquee) {
            updateMarqueePosition(
              currentMarquee.pointerClientX,
              currentMarquee.pointerClientY,
            );
          }
          element.classList.add("is-scrolling");
          if (scrollIdleTimer.current !== null) window.clearTimeout(scrollIdleTimer.current);
          scrollIdleTimer.current = window.setTimeout(() => {
            scrollIdleTimer.current = null;
            viewport.current?.classList.remove("is-scrolling");
            const settled = latestScrollTop.current;
            if (settled === 0) paginationAnchor.current = null;
            if (settled !== committedScrollTop.current) {
              committedScrollTop.current = settled;
              setScrollTop(settled);
            }
          }, 90);
          const nearEnd = element.scrollHeight - (element.scrollTop + element.clientHeight) <= scrollCommitThreshold * 2;
          if (!nearEnd && Math.abs(element.scrollTop - committedScrollTop.current) < scrollCommitThreshold) return;
          if (frame.current !== null) return;
          frame.current = window.requestAnimationFrame(() => {
            frame.current = null;
            const next = latestScrollTop.current;
            committedScrollTop.current = next;
            setScrollTop(next);
          });
        }}
      >
        <div
          className="gallery-canvas"
          ref={canvas}
          style={{ height: layout.height + galleryBottomBufferPixels, width: layout.width }}
        >
          {visible.map((positioned) => <GalleryCard
            key={positioned.image.imageId}
            {...positioned}
            mode={mode}
            active={positioned.image.imageId === activeImageId}
            selected={selectedImageIds.has(positioned.image.imageId)}
            selectionDisabled={selectionDisabled}
            resultBadge={resultBadges?.get(positioned.image.imageId)}
            showSeedActions={Boolean(onAddSemanticSeed)}
            t={t}
            handlers={cardHandlers}
          />)}
        </div>
      </div>
      {marqueeBox && createPortal(
        <div className="selection-marquee" style={marqueeBox} aria-hidden="true" />,
        document.body,
      )}
      <div className="gallery-status" aria-live="polite">
        <span>{t("已加载 {0} 张", images.length)}</span>
        {loadingMore ? <span className="gallery-status-loading">{t("正在加载")}</span> : null}
      </div>
    </section>
  );
}
