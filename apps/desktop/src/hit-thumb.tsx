import { useState } from "react";
import { useThumbnailUrl } from "./thumbnail-store";

import { useUiText } from "./ui-text";

export default function HitThumb({ imageId, timedOut }: { imageId: string; timedOut: boolean }) {
  const t = useUiText();
  const url = useThumbnailUrl(imageId);
  const [failedUrl, setFailedUrl] = useState<string>();
  if (url && failedUrl !== url) {
    return <img src={url} alt="" draggable={false} onError={() => setFailedUrl(url)} />;
  }
  return <span>{url || timedOut ? t("缩略图暂不可用") : t("加载缩略图…")}</span>;
}
