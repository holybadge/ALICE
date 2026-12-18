import { useCallback, useEffect, useState } from "react";
import { Database, Download, PackagePlus, RefreshCw, Sparkles, Trash2 } from "lucide-react";
import { callBackend, type JsonObject, type ModelDownloadResult } from "./backend";
import ChoiceMenu from "./choice-menu";
import ModelSources from "./model-sources";
import { buildSemanticIndex, importSemanticModel, installSemanticModelFromDirectory } from "./semantic-models";
import SettingsHelp from "./settings-help";
import { useUiText } from "./ui-text";

interface EmbeddingModelEntry {
  modelId: string;
  modelRevision: string;
  displayName?: string;
  dimension: number;
  quantization?: string;
  dtype?: string;
  imageCount: number;
  totalCatalogImages?: number;
  updatedAt: number;
  installed?: boolean;
  supportsTextSearch?: boolean;
  supportsImageSearch?: boolean;
}

interface EmbeddingModelsResponse extends JsonObject {
  models: EmbeddingModelEntry[];
  totalCatalogImages?: number;
}

interface Props {
  busy: boolean;
  inferenceBackend: string;
  indexingActive: boolean;
  onIndexCreated: () => void;
  onModelsChanged?: () => void;
}

const PRESET_OPTIONS = [
  { value: "auto", label: "自动识别" },
  { value: "siglip2", label: "SigLIP 2（多语言推荐）" },
  { value: "siglip", label: "SigLIP（多语言）" },
  { value: "clip", label: "CLIP（英文 / 224px）" },
];

export default function SettingsSemanticSection({
  busy,
  inferenceBackend,
  indexingActive,
  onIndexCreated,
  onModelsChanged,
}: Props) {
  const t = useUiText();
  const [models, setModels] = useState<EmbeddingModelEntry[]>([]);
  const [totalCatalogImages, setTotalCatalogImages] = useState(0);
  const [preset, setPreset] = useState("auto");
  const [loading, setLoading] = useState(false);
  const [actionBusy, setActionBusy] = useState(false);
  const [pendingDeleteKey, setPendingDeleteKey] = useState<string | null>(null);
  const [statusMessage, setStatusMessage] = useState<string | null>(null);
  const [errorMessage, setErrorMessage] = useState<string | null>(null);
  const [showDownloader, setShowDownloader] = useState(false);

  const loadModels = useCallback(async () => {
    setErrorMessage(null);
    setLoading(true);
    try {
      const response = await callBackend<EmbeddingModelsResponse>(
        "embeddings.models.list",
        {},
      );
      setModels(response.models ?? []);
      setTotalCatalogImages(response.totalCatalogImages ?? 0);
    } catch (reason) {
      setErrorMessage(reason instanceof Error ? reason.message : String(reason));
    } finally {
      setLoading(false);
    }
  }, []);

  useEffect(() => {
    void loadModels();
  }, [indexingActive, loadModels]);

  const handleInstallSemanticModel = async () => {
    if (busy || actionBusy) return;
    setErrorMessage(null);
    setStatusMessage(null);
    setActionBusy(true);
    try {
      const installed = await importSemanticModel(preset, t("选择语义模型目录（SigLIP 2 / SigLIP / CLIP）"));
      if (!installed) return;
      const capability = installed.supportsTextSearch ? t("支持自然语言和以图搜图") : t("仅支持以图搜图");
      setStatusMessage(t("已导入 {0}，{1}。请在下方构建索引。", installed.displayName, capability));
      await loadModels();
      onModelsChanged?.();
    } catch (reason) {
      setErrorMessage(reason instanceof Error ? reason.message : String(reason));
    } finally {
      setActionBusy(false);
    }
  };

  const handleDownloadedSemanticModel = async (result: ModelDownloadResult) => {
    setErrorMessage(null);
    setStatusMessage(null);
    setActionBusy(true);
    try {
      const installed = await installSemanticModelFromDirectory(
        result.directory,
        result.semanticPreset ?? preset,
      );
      const capability = installed.supportsTextSearch ? t("支持自然语言和以图搜图") : t("仅支持以图搜图");
      setStatusMessage(t("已下载并导入 {0}，{1}。请在下方构建索引。", installed.displayName, capability));
      await loadModels();
      onModelsChanged?.();
    } catch (reason) {
      setErrorMessage(reason instanceof Error ? reason.message : String(reason));
      throw reason;
    } finally {
      setActionBusy(false);
    }
  };

  const handleBuildIndex = async (model: EmbeddingModelEntry) => {
    if (busy || actionBusy) return;
    setErrorMessage(null);
    setStatusMessage(null);
    setActionBusy(true);
    try {
      const response = await buildSemanticIndex(model, inferenceBackend);
      if (response.missingCount === 0) {
        setStatusMessage(t("模型 {0} 已为全部图片建立向量索引。", model.displayName || model.modelId));
      } else {
        onIndexCreated();
        setStatusMessage(t("已提交语义索引任务，共 {0} 张图片。", response.missingCount.toLocaleString()));
      }
      await loadModels();
    } catch (reason) {
      setErrorMessage(reason instanceof Error ? reason.message : String(reason));
    } finally {
      setActionBusy(false);
    }
  };

  const handleDeleteEmbeddings = async (model: EmbeddingModelEntry) => {
    if (busy || actionBusy) return;
    setErrorMessage(null);
    setStatusMessage(null);
    setActionBusy(true);
    try {
      await callBackend("embeddings.deleteModel", {
        schemaVersion: 1,
        modelId: model.modelId,
        modelRevision: model.modelRevision,
      });
      setPendingDeleteKey(null);
      setStatusMessage(t("已清空 {0} 的向量索引（原图与标签不受影响）。", model.displayName || model.modelId));
      await loadModels();
      onModelsChanged?.();
    } catch (reason) {
      setErrorMessage(reason instanceof Error ? reason.message : String(reason));
    } finally {
      setActionBusy(false);
    }
  };

  const disabled = busy || actionBusy || loading || indexingActive;

  return (
    <div className="semantic-section-block">
      <div className="setting-row semantic-profile-row">
        <span className="setting-icon" aria-hidden="true"><Sparkles size={18} /></span>
        <div className="setting-copy">
          <div className="setting-title">
            <strong>{t("语义搜图")}</strong>
            <span className="setting-badge">
              {loading
                ? t("检查中…")
                : t("已安装 {0} 个", models.filter((model) => model.installed !== false).length)}
            </span>
            <SettingsHelp label={t("语义模型目录要求")}>
              <p>{t("使用文字或参考图找相似图片。选择 SigLIP 2、SigLIP 或 CLIP 目录，导入后需构建索引。")}</p>
              <p>{t("支持含 embedding-manifest.json 的模型包，或含 onnx/vision_model*.onnx 的目录。文字搜图还需 onnx/text_model*.onnx 和 tokenizer.json。")}</p>
              <ModelSources kind="semantic" />
            </SettingsHelp>
          </div>
          <div className="setting-description">
            {t("通过本地向量模型支持自然语言描述搜图与以图搜图。")}
          </div>
        </div>
        <div className="setting-control">
          <div className="semantic-install-controls">
            <ChoiceMenu
              ariaLabel={t("语义模型预设")}
              value={preset}
              disabled={disabled}
              options={PRESET_OPTIONS.map(({ value, label }) => ({ value, label: t(label) }))}
              onChange={setPreset}
            />
            <button
              type="button"
              className="secondary icon-text"
              disabled={disabled}
              aria-expanded={showDownloader}
              onClick={() => setShowDownloader((open) => !open)}
            >
              <Download size={15} />{t("在线下载")}
            </button>
            <button
              type="button"
              className="secondary icon-text"
              disabled={disabled}
              onClick={() => void handleInstallSemanticModel()}
            >
              <PackagePlus size={15} />{t("导入语义模型")}
            </button>
            <button
              type="button"
              className="ghost icon-only"
              aria-label={t("刷新语义模型列表")}
              title={t("刷新语义模型列表")}
              disabled={loading || actionBusy}
              onClick={() => void loadModels()}
            >
              <RefreshCw size={15} className={loading ? "is-spinning" : undefined} />
            </button>
          </div>
        </div>
      </div>

      {showDownloader ? (
        <div className="settings-downloader-drawer">
          <ModelSources
            kind="semantic"
            disabled={disabled}
            onDownloaded={handleDownloadedSemanticModel}
          />
        </div>
      ) : null}

      {indexingActive || statusMessage ? (
        <div className="settings-inline-notice" role="status" aria-live="polite">
          {indexingActive ? t("正在构建语义索引，完成后自动更新。") : statusMessage}
        </div>
      ) : null}
      {errorMessage ? (
        <div className="settings-inline-error" role="alert">
          {errorMessage}
        </div>
      ) : null}

      {models.length > 0 ? (
        <div className="semantic-model-list" aria-label={t("已安装语义模型")}>
          {models.map((model) => {
            const key = `${model.modelId}@${model.modelRevision}`;
            const total = model.totalCatalogImages ?? totalCatalogImages;
            const pct = total > 0 ? Math.round((model.imageCount / total) * 100) : 0;
            const quant = (model.quantization || model.dtype || "fp16").toUpperCase();
            return (
              <div className="semantic-model-item" key={key}>
                <span className="setting-icon" aria-hidden="true"><Database size={17} /></span>
                <div className="setting-copy">
                  <strong>{model.displayName || model.modelId}</strong>
                  <div className="setting-title">
                    <span className="setting-badge" title={model.modelRevision}>
                      {t("版本 {0}", model.modelRevision.slice(0, 12))}
                    </span>
                    {model.dimension > 0 ? (
                      <span className="setting-badge">{t("{0} 维", model.dimension)}</span>
                    ) : null}
                    <span className="setting-badge">{quant}</span>
                    {model.installed === false ? (
                      <span className="setting-badge warning">{t("仅存历史向量，未安装权重")}</span>
                    ) : (
                      <span className="setting-badge">
                        {model.supportsTextSearch ? t("文字和图片") : t("仅图片")}
                      </span>
                    )}
                  </div>
                  <div className="setting-title model-index-status">
                    <span>
                      {t(
                        "已建索引 {0} 张",
                        model.imageCount.toLocaleString() + (total > 0 ? ` / ${total.toLocaleString()}` : ""),
                      )}
                    </span>
                    {total > 0 ? (
                      <>
                        <progress aria-label={t("语义索引覆盖率")} value={model.imageCount} max={total} />
                        <span>{pct}%</span>
                      </>
                    ) : null}
                  </div>
                </div>
                <div className="semantic-model-actions">
                  {model.installed !== false ? (
                    <button
                      type="button"
                      className="secondary compact"
                      disabled={disabled || total === 0}
                      onClick={() => void handleBuildIndex(model)}
                    >
                      {model.imageCount > 0 ? t("增量更新索引") : t("构建语义索引")}
                    </button>
                  ) : null}
                  {pendingDeleteKey === key ? (
                    <>
                      <button
                        type="button"
                        className="danger compact"
                        disabled={disabled}
                        onClick={() => void handleDeleteEmbeddings(model)}
                      >
                        {t("确认清空")}
                      </button>
                      <button
                        type="button"
                        className="ghost compact"
                        disabled={disabled}
                        onClick={() => setPendingDeleteKey(null)}
                      >
                        {t("取消")}
                      </button>
                    </>
                  ) : (
                    <button
                      type="button"
                      className="danger compact icon-text"
                      disabled={disabled || model.imageCount === 0}
                      onClick={() => setPendingDeleteKey(key)}
                    >
                      <Trash2 size={13} />{t("清空向量")}
                    </button>
                  )}
                </div>
              </div>
            );
          })}
        </div>
      ) : null}
    </div>
  );
}
