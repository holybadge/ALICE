import { useSyncExternalStore } from "react";
import type { TagConflictPolicy } from "./backend";

export type DefaultGalleryMode = "masonry" | "grid" | "list";
export type TagDisplayLanguage = "zh" | "bilingual" | "en";
export type UiLanguage = "zh-CN" | "en";
export type TagImportConflictAction = "manual" | Exclude<TagConflictPolicy, "skip">;
export interface DesktopPreferences {
  uiLanguage: UiLanguage;
  defaultGalleryMode: DefaultGalleryMode;
  tagDisplayLanguage: TagDisplayLanguage;
  showAllSidebarTags: boolean;
  reducedMotion: boolean;
  autoWatchDirectories: boolean;
  tagImportConflictAction: TagImportConflictAction;
  colorPanelExpanded: boolean;
  notePanelExpanded: boolean;
}
const STORAGE_KEY = "tagger-desktop-preferences-v1";
const defaults: DesktopPreferences = { uiLanguage: "zh-CN", defaultGalleryMode: "masonry", tagDisplayLanguage: "zh", showAllSidebarTags: false, reducedMotion: false, autoWatchDirectories: true, tagImportConflictAction: "manual", colorPanelExpanded: true, notePanelExpanded: true };
let snapshot = defaults;
const listeners = new Set<() => void>();
const parse = (): DesktopPreferences => {
  try {
    const raw = JSON.parse(window.localStorage.getItem(STORAGE_KEY) ?? "null") as Partial<DesktopPreferences> | null;
    return {
      uiLanguage: raw?.uiLanguage === "en" ? "en" : defaults.uiLanguage,
      defaultGalleryMode: raw?.defaultGalleryMode === "grid" || raw?.defaultGalleryMode === "list" ? raw.defaultGalleryMode : defaults.defaultGalleryMode,
      tagDisplayLanguage: raw?.tagDisplayLanguage === "bilingual" || raw?.tagDisplayLanguage === "en" ? raw.tagDisplayLanguage : defaults.tagDisplayLanguage,
      showAllSidebarTags: raw?.showAllSidebarTags === true,
      reducedMotion: raw?.reducedMotion === true,
      autoWatchDirectories: raw?.autoWatchDirectories !== false,
      tagImportConflictAction: raw?.tagImportConflictAction === "overwrite" || raw?.tagImportConflictAction === "merge"
        ? raw.tagImportConflictAction : defaults.tagImportConflictAction,
      // Detail panel disclosure state is intentionally session scoped.  Do not
      // restore stale values from localStorage after restarting the app.
      colorPanelExpanded: defaults.colorPanelExpanded,
      notePanelExpanded: defaults.notePanelExpanded,
    };
  } catch { return defaults; }
};
if (typeof window !== "undefined") snapshot = parse();
const applyDocumentPreferences = () => {
  document.documentElement.lang = snapshot.uiLanguage;
  document.documentElement.dataset.motion = snapshot.reducedMotion ? "reduced" : "full";
};
const emit = () => {
  applyDocumentPreferences();
  listeners.forEach((listener) => listener());
};
export const getDesktopPreferences = () => snapshot;
export const setDesktopPreferences = (patch: Partial<DesktopPreferences>) => {
  if (Object.entries(patch).every(([key, value]) => snapshot[key as keyof DesktopPreferences] === value)) return;
  snapshot = { ...snapshot, ...patch };
  // Disclosure state (dominant colors and notes) follows the current app
  // session only. Other preferences remain persisted across launches.
  const { colorPanelExpanded: _colorPanelExpanded, notePanelExpanded: _notePanelExpanded, ...persisted } = snapshot;
  try { window.localStorage.setItem(STORAGE_KEY, JSON.stringify(persisted)); } catch { /* memory fallback */ }
  emit();
};
const subscribe = (listener: () => void) => { listeners.add(listener); return () => { listeners.delete(listener); }; };
export const useDesktopPreferences = (): DesktopPreferences => useSyncExternalStore(
  subscribe,
  getDesktopPreferences,
  () => defaults,
);
export const prefersReducedMotion = () => getDesktopPreferences().reducedMotion || window.matchMedia("(prefers-reduced-motion: reduce)").matches;
if (typeof window !== "undefined") {
  applyDocumentPreferences();
  window.addEventListener("storage", (event) => {
    if (event.key !== null && event.key !== STORAGE_KEY) return;
    snapshot = parse();
    emit();
  });
}
