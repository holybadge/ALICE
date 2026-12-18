import { useState } from "react";
import { useUiText } from "./ui-text";
import { setDesktopPreferences, useDesktopPreferences } from "./preferences";
import ModelSources from "./model-sources";
import SettingsHelp from "./settings-help";
import {
  Download,
  Languages,
  Check,
  CircleCheck,
  Cpu,
  FolderArchive,
  FolderInput,
  Gauge,
  Image as ImageIcon,
  PackagePlus,
  Palette,
  RefreshCw,
  RotateCcw,
  Sparkles,
  TriangleAlert,
} from "lucide-react";
import type {
  AccentPalette,
  Collection,
  ColorScheme,
  Health,
  InstalledModel,
  ThumbnailProfile,
  WindowsMlStatusResponse,
} from "./app-types";
import type { InferenceRuntimeStatus } from "./backend";
import SettingsPreferences, { SettingsDiagnostics } from "./settings-preferences";
import SettingsBackupSection from "./settings-backup-section";
import SettingsSemanticSection from "./settings-semantic-section";
import SettingsAboutSection from "./settings-about-section";
import CudaSetupGuide from "./cuda-setup-guide";

interface BackendStatus {
  id: string;
  name: string;
  hardwareAccelerated: boolean;
  available: boolean;
  reason?: string;
}

export type CudaRuntimeAction = "pick-dir" | "pick-archive" | "bundled" | { path: string };

const ACCENT_PALETTES: ReadonlyArray<{ value: AccentPalette; label: string }> = [
  { value: "gold", label: "金色" },
  { value: "red", label: "红色" },
  { value: "pink", label: "粉色" },
  { value: "blue", label: "蓝色" },
  { value: "white", label: "白色" },
  { value: "green", label: "绿色" },
];

export default function SettingsPage({
  colorScheme,
  accentPalette,
  thumbnailProfile,
  health,
  connectionError,
  backendWarning,
  backendReport,
  inferenceOptions,
  availableInferenceBackends,
  unavailableHardwareBackends,
  hardwareAccelerationAvailable,
  inferenceBackend,
  selectedModel,
  inferenceRuntime,
  windowsMlStatus,
  configuringRuntime,
  installingWindowsMl,
  busy,
  models,
  collections,
  diagnosticsReport,
  onColorSchemeChange,
  onAccentPaletteChange,
  onThumbnailProfileChange,
  onInferenceBackendChange,
  onConfigureCudaRuntime,
  onRestartBackend,
  onInstallWindowsMlProviders,
  onInstallModel,
  indexingActive,
  onIndexCreated,
  onSemanticModelsChanged,
}: {
  colorScheme: ColorScheme;
  accentPalette: AccentPalette;
  thumbnailProfile: ThumbnailProfile;
  health: Health | null;
  connectionError: string | null;
  backendWarning: boolean;
  backendReport: BackendStatus[] | undefined;
  inferenceOptions: BackendStatus[];
  availableInferenceBackends: BackendStatus[];
  unavailableHardwareBackends: BackendStatus[];
  hardwareAccelerationAvailable: boolean;
  inferenceBackend: string;
  selectedModel: InstalledModel | undefined;
  inferenceRuntime: InferenceRuntimeStatus | null;
  windowsMlStatus?: WindowsMlStatusResponse | null;
  configuringRuntime: boolean;
  installingWindowsMl?: boolean;
  busy: boolean;
  models: InstalledModel[];
  collections: Collection[];
  diagnosticsReport: string;
  onColorSchemeChange: (scheme: ColorScheme) => void;
  onAccentPaletteChange: (palette: AccentPalette) => void;
  onThumbnailProfileChange: (profile: ThumbnailProfile) => void;
  onInferenceBackendChange: (backend: string) => void;
  onConfigureCudaRuntime: (action: CudaRuntimeAction) => Promise<void>;
  onRestartBackend: () => Promise<void>;
  onInstallWindowsMlProviders?: () => Promise<void>;
  onInstallModel: (presetDirectory?: string) => Promise<void>;
  indexingActive: boolean;
  onIndexCreated: () => void;
  onSemanticModelsChanged?: () => void;
}) {
  const t = useUiText();
  const { uiLanguage } = useDesktopPreferences();
  const [showTaggerDownloader, setShowTaggerDownloader] = useState(false);
  const hostProbe = inferenceRuntime?.hostProbe;
  const isWindowsMlMode = Boolean(
    windowsMlStatus?.supported || inferenceRuntime?.platform === "windows",
  );
  const windowsMlCatalogProviders = windowsMlStatus?.catalogProviders ?? [];
  const downloadableWinMlProviders = windowsMlCatalogProviders.filter(
    (provider) =>
      provider.certification !== "uncertified" &&
      (provider.readyState === "notPresent" || provider.readyState === "notReady"),
  );
  const activeHardwareNames = availableInferenceBackends
    .filter((backend) => backend.hardwareAccelerated && backend.available)
    .map((backend) => backend.name);
  const discoveredDir =
    inferenceRuntime && !inferenceRuntime.active && !hardwareAccelerationAvailable
      ? hostProbe?.discoveredRuntimeDirs?.[0] ?? null
      : null;

  const activePaletteLabel =
    ACCENT_PALETTES.find((item) => item.value === accentPalette)?.label ?? t("金色");

  const accelerationBadge = (() => {
    if (configuringRuntime || installingWindowsMl) return { tone: "busy", label: t("配置中…") };
    if (!isWindowsMlMode && inferenceRuntime?.restartRequired) return { tone: "warn", label: t("待热重载") };
    if (hardwareAccelerationAvailable) return { tone: "ready", label: t("GPU 已就绪") };
    if (backendReport === undefined && !inferenceRuntime?.supported) {
      return { tone: "neutral", label: t("未报告") };
    }
    return { tone: "neutral", label: t("CPU 模式") };
  })();

  const accelerationSummary = (() => {
    if (installingWindowsMl) return t("正在安装 Windows ML 组件…");
    if (configuringRuntime) return t("正在验证并加载运行库…");
    if (!isWindowsMlMode && inferenceRuntime?.restartRequired) return t("运行库配置已更新");
    if (hardwareAccelerationAvailable) return t("可用后端：{0}", activeHardwareNames.join(t("、")));
    if (isWindowsMlMode) return t("Windows ML 未检测到可用加速设备");
    if (backendReport === undefined) return t("等待后端报告");
    return null;
  })();

  const runtimeSourceHint = (() => {
    if (!inferenceRuntime?.supported) return null;
    if (inferenceRuntime.active) return t("已启用本地 CUDA");
    if (inferenceRuntime.configured && !inferenceRuntime.error) {
      return t("已配置，等待热重载");
    }
    if (discoveredDir) return t("已发现本机运行库");
    if (inferenceRuntime.configured) return t("已保存的 CUDA 运行库未能激活，请重新导入或恢复 CPU");
    return t("内置 CPU 运行库");
  })();

  const savedBackendUnavailable =
    inferenceBackend !== "auto" &&
    !inferenceOptions.some((backend) => backend.id === inferenceBackend && backend.available);

  const showProbeStrip = Boolean(
    (hostProbe && (hostProbe.detectedGpu || inferenceRuntime?.platform === "linux")) ||
      (isWindowsMlMode && windowsMlCatalogProviders.length > 0),
  );

  return (
    <main className="section-page settings-page">
      <header className="section-header"><h1>{t("应用设置")}</h1></header>

      <section className="settings-group" aria-labelledby="appearance-settings-title">
        <h2 id="appearance-settings-title">{t("外观")}</h2>

        <div className="setting-row">
          <span className="setting-icon"><Languages size={19} /></span>
          <div className="setting-copy">
            <strong>{t("界面语言")}</strong>
          </div>
          <div className="segmented ui-language" role="group" aria-label={t("界面语言")}>
            {(["zh-CN", "en"] as const).map((language) => (
              <button type="button" key={language} lang={language}
                className={uiLanguage === language ? "active" : ""}
                aria-pressed={uiLanguage === language}
                onClick={() => setDesktopPreferences({ uiLanguage: language })}>
                {language === "en" ? t("English（实验性）") : "简体中文"}
              </button>
            ))}
          </div>
        </div>

        <div className="setting-row">
          <span className="setting-icon"><Palette size={19} /></span>
          <div className="setting-copy">
            <strong>{t("明暗模式")}</strong>
          </div>
          <div className="segmented theme-segment" role="group" aria-label={t("明暗模式")}>
            <button
              type="button"
              className={colorScheme === "light" ? "active" : ""}
              aria-pressed={colorScheme === "light"}
              onClick={() => onColorSchemeChange("light")}
            >
              {t("浅色")}
            </button>
            <button
              type="button"
              className={colorScheme === "dark" ? "active" : ""}
              aria-pressed={colorScheme === "dark"}
              onClick={() => onColorSchemeChange("dark")}
            >
              {t("深色")}
            </button>
          </div>
        </div>

        <div className="setting-row palette-setting-row">
          <span className="setting-icon palette-preview" data-palette={accentPalette} aria-hidden="true" />
          <div className="setting-copy">
            <div className="setting-title">
              <strong>{t("主题色")}</strong>
              <span className="setting-badge">{t(activePaletteLabel)}</span>
            </div>
          </div>
          <div className="palette-options" role="group" aria-label={t("主题色")}>
            {ACCENT_PALETTES.map(({ value, label }) => {
              const active = accentPalette === value;
              return (
                <button
                  key={value}
                  type="button"
                  className={active ? "active" : ""}
                  data-palette={value}
                  aria-pressed={active}
                  onClick={() => onAccentPaletteChange(value)}
                >
                  <span className="palette-swatch" aria-hidden="true">
                    {active ? <Check size={12} strokeWidth={2.8} /> : null}
                  </span>
                  <span className="palette-label">{t(label)}</span>
                </button>
              );
            })}
          </div>
        </div>

        <div className="setting-row">
          <span className="setting-icon"><ImageIcon size={19} /></span>
          <div className="setting-copy">
            <strong>{t("缩略图质量")}</strong>
          </div>
          <div className="segmented thumbnail-profile-segment" role="group" aria-label={t("缩略图质量")}>
            <button
              type="button"
              className={thumbnailProfile === "economy" ? "active" : ""}
              aria-pressed={thumbnailProfile === "economy"}
              onClick={() => onThumbnailProfileChange("economy")}
            >
              {t("低耗")}
            </button>
            <button
              type="button"
              className={thumbnailProfile === "balanced" ? "active" : ""}
              aria-pressed={thumbnailProfile === "balanced"}
              onClick={() => onThumbnailProfileChange("balanced")}
            >
              {t("均衡")}
            </button>
            <button
              type="button"
              className={thumbnailProfile === "quality" ? "active" : ""}
              aria-pressed={thumbnailProfile === "quality"}
              onClick={() => onThumbnailProfileChange("quality")}
            >
              {t("高画质")}
            </button>
          </div>
        </div>
      </section>

      <SettingsPreferences collections={collections} />

      <section className="settings-group" aria-labelledby="runtime-settings-title">
        <h2 id="runtime-settings-title">{t("本地服务与 AI 加速")}</h2>

        <div className="setting-row">
          <span className="setting-icon"><Cpu size={19} /></span>
          <div className="setting-copy">
            <div className="setting-title">
              <strong>{t("本地后端")}</strong>
              {health && <>
                <span className="setting-badge">API {health.apiVersion}</span>
                <span className="setting-badge">{t("数据库 v{0}", health.catalogSchemaVersion)}</span>
              </>}
            </div>
            {!health && connectionError && <span role="alert">{connectionError}</span>}
          </div>
          <span role="status" className={`service-state ${backendWarning || connectionError ? "warning" : ""}`}>
            {backendWarning || connectionError ? <TriangleAlert size={15} /> : health ? <CircleCheck size={15} /> : null}
            {health
              ? health.status === "degraded"
                ? t("降级运行")
                : t("正常")
              : connectionError
                ? t("连接失败")
                : t("连接中")}
          </span>
        </div>

        <div className="setting-row ai-acceleration-row">
          <div className="ai-accel-card">
            <header className="ai-accel-header">
              <span className="setting-icon"><Gauge size={19} /></span>
              <div className="setting-copy">
                <strong>{t("AI 加速")}</strong>
                {accelerationSummary && <span role="status">{accelerationSummary}</span>}
              </div>
              <span className={`ai-status-pill ${accelerationBadge.tone}`}>
                {accelerationBadge.tone === "ready" ? <CircleCheck size={13} /> : null}
                {accelerationBadge.tone === "warn" ? <TriangleAlert size={13} /> : null}
                {accelerationBadge.label}
              </span>
            </header>

            {showProbeStrip ? (
              <div className="host-probe-chips" aria-label={t("本机硬件与运行库探测")}>
                {hostProbe?.detectedGpu ? (
                  <span className="host-probe-chip ok">
                    <i className="probe-dot" aria-hidden="true" />
                    {hostProbe.detectedGpu}
                  </span>
                ) : !isWindowsMlMode ? (
                  <span className="host-probe-chip muted">
                    <i className="probe-dot" aria-hidden="true" />
                    {t("未检测到 NVIDIA GPU")}
                  </span>
                ) : null}
                {hostProbe?.driverVersion ? (
                  <span className="host-probe-chip ok">
                    <i className="probe-dot" aria-hidden="true" />
                    {t("驱动 {0}", hostProbe.driverVersion)}
                  </span>
                ) : null}
                {isWindowsMlMode
                  ? windowsMlCatalogProviders.map((provider) => {
                      const ready = provider.readyState === "ready";
                      const stateLabel =
                        provider.readyState === "ready"
                          ? t("已就绪")
                          : provider.readyState === "notReady"
                            ? t("待激活")
                            : provider.readyState === "notPresent"
                              ? t("可下载")
                              : t("未知");
                      return (
                        <span
                          key={provider.name}
                          className={`host-probe-chip ${ready ? "ok" : "warn"}`}
                          title={provider.error ?? `${provider.name} ${provider.version}`}
                        >
                          <i className="probe-dot" aria-hidden="true" />
                          <span>{provider.name.replace(/ExecutionProvider$/, "")}</span>
                          <em className="probe-state">{stateLabel}</em>
                        </span>
                      );
                    })
                  : null}
                {inferenceRuntime?.platform === "linux" && hostProbe ? (
                  <>
                    <span className={`host-probe-chip ${hostProbe.systemCudaFound ? "ok" : "warn"}`}>
                      <i className="probe-dot" aria-hidden="true" />
                      {hostProbe.systemCudaFound ? t("系统 CUDA 已就绪") : t("系统 CUDA 未检测到")}
                    </span>
                    <span className={`host-probe-chip ${hostProbe.systemCudnnFound ? "ok" : "warn"}`}>
                      <i className="probe-dot" aria-hidden="true" />
                      {hostProbe.systemCudnnFound ? t("cuDNN 9 已就绪") : t("cuDNN 9 未检测到")}
                    </span>
                  </>
                ) : null}
              </div>
            ) : null}

            {(!isWindowsMlMode && inferenceRuntime?.error) || windowsMlStatus?.error || savedBackendUnavailable ? (
              <div className="ai-alert-stack">
                {!isWindowsMlMode && inferenceRuntime?.error ? (
                  <div className="ai-alert" role="alert">
                    <TriangleAlert size={15} aria-hidden="true" />
                    <span>{inferenceRuntime.error}</span>
                  </div>
                ) : null}
                {windowsMlStatus?.error ? (
                  <div className="ai-alert" role="alert">
                    <TriangleAlert size={15} aria-hidden="true" />
                    <span>{windowsMlStatus.error}</span>
                  </div>
                ) : null}
                {savedBackendUnavailable ? (
                  <div className="ai-alert" role="alert">
                    <TriangleAlert size={15} aria-hidden="true" />
                    <span>{t("已保存的“{0}”当前不可用，创建任务时会阻止提交。", inferenceBackend)}</span>
                  </div>
                ) : null}
              </div>
            ) : null}

            <div className="ai-control-panel">
              <div className="ai-control-row">
                <div className="ai-control-meta">
                  <strong>{t("推理模式")}</strong>
                </div>
                <div className="backend-options" role="group" aria-label={t("推理后端")}>
                  <button
                    type="button"
                    className={inferenceBackend === "auto" ? "active" : ""}
                    aria-pressed={inferenceBackend === "auto"}
                    onClick={() => onInferenceBackendChange("auto")}
                  >
                    {t("自动")}
                  </button>
                  {inferenceOptions.map((backend) => {
                    const modelSupports =
                      !selectedModel ||
                      selectedModel.backendPreference.length === 0 ||
                      selectedModel.backendPreference.includes(backend.id);
                    const disabled = !backend.available || !modelSupports;
                    const disabledReason = !backend.available
                      ? backend.reason
                        ? t("不可用：{0}", backend.reason)
                        : t("不可用")
                      : !modelSupports
                        ? t("当前模型不支持")
                        : undefined;
                    return (
                      <button
                        type="button"
                        key={backend.id}
                        className={inferenceBackend === backend.id ? "active" : ""}
                        aria-pressed={inferenceBackend === backend.id}
                        disabled={disabled}
                        title={disabledReason}
                        onClick={() => onInferenceBackendChange(backend.id)}
                      >
                        {backend.name}
                      </button>
                    );
                  })}
                </div>
              </div>

              {isWindowsMlMode ? (
                <div className="ai-control-row">
                  <div className="ai-control-meta">
                    <strong>{t("Windows ML 组件")}</strong>
                    <div className="setting-title">
                      <span className="setting-badge">{windowsMlStatus?.supported ? windowsMlStatus.summary : t("已启用 Windows ML")}</span>
                      {installingWindowsMl ? (
                        <span role="status">{t("正在后台获取组件，可能需要几分钟。可以继续浏览图库。")}</span>
                      ) : downloadableWinMlProviders.length > 0 && (
                        <span className="setting-badge">{t("可安装 {0} 个组件", downloadableWinMlProviders.length)}</span>
                      )}
                    </div>
                    {windowsMlStatus?.supported && onInstallWindowsMlProviders && (
                      <span>{t("检查或安装时，Windows ML 可能联网下载厂商组件。请先阅读下方「支持的执行提供程序（EP）」中的各厂商许可。")}</span>
                    )}
                  </div>
                  {windowsMlStatus?.supported && onInstallWindowsMlProviders ? (
                    <div className="ai-runtime-actions" role="group" aria-label={t("Windows ML 加速组件")}>
                      <button
                        type="button"
                        className={
                          downloadableWinMlProviders.length > 0
                            ? "ai-primary-action icon-text"
                            : "secondary icon-text"
                        }
                        aria-busy={installingWindowsMl || undefined}
                        disabled={Boolean(installingWindowsMl) || busy}
                        onClick={() => void onInstallWindowsMlProviders()}
                      >
                        {installingWindowsMl ? (
                          <><RefreshCw className="is-spinning" size={14} />{t("正在安装组件…")}</>
                        ) : downloadableWinMlProviders.length > 0 ? (
                          <><Sparkles size={14} />{t("安装厂商加速组件")}</>
                        ) : (
                          <><RefreshCw size={14} />{t("检查加速组件")}</>
                        )}
                      </button>
                    </div>
                  ) : null}
                </div>
              ) : inferenceRuntime?.supported ? (
                <div className="ai-control-row">
                  <div className="ai-control-meta">
                    <strong>{t("CUDA 运行库")}</strong>
                    <span className="setting-badge" title={discoveredDir ?? undefined}>{runtimeSourceHint}</span>
                  </div>
                  <div className="ai-runtime-actions" role="group" aria-label={t("CUDA 组件配置")}>
                    {inferenceRuntime.restartRequired ? (
                      <button
                        type="button"
                        className="ai-primary-action icon-text"
                        disabled={configuringRuntime || busy}
                        onClick={() => void onRestartBackend()}
                      >
                        <RefreshCw size={14} />{t("热重载服务")}
                      </button>
                    ) : null}
                    {discoveredDir ? (
                      <button
                        type="button"
                        className="ai-primary-action icon-text"
                        disabled={configuringRuntime || busy}
                        title={t("使用已检测到的组件目录：{0}", discoveredDir)}
                        onClick={() => void onConfigureCudaRuntime({ path: discoveredDir })}
                      >
                        <Sparkles size={14} />{t("一键启用本地 CUDA")}
                      </button>
                    ) : null}
                    <button
                      type="button"
                      className="secondary icon-text"
                      disabled={configuringRuntime || busy}
                      onClick={() => void onConfigureCudaRuntime("pick-dir")}
                    >
                      <FolderInput size={14} />{t("导入目录")}
                    </button>
                    <button
                      type="button"
                      className="secondary icon-text"
                      disabled={configuringRuntime || busy}
                      onClick={() => void onConfigureCudaRuntime("pick-archive")}
                    >
                      <FolderArchive size={14} />{t("导入压缩包")}
                    </button>
                    {inferenceRuntime.configured || inferenceRuntime.active ? (
                      <button
                        type="button"
                        className="secondary icon-text ai-restore-action"
                        disabled={configuringRuntime || busy}
                        onClick={() => void onConfigureCudaRuntime("bundled")}
                      >
                        <RotateCcw size={14} />{t("恢复 CPU 运行库")}
                      </button>
                    ) : null}
                  </div>
                </div>
              ) : null}
            </div>

            {inferenceRuntime || (unavailableHardwareBackends.length > 0 && !hardwareAccelerationAvailable) ? (
              <footer className="ai-accel-footer">
                {inferenceRuntime || windowsMlStatus?.supported ? (
                  <CudaSetupGuide
                    platform={windowsMlStatus?.supported ? "windows" : (inferenceRuntime?.platform ?? "linux")}
                    supported={Boolean(windowsMlStatus?.supported || inferenceRuntime?.supported)}
                    hostProbe={hostProbe}
                    windowsMlMode={isWindowsMlMode}
                  />
                ) : null}
                {unavailableHardwareBackends.length > 0 && !hardwareAccelerationAvailable ? (
                  <SettingsHelp className="ai-disclosure" label={t("查看不可用后端原因")} showLabel>
                    <ul>
                      {unavailableHardwareBackends.map((backend) => (
                        <li key={backend.id}>
                          <strong>{backend.name}</strong>{t("：{0}", backend.reason ?? t("未提供原因"))}
                        </li>
                      ))}
                    </ul>
                  </SettingsHelp>
                ) : null}
              </footer>
            ) : null}
          </div>
        </div>
      </section>

      <section className="settings-group model-settings" aria-labelledby="model-settings-title">
        <h2 id="model-settings-title">{t("本地模型")}</h2>
        <div className="setting-row">
          <span className="setting-icon"><PackagePlus size={19} /></span>
          <div className="setting-copy">
            <div className="setting-title">
              <strong>{t("自动打标")}</strong>
              <span className="setting-badge">{t("已安装 {0} 个", models.length)}</span>
              <SettingsHelp label={t("打标模型目录要求")}>
                <p>{t("打标模型为图片生成标签。选择包含 model.onnx 和 selected_tags.csv 的目录，导入后自动加载。")}</p>
                <ModelSources kind="tagger" />
              </SettingsHelp>
            </div>
            {models.length > 0 && <div className="setting-title">
              {models.map((model) => <span className="setting-badge" key={`${model.modelId}:${model.revision}`}>{model.modelId}</span>)}
            </div>}
          </div>
          <div className="setting-inline-actions">
            <button
              type="button"
              className="secondary icon-text"
              disabled={busy}
              aria-expanded={showTaggerDownloader}
              onClick={() => setShowTaggerDownloader((open) => !open)}
            >
              <Download size={15} />{t("在线下载")}
            </button>
            <button type="button" className="secondary icon-text" disabled={busy} onClick={() => void onInstallModel()}>
              <PackagePlus size={15} />{t("导入打标模型")}
            </button>
          </div>
        </div>
        {showTaggerDownloader ? (
          <div className="settings-downloader-drawer">
            <ModelSources
              kind="tagger"
              disabled={busy}
              onDownloaded={(result) => onInstallModel(result.directory)}
            />
          </div>
        ) : null}
        {health?.capabilities?.includes("embeddings.semantic.v1") ? (
          <SettingsSemanticSection
            busy={busy}
            inferenceBackend={inferenceBackend}
            indexingActive={indexingActive}
            onIndexCreated={onIndexCreated}
            onModelsChanged={onSemanticModelsChanged}
          />
        ) : null}
      </section>

      <SettingsBackupSection busy={busy} />

      <SettingsDiagnostics report={diagnosticsReport} />

      <SettingsAboutSection />
    </main>
  );
}
