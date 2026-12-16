import { useCallback, useEffect, useSyncExternalStore } from "react";
import {
  getCustomTagDictionary,
  importCustomTagDictionary,
  resetCustomTagDictionary,
  syncTagDisplayLanguage,
  type CustomTagDictionaryPayload,
} from "./backend";
import { useDesktopPreferences, type TagDisplayLanguage } from "./preferences";

export interface TagTranslationSnapshot {
  ready: boolean;
  builtinCount: number;
  customCount: number;
  customSourceName: string | null;
  customUpdatedAt: number | null;
  revision: number;
}

interface SearchIndexEntry {
  key: string;
  primaryLower: string;
  aliasesLower: string[];
}

const listeners = new Set<() => void>();
let builtinOrder: string[] = [];
let builtinEntries = new Map<string, string[]>();
let customEntries = new Map<string, string[]>();
let mergedEntries = new Map<string, string[]>();
let searchIndex: SearchIndexEntry[] = [];
let loadStarted = false;
let syncedLanguage: TagDisplayLanguage | null = null;

let snapshot: TagTranslationSnapshot = {
  ready: false,
  builtinCount: 0,
  customCount: 0,
  customSourceName: null,
  customUpdatedAt: null,
  revision: 0,
};

function normalizeTagKey(raw: string): string {
  return raw.trim().toLowerCase();
}

function normalizeSearchTerm(raw: string): string {
  return raw.trim().toLowerCase().replace(/\s+/g, " ");
}

function cleanTermList(key: string, values: unknown): string[] {
  const list = Array.isArray(values) ? values : typeof values === "string" ? [values] : [];
  const cleaned: string[] = [];
  const seen = new Set<string>([key]);
  for (const item of list) {
    if (typeof item !== "string") continue;
    const compact = item.trim().replace(/\s+/g, " ");
    if (!compact) continue;
    const lowered = compact.toLowerCase();
    if (seen.has(lowered)) continue;
    seen.add(lowered);
    cleaned.push(compact);
    if (cleaned.length >= 8) break;
  }
  return cleaned;
}

function rebuildIndex(
  customMeta?: { sourceName: string | null; updatedAt: number | null },
  readyOverride?: boolean,
) {
  const nextMerged = new Map<string, string[]>();
  const orderedKeys: string[] = [];
  const seen = new Set<string>();

  for (const key of builtinOrder) {
    const terms = customEntries.get(key) ?? builtinEntries.get(key);
    if (terms && terms.length > 0) {
      nextMerged.set(key, terms);
      orderedKeys.push(key);
      seen.add(key);
    }
  }
  for (const [key, terms] of customEntries.entries()) {
    if (!seen.has(key) && terms.length > 0) {
      nextMerged.set(key, terms);
      orderedKeys.push(key);
      seen.add(key);
    }
  }

  const nextIndex: SearchIndexEntry[] = new Array(orderedKeys.length);
  for (let i = 0; i < orderedKeys.length; i += 1) {
    const key = orderedKeys[i];
    const terms = nextMerged.get(key)!;
    nextIndex[i] = {
      key,
      primaryLower: normalizeSearchTerm(terms[0]),
      aliasesLower: terms.slice(1).map(normalizeSearchTerm),
    };
  }

  mergedEntries = nextMerged;
  searchIndex = nextIndex;
  snapshot = {
    ready: readyOverride ?? snapshot.ready,
    builtinCount: builtinEntries.size,
    customCount: customEntries.size,
    customSourceName: customMeta ? customMeta.sourceName : snapshot.customSourceName,
    customUpdatedAt: customMeta ? customMeta.updatedAt : snapshot.customUpdatedAt,
    revision: snapshot.revision + 1,
  };
  listeners.forEach((listener) => listener());
}

function applyCustomPayload(payload: CustomTagDictionaryPayload | null | undefined) {
  const nextCustom = new Map<string, string[]>();
  if (payload?.entries) {
    for (const [rawKey, values] of Object.entries(payload.entries)) {
      const key = normalizeTagKey(rawKey);
      if (!key) continue;
      const cleaned = cleanTermList(key, values);
      if (cleaned.length > 0) nextCustom.set(key, cleaned);
    }
  }
  customEntries = nextCustom;
  rebuildIndex({
    sourceName: payload?.sourceName ?? null,
    updatedAt: payload?.updatedAt ?? null,
  });
}

function hasTauriRuntime(): boolean {
  return typeof window !== "undefined"
    && Boolean((window as { __TAURI_INTERNALS__?: unknown }).__TAURI_INTERNALS__);
}

export function ensureTagTranslationsLoaded(): void {
  if (loadStarted || typeof window === "undefined") return;
  loadStarted = true;
  const url = "/tag-translations-zh.json";

  void fetch(url)
    .then((response) => (response.ok ? response.json() : null))
    .then((data: { entries?: Record<string, string[]> } | null) => {
      if (data?.entries && typeof data.entries === "object") {
        const nextBuiltin = new Map<string, string[]>();
        const order: string[] = [];
        for (const [rawKey, values] of Object.entries(data.entries)) {
          const key = normalizeTagKey(rawKey);
          if (!key) continue;
          const cleaned = cleanTermList(key, values);
          if (cleaned.length > 0) {
            nextBuiltin.set(key, cleaned);
            order.push(key);
          }
        }
        builtinEntries = nextBuiltin;
        builtinOrder = order;
      }
      rebuildIndex(undefined, true);
    })
    .catch(() => {
      rebuildIndex(undefined, true);
    });

  if (hasTauriRuntime()) {
    void getCustomTagDictionary()
      .then((payload) => {
        applyCustomPayload(payload);
      })
      .catch(() => {
        /* Keep built-in dictionary when custom dictionary command is unavailable. */
      });
  }
}

export function getTagTranslationTerms(rawName: string): readonly string[] | undefined {
  return mergedEntries.get(normalizeTagKey(rawName));
}

export function getTagPrimaryTranslation(rawName: string): string | null {
  return getTagTranslationTerms(rawName)?.[0] ?? null;
}

export function formatTagLabel(rawName: string, language: TagDisplayLanguage): string {
  if (language === "en") return rawName;
  const primary = getTagPrimaryTranslation(rawName);
  if (!primary || primary.toLowerCase() === rawName.toLowerCase()) return rawName;
  if (language === "bilingual") return `${primary} (${rawName})`;
  return primary;
}

export function formatTagTitlePrefix(rawName: string, language: TagDisplayLanguage): string {
  const primary = getTagPrimaryTranslation(rawName);
  if (!primary || primary.toLowerCase() === rawName.toLowerCase()) return rawName;
  if (language === "en") return `${rawName} (${primary})`;
  return `${primary} (${rawName})`;
}

export function searchTranslatedTagNames(rawQuery: string, limit = 30): string[] {
  const query = normalizeSearchTerm(rawQuery);
  if (!query || searchIndex.length === 0) return [];

  const buckets: string[][] = [[], [], [], [], [], []];
  for (let i = 0; i < searchIndex.length; i += 1) {
    const entry = searchIndex[i];
    if (entry.primaryLower === query) {
      buckets[0].push(entry.key);
      continue;
    }
    if (entry.aliasesLower.some((alias) => alias === query)) {
      buckets[1].push(entry.key);
      continue;
    }
    if (entry.primaryLower.startsWith(query)) {
      buckets[2].push(entry.key);
      continue;
    }
    if (entry.aliasesLower.some((alias) => alias.startsWith(query))) {
      buckets[3].push(entry.key);
      continue;
    }
    if (entry.primaryLower.includes(query)) {
      buckets[4].push(entry.key);
      continue;
    }
    if (entry.aliasesLower.some((alias) => alias.includes(query))) {
      buckets[5].push(entry.key);
    }
  }

  const results: string[] = [];
  for (const bucket of buckets) {
    for (const key of bucket) {
      results.push(key);
      if (results.length >= limit) return results;
    }
  }
  return results;
}

export async function importCustomTagDictionaryFile(path: string): Promise<CustomTagDictionaryPayload> {
  const payload = await importCustomTagDictionary(path);
  applyCustomPayload(payload);
  return payload;
}

export async function resetCustomTagDictionaryFile(): Promise<CustomTagDictionaryPayload> {
  const payload = await resetCustomTagDictionary();
  applyCustomPayload(payload);
  return payload;
}

function subscribe(listener: () => void) {
  ensureTagTranslationsLoaded();
  listeners.add(listener);
  return () => {
    listeners.delete(listener);
  };
}

function getSnapshot(): TagTranslationSnapshot {
  return snapshot;
}

export function useTagTranslations() {
  const state = useSyncExternalStore(subscribe, getSnapshot, getSnapshot);
  const { tagDisplayLanguage } = useDesktopPreferences();

  useEffect(() => {
    if (!hasTauriRuntime() || syncedLanguage === tagDisplayLanguage) return;
    syncedLanguage = tagDisplayLanguage;
    void syncTagDisplayLanguage(tagDisplayLanguage).catch(() => {
      /* Ignore when running in browser-only test harnesses without the command. */
    });
  }, [tagDisplayLanguage]);

  const formatTag = useCallback(
    (rawName: string) => formatTagLabel(rawName, tagDisplayLanguage),
    [tagDisplayLanguage, state.revision],
  );

  const formatTagTitle = useCallback(
    (rawName: string) => formatTagTitlePrefix(rawName, tagDisplayLanguage),
    [tagDisplayLanguage, state.revision],
  );

  const getPrimary = useCallback(
    (rawName: string) => getTagPrimaryTranslation(rawName),
    [state.revision],
  );

  return {
    ...state,
    language: tagDisplayLanguage,
    formatTag,
    formatTagTitle,
    getPrimary,
    searchNames: searchTranslatedTagNames,
  };
}
