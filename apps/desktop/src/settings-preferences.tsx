import { useUiText } from "./ui-text";
import SettingsHelp from "./settings-help";
import { useState } from "react";
import { writeText } from "@tauri-apps/plugin-clipboard-manager";
import { open } from "@tauri-apps/plugin-dialog";
import { BookOpenText, Columns3, Copy, FolderSearch, Gauge, Languages, RotateCcw, Upload } from "lucide-react";
import {
  setDesktopPreferences,
  useDesktopPreferences,
  type DefaultGalleryMode,
  type TagDisplayLanguage,
} from "./preferences";
import {
  importCustomTagDictionaryFile,
  resetCustomTagDictionaryFile,
  useTagTranslations,
} from "./tag-translations";

export default function SettingsPreferences() {
  const t = useUiText();
  const preferences = useDesktopPreferences();
  const locale = preferences.uiLanguage;
  const tagTranslations = useTagTranslations();
  const [dictionaryBusy, setDictionaryBusy] = useState(false);
  const [dictionaryMessage, setDictionaryMessage] = useState<string | null>(null);
  const [dictionaryError, setDictionaryError] = useState<string | null>(null);

  const importDictionary = async () => {
    if (dictionaryBusy) return;
    setDictionaryError(null);
    setDictionaryMessage(null);
    try {
      const selected = await open({
        title: t("导入标签翻译词典（CSV / TSV / JSON）"),
        multiple: false,
        filters: [{ name: t("标签翻译词典"), extensions: ["csv", "tsv", "json"] }],
      });
      if (!selected || Array.isArray(selected)) return;
      setDictionaryBusy(true);
      const payload = await importCustomTagDictionaryFile(selected);
      setDictionaryMessage(payload.sourceName
        ? t("已导入 {0} 条自定义翻译（{1}），立即生效。", payload.count, payload.sourceName)
        : t("已导入 {0} 条自定义翻译，立即生效。", payload.count));
    } catch (reason) {
      setDictionaryError(reason instanceof Error ? reason.message : String(reason));
    } finally {
      setDictionaryBusy(false);
    }
  };

  const resetDictionary = async () => {
    if (dictionaryBusy) return;
    setDictionaryBusy(true);
    setDictionaryError(null);
    setDictionaryMessage(null);
    try {
      await resetCustomTagDictionaryFile();
      setDictionaryMessage(t("已恢复内置中文翻译词典。"));
    } catch (reason) {
      setDictionaryError(reason instanceof Error ? reason.message : String(reason));
    } finally {
      setDictionaryBusy(false);
    }
  };

  return (
    <section className="settings-group" aria-labelledby="browsing-settings-title">
      <h2 id="browsing-settings-title">{t("浏览与导入")}</h2>
      <div className="setting-row">
        <span className="setting-icon"><Columns3 size={19} /></span>
        <div className="setting-title">
          <strong>{t("默认浏览布局")}</strong>
          <SettingsHelp label={t("默认浏览布局说明")}>{t("首次打开图库时使用此布局。已打开的图库保留各自的布局。")}</SettingsHelp>
        </div>
        <div className="segmented" role="group" aria-label={t("默认浏览布局")}>
          {([["masonry", t("瀑布流")], ["grid", t("网格")], ["list", t("列表")]] as Array<[DefaultGalleryMode, string]>).map(([value, label]) => (
            <button key={value} type="button" className={preferences.defaultGalleryMode === value ? "active" : ""}
              aria-pressed={preferences.defaultGalleryMode === value} onClick={() => setDesktopPreferences({ defaultGalleryMode: value })}>
              {t(label)}
            </button>
          ))}
        </div>
      </div>
      <div className="setting-row">
        <span className="setting-icon"><Languages size={19} /></span>
        <div className="setting-title">
          <strong>{t("标签显示语言")}</strong>
          <SettingsHelp label={t("标签显示语言说明")}>{t("仅影响标签显示。存储与导出仍使用英文标准标签。")}</SettingsHelp>
        </div>
        <div className="segmented" role="group" aria-label={t("标签显示语言")}>
          {([["zh", t("中文优先")], ["bilingual", t("中英双语")], ["en", t("仅英文")]] as Array<[TagDisplayLanguage, string]>).map(([value, label]) => (
            <button key={value} type="button" className={preferences.tagDisplayLanguage === value ? "active" : ""}
              aria-pressed={preferences.tagDisplayLanguage === value} onClick={() => setDesktopPreferences({ tagDisplayLanguage: value })}>
              {t(label)}
            </button>
          ))}
        </div>
      </div>
      <div className="setting-row">
        <span className="setting-icon"><BookOpenText size={19} /></span>
        <div className="setting-copy">
          <div className="setting-title">
            <strong>{t("标签翻译词典")}</strong>
            <span className="setting-badge">{t("内置 {0} 条", tagTranslations.builtinCount.toLocaleString(locale))}</span>
            {tagTranslations.customCount > 0 && (
              <span className="setting-badge" title={tagTranslations.customSourceName ?? undefined}>{t("自定义 {0} 条", tagTranslations.customCount.toLocaleString(locale))}</span>
            )}
            <SettingsHelp label={t("标签翻译词典说明")}>{t("导入 CSV、TSV 或 JSON 词典可覆盖内置翻译。恢复默认会移除自定义翻译。")}</SettingsHelp>
          </div>
          {dictionaryMessage && <small role="status">{dictionaryMessage}</small>}
          {dictionaryError && <small role="alert" className="detail-error">{dictionaryError}</small>}
        </div>
        <div className="setting-inline-actions" aria-label={t("标签翻译词典操作")}>
          <button type="button" className="secondary icon-text" disabled={dictionaryBusy} onClick={() => void importDictionary()}>
            <Upload size={15} />{t("导入词典")}
          </button>
          {tagTranslations.customCount > 0 && (
            <button type="button" className="secondary icon-text" disabled={dictionaryBusy} onClick={() => void resetDictionary()}>
              <RotateCcw size={15} />{t("恢复默认")}
            </button>
          )}
        </div>
      </div>
      <div className="setting-row">
        <span className="setting-icon"><Gauge size={19} /></span>
        <div className="setting-title">
          <strong>{t("减少界面动画")}</strong>
          <SettingsHelp label={t("减少界面动画说明")}>{t("减少界面过渡、按钮涟漪和滚动动画。系统的减少动态效果偏好始终优先。")}</SettingsHelp>
        </div>
        <label className="setting-checkboxes" title={t("减少界面动画")}>
          <input type="checkbox" aria-label={t("减少界面动画")} checked={preferences.reducedMotion}
            onChange={(event) => setDesktopPreferences({ reducedMotion: event.target.checked })} />
        </label>
      </div>
      <div className="setting-row">
        <span className="setting-icon"><FolderSearch size={19} /></span>
        <div className="setting-title">
          <strong>{t("新导入目录自动监控")}</strong>
          <SettingsHelp label={t("新导入目录自动监控说明")}>{t("关闭后新目录仅扫描一次，不再跟踪后续变化。已监控的目录不受影响。")}</SettingsHelp>
        </div>
        <label className="setting-checkboxes" title={t("新导入目录自动监控")}>
          <input type="checkbox" aria-label={t("新导入目录自动监控")} checked={preferences.autoWatchDirectories}
            onChange={(event) => setDesktopPreferences({ autoWatchDirectories: event.target.checked })} />
        </label>
      </div>
    </section>
  );
}

export function SettingsDiagnostics({ report }: { report: string }) {
  const t = useUiText();
  const [status, setStatus] = useState("");
  const copy = async () => {
    try { await writeText(report); setStatus(t("已复制诊断摘要。")); }
    catch (reason) { setStatus(t("复制失败：{0}", String(reason))); }
  };
  return (
    <section className="settings-group" aria-labelledby="diagnostic-settings-title">
      <h2 id="diagnostic-settings-title">{t("诊断")}</h2>
      <div className="setting-row">
        <span className="setting-icon"><Copy size={19} /></span>
        <div className="setting-copy">
          <strong>{t("本地诊断摘要")}</strong>
          {status && <small role="status">{status}</small>}
        </div>
        <div className="setting-inline-actions">
          <SettingsHelp className="settings-diagnostic-preview" label={t("预览将复制的内容")} showLabel>
            <pre>{report}</pre>
          </SettingsHelp>
          <button type="button" className="secondary icon-text" onClick={() => void copy()}>
            <Copy size={16} />{t("复制诊断摘要")}
          </button>
        </div>
      </div>
    </section>
  );
}
