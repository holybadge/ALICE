import { useCallback, useEffect, useId, useLayoutEffect, useRef, useState, type FormEvent, type ReactNode } from "react";
import { createPortal } from "react-dom";
import { X } from "lucide-react";
import { callBackend, type JsonObject } from "./backend";
import { useUiText } from "./ui-text";
import { useTagTranslations } from "./tag-translations";
import { categoryName, type TagSearchItem, type TagSearchResponse } from "./tag-types";

interface Props {
  ariaLabel: string;
  disabled?: boolean;
  placeholder?: string;
  renderActions: (tag: TagSearchItem) => ReactNode;
  onPrimarySelect?: (tag: TagSearchItem) => void;
  floatingResults?: boolean;
  inline?: boolean;
  closeOnAction?: boolean;
  onWarning?: (message: string) => void;
}

export function tagCategoryLabel(category: number, t: ReturnType<typeof useUiText>) {
  return category === 0 || category === 4 || category === 9
    ? t(categoryName(category))
    : t("类别 {0}", category);
}

export default function TagSearch({
  ariaLabel,
  disabled = false,
  placeholder,
  renderActions,
  onPrimarySelect,
  floatingResults = false,
  inline = false,
  closeOnAction = true,
  onWarning,
}: Props) {
  const t = useUiText();
  const resultId = useId();
  const { language, getPrimary, searchNames } = useTagTranslations();
  const [query, setQuery] = useState("");
  const [results, setResults] = useState<TagSearchItem[]>([]);
  const [searched, setSearched] = useState(false);
  const [resultsOpen, setResultsOpen] = useState(false);
  const [busy, setBusy] = useState(false);
  const [error, setError] = useState<string | null>(null);
  const composing = useRef(false);
  const debounceTimer = useRef<number | null>(null);
  const requestGeneration = useRef(0);
  const root = useRef<HTMLDivElement>(null);
  const inputRef = useRef<HTMLInputElement>(null);
  const resultsRef = useRef<HTMLDivElement>(null);

  const clearPendingDebounce = useCallback(() => {
    if (debounceTimer.current !== null) {
      window.clearTimeout(debounceTimer.current);
      debounceTimer.current = null;
    }
  }, []);

  useEffect(() => () => {
    clearPendingDebounce();
    requestGeneration.current += 1;
  }, [clearPendingDebounce]);

  // Visibility is an input intent, never a side effect of receiving results.
  // In particular, refocusing the input from a portal must not reopen it.
  const dismiss = useCallback(() => {
    clearPendingDebounce();
    requestGeneration.current += 1;
    setBusy(false);
    setResultsOpen(false);
  }, [clearPendingDebounce]);

  const dismissAndFocus = useCallback(() => {
    dismiss();
    inputRef.current?.focus({ preventScroll: true });
  }, [dismiss]);

  useEffect(() => {
    if (disabled) dismiss();
  }, [disabled, dismiss]);

  const showResults = resultsOpen && (
    results.length > 0 || (inline && (Boolean(error) || (searched && results.length === 0)))
  );
  const usePortal = floatingResults && showResults;

  useLayoutEffect(() => {
    const panel = resultsRef.current;
    const anchor = root.current;
    if (!usePortal || !panel || !anchor) return;
    const scroller = anchor.closest(".filters");
    const anchorEl = (inline ? anchor.closest(".omni-search") : null) ?? anchor;
    const position = () => {
      const rect = anchorEl.getBoundingClientRect();
      const bounds = scroller?.getBoundingClientRect();
      if (!rect.width || (bounds && (rect.bottom <= bounds.top || rect.top >= bounds.bottom))) {
        dismiss();
        return;
      }
      const below = window.innerHeight - rect.bottom - 12;
      const above = rect.top - 46;
      const upwards = below < 240 && above > below;
      const width = inline ? Math.max(rect.width, Math.min(460, window.innerWidth - 24)) : rect.width;
      const left = Math.max(12, Math.min(rect.left, window.innerWidth - width - 12));
      panel.style.left = `${Math.round(left)}px`;
      panel.style.width = `${Math.round(width)}px`;
      panel.style.maxHeight = `${Math.max(120, Math.round(upwards ? above : below))}px`;
      if (upwards) {
        panel.style.top = "auto";
        panel.style.bottom = `${Math.round(window.innerHeight - rect.top + 6)}px`;
      } else {
        panel.style.top = `${Math.round(rect.bottom + 6)}px`;
        panel.style.bottom = "auto";
      }
    };
    position();
    window.addEventListener("resize", position);
    scroller?.addEventListener("scroll", position);
    return () => {
      window.removeEventListener("resize", position);
      scroller?.removeEventListener("scroll", position);
    };
  }, [dismiss, inline, usePortal]);

  useEffect(() => {
    if (!resultsOpen) return;
    const dismissOutside = (event: Event) => {
      const target = event.target;
      if (target instanceof Node && !root.current?.contains(target) && !resultsRef.current?.contains(target)) dismiss();
    };
    const closeOnEscape = (event: KeyboardEvent) => {
      if (event.key !== "Escape" || event.defaultPrevented || event.isComposing) return;
      event.preventDefault();
      event.stopPropagation();
      dismissAndFocus();
    };
    document.addEventListener("pointerdown", dismissOutside, true);
    document.addEventListener("focusin", dismissOutside, true);
    document.addEventListener("keydown", closeOnEscape);
    return () => {
      document.removeEventListener("pointerdown", dismissOutside, true);
      document.removeEventListener("focusin", dismissOutside, true);
      document.removeEventListener("keydown", closeOnEscape);
    };
  }, [dismiss, dismissAndFocus, resultsOpen]);

  const executeSearch = useCallback(async (rawQuery: string, explicit: boolean) => {
    const trimmed = rawQuery.trim();
    if (!trimmed) {
      setResults([]);
      setSearched(false);
      setResultsOpen(false);
      setError(null);
      if (explicit) {
        const message = t("请输入标签关键词后再查找。");
        setError(message);
        if (inline) setResultsOpen(true);
        onWarning?.(message);
      }
      return;
    }

    const generation = ++requestGeneration.current;
    setBusy(true);
    setError(null);
    try {
      const translatedMatches = searchNames(trimmed, 40);
      const params: JsonObject = {
        schemaVersion: 1,
        query: trimmed,
        limit: 40,
      };
      if (translatedMatches.length > 0) params.names = translatedMatches;
      const response = await callBackend<TagSearchResponse>("tags.search", params);
      if (generation !== requestGeneration.current) return;
      setResults(response.tags);
      setSearched(true);
    } catch (reason) {
      if (generation !== requestGeneration.current) return;
      setError(reason instanceof Error ? reason.message : String(reason));
      setResults([]);
      setSearched(false);
    } finally {
      if (generation === requestGeneration.current) setBusy(false);
    }
  }, [inline, onWarning, searchNames, t]);

  // Schedule exactly once per edit. Parent renders (e.g. job progress or a
  // new onWarning callback) must neither restart nor resurrect a request.
  const edit = (value: string) => {
    dismiss();
    setQuery(value);
    setResults([]);
    setSearched(false);
    setError(null);
    if (disabled || composing.current || !value.trim()) return;
    setResultsOpen(true);
    debounceTimer.current = window.setTimeout(() => {
      debounceTimer.current = null;
      void executeSearch(value, false);
    }, 240);
  };

  const selectPrimary = useCallback((tag: TagSearchItem) => {
    if (!onPrimarySelect) return;
    onPrimarySelect(tag);
    dismiss();
    setQuery("");
    setResults([]);
    setSearched(false);
    setError(null);
    inputRef.current?.focus({ preventScroll: true });
  }, [dismiss, onPrimarySelect]);

  const search = (event: FormEvent<HTMLFormElement>) => {
    event.preventDefault();
    if (disabled || composing.current) return;
    if (onPrimarySelect && resultsOpen && results.length > 0) {
      selectPrimary(results[0]);
      return;
    }
    dismiss();
    setResultsOpen(true);
    void executeSearch(query, true);
  };

  const resultsNode = showResults ? (
    <div
      className={floatingResults ? "search-results-container inline-tag-results-portal" : "search-results-container"}
      ref={resultsRef}
      data-overlay-owner={floatingResults ? "gallery-filters" : undefined}
    >
      {error ? (
        <p className="detail-error inline-tag-feedback" role="alert">{error}</p>
      ) : results.length === 0 ? (
        <p className="detail-muted inline-tag-feedback" role="status">{t("未找到匹配标签，请换用其他中英文关键词。")}</p>
      ) : (
        <>
          <div className="search-results-bar">
            <span>{t("匹配 {0} 项", results.length)}</span>
            <button
              type="button"
              className="search-results-dismiss"
              onClick={dismissAndFocus}
            >
              {t("收起结果")}
            </button>
          </div>
          <ul
            id={resultId}
            className="tag-list search-results"
            aria-label={t("标签搜索结果")}
            onClick={(event) => {
              const target = event.target instanceof Element ? event.target : null;
              if (closeOnAction && target?.closest("button")) {
                dismissAndFocus();
              }
            }}
          >
            {results.map((tag) => {
              const primary = getPrimary(tag.name);
              const hasDistinctTranslation = Boolean(primary && primary.toLowerCase() !== tag.name.toLowerCase());
              const heading = language === "en" || !hasDistinctTranslation ? tag.name : primary!;
              const secondaryTag = hasDistinctTranslation
                ? (language === "en" ? primary! : tag.name)
                : null;
              return (
                <li key={tag.tagId}>
                  {onPrimarySelect ? (
                    <button
                      type="button"
                      className="tag-search-item-primary"
                      onClick={() => selectPrimary(tag)}
                    >
                      <div className="tag-search-item-title">
                        <strong title={hasDistinctTranslation ? `${primary} (${tag.name})` : tag.name}>{heading}</strong>
                        {secondaryTag ? <code className="tag-raw-name">{secondaryTag}</code> : null}
                      </div>
                      <div className="tag-search-item-meta">
                        <span className="tag-search-category">{tagCategoryLabel(tag.category, t)}</span>
                        <span className="tag-search-count">{tag.sourceCount.toLocaleString()}</span>
                      </div>
                    </button>
                  ) : (
                    <div className="tag-search-item-copy">
                      <div className="tag-search-item-title">
                        <strong title={hasDistinctTranslation ? `${primary} (${tag.name})` : tag.name}>{heading}</strong>
                        {secondaryTag ? <code className="tag-raw-name">{secondaryTag}</code> : null}
                      </div>
                      <div className="tag-search-item-meta">
                        <span className="tag-search-category">{tagCategoryLabel(tag.category, t)}</span>
                        <span className="tag-search-count">{tag.sourceCount.toLocaleString()}</span>
                      </div>
                    </div>
                  )}
                  {renderActions(tag)}
                </li>
              );
            })}
          </ul>
        </>
      )}
    </div>
  ) : null;

  return (
    <div
      className={inline ? "tag-search inline" : "tag-search"}
      ref={root}
    >
      <form role="search" aria-label={ariaLabel} aria-busy={busy} onSubmit={(event) => void search(event)}>
        <input
          ref={inputRef}
          type="search"
          name="tag-query"
          autoComplete="off"
          spellCheck={false}
          aria-label={ariaLabel}
          aria-controls={showResults && results.length ? resultId : undefined}
          value={query}
          onChange={(event) => edit(event.currentTarget.value)}
          onCompositionStart={() => { composing.current = true; dismiss(); }}
          onCompositionEnd={(event) => { composing.current = false; edit(event.currentTarget.value); }}
          onClick={() => { if (searched && !composing.current) setResultsOpen(true); }}
          onKeyDown={(event) => {
            if (event.key !== "ArrowDown" || event.nativeEvent.isComposing) return;
            if (!resultsOpen && searched) {
              event.preventDefault();
              setResultsOpen(true);
              return;
            }
            const firstAction = (resultsRef.current ?? root.current)?.querySelector<HTMLButtonElement>(".search-results button:not([disabled])");
            if (firstAction) { event.preventDefault(); firstAction.focus(); }
          }}
          placeholder={placeholder ?? t("输入中文或英文标签…")}
          disabled={disabled}
        />
        {inline ? (
          query.length > 0 ? (
            <button
              type="button"
              className="query-input-clear"
              title={t("清空标签搜索")}
              aria-label={t("清空标签搜索")}
              onClick={() => {
                edit("");
                inputRef.current?.focus();
              }}
            >
              <X size={13} aria-hidden="true" />
            </button>
          ) : null
        ) : (
          <button disabled={disabled || busy}>{busy ? t("查找中…") : t("查找标签")}</button>
        )}
      </form>
      {!inline && error && <p className="detail-error" role="alert">{error}</p>}
      {!inline && searched && results.length === 0 && <p className="detail-muted" role="status">{t("匹配标签列表为空，请换用其他中文或英文关键词。")}</p>}
      {floatingResults ? (resultsNode ? createPortal(resultsNode, document.body) : null) : resultsNode}
    </div>
  );
}
