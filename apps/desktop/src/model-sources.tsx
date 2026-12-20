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

type ModelMirror = "huggingface" | "modelscope";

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

function estimateProgressPercent(progress: ModelDownloadProgressEvent | null): number | null {
  if (!progress || progress.fileCount <= 0) return null;
  const completedFiles = Math.max(0, progress.fileIndex - 1);
  const currentWeight =
    progress.phase === "completed" || progress.phase === "verified"
      ? 1
      : progress.phase === "verifying"
        ? 0.85
        : 0.45;
  return Math.min(100, Math.max(4, Math.round(((completedFiles + currentWeight) / progress.fileCount) * 100)));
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
  const [mirror, setMirror] = useState<ModelMirror>("huggingface");
  const [failedUrl, setFailedUrl] = useState("");
  const [activeModelId, setActiveModelId] = useState<string | null>(null);
  const [progress, setProgress] = useState<ModelDownloadProgressEvent | null>(null);
  const [statusMessage, setStatusMessage] = useState<string | null>(null);
  const [errorMessage, setErrorMessage] = useState<string | null>(null);
  const sources = kind === "tagger" ? tagger : semantic;
  const interactive = Boolean(onDownloaded);

  useEffect(() => {
    if (!interactive) return;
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
  }, [interactive, sources]);

  const startDownload = async (entry: ModelEntry) => {
    if (disabled || activeModelId) return;
    setActiveModelId(entry.id);
    setProgress(null);
    setErrorMessage(null);
    setStatusMessage(null);
    try {
      const result = await downloadModelPackage(entry.id, mirror);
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

  const openRepo = (url: string) => {
    setFailedUrl("");
    void openUrl(url).catch(() => setFailedUrl(url));
  };

  const progressPercent = estimateProgressPercent(progress);

  return (
    <div className={`model-sources${interactive ? " is-downloader" : ""}`}>
      {interactive ? (
        <div className="model-sources-toolbar">
          <span className="model-sources-toolbar-label">{t("下载镜像源")}</span>
          <div className="segmented model-mirror-switch" role="group" aria-label={t("下载镜像源")}>
            <button
              type="button"
              data-mirror="huggingface"
              className={mirror === "huggingface" ? "active" : ""}
              aria-pressed={mirror === "huggingface"}
              disabled={activeModelId !== null}
              onClick={() => setMirror("huggingface")}
            >
              Hugging Face
            </button>
            <button
              type="button"
              data-mirror="modelscope"
              className={mirror === "modelscope" ? "active" : ""}
              aria-pressed={mirror === "modelscope"}
              disabled={activeModelId !== null}
              onClick={() => setMirror("modelscope")}
            >
              ModelScope
            </button>
          </div>
        </div>
      ) : null}

      {!interactive ? (
        <p className="model-sources-note">
          {t("若无法访问 Hugging Face，可从 ModelScope 下载。请从同一仓库的同一版本获取所需文件。")}
        </p>
      ) : null}
      {kind === "semantic" && !interactive ? (
        <p className="model-sources-note">
          {t("保留仓库目录名和 onnx/ 子目录，导入时选择仓库根目录。下载 vision_model.onnx 和 text_model.onnx，So400m 请改用 text_model_int8.onnx。tokenizer.json 放在根目录。原版 SigLIP 与 SigLIP 2 不可混用，不能直接导入 .safetensors。")}
        </p>
      ) : null}

      <div className="model-sources-list">
        {sources.map((entry) => {
          const downloadingThis = activeModelId === entry.id;
          const repoSlug = mirror === "modelscope" ? entry.ms : entry.hf;
          return (
            <div key={entry.id} className={`model-source-links${downloadingThis ? " is-downloading" : ""}`}>
              <div className="model-source-info">
                <strong>{entry.name}</strong>
                {interactive ? (
                  <span className="model-source-repo" title={repoSlug}>
                    {repoSlug}
                  </span>
                ) : null}
              </div>

              <div className="model-source-actions">
                <div className="model-source-ext-links">
                  <a
                    href={`https://huggingface.co/${entry.hf}`}
                    aria-label={`${entry.name} (Hugging Face)`}
                    onClick={(event) => {
                      event.preventDefault();
                      openRepo(`https://huggingface.co/${entry.hf}`);
                    }}
                  >
                    <ExternalLink size={12} aria-hidden="true" /> HF
                  </a>
                  <a
                    href={`https://modelscope.cn/models/${entry.ms}`}
                    aria-label={`${entry.name} (ModelScope)`}
                    onClick={(event) => {
                      event.preventDefault();
                      openRepo(`https://modelscope.cn/models/${entry.ms}`);
                    }}
                  >
                    <ExternalLink size={12} aria-hidden="true" /> MS
                  </a>
                </div>

                {interactive ? (
                  downloadingThis ? (
                    <button
                      type="button"
                      className="secondary compact icon-text model-download-btn"
                      onClick={() => void cancelModelDownload()}
                    >
                      <X size={13} />
                      <span>{t("取消")}</span>
                    </button>
                  ) : (
                    <button
                      type="button"
                      className="secondary compact icon-text model-download-btn"
                      disabled={disabled || activeModelId !== null}
                      onClick={() => void startDownload(entry)}
                    >
                      <Download size={13} />
                      <span>{t("下载")}</span>
                    </button>
                  )
                ) : null}
              </div>

              {downloadingThis ? (
                <div className="model-download-progress" role="status" aria-live="polite">
                  <div className="model-download-progress-meta">
                    <span>
                      {progress
                        ? progress.phase === "verifying"
                          ? t("正在校验 ({0}/{1}) {2}…", progress.fileIndex, progress.fileCount, progress.currentFile)
                          : t(
                              "正在下载 ({0}/{1}) {2}（{3}）",
                              progress.fileIndex,
                              progress.fileCount,
                              progress.currentFile,
                              formatDownloadBytes(progress.fileBytes),
                            )
                        : t("正在连接镜像源并准备下载…")}
                    </span>
                    {progressPercent !== null ? <span>{progressPercent}%</span> : null}
                  </div>
                  <div
                    className={`model-download-progress-track${progressPercent === null ? " is-indeterminate" : ""}`}
                    role="progressbar"
                    aria-label={t("模型下载进度")}
                    aria-valuemin={0}
                    aria-valuemax={100}
                    aria-valuenow={progressPercent ?? undefined}
                  >
                    <span
                      className="model-download-progress-fill"
                      style={progressPercent !== null ? { width: `${progressPercent}%` } : undefined}
                    />
                  </div>
                </div>
              ) : null}
            </div>
          );
        })}
      </div>

      {statusMessage ? (
        <p className="model-download-status" role="status">
          {statusMessage}
        </p>
      ) : null}
      {errorMessage ? <p className="model-download-error" role="alert">{errorMessage}</p> : null}
      {failedUrl ? (
        <p className="model-download-error" role="alert">
          {t("无法打开浏览器，请复制网址访问：{0}", failedUrl)}
        </p>
      ) : null}
    </div>
  );
}
