import { useState } from "react";
import {
  Cpu,
  Download,
  FolderArchive,
  FolderInput,
  Gauge,
  PackagePlus,
  RefreshCw,
  RotateCcw,
  Sparkles,
  TriangleAlert,
} from "lucide-react";
import CudaSetupGuide from "../cuda-setup-guide";
import ModelSources from "../model-sources";
import SettingsHelp from "../settings-help";
import SettingsSemanticSection from "../settings-semantic-section";
import { useUiText } from "../ui-text";
import { SettingsBanner, SettingsCard, SettingsRow } from "./settings-primitives";
import type { SettingsPageProps } from "./types";

export default function AiModelsPanel({
  health,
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
  onInferenceBackendChange,
  onConfigureCudaRuntime,
  onRestartBackend,
  onInstallWindowsMlProviders,
  onInstallModel,
  indexingActive,
  onIndexCreated,
  onSemanticModelsChanged,
  visibleItems,
}: Pick<
  SettingsPageProps,
  | "health"
  | "backendReport"
  | "inferenceOptions"
  | "availableInferenceBackends"
  | "unavailableHardwareBackends"
  | "hardwareAccelerationAvailable"
  | "inferenceBackend"
  | "selectedModel"
  | "inferenceRuntime"
  | "windowsMlStatus"
  | "configuringRuntime"
  | "installingWindowsMl"
  | "busy"
  | "models"
  | "onInferenceBackendChange"
  | "onConfigureCudaRuntime"
  | "onRestartBackend"
  | "onInstallWindowsMlProviders"
  | "onInstallModel"
  | "indexingActive"
  | "onIndexCreated"
  | "onSemanticModelsChanged"
> & {
  visibleItems?: Set<string>;
}) {
  const t = useUiText();
  const [showTaggerDownloader, setShowTaggerDownloader] = useState(false);

  const show = (id: string) => !visibleItems || visibleItems.has(id);
  const showAcceleration = show("ai.acceleration");
  const showTagger = show("ai.tagger");
  const showSemantic =
    show("ai.semantic") && Boolean(health?.capabilities?.includes("embeddings.semantic.v1"));
  const showModelsCard = showTagger || showSemantic;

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
    return t("当前使用 CPU 执行本地推理，可按需启用 GPU 加速。");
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
    <div className="settings-panel-stack">
      {showAcceleration ? (
        <SettingsCard title={t("AI 加速")} titleId="ai-accel-title">
          <div className="ai-accel-card">
            <header className="ai-accel-header">
              <span className={`setting-icon ai-accel-icon tone-${accelerationBadge.tone}`} aria-hidden="true">
                <Gauge size={19} />
              </span>
              <div className="ai-accel-heading">
                <strong>{t("本地推理加速")}</strong>
                {accelerationSummary ? <span className="ai-accel-summary">{accelerationSummary}</span> : null}
              </div>
              <span className={`ai-status-pill tone-${accelerationBadge.tone}`} role="status">
                {accelerationBadge.label}
              </span>
            </header>

            {showProbeStrip ? (
              <div className="host-probe-chips" aria-label={t("本机硬件与运行库探测")}>
                <span className={`probe-chip ${hostProbe?.detectedGpu ? "is-ok" : "is-muted"}`}>
                  {hostProbe?.detectedGpu ? hostProbe.detectedGpu : t("未检测到 NVIDIA GPU")}
                </span>
                {hostProbe?.driverVersion ? (
                  <span className="probe-chip is-muted">{t("驱动 {0}", hostProbe.driverVersion)}</span>
                ) : null}
                {isWindowsMlMode ? (
                  windowsMlCatalogProviders.map((provider) => {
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
                        className={`probe-chip ${ready ? "is-ok" : "is-muted"}`}
                        title={`${provider.name} · ${provider.readyState}`}
                      >
                        {provider.name} · {stateLabel}
                      </span>
                    );
                  })
                ) : inferenceRuntime?.platform === "linux" && hostProbe ? (
                  <>
                    <span className={`probe-chip ${hostProbe.systemCudaFound ? "is-ok" : "is-muted"}`}>
                      {hostProbe.systemCudaFound ? t("系统 CUDA 已就绪") : t("系统 CUDA 未检测到")}
                    </span>
                    <span className={`probe-chip ${hostProbe.systemCudnnFound ? "is-ok" : "is-muted"}`}>
                      {hostProbe.systemCudnnFound ? t("cuDNN 9 已就绪") : t("cuDNN 9 未检测到")}
                    </span>
                  </>
                ) : null}
              </div>
            ) : null}

            {savedBackendUnavailable ? (
              <div className="ai-accel-alert" role="alert">
                <TriangleAlert size={14} aria-hidden="true" />
                <span>{t("已保存的“{0}”当前不可用，创建任务时会阻止提交。", inferenceBackend)}</span>
              </div>
            ) : null}

            {!isWindowsMlMode && inferenceRuntime?.error ? (
              <div className="ai-accel-alert" role="alert">
                <TriangleAlert size={14} aria-hidden="true" />
                <span>{inferenceRuntime.error}</span>
              </div>
            ) : null}

            <div className="ai-accel-controls">
              <div className="ai-control-row">
                <div className="ai-control-meta">
                  <div className="setting-title">
                    <strong>{t("推理模式")}</strong>
                    <SettingsHelp label={t("推理模式说明")}>
                      {t("自动模式会选择可用的加速后端。指定后端后，若该后端不可用，任务将无法启动。")}
                    </SettingsHelp>
                  </div>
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
                      <span className="setting-badge">
                        {windowsMlStatus?.supported ? windowsMlStatus.summary : t("已启用 Windows ML")}
                      </span>
                      {installingWindowsMl ? (
                        <span role="status">{t("正在后台获取组件，可能需要几分钟。可以继续浏览图库。")}</span>
                      ) : downloadableWinMlProviders.length > 0 ? (
                        <span className="setting-badge">
                          {t("可安装 {0} 个组件", downloadableWinMlProviders.length)}
                        </span>
                      ) : null}
                    </div>
                    {windowsMlStatus?.supported && onInstallWindowsMlProviders ? (
                      <span className="ai-control-hint">
                        {t("检查或安装时，Windows ML 可能联网下载厂商组件。请先阅读下方「支持的执行提供程序（EP）」中的各厂商许可。")}
                      </span>
                    ) : null}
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
                    <span className="setting-badge" title={discoveredDir ?? undefined}>
                      {runtimeSourceHint}
                    </span>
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
        </SettingsCard>
      ) : null}

      {showModelsCard ? (
        <SettingsCard title={t("本地模型")} titleId="model-settings-title" className="model-settings">
          {showTagger ? (
            <>
              <SettingsRow
                icon={<PackagePlus size={18} />}
                title={t("自动打标")}
                badges={<span className="setting-badge">{t("已安装 {0} 个", models.length)}</span>}
                help={
                  <SettingsHelp label={t("打标模型目录要求")}>
                    <p>{t("打标模型为图片生成标签。选择包含 model.onnx 和 selected_tags.csv 的目录，导入后自动加载。")}</p>
                    <ModelSources kind="tagger" />
                  </SettingsHelp>
                }
                description={t("使用本地 ONNX 模型为图片自动识别角色、风格与画面元素标签。")}
                control={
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
                    <button
                      type="button"
                      className="secondary icon-text"
                      disabled={busy}
                      onClick={() => void onInstallModel()}
                    >
                      <PackagePlus size={15} />{t("导入打标模型")}
                    </button>
                  </div>
                }
              />

              {models.length > 0 ? (
                <div className="installed-model-list" aria-label={t("已安装打标模型")}>
                  {models.map((model) => (
                    <div className="installed-model-item" key={`${model.modelId}:${model.revision}`}>
                      <span className="setting-icon" aria-hidden="true"><Cpu size={16} /></span>
                      <div className="installed-model-meta">
                        <strong>{model.modelId}</strong>
                        <div className="setting-title">
                          {model.revision ? (
                            <span className="setting-badge">{t("版本 {0}", model.revision.slice(0, 12))}</span>
                          ) : null}
                          <span className="setting-badge">{t("自动打标")}</span>
                        </div>
                      </div>
                    </div>
                  ))}
                </div>
              ) : (
                <SettingsBanner tone="info">
                  {t("尚未安装自动打标模型，可通过上方「在线下载」或「导入打标模型」添加。")}
                </SettingsBanner>
              )}

              {showTaggerDownloader ? (
                <div className="settings-downloader-drawer">
                  <ModelSources
                    kind="tagger"
                    disabled={busy}
                    onDownloaded={(result) => onInstallModel(result.directory)}
                  />
                </div>
              ) : null}
            </>
          ) : null}

          {showSemantic ? (
            <SettingsSemanticSection
              busy={busy}
              inferenceBackend={inferenceBackend}
              indexingActive={indexingActive}
              onIndexCreated={onIndexCreated}
              onModelsChanged={onSemanticModelsChanged}
            />
          ) : null}
        </SettingsCard>
      ) : null}
    </div>
  );
}
