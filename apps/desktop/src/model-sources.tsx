import { useEffect, useState } from "react";
import { openUrl } from "@tauri-apps/plugin-opener";
import { Download, ExternalLink, X } from "lucide-react";
import {
  cancelModelDownload,
  downloadModelPackage,
  onModelDownloadProgress,
  type ModelDownloadProgressEvent,
  type ModelDownloadResult,
} from "./backend";
import { useUiText } from "./ui-text";

interface ModelEntry {
  id: string;
  name: string;
  hf: string;
  ms: string;
}

const tagger: ModelEntry[] = [
  {
    id: "wd-eva02-large-tagger-v3",
    name: "WD EVA02 Large v3",
    hf: "SmilingWolf/wd-eva02-large-tagger-v3",
    ms: "fireicewolf/wd-eva02-large-tagger-v3",
  },
];

const semantic: ModelEntry[] = [
  { id: "siglip2-base-patch16-256", name: "SigLIP 2 Base 256", hf: "onnx-community/siglip2-base-patch16-256-ONNX" },
  { id: "siglip2-base-patch16-224", name: "SigLIP 2 Base 224", hf: "onnx-community/siglip2-base-patch16-224-ONNX" },
  { id: "siglip2-so400m-patch14-384", name: "SigLIP 2 So400m 384", hf: "onnx-community/siglip2-so400m-patch14-384-ONNX" },
  { id: "clip-vit-base-patch32", name: "CLIP ViT-B/32", hf: "Xenova/clip-vit-base-patch32" },
].map((model) => ({ ...model, ms: model.hf }));

function formatDownloadBytes(bytes: number): string {
  if (bytes < 1024 * 1024) return `${(bytes / 1024).toFixed(0)} KB`;
  if (bytes < 1024 * 1024 * 1024) return `${(bytes / (1024 * 1024)).toFixed(1)} MB`;
  return `${(bytes / (1024 * 1024 * 1024)).toFixed(2)} GB`;
}

export default function ModelSources({
  kind,
  disabled = false,
  onDownloaded,
}: {
  kind: "tagger" | "semantic";
  disabled?: boolean;
  onDownloaded?: (result: ModelDownloadResult) => Promise<void> | void;
}) {
  const t = useUiText();
  const [failedUrl, setFailedUrl] = useState("");
  const [activeModelId, setActiveModelId] = useState<string | null>(null);
  const [progress, setProgress] = useState<ModelDownloadProgressEvent | null>(null);
  const [statusMessage, setStatusMessage] = useState<string | null>(null);
  const [errorMessage, setErrorMessage] = useState<string | null>(null);
  const sources = kind === "tagger" ? tagger : semantic;

  useEffect(() => {
    let active = true;
    let unlisten: (() => void) | null = null;
    void onModelDownloadProgress((event) => {
      if (!active) return;
      if (sources.some((entry) => entry.id === event.modelId)) {
        setProgress(event);
      }
    }).then((fn) => {
      if (active) unlisten = fn;
      else fn();
    }).catch(() => {});
    return () => {
      active = false;
      unlisten?.();
    };
  }, [sources]);

  const startDownload = async (entry: ModelEntry, source: "huggingface" | "modelscope") => {
    if (disabled || activeModelId) return;
    setActiveModelId(entry.id);
    setProgress(null);
    setErrorMessage(null);
    setStatusMessage(null);
    try {
      const result = await downloadModelPackage(entry.id, source);
      setStatusMessage(
        onDownloaded
          ? t("已下载并校验 {0}，正在导入…", entry.name)
          : t("已下载并校验 {0}：{1}", entry.name, result.directory),
      );
      if (onDownloaded) {
        await onDownloaded(result);
        setStatusMessage(t("已下载并导入 {0}。", entry.name));
      }
    } catch (reason) {
      const message = reason instanceof Error ? reason.message : String(reason);
      if (message.includes("cancelled")) {
        setStatusMessage(t("已取消模型下载。"));
      } else {
        setErrorMessage(message);
      }
    } finally {
      setActiveModelId(null);
      setProgress(null);
    }
  };

  return (
    <div className="model-sources">
      <p>{t("若无法访问 Hugging Face，可从 ModelScope 下载。请从同一仓库的同一版本获取所需文件。")}</p>
      {kind === "semantic" && (
        <p>{t("保留仓库目录名和 onnx/ 子目录，导入时选择仓库根目录。下载 vision_model.onnx 和 text_model.onnx，So400m 请改用 text_model_int8.onnx。tokenizer.json 放在根目录。原版 SigLIP 与 SigLIP 2 不可混用，不能直接导入 .safetensors。")}</p>
      )}
      {sources.map((entry) => {
        const downloadingThis = activeModelId === entry.id;
        return (
          <div key={entry.id} className="model-source-links">
            <strong>{entry.name}</strong>
            <button
              type="button"
              className="secondary icon-text model-download-btn"
              disabled={disabled || activeModelId !== null}
              onClick={() => void startDownload(entry, "huggingface")}
            >
              <Download size={13} />
              <span>{t("下载 (HF)")}</span>
            </button>
            <button
              type="button"
              className="secondary icon-text model-download-btn"
              disabled={disabled || activeModelId !== null}
              onClick={() => void startDownload(entry, "modelscope")}
            >
              <Download size={13} />
              <span>{t("下载 (ModelScope)")}</span>
            </button>
            {downloadingThis && (
              <button
                type="button"
                className="secondary icon-text model-download-btn"
                onClick={() => void cancelModelDownload()}
              >
                <X size={13} />
                <span>{t("取消")}</span>
              </button>
            )}
            <a
              href={`https://huggingface.co/${entry.hf}`}
              aria-label={`${entry.name} · Hugging Face`}
              onClick={(event) => {
                event.preventDefault();
                setFailedUrl("");
                void openUrl(`https://huggingface.co/${entry.hf}`).catch(() =>
                  setFailedUrl(`https://huggingface.co/${entry.hf}`),
                );
              }}
            >
              <ExternalLink size={12} aria-hidden="true" /> HF
            </a>
            <a
              href={`https://modelscope.cn/models/${entry.ms}`}
              aria-label={`${entry.name} · ModelScope`}
              onClick={(event) => {
                event.preventDefault();
                setFailedUrl("");
                void openUrl(`https://modelscope.cn/models/${entry.ms}`).catch(() =>
                  setFailedUrl(`https://modelscope.cn/models/${entry.ms}`),
                );
              }}
            >
              <ExternalLink size={12} aria-hidden="true" /> MS
            </a>
          </div>
        );
      })}
      {activeModelId && (
        <p className="model-download-status" role="status">
          {progress
            ? progress.phase === "verifying"
              ? t("正在校验 ({0}/{1}) {2}…", progress.fileIndex, progress.fileCount, progress.currentFile)
              : t(
                  "正在下载 ({0}/{1}) {2} · {3}",
                  progress.fileIndex,
                  progress.fileCount,
                  progress.currentFile,
                  formatDownloadBytes(progress.fileBytes),
                )
            : t("正在连接镜像源并准备下载…")}
        </p>
      )}
      {statusMessage && <p className="model-download-status" role="status">{statusMessage}</p>}
      {errorMessage && <p role="alert">{errorMessage}</p>}
      {failedUrl && <p role="alert">{t("无法打开浏览器，请复制网址访问：{0}", failedUrl)}</p>}
    </div>
  );
}
