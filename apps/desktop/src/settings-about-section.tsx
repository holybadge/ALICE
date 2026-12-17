import { useEffect, useState } from "react";
import { openUrl } from "@tauri-apps/plugin-opener";
import {
  ArrowUpRight,
  CircleCheck,
  ExternalLink,
  Info,
  RefreshCw,
  TriangleAlert,
} from "lucide-react";
import { checkForUpdates, getAppVersion, type UpdateCheckResult } from "./backend";
import { useUiText } from "./ui-text";

const PROJECT_REPO_URL = "https://github.com/holybadge/ALICE";
const PROJECT_DOCS_URL = "https://holybadge.github.io/ALICE/";
const PROJECT_ISSUES_URL = "https://github.com/holybadge/ALICE/issues";

async function openExternal(url: string) {
  try {
    await openUrl(url);
  } catch {
    window.open(url, "_blank", "noopener,noreferrer");
  }
}

export default function SettingsAboutSection() {
  const t = useUiText();
  const [version, setVersion] = useState("0.2.1");
  const [checking, setChecking] = useState(false);
  const [result, setResult] = useState<UpdateCheckResult | null>(null);
  const [error, setError] = useState<string | null>(null);

  useEffect(() => {
    let active = true;
    void getAppVersion().then((value) => {
      if (active && value) setVersion(value);
    });
    return () => {
      active = false;
    };
  }, []);

  const handleCheckUpdates = async () => {
    if (checking) return;
    setChecking(true);
    setError(null);
    try {
      const checked = await checkForUpdates();
      setResult(checked);
    } catch (reason) {
      setResult(null);
      setError(reason instanceof Error ? reason.message : String(reason));
    } finally {
      setChecking(false);
    }
  };

  return (
    <section className="settings-group about-settings" aria-labelledby="about-settings-title">
      <h2 id="about-settings-title">{t("关于")}</h2>

      <div className="setting-row">
        <span className="setting-icon"><Info size={19} /></span>
        <div className="setting-copy">
          <div className="setting-title">
            <strong>ALICE</strong>
            <span className="setting-badge">v{version}</span>
            <span className="setting-badge">GPL-3.0-only</span>
          </div>
          <div className="about-links" aria-label={t("项目链接")}>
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

      {result ? (
        <div
          className={`about-update-feedback ${result.updateAvailable ? "available" : "current"}`}
          role="status"
          aria-live="polite"
        >
          {result.updateAvailable ? (
            <>
              <ArrowUpRight size={15} aria-hidden="true" />
              <span>
                {t("发现新版本 v{0}（当前 v{1}）。", result.latestVersion ?? "", result.currentVersion)}
              </span>
              <button
                type="button"
                className="secondary compact icon-text"
                onClick={() => void openExternal(result.releaseUrl)}
              >
                {t("前往发布页")}
                <ExternalLink size={12} aria-hidden="true" />
              </button>
            </>
          ) : result.status === "no_releases" ? (
            <>
              <CircleCheck size={15} aria-hidden="true" />
              <span>{t("当前 v{0}，仓库尚无更新的正式发布版本。", result.currentVersion)}</span>
            </>
          ) : (
            <>
              <CircleCheck size={15} aria-hidden="true" />
              <span>
                {t("当前已是最新版本（v{0}）。", result.latestVersion ?? result.currentVersion)}
              </span>
            </>
          )}
        </div>
      ) : null}

      {error ? (
        <div className="about-update-feedback error" role="alert">
          <TriangleAlert size={15} aria-hidden="true" />
          <span>{t("检查更新失败：{0}", error)}</span>
        </div>
      ) : null}
    </section>
  );
}
