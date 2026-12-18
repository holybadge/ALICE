import { useEffect, useMemo, useRef, useState } from "react";
import { Search, X } from "lucide-react";
import { listWatchedDirectories } from "./backend";
import AiModelsPanel from "./settings/ai-models-panel";
import AppearancePanel from "./settings/appearance-panel";
import BrowsingPanel from "./settings/browsing-panel";
import DataMigrationPanel from "./settings/data-migration-panel";
import DirectoriesPanel from "./settings/directories-panel";
import SettingsNav from "./settings/settings-nav";
import SystemAboutPanel from "./settings/system-about-panel";
import {
  matchSettingsSearch,
  SETTINGS_SECTIONS,
  type CudaRuntimeAction,
  type SettingsPageProps,
  type SettingsTabId,
} from "./settings/types";
import { useUiText } from "./ui-text";

export type { CudaRuntimeAction };

let lastActiveTab: SettingsTabId = "appearance";

export default function SettingsPage(props: SettingsPageProps) {
  const t = useUiText();
  const [activeTab, setActiveTab] = useState<SettingsTabId>(lastActiveTab);
  const [searchQuery, setSearchQuery] = useState("");
  const [watchedDirectoryCount, setWatchedDirectoryCount] = useState<number | null>(null);
  const pageRef = useRef<HTMLElement | null>(null);

  useEffect(() => {
    let active = true;
    void listWatchedDirectories()
      .then((list) => {
        if (active) setWatchedDirectoryCount(list.length);
      })
      .catch(() => {});
    return () => {
      active = false;
    };
  }, []);

  const handleSelectTab = (tab: SettingsTabId) => {
    lastActiveTab = tab;
    setActiveTab(tab);
    setSearchQuery("");
    if (pageRef.current) {
      pageRef.current.scrollTop = 0;
    }
  };

  const trimmedQuery = searchQuery.trim();
  const isSearching = trimmedQuery.length > 0;
  const searchMatches = useMemo(
    () => (isSearching ? matchSettingsSearch(trimmedQuery) : new Map<SettingsTabId, Set<string>>()),
    [isSearching, trimmedQuery],
  );

  const isWindowsMlMode = Boolean(
    props.windowsMlStatus?.supported || props.inferenceRuntime?.platform === "windows",
  );
  const aiTone: "ready" | "warn" | "neutral" =
    (!isWindowsMlMode && (props.inferenceRuntime?.restartRequired || props.inferenceRuntime?.error))
      ? "warn"
      : props.hardwareAccelerationAvailable
        ? "ready"
        : "neutral";
  const systemWarn = Boolean(props.backendWarning || props.connectionError);

  const activeSection =
    SETTINGS_SECTIONS.find((section) => section.id === activeTab) ?? SETTINGS_SECTIONS[0];

  const renderPanel = (tab: SettingsTabId, visibleItems?: Set<string>) => {
    switch (tab) {
      case "appearance":
        return (
          <AppearancePanel
            colorScheme={props.colorScheme}
            accentPalette={props.accentPalette}
            onColorSchemeChange={props.onColorSchemeChange}
            onAccentPaletteChange={props.onAccentPaletteChange}
            visibleItems={visibleItems}
          />
        );
      case "browsing":
        return (
          <BrowsingPanel
            thumbnailProfile={props.thumbnailProfile}
            onThumbnailProfileChange={props.onThumbnailProfileChange}
            visibleItems={visibleItems}
          />
        );
      case "directories":
        return (
          <DirectoriesPanel
            collections={props.collections}
            visibleItems={visibleItems}
            onWatchedCountChange={setWatchedDirectoryCount}
          />
        );
      case "ai":
        return (
          <AiModelsPanel
            health={props.health}
            backendReport={props.backendReport}
            inferenceOptions={props.inferenceOptions}
            availableInferenceBackends={props.availableInferenceBackends}
            unavailableHardwareBackends={props.unavailableHardwareBackends}
            hardwareAccelerationAvailable={props.hardwareAccelerationAvailable}
            inferenceBackend={props.inferenceBackend}
            selectedModel={props.selectedModel}
            inferenceRuntime={props.inferenceRuntime}
            windowsMlStatus={props.windowsMlStatus}
            configuringRuntime={props.configuringRuntime}
            installingWindowsMl={props.installingWindowsMl}
            busy={props.busy}
            models={props.models}
            onInferenceBackendChange={props.onInferenceBackendChange}
            onConfigureCudaRuntime={props.onConfigureCudaRuntime}
            onRestartBackend={props.onRestartBackend}
            onInstallWindowsMlProviders={props.onInstallWindowsMlProviders}
            onInstallModel={props.onInstallModel}
            indexingActive={props.indexingActive}
            onIndexCreated={props.onIndexCreated}
            onSemanticModelsChanged={props.onSemanticModelsChanged}
            visibleItems={visibleItems}
          />
        );
      case "data":
        return (
          <DataMigrationPanel
            busy={props.busy}
            visibleItems={visibleItems}
            forceExpandRelink={Boolean(visibleItems?.has("data.relink"))}
          />
        );
      case "system":
        return (
          <SystemAboutPanel
            health={props.health}
            connectionError={props.connectionError}
            backendWarning={props.backendWarning}
            diagnosticsReport={props.diagnosticsReport}
            visibleItems={visibleItems}
          />
        );
    }
  };

  const matchedSections = SETTINGS_SECTIONS.filter((section) => searchMatches.has(section.id));

  return (
    <main ref={pageRef} className="section-page settings-page">
      <header className="section-header settings-header">
        <div className="settings-header-title">
          <h1>{t("应用设置")}</h1>
        </div>
        <div className="settings-search" role="search">
          <Search size={15} className="settings-search-icon" aria-hidden="true" />
          <input
            type="search"
            value={searchQuery}
            placeholder={t("搜索设置（CUDA、备份、词典…）")}
            aria-label={t("搜索设置")}
            onChange={(event) => setSearchQuery(event.target.value)}
            onKeyDown={(event) => {
              if (event.key === "Escape" && searchQuery) {
                event.stopPropagation();
                setSearchQuery("");
              }
            }}
          />
          {searchQuery ? (
            <button
              type="button"
              className="settings-search-clear"
              aria-label={t("清除搜索")}
              onClick={() => setSearchQuery("")}
            >
              <X size={14} aria-hidden="true" />
            </button>
          ) : null}
        </div>
      </header>

      <div className="settings-shell">
        <SettingsNav
          activeTab={activeTab}
          isSearching={isSearching}
          indicators={{
            watchedDirectoryCount,
            aiTone,
            systemWarn,
          }}
          onSelectTab={handleSelectTab}
        />

        <div className="settings-content">
          {isSearching ? (
            <div className="settings-search-results" role="region" aria-label={t("设置搜索结果")}>
              <div className="settings-pane-heading">
                <h2>{t("搜索结果")}</h2>
                <p>
                  {matchedSections.length > 0
                    ? t("找到 {0} 个相关分组，包含“{1}”。", matchedSections.length, trimmedQuery)
                    : t("未找到与“{0}”匹配的设置项。", trimmedQuery)}
                </p>
              </div>
              {matchedSections.length > 0 ? (
                <div className="settings-search-groups">
                  {matchedSections.map((section) => (
                    <div key={section.id} className="settings-search-group">
                      <div className="settings-search-group-header">
                        <span>{t(section.label)}</span>
                        <button
                          type="button"
                          className="ghost compact"
                          onClick={() => handleSelectTab(section.id)}
                        >
                          {t("进入分区")}
                        </button>
                      </div>
                      {renderPanel(section.id, searchMatches.get(section.id))}
                    </div>
                  ))}
                </div>
              ) : (
                <div className="settings-search-empty">
                  <Search size={22} aria-hidden="true" />
                  <strong>{t("没有找到匹配的设置")}</strong>
                  <span>{t("试试输入其他关键词，例如“主题”“CUDA”“模型”“备份”或“词典”。")}</span>
                  <button
                    type="button"
                    className="secondary compact"
                    onClick={() => setSearchQuery("")}
                  >
                    {t("清除搜索")}
                  </button>
                </div>
              )}
            </div>
          ) : (
            <div
              key={activeSection.id}
              id={`settings-panel-${activeSection.id}`}
              role="tabpanel"
              aria-labelledby={`settings-tab-${activeSection.id}`}
              className="settings-tabpanel"
            >
              <div className="settings-pane-heading">
                <h2>{t(activeSection.label)}</h2>
                <p>{t(activeSection.description)}</p>
              </div>
              {renderPanel(activeSection.id)}
            </div>
          )}
        </div>
      </div>
    </main>
  );
}
