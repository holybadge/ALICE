import type { KeyboardEvent } from "react";
import {
  Cpu,
  DatabaseBackup,
  FolderSync,
  Info,
  LayoutGrid,
  Palette,
} from "lucide-react";
import { useUiText } from "../ui-text";
import { SETTINGS_SECTIONS, type SettingsTabId } from "./types";

const TAB_ICONS: Record<SettingsTabId, typeof Palette> = {
  appearance: Palette,
  browsing: LayoutGrid,
  directories: FolderSync,
  ai: Cpu,
  data: DatabaseBackup,
  system: Info,
};

export interface SettingsNavIndicators {
  watchedDirectoryCount: number | null;
  aiTone: "ready" | "warn" | "neutral";
  systemWarn: boolean;
}

export default function SettingsNav({
  activeTab,
  isSearching,
  indicators,
  onSelectTab,
}: {
  activeTab: SettingsTabId;
  isSearching: boolean;
  indicators: SettingsNavIndicators;
  onSelectTab: (tab: SettingsTabId) => void;
}) {
  const t = useUiText();

  const handleKeyDown = (event: KeyboardEvent<HTMLDivElement>) => {
    const ids = SETTINGS_SECTIONS.map((item) => item.id);
    const currentIndex = ids.indexOf(activeTab);
    let nextIndex = -1;
    if (event.key === "ArrowDown" || event.key === "ArrowRight") {
      nextIndex = (currentIndex + 1) % ids.length;
    } else if (event.key === "ArrowUp" || event.key === "ArrowLeft") {
      nextIndex = (currentIndex - 1 + ids.length) % ids.length;
    } else if (event.key === "Home") {
      nextIndex = 0;
    } else if (event.key === "End") {
      nextIndex = ids.length - 1;
    }
    if (nextIndex >= 0) {
      event.preventDefault();
      const nextId = ids[nextIndex];
      onSelectTab(nextId);
      const nextBtn = event.currentTarget.querySelector<HTMLButtonElement>(
        `[data-settings-tab="${nextId}"]`,
      );
      nextBtn?.focus();
    }
  };

  return (
    <nav className="settings-nav" aria-label={t("设置分类")}>
      <div
        className="settings-nav-list"
        role="tablist"
        aria-orientation="vertical"
        onKeyDown={handleKeyDown}
      >
        {SETTINGS_SECTIONS.map((section) => {
          const Icon = TAB_ICONS[section.id];
          const selected = !isSearching && activeTab === section.id;
          return (
            <button
              key={section.id}
              type="button"
              role="tab"
              id={`settings-tab-${section.id}`}
              aria-selected={selected}
              aria-controls={`settings-panel-${section.id}`}
              tabIndex={selected || (isSearching && section.id === activeTab) ? 0 : -1}
              data-settings-tab={section.id}
              className={`settings-nav-item${selected ? " active" : ""}`}
              onClick={() => onSelectTab(section.id)}
            >
              <span className="settings-nav-icon" aria-hidden="true">
                <Icon size={17} />
              </span>
              <span className="settings-nav-label">{t(section.label)}</span>
              {section.id === "directories" &&
              indicators.watchedDirectoryCount !== null &&
              indicators.watchedDirectoryCount > 0 ? (
                <span className="settings-nav-count">
                  {indicators.watchedDirectoryCount}
                </span>
              ) : null}
              {section.id === "ai" && indicators.aiTone !== "neutral" ? (
                <span
                  className={`settings-nav-dot is-${indicators.aiTone}`}
                  aria-hidden="true"
                />
              ) : null}
              {section.id === "system" && indicators.systemWarn ? (
                <span className="settings-nav-dot is-warn" aria-hidden="true" />
              ) : null}
            </button>
          );
        })}
      </div>
    </nav>
  );
}
