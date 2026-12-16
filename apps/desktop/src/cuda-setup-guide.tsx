import { useUiText } from "./ui-text";
import SettingsHelp from "./settings-help";
import { useState } from "react";
import { openUrl } from "@tauri-apps/plugin-opener";
import type { HostAccelerationProbe } from "./backend";

const linuxResources = [
  ["NVIDIA 驱动", "https://www.nvidia.com/Download/index.aspx"],
  ["ONNX Runtime GPU 下载", "https://github.com/microsoft/onnxruntime/releases"],
  ["CUDA 版本对应表", "https://onnxruntime.ai/docs/execution-providers/CUDA-ExecutionProvider.html"],
  ["CUDA 下载", "https://developer.nvidia.com/cuda-downloads"],
  ["cuDNN 安装", "https://docs.nvidia.com/deeplearning/cudnn/installation/latest/index.html"],
] as const;

const windowsMlResources = [
  ["Windows ML 概览", "https://learn.microsoft.com/windows/ai/new-windows-ml/overview"],
  ["支持的执行提供程序（EP）", "https://learn.microsoft.com/windows/ai/new-windows-ml/supported-execution-providers"],
] as const;

export default function CudaSetupGuide({
  platform,
  supported,
  hostProbe,
  windowsMlMode = false,
}: {
  platform: string;
  supported: boolean;
  hostProbe?: HostAccelerationProbe;
  windowsMlMode?: boolean;
}) {
  const t = useUiText();
  const [linkError, setLinkError] = useState<string | null>(null);
  const openResource = async (url: string) => {
    setLinkError(null);
    try {
      await openUrl(url);
    } catch {
      setLinkError(t("无法打开浏览器，请复制网址访问：{0}", url));
    }
  };

  if (windowsMlMode || platform === "windows") {
    return (
      <SettingsHelp className="cuda-setup-guide" label={t("了解 Windows ML 硬件加速")} showLabel>
        <p>
          {t("Windows 版 ALICE 内置 Windows ML 与 DirectML，无需手动下载或拼接 CUDA / cuDNN 动态库，开箱支持 NVIDIA、AMD、Intel 与 Qualcomm 显卡/NPU。")}
        </p>
        <ol>
          <li>
            <strong>{t("开箱即用 DirectML 加速。")}</strong>
            {t("任何支持 DirectX 12 的显卡（包括 Windows 10 与离线环境）均可直接使用内置 DirectML 执行推理。")}
          </li>
          <li>
            <strong>{t("Windows 11 24H2+ 厂商优化组件。")}</strong>
            {t("在 Windows 11 24H2 及以上版本，点击上方「安装厂商加速组件」即可通过 Windows ML 目录按需获取本机厂商 EP（如 NVIDIA TensorRT RTX、AMD GPU、Intel OpenVINO、Qualcomm QNN），安装完成后立即生效，无需重启应用。")}
          </li>
          <li>
            <strong>{t("保持显卡驱动更新。")}</strong>
            {hostProbe?.detectedGpu
              ? <>{t("当前已检测到")} <code>{hostProbe.detectedGpu}</code>{t("（驱动 {0}）。", hostProbe.driverVersion ?? t("未知"))}</>
              : <>{t("请确保已安装最新显卡驱动，以获得最佳推理吞吐与算子兼容性。")}</>}
          </li>
        </ol>
        <nav className="cuda-setup-links" aria-label={t("Windows ML 官方文档")}>
          {windowsMlResources.map(([label, url]) => (
            <a
              key={url}
              href={url}
              onClick={(event) => {
                event.preventDefault();
                void openResource(url);
              }}
            >
              {t(label)} ↗
            </a>
          ))}
        </nav>
        {linkError ? <p role="alert">{linkError}</p> : null}
      </SettingsHelp>
    );
  }

  return (
    <SettingsHelp className="cuda-setup-guide" label={t("如何启用 GPU 加速")} showLabel>
      <p>{t("适用于 NVIDIA 显卡。导入匹配的 C/C++ GPU 运行库后，本地服务会自动热重载生效，无需重启主窗口。")}</p>
      {supported ? (
        <>
          <ol>
            <li>
              <strong>{t("确认 NVIDIA 驱动。")}</strong>
              {hostProbe?.detectedGpu
                ? <>{t("已检测到")} <code>{hostProbe.detectedGpu}</code>{t("（驱动 {0}）。", hostProbe.driverVersion ?? t("未知"))}</>
                : <>{t("安装 NVIDIA 驱动后，运行")} <code>nvidia-smi</code> {t("确认显卡可见。")}</>}
            </li>
            <li>
              <strong>{t("准备 Linux x64 组件。")}</strong>
              {t("下载 ONNX Runtime GPU 的 Linux x64 发行包（可直接导入")} <code>.tgz</code>/<code>.tar.gz</code>/<code>.zip</code> {t("或解压目录），并确保系统已安装匹配的 CUDA 与 cuDNN 运行库。目录需包含")} <code>libonnxruntime.so.1</code>{t("、")}<code>libonnxruntime_providers_shared.so</code> {t("和")} <code>libonnxruntime_providers_cuda.so</code>{t("。")}
            </li>
            <li>
              <strong>{t("一键导入并热生效。")}</strong>
              {t("点击上方“导入目录”或“导入压缩包”（或直接启用检测到的本地组件）。验证通过后会自动热切换本地服务，推理模式选择“自动”或“ONNX Runtime CUDA”即可。")}
            </li>
          </ol>
          <p>
            <strong>{t("排障提示：")}</strong>{t("提示缺少文件时请核对组件架构与版本；提示共享库加载失败时请检查系统 CUDA/cuDNN 版本匹配。随时可点击“恢复随包 CPU 运行库”即时回退。")}
          </p>
        </>
      ) : (
        <p>{t("当前平台暂不支持应用内导入 CUDA 组件，支持范围为 Linux x86_64（Windows 请使用内置 Windows ML）。")}</p>
      )}
      <nav className="cuda-setup-links" aria-label={t("加速组件官方下载与说明")}>
        {linuxResources.map(([label, url]) => (
          <a
            key={url}
            href={url}
            onClick={(event) => {
              event.preventDefault();
              void openResource(url);
            }}
          >
            {t(label)} ↗
          </a>
        ))}
      </nav>
      {linkError ? <p role="alert">{linkError}</p> : null}
    </SettingsHelp>
  );
}
