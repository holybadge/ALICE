import { Profiler, useCallback, useState } from "react";
import { createRoot } from "react-dom/client";
import VirtualGallery, { type GalleryImage } from "./virtual-gallery";
import { thumbnailStore } from "./thumbnail-store";
import "./style.css";

const pixel = "data:image/svg+xml,%3Csvg xmlns='http://www.w3.org/2000/svg' width='640' height='480'%3E%3Crect width='320' height='240' fill='%23d65f5f'/%3E%3Crect x='320' width='320' height='240' fill='%2358c7a9'/%3E%3Crect y='240' width='320' height='240' fill='%235b75d6'/%3E%3Crect x='320' y='240' width='320' height='240' fill='%23d6bd55'/%3E%3C/svg%3E";
const harnessParameters = new URLSearchParams(window.location.search);
const compactGridPerformanceMode = harnessParameters.has("compact-grid");
const paginationMode = harnessParameters.has("pagination");
const paginationResetMode = harnessParameters.has("pagination-reset");
const locateMode = harnessParameters.has("locate");
const scrollPerformanceMode = compactGridPerformanceMode || paginationMode || harnessParameters.has("scroll-performance");
const requestedMode = harnessParameters.get("mode");
const harnessMode = compactGridPerformanceMode
  ? "grid"
  : requestedMode === "grid" || requestedMode === "list"
    ? requestedMode
    : "masonry";
declare global {
  interface Window {
    __taggerInteractionMetrics: { galleryCommits: number };
  }
}
window.__taggerInteractionMetrics = { galleryCommits: 0 };
const allImages: GalleryImage[] = Array.from({ length: scrollPerformanceMode ? 4096 : 80 }, (_, index) => ({
  imageId: `image-${index}`,
  path: `/fixture/image-${index}.jpg`,
  displayName: `image-${String(index).padStart(3, "0")}.jpg`,
  width: 4096,
  height: 3072,
  fileSize: 1024 + index,
  createdAt: 1,
  mimeType: "image/jpeg",
  modifiedAt: 1,
  importedAt: 1,
  availability: "available",
  colorBucket: index % 12,
  hue: (index % 12) * 30,
  saturation: 0.62,
  lightness: 0.58,
  transparentRatio: 0,
  primaryRgb: 0x6f89b3,
  dominantColors: [
    { rank: 0, weight: 0.55, rgb: 0x6f89b3, oklabL: 0.58, oklabA: 0.01, oklabB: 0.04, colorBucket: index % 12 },
    { rank: 1, weight: 0.3, rgb: 0xd8c8a8, oklabL: 0.8, oklabA: 0.0, oklabB: 0.05, colorBucket: 12 },
    { rank: 2, weight: 0.15, rgb: 0x30343c, oklabL: 0.2, oklabA: 0.0, oklabB: 0.0, colorBucket: 12 },
  ],
    favorite: index % 9 === 0,
    rating: index % 6,
    note: "",
}));
const thumbnails = Object.fromEntries(allImages.map((image) => [image.imageId, pixel]));
thumbnailStore.setBatch(thumbnails, allImages.length + 10, new Set());

function Harness() {
  const [selected, setSelected] = useState<Set<string>>(new Set());
  const [activeImageId, setActiveImageId] = useState<string | null>(null);
  const [images, setImages] = useState(() => paginationMode ? allImages.slice(0, 800) : allImages);
  const [loadingMore, setLoadingMore] = useState(false);
  const loadMore = useCallback(() => {
    if (!paginationMode || loadingMore || images.length >= allImages.length) return;
    setLoadingMore(true);
    const appendPage = () => {
      if (paginationResetMode) {
        const viewport = document.querySelector<HTMLElement>(".gallery-viewport");
        if (viewport) {
          viewport.scrollTop = 0;
          viewport.dispatchEvent(new Event("scroll"));
        }
      }
      setImages((current) => allImages.slice(0, Math.min(allImages.length, current.length + 240)));
      setLoadingMore(false);
    };
    if (harnessParameters.has("manual-page")) {
      window.addEventListener("append-page", appendPage, { once: true });
    } else {
      window.setTimeout(appendPage, 80);
    }
  }, [images.length, loadingMore]);
  return (
    <div className="desktop-app interaction-harness" id="interaction-ready">
      <header className="interaction-harness-header">
        <strong>ALICE pointer interaction harness</strong>
      </header>
      <main className="interaction-harness-main">
        <aside className="interaction-harness-nav" aria-label="fixture navigation">导航栏</aside>
        <Profiler id="virtual-gallery" onRender={() => { window.__taggerInteractionMetrics.galleryCommits += 1; }}>
        <VirtualGallery
          images={images}
          hasMore={paginationMode && images.length < allImages.length}
          loadingMore={loadingMore}
          mode={harnessMode}
          scrollToTopToken={0}
          locateRequest={locateMode ? { imageId: "image-600", token: 1 } : null}
          scale={1}
          gridColumns={compactGridPerformanceMode ? 16 : 10}
          formatBytes={(value) => `${value ?? 0} B`}
          activeImageId={activeImageId}
          selectedImageIds={selected}
          onVisibleImages={() => undefined}
          onActivateImage={(image) => setActiveImageId(image.imageId)}
          onToggleSelection={(image) => setSelected((current) => {
            const next = new Set(current);
            if (next.has(image.imageId)) next.delete(image.imageId);
            else next.add(image.imageId);
            return next;
          })}
          onSelectImages={(items) => setSelected((current) => {
            const next = new Set(current);
            for (const image of items) {
              if (next.has(image.imageId)) next.delete(image.imageId);
              else next.add(image.imageId);
            }
            return next;
          })}
          onContextMenu={() => undefined}
          onPreviewImage={() => undefined}
          onLoadMore={loadMore}
        />
        </Profiler>
        <aside className="interaction-harness-detail" aria-label="fixture detail sidebar">详情栏</aside>
      </main>
    </div>
  );
}

createRoot(document.getElementById("root")!).render(<Harness />);
