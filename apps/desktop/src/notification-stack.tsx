import { useEffect, useRef, useState } from "react";
import { ChevronDown, Cpu, Pause, Play, RotateCcw, X, Zap } from "lucide-react";
import type { InferenceRuntimeStatus } from "./backend";
import type {
  Health,
  ImportFailureReport,
  Job,
  LocalImportProgress,
  UiMessage,
  WindowsMlStatusResponse,
} from "./app-types";
import { importFailureReason } from "./data-exchange";
import { useUiText } from "./ui-text";
import { statusText } from "./filter-model";

export interface NotificationInferenceContext {
  health: Health | null;
  windowsMlStatus: WindowsMlStatusResponse | null;
  inferenceRuntime: InferenceRuntimeStatus | null;
  inferenceBackend: string;
}

export interface NotificationStackProps {
  messages: UiMessage[];
  dismissMessage: (id: number) => void;
  importFailureReport: ImportFailureReport | null;
  clearImportFailures: () => void;
  dataExchangeActivity: { label: string; scope: string } | null;
  localImport: LocalImportProgress | null;
  cancelLocalImport: () => void;
  activeProgressJob: Job | undefined;
  failedProgressJob: Job | undefined;
  inferenceContext?: NotificationInferenceContext;
  updateJob: (job: Job, action: "pause" | "resume" | "cancel" | "retry") => Promise<void>;
  dismissFailedJob: (id: string) => void;
}

function formatWinMlProviderShort(provider: string): string {
  const lower = provider.toLowerCase();
  if (lower.includes("tensorrtrtx")) return "TensorRT RTX";
  if (lower.includes("dml") || lower.includes("directml")) return "DirectML";
  if (lower.includes("openvino")) return "OpenVINO";
  if (lower.includes("qnn")) return "QNN";
  if (lower.includes("migraphx")) return "MIGraphX";
  return provider.replace(/ExecutionProvider$/i, "");
}

function resolveInferenceHardware(
  job: Job,
  context?: NotificationInferenceContext,
): { epLabel: string; hardwareModel: string | null; accelerated: boolean } | null {
  if (job.type !== "inference" && job.type !== "embeddings.index") return null;
  const backends = context?.health?.inferenceBackends ?? [];
  const winml = context?.windowsMlStatus ?? null;
  const detectedGpu = context?.inferenceRuntime?.hostProbe?.detectedGpu ?? null;

  let backendId = job.payload.selectedBackend ?? null;
  if (!backendId && context?.inferenceBackend && context.inferenceBackend !== "auto") {
    backendId = context.inferenceBackend;
  }
  if (!backendId) {
    const preferred =
      backends.find((item) => item.available && item.hardwareAccelerated) ??
      backends.find((item) => item.available);
    backendId = preferred?.id ?? null;
  }

  const matchedBackend = backendId ? backends.find((item) => item.id === backendId) : undefined;
  if (backendId === "onnxCpu") {
    return { epLabel: "ONNX CPU", hardwareModel: null, accelerated: false };
  }

  let epLabel = matchedBackend?.name ?? "本地推理";
  let accelerated = Boolean(matchedBackend?.hardwareAccelerated);
  if (backendId === "windowsMl") {
    accelerated = winml?.hardwareAccelerated ?? accelerated;
    if (winml?.activeProvider) {
      epLabel = formatWinMlProviderShort(winml.activeProvider);
    } else if (matchedBackend?.name) {
      const paren = /\(([^)]+)\)/.exec(matchedBackend.name)?.[1];
      epLabel = paren ?? matchedBackend.name;
    } else {
      epLabel = "Windows ML";
    }
  } else if (backendId === "onnxCuda") {
    epLabel = "CUDA";
    accelerated = true;
  } else if (backendId === "onnxDirectml") {
    epLabel = "DirectML";
    accelerated = true;
  } else if (backendId === "tensorrt") {
    epLabel = "TensorRT";
    accelerated = true;
  }

  let hardwareModel: string | null = null;
  if (accelerated) {
    if (detectedGpu) {
      hardwareModel = detectedGpu;
    } else if (winml?.epDevices?.length) {
      const activeEp = winml.activeProvider?.toLowerCase();
      const matchedDevice =
        (activeEp
          ? winml.epDevices.find((device) => device.epName.toLowerCase() === activeEp)
          : undefined) ??
        winml.epDevices.find((device) => device.deviceType === "gpu" || device.deviceType === "npu");
      if (matchedDevice?.deviceVendor) {
        const typeTag = matchedDevice.deviceType === "unknown"
          ? ""
          : ` ${matchedDevice.deviceType.toUpperCase()}`;
        hardwareModel = `${matchedDevice.deviceVendor}${typeTag}`;
      }
    }
  }

  return { epLabel, hardwareModel, accelerated };
}

function resolveJobStageLabel(job: Job): string {
  if (job.status === "queued") return "排队中";
  if (job.status === "paused") return "已暂停";
  if (job.status === "failed") return "已失败";
  if (job.type === "inference" && job.status === "running") {
    if (job.completed === 0) {
      return job.payload.selectedBackend ? "加载模型并预热" : "初始化推理引擎";
    }
    return "推理中";
  }
  if (job.type === "embeddings.index" && job.status === "running") {
    if (job.completed === 0) {
      return job.payload.selectedBackend ? "加载视觉模型" : "初始化向量引擎";
    }
    return "构建向量";
  }
  if (job.type === "directoryScan" && job.total === 0) return "扫描目录";
  return statusText[job.status];
}

// Measure only completed batches, excluding model warm-up and paused time.
function useInferenceEta(job: Job | undefined) {
  const samples = useRef<Array<{ completed: number; updatedAt: number }>>([]);
  const t = useUiText();
  const [seconds, setEstimate] = useState<number | null>(null);
  const { id, completed = 0, total = 0, updatedAt = 0, status } = job ?? {};
  useEffect(() => {
    samples.current = [];
    setEstimate(null);
  }, [id, status, total]);
  useEffect(() => {
    if (status !== "running" || completed <= 0 || completed >= total) {
      samples.current = [];
      setEstimate(null);
      return;
    }
    const history = samples.current;
    const last = history.at(-1);
    if (last && (last.completed > completed || last.updatedAt > updatedAt)) {
      history.length = 0;
      setEstimate(null);
    }
    if (history.length && last?.completed === completed) return;
    history.push({ completed, updatedAt });
    while (history.length > 2 && history[1].updatedAt <= updatedAt - 20000) history.shift();
    const elapsed = updatedAt - history[0].updatedAt;
    if (elapsed < 1000) return;
    const seconds = Math.ceil((total - completed) * elapsed / (completed - history[0].completed) / 1000);
    setEstimate(seconds);
  }, [id, status, completed, total, updatedAt]);
  if (seconds === null) return null;
  return seconds >= 3600 ? t("{0} 小时 {1} 分", Math.floor(seconds / 3600), Math.floor(seconds / 60) % 60) :
    seconds >= 60 ? t("{0} 分 {1} 秒", Math.floor(seconds / 60), seconds % 60) : t("{0} 秒", seconds);
}

function ProgressBar({
  label,
  value,
  max,
  indeterminate = false,
  failed = false,
  paused = false,
}: {
  label: string;
  value?: number;
  max?: number;
  indeterminate?: boolean;
  failed?: boolean;
  paused?: boolean;
}) {
  const safeMax = Math.max(max ?? 1, 1);
  const safeValue = Math.min(Math.max(value ?? 0, 0), safeMax);
  const percent = indeterminate ? null : Math.round((safeValue / safeMax) * 100);
  return (
    <div
      className={`task-progress-bar${indeterminate ? " indeterminate" : ""}${failed ? " failed" : ""}${paused ? " paused" : ""}`}
      role="progressbar"
      aria-label={label}
      aria-valuemin={0}
      aria-valuemax={safeMax}
      aria-valuenow={indeterminate ? undefined : safeValue}
    >
      <div
        className="task-progress-fill"
        style={percent === null ? undefined : { width: `${percent}%` }}
      />
    </div>
  );
}

function ImportFailureCard({ report, onDismiss }: { report: ImportFailureReport; onDismiss: () => void }) {
  const t = useUiText();
  return (
    <section className="import-failure-card" aria-label={t("导入失败")}>
      <button
        type="button"
        className="icon-button"
        title={t("关闭消息")}
        aria-label={t("关闭消息")}
        onClick={onDismiss}
      >
        <X size={16} aria-hidden="true" />
      </button>
      {"message" in report ? (
        <div className="import-failure-message" role="alert">
          <strong>{t("导入失败")}</strong>
          <p>{report.message}</p>
        </div>
      ) : (
        <details className="import-failure-list">
          <summary>
            <strong role="status">{report.importedCount === undefined
              ? t("导入失败 {0} 项", report.failedCount)
              : t("导入结束：成功 {0} 项，失败 {1} 项", report.importedCount, report.failedCount)}</strong>
            {report.items[0] && <small className="import-failure-preview">{t(importFailureReason(report.items[0]))}</small>}
          </summary>
          <div className="import-failure-details">
            {report.items.map((failure, index) => (
              <div className="import-failure-row" key={`${failure.displayName}:${index}`}>
                <strong title={failure.displayName}>
                  {failure.recordNumber ? <span className="failure-record-index">{t("第 {0} 项", failure.recordNumber)}</span> : null}
                  {failure.displayName}
                </strong>
                <p>{t(importFailureReason(failure))}</p>
                {failure.message && failure.code !== "missing_local_original" && failure.message !== importFailureReason(failure)
                  ? <small>{failure.message}</small> : null}
              </div>
            ))}
            {report.failedCount > report.items.length && <p className="import-failure-hint">{t("仅显示前 {0} 项失败明细。", report.items.length)}</p>}
            {report.importedCount !== undefined && <p className="import-failure-hint">{t("导入按项保存，失败项也可能已写入图片或部分属性。已写入的数据会保留，修正失败项后可重试。")}</p>}
          </div>
        </details>
      )}
    </section>
  );
}

export default function NotificationStack({
  messages,
  dismissMessage,
  importFailureReport,
  clearImportFailures,
  dataExchangeActivity,
  localImport,
  cancelLocalImport,
  activeProgressJob,
  failedProgressJob,
  inferenceContext,
  updateJob,
  dismissFailedJob,
}: NotificationStackProps) {
  const t = useUiText();
  const inferenceJob = activeProgressJob?.type === "inference" || activeProgressJob?.type === "embeddings.index"
    ? activeProgressJob : undefined;
  const [collapsedId, setCollapsedId] = useState<string | null>(null);
  const collapsed = !localImport && inferenceJob?.id === collapsedId;
  const eta = useInferenceEta(inferenceJob);
  if (!(localImport || dataExchangeActivity || activeProgressJob || failedProgressJob || importFailureReport || messages.length > 0)) {
    return null;
  }

  const activeTitle = activeProgressJob
    ? activeProgressJob.type === "inference"
      ? "本地推理"
      : activeProgressJob.type === "embeddings.index"
        ? "语义索引"
        : activeProgressJob.type === "duplicateDetection"
          ? (activeProgressJob.payload.standard === "variants" ? "查找相似变体" : "查找严格重复")
          : "导入目录"
    : "";
  const activeHardware = activeProgressJob
    ? resolveInferenceHardware(activeProgressJob, inferenceContext)
    : null;
  const activeStage = activeProgressJob ? resolveJobStageLabel(activeProgressJob) : "";
  const activeIndeterminate = Boolean(
    activeProgressJob &&
      activeProgressJob.status === "running" &&
      (activeProgressJob.total <= 0 ||
        ((activeProgressJob.type === "inference" || activeProgressJob.type === "embeddings.index") &&
          activeProgressJob.completed === 0)),
  );
  const activePercent =
    activeProgressJob && activeProgressJob.total > 0 && !activeIndeterminate
      ? Math.round((activeProgressJob.completed / activeProgressJob.total) * 100)
      : null;

  const failedHardware = failedProgressJob
    ? resolveInferenceHardware(failedProgressJob, inferenceContext)
    : null;

  return (
    <div className="notification-stack" aria-label={t("消息与任务进度")}>
      {messages.map((message) => (
        <div key={message.id} className={`bottom-message ${message.kind}`} role={message.kind === "error" ? "alert" : "status"}>
          <span>{t(message.text, ...(message.values ?? []))}</span>
          <button type="button" className="icon-button" title={t("关闭消息")} aria-label={t("关闭消息")} onClick={() => dismissMessage(message.id)}><X size={16} /></button>
        </div>
      ))}
      {importFailureReport && <ImportFailureCard report={importFailureReport} onDismiss={clearImportFailures} />}
      {dataExchangeActivity && (
        <div className="task-progress exchange-task" role="status">
          <div className="task-progress-header">
            <div className="task-progress-title-group">
              <span className="task-status-dot running" aria-hidden="true" />
              <strong>{t(dataExchangeActivity.label)}</strong>
              <span className="task-stage-pill muted exchange-scope" title={dataExchangeActivity.scope}>
                {dataExchangeActivity.scope}
              </span>
            </div>
          </div>
          <ProgressBar label={t(dataExchangeActivity.label)} indeterminate />
        </div>
      )}
      {(localImport || activeProgressJob || failedProgressJob) && (
        <footer
          className={`task-progress${collapsed ? " collapsed" : ""}${failedProgressJob && !localImport && !activeProgressJob ? " failed" : ""}${activeProgressJob?.status === "paused" ? " paused" : ""}`}
          aria-label={t("当前后台任务")}
        >
          {localImport ? (
            <>
              <div className="task-progress-header">
                <div className="task-progress-title-group">
                  <span className="task-status-dot running" aria-hidden="true" />
                  <strong>{t("导入图片")}</strong>
                  <span className="task-stage-pill">{t("新增 {0}", localImport.imported)}</span>
                  {localImport.reused > 0 ? <span className="task-stage-pill muted">{t("复用 {0}", localImport.reused)}</span> : null}
                </div>
                <div className="task-progress-right">
                  <span className="task-progress-counter">
                    {localImport.completed} / {localImport.total}
                    <em>{Math.round(localImport.completed / localImport.total * 100)}%</em>
                  </span>
                  <button type="button" className="danger compact" disabled={localImport.cancelling} onClick={cancelLocalImport}>{t("取消")}</button>
                </div>
              </div>
              <ProgressBar
                label={t("导入图片进度")}
                value={localImport.completed}
                max={Math.max(localImport.total, 1)}
              />
            </>
          ) : activeProgressJob ? (
            <>
              {inferenceJob && (
                <button
                  type="button"
                  className="task-tray-toggle icon-button secondary"
                  aria-expanded={!collapsed}
                  aria-label={collapsed ? t("展开推理进度") : t("收起推理进度")}
                  title={collapsed ? t("展开推理进度") : t("收起推理进度")}
                  onClick={() => setCollapsedId(collapsed ? null : inferenceJob.id)}
                >
                  {!collapsed && <ChevronDown size={16} aria-hidden="true" />}
                </button>
              )}
              {!collapsed && <div className="task-progress-header">
                <div className="task-progress-title-group">
                  <span
                    className={`task-status-dot ${activeProgressJob.status === "paused" ? "paused" : "running"}`}
                    aria-hidden="true"
                  />
                  <strong>{t(activeTitle)}</strong>
                  <span className={`task-stage-pill${activeProgressJob.status === "paused" ? " paused" : ""}`}>
                    {t(activeStage)}
                  </span>
                  {activeHardware ? (
                    <span
                      className={`task-ep-badge${activeHardware.accelerated ? " accelerated" : ""}`}
                      title={activeHardware.hardwareModel ? `${t(activeHardware.epLabel)} (${activeHardware.hardwareModel})` : t(activeHardware.epLabel)}
                    >
                      {activeHardware.accelerated ? <Zap size={12} aria-hidden="true" /> : <Cpu size={12} aria-hidden="true" />}
                      <span className="task-ep-name">{t(activeHardware.epLabel)}</span>
                      {activeHardware.hardwareModel ? (
                        <span className="task-ep-hardware">{activeHardware.hardwareModel}</span>
                      ) : null}
                    </span>
                  ) : null}
                </div>
                <div className="task-progress-right">
                  <span className="task-progress-counter">
                    {eta && <span>{t("预计剩余 {0}", eta)}</span>}
                    {activeProgressJob.total > 0
                      ? `${activeProgressJob.completed} / ${activeProgressJob.total}`
                      : t("正在枚举")}
                    {activePercent !== null ? <em>{activePercent}%</em> : null}
                  </span>
                  <div className="progress-actions">
                    {activeProgressJob.status === "paused"
                      ? <button type="button" className="secondary compact" onClick={() => void updateJob(activeProgressJob, "resume")}><Play size={12} aria-hidden="true" />{t("继续")}</button>
                      : <button type="button" className="secondary compact" onClick={() => void updateJob(activeProgressJob, "pause")}><Pause size={12} aria-hidden="true" />{t("暂停")}</button>}
                    <button type="button" className="danger compact" onClick={() => void updateJob(activeProgressJob, "cancel")}>{t("取消")}</button>
                  </div>
                </div>
              </div>}
              <ProgressBar
                label={t("{0}进度", t(activeTitle))}
                value={activeProgressJob.total > 0 ? activeProgressJob.completed : undefined}
                max={Math.max(activeProgressJob.total, 1)}
                indeterminate={activeIndeterminate}
                paused={activeProgressJob.status === "paused"}
              />
            </>
          ) : failedProgressJob ? (
            <>
              <div className="task-progress-header">
                <div className="task-progress-title-group">
                  <span className="task-status-dot failed" aria-hidden="true" />
                  <strong>
                    {failedProgressJob.type === "inference"
                      ? t("本地推理失败")
                      : failedProgressJob.type === "embeddings.index"
                        ? t("语义索引构建失败")
                        : failedProgressJob.type === "modelInstall"
                          ? t("模型导入失败")
                          : t("后台任务失败")}
                  </strong>
                  {failedHardware ? (
                    <span className="task-ep-badge">
                      {failedHardware.accelerated ? <Zap size={12} aria-hidden="true" /> : <Cpu size={12} aria-hidden="true" />}
                      <span className="task-ep-name">{t(failedHardware.epLabel)}</span>
                      {failedHardware.hardwareModel ? (
                        <span className="task-ep-hardware">{failedHardware.hardwareModel}</span>
                      ) : null}
                    </span>
                  ) : null}
                  <span className="task-error-reason" title={failedProgressJob.errorMessage ?? failedProgressJob.errorCode ?? undefined}>
                    {failedProgressJob.errorMessage ?? failedProgressJob.errorCode ?? t("错误详情待读取")}
                  </span>
                </div>
                <div className="task-progress-right">
                  {failedProgressJob.total > 0 ? (
                    <span className="task-progress-counter">
                      {failedProgressJob.completed} / {failedProgressJob.total}
                    </span>
                  ) : null}
                  <div className="progress-actions">
                    <button type="button" className="secondary compact" onClick={() => void updateJob(failedProgressJob, "retry")}><RotateCcw size={12} aria-hidden="true" />{t("重试")}</button>
                    <button type="button" className="secondary compact" onClick={() => dismissFailedJob(failedProgressJob.id)}>{t("关闭")}</button>
                  </div>
                </div>
              </div>
              <ProgressBar
                label={t("失败任务进度")}
                value={failedProgressJob.completed}
                max={Math.max(failedProgressJob.total, 1)}
                failed
              />
            </>
          ) : null}
        </footer>
      )}
    </div>
  );
}
