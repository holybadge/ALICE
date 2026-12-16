import { useUiText } from "./ui-text";
import { memo, useMemo } from "react";
import type { GalleryImage } from "./virtual-gallery";

interface Props {
  images: GalleryImage[];
  formatBytes: (bytes: number | null) => string;
}

function SelectionInspector({ images, formatBytes }: Props) {
  const t = useUiText();
  const separator = t("、");
  const summary = useMemo(() => summarize(images, separator), [images, separator]);
  const names = images.slice(0, 4).map((image) => image.displayName);
  const titleNames = images.slice(0, 100).map((image) => image.displayName);
  if (images.length > titleNames.length) titleNames.push(t("…另有 {0} 张", images.length - titleNames.length));
  return (
    <aside className="selection-inspector" aria-label={t("多选图片信息")}>
      <h2>{t("已选 {0} 张图片", images.length)}</h2>
      <p className="selection-names" title={titleNames.join("\n")}>
        {names.join(separator)}{images.length > names.length ? "…" : ""}
      </p>
      <dl>
        <div><dt>{t("合计大小")}</dt><dd>{formatBytes(summary.knownBytes)}</dd></div>
        <div><dt>{t("尺寸范围")}</dt><dd>{summary.dimensions ?? t("信息待提供")}</dd></div>
        <div><dt>{t("图像格式")}</dt><dd>{summary.formats ?? t("信息待提供")}</dd></div>
        <div><dt>{t("可用")}</dt><dd>{summary.available} / {images.length}</dd></div>
      </dl>
    </aside>
  );
}

export default memo(SelectionInspector);

const summarize = (images: GalleryImage[], separator: string) => {
  const labels: Record<string, string> = {
    "image/jpeg": "JPEG",
    "image/png": "PNG",
    "image/gif": "GIF",
    "image/webp": "WebP",
  };
  let knownBytes = 0;
  let available = 0;
  let minimumWidth = Number.POSITIVE_INFINITY;
  let maximumWidth = 0;
  let minimumHeight = Number.POSITIVE_INFINITY;
  let maximumHeight = 0;
  const formats = new Set<string>();
  for (const image of images) {
    knownBytes += image.fileSize ?? 0;
    if (image.availability === "available") available += 1;
    if (image.width) {
      minimumWidth = Math.min(minimumWidth, image.width);
      maximumWidth = Math.max(maximumWidth, image.width);
    }
    if (image.height) {
      minimumHeight = Math.min(minimumHeight, image.height);
      maximumHeight = Math.max(maximumHeight, image.height);
    }
    if (image.mimeType) formats.add(image.mimeType);
  }
  return {
    knownBytes,
    available,
    dimensions: Number.isFinite(minimumWidth) && Number.isFinite(minimumHeight)
      ? `${minimumWidth}–${maximumWidth} × ${minimumHeight}–${maximumHeight}`
      : null,
    formats: formats.size === 0
      ? null
      : [...formats].map((format) => labels[format] ?? format).join(separator),
  };
};
