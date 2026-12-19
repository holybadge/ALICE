import { useState } from "react";
import { open } from "@tauri-apps/plugin-dialog";
import {
  BookOpenText,
  Columns3,
  Image as ImageIcon,
  Import,
  Languages,
  LayoutGrid,
  List,
  RotateCcw,
  Upload,
} from "lucide-react";
import type { ThumbnailProfile } from "../app-types";
import {
  setDesktopPreferences,
  useDesktopPreferences,
  type DefaultGalleryMode,
  type TagDisplayLanguage,
  type TagImportConflictAction,
} from "../preferences";
import SettingsHelp from "../settings-help";
import {
  importCustomTagDictionaryFile,
  resetCustomTagDictionaryFile,
  useTagTranslations,
} from "../tag-translations";
import { useUiText } from "../ui-text";
import { SettingsBanner, SettingsCard, SettingsRow } from "./settings-primitives";

export default function BrowsingPanel({
  thumbnailProfile,
  onThumbnailProfileChange,
  visibleItems,
}: {
  thumbnailProfile: ThumbnailProfile;
  onThumbnailProfileChange: (profile: ThumbnailProfile) => void;
  visibleItems?: Set<string>;
}) {
  const t = useUiText();
  const preferences = useDesktopPreferences();
  const locale = preferences.uiLanguage;
  const tagTranslations = useTagTranslations();
  const [dictionaryBusy, setDictionaryBusy] = useState(false);
  const [dictionaryMessage, setDictionaryMessage] = useState<string | null>(null);
  const [dictionaryError, setDictionaryError] = useState<string | null>(null);

  const show = (id: string) => !visibleItems || visibleItems.has(id);
  const showGalleryCard = show("browsing.layout") || show("browsing.thumbnail");
  const showTagCard = show("browsing.tagLanguage") || show("browsing.tagImportConflict") || show("browsing.dictionary");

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
      setDictionaryMessage(
        payload.sourceName
          ? t("已导入 {0} 条自定义翻译（{1}），立即生效。", payload.count, payload.sourceName)
          : t("已导入 {0} 条自定义翻译，立即生效。", payload.count),
      );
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

  const layoutOptions: ReadonlyArray<{
    value: DefaultGalleryMode;
    label: string;
    Icon: typeof Columns3;
  }> = [
    { value: "masonry", label: t("瀑布流"), Icon: Columns3 },
    { value: "grid", label: t("网格"), Icon: LayoutGrid },
    { value: "list", label: t("列表"), Icon: List },
  ];

  const tagLanguageOptions: ReadonlyArray<[TagDisplayLanguage, string]> = [
    ["zh", t("中文优先")],
    ["bilingual", t("中英双语")],
    ["en", t("仅英文")],
  ];

  const conflictActions: ReadonlyArray<[TagImportConflictAction, string]> = [
    ["manual", t("无（手动处理）")],
    ["overwrite", t("覆盖")],
    ["merge", t("合并")],
  ];

  return (
    <div className="settings-panel-stack">
      {showGalleryCard ? (
        <SettingsCard title={t("图库浏览")} titleId="browsing-gallery-title">
          {show("browsing.layout") ? (
            <SettingsRow
              icon={<Columns3 size={18} />}
              title={t("默认浏览布局")}
              description={t("打开总览或图库时默认使用的视图模式。")}
              control={
                <div className="segmented" role="group" aria-label={t("默认浏览布局")}>
                  {layoutOptions.map(({ value, label, Icon }) => (
                    <button
                      key={value}
                      type="button"
                      className={`icon-text${preferences.defaultGalleryMode === value ? " active" : ""}`}
                      aria-pressed={preferences.defaultGalleryMode === value}
                      onClick={() => setDesktopPreferences({ defaultGalleryMode: value })}
                    >
                      <Icon size={14} aria-hidden="true" />
                      <span>{label}</span>
                    </button>
                  ))}
                </div>
              }
            />
          ) : null}

          {show("browsing.thumbnail") ? (
            <SettingsRow
              icon={<ImageIcon size={18} />}
              title={t("缩略图质量")}
              description={t("低耗更省内存与缓存空间，高画质在高分屏与瀑布流下更清晰。")}
              control={
                <div
                  className="segmented thumbnail-profile-segment"
                  role="group"
                  aria-label={t("缩略图质量")}
                >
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
              }
            />
          ) : null}
        </SettingsCard>
      ) : null}

      {showTagCard ? (
        <SettingsCard title={t("标签与翻译")} titleId="browsing-tags-title">
          {show("browsing.tagLanguage") ? (
            <SettingsRow
              icon={<Languages size={18} />}
              title={t("标签显示语言")}
              description={t("控制详情侧栏、筛选条与搜索候选中标签的展示语言。")}
              control={
                <div className="segmented" role="group" aria-label={t("标签显示语言")}>
                  {tagLanguageOptions.map(([value, label]) => (
                    <button
                      key={value}
                      type="button"
                      className={preferences.tagDisplayLanguage === value ? "active" : ""}
                      aria-pressed={preferences.tagDisplayLanguage === value}
                      onClick={() => setDesktopPreferences({ tagDisplayLanguage: value })}
                    >
                      {label}
                    </button>
                  ))}
                </div>
              }
            />
          ) : null}

          {show("browsing.tagImportConflict") ? (
            <SettingsRow
              icon={<Import size={18} />}
              title={t("标签导入冲突默认动作")}
              description={t("仅用于图库包。手动处理会先显示审核；覆盖以包内标签为准；合并保留本地独有标签，同名标签使用包内状态。")}
              control={
                <div className="segmented" role="group" aria-label={t("标签导入冲突默认动作")}>
                  {conflictActions.map(([value, label]) => (
                    <button
                      key={value}
                      type="button"
                      className={preferences.tagImportConflictAction === value ? "active" : ""}
                      aria-pressed={preferences.tagImportConflictAction === value}
                      onClick={() => setDesktopPreferences({ tagImportConflictAction: value })}
                    >
                      {label}
                    </button>
                  ))}
                </div>
              }
            />
          ) : null}

          {show("browsing.dictionary") ? (
            <>
              <SettingsRow
                icon={<BookOpenText size={18} />}
                title={t("标签翻译词典")}
                badges={
                  <>
                    <span className="setting-badge">
                      {t("内置 {0} 条", tagTranslations.builtinCount.toLocaleString(locale))}
                    </span>
                    {tagTranslations.customCount > 0 ? (
                      <span
                        className="setting-badge"
                        title={tagTranslations.customSourceName ?? undefined}
                      >
                        {t("自定义 {0} 条", tagTranslations.customCount.toLocaleString(locale))}
                      </span>
                    ) : null}
                  </>
                }
                help={
                  <SettingsHelp label={t("标签翻译词典说明")}>
                    {t("导入 CSV、TSV 或 JSON 词典可覆盖内置翻译。恢复默认会移除自定义翻译。")}
                  </SettingsHelp>
                }
                description={t("支持导入自定义词典覆盖或扩充内置标签中文翻译。")}
                control={
                  <div className="setting-inline-actions" aria-label={t("标签翻译词典操作")}>
                    <button
                      type="button"
                      className="secondary icon-text"
                      disabled={dictionaryBusy}
                      onClick={() => void importDictionary()}
                    >
                      <Upload size={15} />
                      {t("导入词典")}
                    </button>
                    {tagTranslations.customCount > 0 ? (
                      <button
                        type="button"
                        className="secondary icon-text"
                        disabled={dictionaryBusy}
                        onClick={() => void resetDictionary()}
                      >
                        <RotateCcw size={15} />
                        {t("恢复默认")}
                      </button>
                    ) : null}
                  </div>
                }
              />
              {dictionaryMessage ? (
                <SettingsBanner tone="success">{dictionaryMessage}</SettingsBanner>
              ) : null}
              {dictionaryError ? (
                <SettingsBanner tone="error">{dictionaryError}</SettingsBanner>
              ) : null}
            </>
          ) : null}
        </SettingsCard>
      ) : null}
    </div>
  );
}
