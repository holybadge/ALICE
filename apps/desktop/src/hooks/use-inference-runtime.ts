import { useCallback, useEffect, useMemo, useRef, useState } from "react";
import { useUiText } from "../ui-text";
import { open } from "@tauri-apps/plugin-dialog";
import {
  callBackend,
  createUuidV7,
  getInferenceRuntimeStatus,
  installCudaRuntime,
  restartBackend,
  useBundledInferenceRuntime,
  type InferenceRuntimeStatus,
} from "../backend";
import type { CudaRuntimeAction } from "../settings-page";
import type { DesktopPreferences } from "../preferences";
import { version as appVersion } from "../../package.json";
import type {
  DuplicateDetectionStandard,
  Health,
  ImageSummary,
  InstalledModel,
  Job,
  JobResponse,
  JobsResponse,
  ModelInstallResponse,
  ModelsResponse,
  WindowsMlStatusResponse,
} from "../app-types";

interface UseInferenceRuntimeOptions {
  desktopPreferences: DesktopPreferences;
  selectedImage: ImageSummary | null;
  selectedImageIds: Set<string>;
  batchBusy: boolean;
  setBusy: (busy: boolean) => void;
  setBatchBusy: (busy: boolean) => void;
  setSelectionActionsExpanded: (expanded: boolean) => void;
  setError: (message: string | null) => void;
  setNotice: (message: string) => void;
}

export function useInferenceRuntime({
  desktopPreferences,
  selectedImage,
  selectedImageIds,
  batchBusy,
  setBusy,
  setBatchBusy,
  setSelectionActionsExpanded,
  setError,
  setNotice,
}: UseInferenceRuntimeOptions) {
  const t = useUiText();
  const [health, setHealth] = useState<Health | null>(null);
  const [inferenceRuntime, setInferenceRuntime] = useState<InferenceRuntimeStatus | null>(null);
  const [windowsMlStatus, setWindowsMlStatus] = useState<WindowsMlStatusResponse | null>(null);
  const [configuringRuntime, setConfiguringRuntime] = useState(false);
  const [installingWindowsMl, setInstallingWindowsMl] = useState(false);
  const [connectionError, setConnectionError] = useState<string | null>(null);
  const [models, setModels] = useState<InstalledModel[]>([]);
  const [selectedModelKey, setSelectedModelKey] = useState("");
  const [savedBackend, setInferenceBackend] = useState<string>(
    () => window.localStorage.getItem("tagger-inference-backend") ?? "auto",
  );
  const setInferenceBackendPreference = useCallback((value: string) => {
    setInferenceBackend(value);
    window.localStorage.setItem("tagger-inference-backend", value);
  }, []);

  // Older Windows releases could persist a standalone CUDA provider. Only
  // migrate a removed option, never a provider reporting a temporary failure.
  const migrateLegacyCuda = savedBackend === "onnxCuda" &&
    health?.capabilities.includes("inference.windowsMl.v1") &&
    health.inferenceBackends?.some(({ id }) => id === "windowsMl") &&
    !health.inferenceBackends.some(({ id }) => id === "onnxCuda");
  const inferenceBackend = migrateLegacyCuda ? "auto" : savedBackend;
  useEffect(() => {
    if (!migrateLegacyCuda) return;
    setInferenceBackendPreference("auto");
    setNotice(t("当前 Windows 版本不再提供独立 CUDA 后端，已将推理模式切换为自动。请重新创建之前失败的任务。"));
  }, [migrateLegacyCuda, setInferenceBackendPreference, setNotice, t]);
  const [jobs, setJobs] = useState<Job[]>([]);
  const [dismissedFailedJobIds, setDismissedFailedJobIds] = useState<Set<string>>(() => new Set());
  const [inferenceConfirmOpen, setInferenceConfirmOpen] = useState(false);
  const [duplicateDetectionConfirmOpen, setDuplicateDetectionConfirmOpen] = useState(false);
  const [duplicateDetectionStandard, setDuplicateDetectionStandard] =
    useState<DuplicateDetectionStandard>("strict");
  const jobFailureSessionStartedAt = useRef(Date.now());
  const pendingModelRepositoryJob = useRef<string | null>(null);

  const refreshHealth = useCallback(async () => {
    const value = await callBackend<Health>("health");
    setConnectionError(null);
    setHealth(value);
    return value;
  }, []);

  useEffect(() => {
    let active = true;
    if (!health?.capabilities.includes("inference.windowsMl.v1")) {
      setWindowsMlStatus(null);
      return;
    }
    void callBackend<WindowsMlStatusResponse>("inference.windowsMl.status")
      .then((status) => {
        if (active) setWindowsMlStatus(status);
      })
      .catch(() => {
        /* Non-Windows or legacy hosts do not expose Windows ML status. */
      });
    return () => { active = false; };
  }, [health]);

  const refreshModels = useCallback(async () => {
    const response = await callBackend<ModelsResponse>("models.list");
    setModels(response.models);
    setSelectedModelKey((current) => {
      if (response.models.some((model) => `${model.modelId}:${model.revision}` === current)) {
        return current;
      }
      const first = response.models[0];
      return first ? `${first.modelId}:${first.revision}` : "";
    });
  }, []);

  const refreshJobs = useCallback(async () => {
    const response = await callBackend<JobsResponse>("jobs.list", {
      schemaVersion: 1,
      limit: 100,
    });
    setJobs(response.jobs.filter(
      (job) =>
        job.type === "directoryScan" ||
        job.type === "inference" ||
        job.type === "embeddings.index" ||
        job.type === "duplicateDetection" ||
        job.type === "modelInstall",
    ));
  }, []);

  useEffect(() => {
    let active = true;
    void getInferenceRuntimeStatus().then((status) => {
      if (active) setInferenceRuntime(status);
    }).catch(() => { /* Older development hosts may not expose runtime configuration. */ });
    return () => { active = false; };
  }, []);

  const shouldPollJobs = health !== null && jobs.some(
    (job) => job.status === "queued" || job.status === "running",
  );

  useEffect(() => {
    if (!shouldPollJobs) return;
    const timer = window.setInterval(() => { void refreshJobs(); }, 1000);
    return () => window.clearInterval(timer);
  }, [refreshJobs, shouldPollJobs]);

  const configureCudaRuntime = async (action: CudaRuntimeAction) => {
    if (configuringRuntime) return;
    let source: string | null = null;
    if (action === "pick-dir") {
      const selected = await open({
        multiple: false,
        directory: true,
        title: t("选择完整的 CUDA 推理组件目录"),
      });
      if (!selected || Array.isArray(selected)) return;
      source = selected;
    } else if (action === "pick-archive") {
      const selected = await open({
        multiple: false,
        directory: false,
        title: t("选择 CUDA 推理组件压缩包"),
        filters: [{ name: t("推理组件压缩包"), extensions: ["zip", "tgz", "gz"] }],
      });
      if (!selected || Array.isArray(selected)) return;
      source = selected;
    } else if (typeof action === "object") {
      source = action.path;
    }
    setConfiguringRuntime(true);
    setError(null);
    try {
      const status = source
        ? await installCudaRuntime(source)
        : await useBundledInferenceRuntime();
      setInferenceRuntime(status);
      await refreshHealth().catch(() => {});
      setNotice(
        source
          ? status.restartRequired
            ? "CUDA 组件已验证并保存；点击“热重载服务”立即生效。"
            : "CUDA 推理组件已启用，本地服务已热重载生效。"
          : status.restartRequired
            ? "已切回随包 CPU 运行库；点击“热重载服务”立即生效。"
            : "已恢复随包 CPU 运行库，本地服务已热重载生效。",
      );
    } catch (reason) {
      setError(String(reason));
    } finally {
      setConfiguringRuntime(false);
    }
  };

  const handleRestartBackend = async () => {
    if (configuringRuntime) return;
    setConfiguringRuntime(true);
    setError(null);
    try {
      const status = await restartBackend();
      setInferenceRuntime(status);
      await Promise.all([refreshHealth(), refreshModels()]).catch(() => {});
      setNotice("本地推理服务已热重载。");
    } catch (reason) {
      setError(String(reason));
    } finally {
      setConfiguringRuntime(false);
    }
  };

  const installWindowsMlProviders = async () => {
    if (installingWindowsMl) return;
    setInstallingWindowsMl(true);
    setError(null);
    try {
      const status = await callBackend<WindowsMlStatusResponse>(
        "inference.windowsMl.installProviders",
      );
      setWindowsMlStatus(status);
      await refreshHealth().catch(() => {});
      if (status.error) {
        setNotice(t("Windows ML 组件检查已完成（存在部分提示）：{0}", status.summary));
      } else {
        setNotice(t("Windows ML 硬件加速组件已就绪：{0}", status.summary));
      }
    } catch (reason) {
      setError(String(reason));
    } finally {
      setInstallingWindowsMl(false);
    }
  };

  const installModel = async (presetDirectory?: string) => {
    setBusy(true);
    setError(null);
    try {
      const selected = presetDirectory ?? (await open({ title: t("选择打标模型目录（model.onnx 和 selected_tags.csv）"), multiple: false, directory: true }));
      if (!selected || Array.isArray(selected)) return;
      const jobId = await createUuidV7();
      await callBackend<ModelInstallResponse>("models.install", {
        schemaVersion: 2,
        id: jobId,
        sourceDirectory: selected,
        profile: "wd-eva02-large-tagger-v3",
        createdAt: Date.now(),
      });
      pendingModelRepositoryJob.current = jobId;
      setNotice(t("打标模型导入任务已创建；完成后将自动加载模型。"));
      await refreshJobs();
    } catch (reason) {
      setError(String(reason));
    } finally {
      setBusy(false);
    }
  };

  const updateJob = async (
    job: Job,
    action: "pause" | "resume" | "cancel" | "retry",
  ) => {
    setError(null);
    try {
      await callBackend<JobResponse>("jobs.update", {
        schemaVersion: 1,
        id: job.id,
        action,
        at: Date.now(),
      });
      await refreshJobs();
      if (action === "retry") {
        setDismissedFailedJobIds((current) => {
          const next = new Set(current);
          next.delete(job.id);
          return next;
        });
        setNotice(job.type === "inference"
          ? "推理任务已重新排队，将从已持久化进度继续。"
          : "任务已重新排队。");
      } else if (action === "cancel" && job.type === "modelInstall") {
        setNotice("安装任务已取消；若文件发布已开始，模型包可能仍已完成安装，重启后可确认。");
      }
    } catch (reason) {
      setError(String(reason));
    }
  };

  const availableInferenceBackends = health?.inferenceBackends ?? [];

  const createInference = async () => {
    const imageIds = selectedImageIds.size > 0
      ? [...selectedImageIds]
      : selectedImage ? [selectedImage.imageId] : [];
    const model = models.find(
      (candidate) => `${candidate.modelId}:${candidate.revision}` === selectedModelKey,
    ) ?? models[0];
    if (!model || imageIds.length === 0) return;
    if (inferenceBackend !== "auto") {
      const backend = availableInferenceBackends.find((item) => item.id === inferenceBackend);
      if (!backend || !backend.available || (model.backendPreference.length > 0 && !model.backendPreference.includes(inferenceBackend))) {
        setError(t("所选推理后端当前不可用或模型不支持，请改用自动策略。"));
        return;
      }
    }
    setBusy(true);
    setError(null);
    try {
      await callBackend<JobResponse>("inference.create", {
        schemaVersion: 1,
        id: await createUuidV7(),
        imageIds,
        modelId: model.modelId,
        revision: model.revision,
        ...(inferenceBackend === "auto" ? {} : { backend: inferenceBackend }),
        createdAt: Date.now(),
      });
      setNotice(t("已创建 {0} 张图片的本地推理任务。", imageIds.length));
      setInferenceConfirmOpen(false);
      await refreshJobs();
    } catch (reason) {
      setError(reason instanceof Error ? reason.message : String(reason));
    } finally {
      setBusy(false);
    }
  };

  const createDuplicateDetection = async () => {
    const imageIds = [...selectedImageIds];
    if (imageIds.length < 2 || imageIds.length > 10000 || batchBusy) return;
    setSelectionActionsExpanded(false);
    setBatchBusy(true);
    setError(null);
    try {
      await callBackend<JobResponse>("duplicates.detect", {
        schemaVersion: 1,
        id: await createUuidV7(),
        imageIds,
        standard: duplicateDetectionStandard,
        createdAt: Date.now(),
      });
      setDuplicateDetectionConfirmOpen(false);
      setNotice(duplicateDetectionStandard === "strict"
        ? t("已创建 {0} 张图片的严格重复候选检测任务。", imageIds.length)
        : t("已创建 {0} 张图片的相似变体候选检测任务。", imageIds.length));
      await refreshJobs();
    } catch (reason) {
      setError(reason instanceof Error ? reason.message : String(reason));
    } finally {
      setBatchBusy(false);
    }
  };

  const selectedModel = models.find(
    (model) => `${model.modelId}:${model.revision}` === selectedModelKey,
  ) ?? models[0];
  const backendWarning = connectionError !== null || health?.status === "degraded";
  const backendReport = health?.inferenceBackends;
  const inferenceOptions = backendReport ?? [];
  const hardwareAccelerationAvailable = availableInferenceBackends.some(
    (backend) => backend.hardwareAccelerated && backend.available,
  );
  const unavailableHardwareBackends = availableInferenceBackends.filter(
    (backend) => backend.hardwareAccelerated && !backend.available,
  );

  const diagnosticsReport = useMemo(() => {
    const latestInference = jobs.reduce<Job | null>(
      (latest, job) => job.type === "inference" && (!latest || job.updatedAt > latest.updatedAt) ? job : latest,
      null,
    );
    const lines = [
      `ALICE Desktop ${appVersion}`,
      `health: ${health?.status ?? "unavailable"}`,
      `api: ${health?.apiVersion ?? "—"}`,
      `catalog schema: ${health?.catalogSchemaVersion ?? "—"}`,
      `inference backends: ${availableInferenceBackends.map((backend) => `${backend.id}=${backend.available ? "available" : "unavailable"}`).join(", ") || "—"}`,
      ...(windowsMlStatus?.supported
        ? [
            `windows ml: active=${windowsMlStatus.activeProvider ?? "none"}, summary=${windowsMlStatus.summary}`,
            `windows ml catalog: ${windowsMlStatus.catalogProviders.map((provider) => `${provider.name}@${provider.version || "?"}=${provider.readyState}`).join(", ") || "—"}`,
          ]
        : []),
      `installed models: ${models.length}`,
      ...models.map((model) => `model: ${model.modelId} @ ${model.revision}`),
      `selected inference backend: ${inferenceBackend}`,
      `preferences: layout=${desktopPreferences.defaultGalleryMode}, reducedMotion=${desktopPreferences.reducedMotion}`,
      `user agent: ${navigator.userAgent}`,
    ];
    if (latestInference) {
      lines.push(
        `latest inference: ${latestInference.status} ${latestInference.completed}/${latestInference.total}`,
        `actual inference backend: ${latestInference.payload.selectedBackend ?? "—"}`,
        `batch size: ${latestInference.payload.batchSize ?? "—"}`,
      );
      const timing = latestInference.payload.timing;
      if (timing) {
        lines.push(
          `timing ms: initialization=${timing.initializationMilliseconds ?? "—"}, preprocessing=${timing.preprocessingMilliseconds}, inference=${timing.inferenceMilliseconds}, persistence=${timing.persistenceMilliseconds}, processed=${timing.processedImages}`,
        );
      }
    }
    return lines.join("\n");
  }, [
    availableInferenceBackends,
    desktopPreferences.defaultGalleryMode,
    desktopPreferences.reducedMotion,
    health,
    inferenceBackend,
    jobs,
    models,
    windowsMlStatus,
  ]);

  const activeInferenceJob = jobs.find(
    (job) => job.type === "inference" && ["queued", "running", "paused"].includes(job.status),
  );
  const activeEmbeddingJob = jobs.find(
    (job) => job.type === "embeddings.index" && ["queued", "running", "paused"].includes(job.status),
  );
  const activeDirectoryJob = jobs.find(
    (job) => job.type === "directoryScan" && ["queued", "running", "paused"].includes(job.status),
  );
  const activeDuplicateJob = jobs.find(
    (job) => job.type === "duplicateDetection" && ["queued", "running", "paused"].includes(job.status),
  );
  const activeProgressJob =
    activeInferenceJob ?? activeEmbeddingJob ?? activeDuplicateJob ?? activeDirectoryJob;
  const failedProgressJob = jobs.find(
    (job) =>
      ["inference", "embeddings.index", "modelInstall", "duplicateDetection", "directoryScan"].includes(job.type) &&
      job.status === "failed" &&
      job.updatedAt >= jobFailureSessionStartedAt.current &&
      !dismissedFailedJobIds.has(job.id),
  );

  return {
    health,
    setHealth,
    inferenceRuntime,
    setInferenceRuntime,
    windowsMlStatus,
    configuringRuntime,
    installingWindowsMl,
    connectionError,
    setConnectionError,
    models,
    selectedModelKey,
    setSelectedModelKey,
    selectedModel,
    inferenceBackend,
    setInferenceBackendPreference,
    jobs,
    dismissedFailedJobIds,
    setDismissedFailedJobIds,
    inferenceConfirmOpen,
    setInferenceConfirmOpen,
    duplicateDetectionConfirmOpen,
    setDuplicateDetectionConfirmOpen,
    duplicateDetectionStandard,
    setDuplicateDetectionStandard,
    pendingModelRepositoryJob,
    refreshHealth,
    refreshModels,
    refreshJobs,
    configureCudaRuntime,
    handleRestartBackend,
    installWindowsMlProviders,
    installModel,
    updateJob,
    createInference,
    createDuplicateDetection,
    backendWarning,
    backendReport,
    availableInferenceBackends,
    inferenceOptions,
    hardwareAccelerationAvailable,
    unavailableHardwareBackends,
    diagnosticsReport,
    activeProgressJob,
    activeEmbeddingJob,
    activeDuplicateJob,
    failedProgressJob,
  };
}
