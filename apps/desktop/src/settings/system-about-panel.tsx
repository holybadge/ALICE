import { useEffect, useState } from "react";
import { writeText } from "@tauri-apps/plugin-clipboard-manager";
import { openUrl } from "@tauri-apps/plugin-opener";
import {
  ArrowUpRight,
  CircleCheck,
  Copy,
  Cpu,
  ExternalLink,
  RefreshCw,
  TriangleAlert,
} from "lucide-react";
import type { Health } from "../app-types";
import { checkForUpdates, getAppVersion, type UpdateCheckResult } from "../backend";
import SettingsHelp from "../settings-help";
import { useUiText } from "../ui-text";
import { SettingsCard, SettingsRow } from "./settings-primitives";

const PROJECT_REPO_URL = "https://github.com/holybadge/ALICE";
const PROJECT_DOCS_URL = "https://holybadge.github.io/ALICE/";
const PROJECT_ISSUES_URL = "https://github.com/holybadge/ALICE/issues";
const PRODUCT_LOGO = "/alice-logo.svg";

async function openExternal(url: string) {
  try {
    await openUrl(url);
  } catch {
    window.open(url, "_blank", "noopener,noreferrer");
  }
}

export default function SystemAboutPanel({
  health,
  connectionError,
  backendWarning,
  diagnosticsReport,
  visibleItems,
}: {
  health: Health | null;
  connectionError: string | null;
  backendWarning: boolean;
  diagnosticsReport: string;
  visibleItems?: Set<string>;
}) {
  const t = useUiText();
  const [diagStatus, setDiagStatus] = useState("");
  const [version, setVersion] = useState("0.2.2");
  const [checking, setChecking] = useState(false);
  const [updateResult, setUpdateResult] = useState<UpdateCheckResult | null>(null);
  const [updateError, setUpdateError] = useState<string | null>(null);

  const show = (id: string) => !visibleItems || visibleItems.has(id);
  const showServiceCard = show("system.backend") || show("system.diagnostics");
  const showAboutCard = show("system.about");

  useEffect(() => {
    let active = true;
    void getAppVersion().then((value) => {
      if (active && value) setVersion(value);
    });
    return () => {
      active = false;
    };
  }, []);

  const handleCopyDiagnostics = async () => {
    try {
      await writeText(diagnosticsReport);
      setDiagStatus(t("已复制诊断摘要。"));
    } catch (reason) {
      setDiagStatus(t("复制失败：{0}", String(reason)));
    }
  };

  const handleCheckUpdates = async () => {
    if (checking) return;
    setChecking(true);
    setUpdateError(null);
    try {
      const checked = await checkForUpdates();
      setUpdateResult(checked);
    } catch (reason) {
      setUpdateResult(null);
      setUpdateError(reason instanceof Error ? reason.message : String(reason));
    } finally {
      setChecking(false);
    }
  };

  return (
    <div className="settings-panel-stack">
      {showServiceCard ? (
        <SettingsCard title={t("本地服务与诊断")} titleId="system-service-title">
          {show("system.backend") ? (
            <SettingsRow
              icon={<Cpu size={18} />}
              title={t("本地后端")}
              badges={
                health ? (
                  <>
                    <span className="setting-badge">API {health.apiVersion}</span>
                    <span className="setting-badge">{t("数据库 v{0}", health.catalogSchemaVersion)}</span>
                  </>
                ) : null
              }
              description={
                !health && connectionError ? (
                  <span className="detail-error" role="alert">{connectionError}</span>
                ) : (
                  t("所有图片索引、标签检索与 AI 推理均在本机离线服务中完成。")
                )
              }
              control={
                <span
                  role="status"
                  className={`service-state ${backendWarning || connectionError ? "warning" : ""}`}
                >
                  {backendWarning || connectionError ? (
                    <TriangleAlert size={15} />
                  ) : health ? (
                    <CircleCheck size={15} />
                  ) : null}
                  {health
                    ? health.status === "degraded"
                      ? t("降级运行")
                      : t("正常")
                    : connectionError
                      ? t("连接失败")
                      : t("连接中")}
                </span>
              }
            />
          ) : null}

          {show("system.diagnostics") ? (
            <SettingsRow
              icon={<Copy size={18} />}
              title={t("本地诊断摘要")}
              description={
                diagStatus ? (
                  <span role="status">{diagStatus}</span>
                ) : (
                  t("生成脱敏的运行环境与后端健康摘要（不含文件路径或图片内容），便于提交问题反馈。")
                )
              }
              control={
                <div className="setting-inline-actions">
                  <SettingsHelp
                    className="settings-diagnostic-preview"
                    label={t("预览将复制的内容")}
                    showLabel
                  >
                    <pre>{diagnosticsReport}</pre>
                  </SettingsHelp>
                  <button
                    type="button"
                    className="secondary icon-text"
                    onClick={() => void handleCopyDiagnostics()}
                  >
                    <Copy size={15} />{t("复制诊断摘要")}
                  </button>
                </div>
              }
            />
          ) : null}
        </SettingsCard>
      ) : null}

      {showAboutCard ? (
        <SettingsCard title={t("关于")} titleId="about-settings-title" className="about-settings">
          <div className="about-hero">
            <img
              className="about-brand-mark"
              src={PRODUCT_LOGO}
              width={44}
              height={44}
              alt=""
              draggable={false}
            />
            <div className="about-hero-copy">
              <div className="setting-title">
                <strong className="about-app-name">ALICE</strong>
                <span className="setting-badge">v{version}</span>
                <span className="setting-badge">GPL-3.0-only</span>
              </div>
              <p className="about-tagline">
                {t("本地优先的高性能图像管理与智能标注工作台，无云账号、无遥测。")}
              </p>
            </div>
            <div className="setting-inline-actions">
              <button
                type="button"
                className="secondary icon-text"
                disabled={checking}
                aria-busy={checking || undefined}
                onClick={() => void handleCheckUpdates()}
              >
                <RefreshCw size={15} className={checking ? "is-spinning" : undefined} />
                {checking ? t("正在检查…") : t("检查新版本")}
              </button>
            </div>
          </div>

          {updateResult ? (
            <div
              className={`about-update-feedback ${updateResult.updateAvailable ? "available" : "current"}`}
              role="status"
              aria-live="polite"
            >
              {updateResult.updateAvailable ? (
                <>
                  <ArrowUpRight size={15} aria-hidden="true" />
                  <span>
                    {t(
                      "发现新版本 v{0}（当前 v{1}）。",
                      updateResult.latestVersion ?? "",
                      updateResult.currentVersion,
                    )}
                  </span>
                  <button
                    type="button"
                    className="secondary compact icon-text"
                    onClick={() => void openExternal(updateResult.releaseUrl)}
                  >
                    {t("前往发布页")}
                    <ExternalLink size={12} aria-hidden="true" />
                  </button>
                </>
              ) : updateResult.status === "no_releases" ? (
                <>
                  <CircleCheck size={15} aria-hidden="true" />
                  <span>{t("当前 v{0}，仓库尚无更新的正式发布版本。", updateResult.currentVersion)}</span>
                </>
              ) : (
                <>
                  <CircleCheck size={15} aria-hidden="true" />
                  <span>
                    {t("当前已是最新版本（v{0}）。", updateResult.latestVersion ?? updateResult.currentVersion)}
                  </span>
                </>
              )}
            </div>
          ) : null}

          {updateError ? (
            <div className="about-update-feedback error" role="alert">
              <TriangleAlert size={15} aria-hidden="true" />
              <span>{t("检查更新失败：{0}", updateError)}</span>
            </div>
          ) : null}

          <div className="about-footer-links" aria-label={t("项目链接")}>
            <button
              type="button"
              className="about-link-button"
              onClick={() => void openExternal(PROJECT_REPO_URL)}
            >
              <span>GitHub</span>
              <ExternalLink size={12} aria-hidden="true" />
            </button>
            <button
              type="button"
              className="about-link-button"
              onClick={() => void openExternal(PROJECT_DOCS_URL)}
            >
              <span>{t("项目文档")}</span>
              <ExternalLink size={12} aria-hidden="true" />
            </button>
            <button
              type="button"
              className="about-link-button"
              onClick={() => void openExternal(PROJECT_ISSUES_URL)}
            >
              <span>{t("问题反馈")}</span>
              <ExternalLink size={12} aria-hidden="true" />
            </button>
          </div>
        </SettingsCard>
      ) : null}
    </div>
  );
}
