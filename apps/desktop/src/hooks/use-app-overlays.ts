import { useCallback, useEffect, useState, type Dispatch, type SetStateAction } from "react";
import { isOverlayTarget } from "../dialog";
import type { ImageContextMenu } from "../app-types";
import type { PrimaryView } from "../sidebar";

interface UseAppOverlaysArgs {
  view: PrimaryView;
  inspectorExpanded: boolean;
  filtersExpanded: boolean;
  setFiltersExpanded: Dispatch<SetStateAction<boolean>>;
  imageContextMenu: ImageContextMenu | null;
  setImageContextMenu: Dispatch<SetStateAction<ImageContextMenu | null>>;
  selectionActionsExpanded: boolean;
  setSelectionActionsExpanded: Dispatch<SetStateAction<boolean>>;
}

export function useAppOverlays({
  view,
  inspectorExpanded,
  filtersExpanded,
  setFiltersExpanded,
  imageContextMenu,
  setImageContextMenu,
  selectionActionsExpanded,
  setSelectionActionsExpanded,
}: UseAppOverlaysArgs) {
  const [inspectorContentMounted, setInspectorContentMounted] = useState(true);
  const [browserFullscreen, setBrowserFullscreen] = useState(false);

  const isBrowserView = view === "overview" || view === "browser";
  const toggleBrowserFullscreen = useCallback(() => {
    setBrowserFullscreen((current) => !current);
  }, []);

  useEffect(() => {
    if (!isBrowserView && browserFullscreen) {
      setBrowserFullscreen(false);
    }
  }, [browserFullscreen, isBrowserView]);

  useEffect(() => {
    const handleFullscreenShortcut = (event: KeyboardEvent) => {
      if (event.defaultPrevented) return;
      const target = event.target instanceof Element ? event.target : null;
      if (target?.closest("[aria-modal='true'], [data-modal-portal='true']")) return;
      if (event.key === "F11" && !event.ctrlKey && !event.metaKey && !event.altKey && !event.shiftKey) {
        if (!isBrowserView) return;
        event.preventDefault();
        setBrowserFullscreen((current) => !current);
        return;
      }
      if (event.key === "Escape" && browserFullscreen) {
        if (filtersExpanded || imageContextMenu || selectionActionsExpanded) return;
        if (
          document.querySelector(
            ".modal-backdrop, [aria-modal='true'], [data-modal-portal='true'], .toolbar-menu-popover, .view-menu-popover, .choice-menu-popover, .tag-context-menu",
          )
        ) {
          return;
        }
        if (target?.closest(".omni-search input")) {
          event.preventDefault();
          (target as HTMLElement).blur();
          return;
        }
        if (target?.closest("input, textarea, select, [contenteditable='true']")) return;
        event.preventDefault();
        setBrowserFullscreen(false);
      }
    };
    window.addEventListener("keydown", handleFullscreenShortcut);
    return () => window.removeEventListener("keydown", handleFullscreenShortcut);
  }, [browserFullscreen, filtersExpanded, imageContextMenu, isBrowserView, selectionActionsExpanded]);

  useEffect(() => {
    if (inspectorExpanded) {
      setInspectorContentMounted(true);
      return;
    }
    const timer = window.setTimeout(() => setInspectorContentMounted(false), 260);
    return () => window.clearTimeout(timer);
  }, [inspectorExpanded]);

  useEffect(() => {
    const handleShortcut = (event: KeyboardEvent) => {
      if (event.defaultPrevented) return;
      if (!(event.ctrlKey || event.metaKey) || event.altKey || event.shiftKey) return;
      if (event.key.toLowerCase() !== "k") return;
      const target = event.target instanceof Element ? event.target : null;
      if (target?.closest("[aria-modal='true'], [data-modal-portal='true']")) return;
      const input = document.querySelector<HTMLInputElement>(".omni-search input:not([disabled])");
      if (input) {
        event.preventDefault();
        input.focus({ preventScroll: true });
        input.select();
        return;
      }
      const trigger = document.querySelector<HTMLElement>(".query-console-trigger");
      if (!trigger) return;
      event.preventDefault();
      setFiltersExpanded((current) => !current);
    };
    window.addEventListener("keydown", handleShortcut);
    return () => window.removeEventListener("keydown", handleShortcut);
  }, [setFiltersExpanded]);

  useEffect(() => {
    if (!filtersExpanded) return;
    let pointerDownInsideFilters = false;
    const isWithinFiltersOrCompanion = (target: Element | null) => {
      const filterEl = document.querySelector<HTMLElement>(".filters");
      return (
        isOverlayTarget(target, filterEl) ||
        Boolean(target?.closest(".omni-search, .query-console-trigger, .floating-actions, .modal-backdrop, [data-modal-portal='true']"))
      );
    };
    const trackPointerDown = (event: PointerEvent) => {
      const target = event.target instanceof Element ? event.target : null;
      pointerDownInsideFilters = isWithinFiltersOrCompanion(target);
    };
    const closeOnEscape = (event: KeyboardEvent) => {
      if (event.key !== "Escape" || event.defaultPrevented) return;
      const target = event.target instanceof Element ? event.target : null;
      if (target?.closest("[aria-modal='true'], [data-modal-portal='true']")) return;
      setFiltersExpanded(false);
    };
    const closeOnOutsideClick = (event: Event) => {
      const startedInside = pointerDownInsideFilters;
      pointerDownInsideFilters = false;
      if (startedInside) return;
      const target = event.target instanceof Element ? event.target : null;
      if (!isWithinFiltersOrCompanion(target)) {
        setFiltersExpanded(false);
      }
    };
    window.addEventListener("pointerdown", trackPointerDown, true);
    window.addEventListener("keydown", closeOnEscape);
    window.addEventListener("click", closeOnOutsideClick);
    return () => {
      window.removeEventListener("pointerdown", trackPointerDown, true);
      window.removeEventListener("keydown", closeOnEscape);
      window.removeEventListener("click", closeOnOutsideClick);
    };
  }, [filtersExpanded, setFiltersExpanded]);

  useEffect(() => {
    if (!imageContextMenu) return;
    const menu = document.querySelector<HTMLElement>(".image-context-menu");
    const previousFocus = document.activeElement instanceof HTMLElement ? document.activeElement : null;
    const frame = window.requestAnimationFrame(() =>
      menu?.querySelector<HTMLElement>("button:not([disabled])")?.focus({ preventScroll: true }),
    );
    const close = (event: Event) => {
      const target = event.target instanceof Element ? event.target : null;
      if (event instanceof PointerEvent && target?.closest(".image-context-menu")) return;
      if (event instanceof KeyboardEvent) {
        if (["ArrowDown", "ArrowUp", "Home", "End"].includes(event.key)) {
          const buttons = [...(menu?.querySelectorAll<HTMLButtonElement>("button:not([disabled])") ?? [])];
          if (buttons.length === 0) return;
          const index = buttons.findIndex((button) => button === document.activeElement);
          const next = event.key === "Home"
            ? 0
            : event.key === "End"
              ? buttons.length - 1
              : (index + (event.key === "ArrowDown" ? 1 : -1) + buttons.length) % buttons.length;
          event.preventDefault();
          event.stopPropagation();
          buttons[next].focus({ preventScroll: true });
          return;
        }
        if (event.key !== "Escape" && event.key !== "Tab") return;
        if (event.key === "Escape") {
          event.preventDefault();
          event.stopPropagation();
        }
        if (previousFocus?.isConnected) previousFocus.focus({ preventScroll: true });
      }
      setImageContextMenu(null);
    };
    window.addEventListener("pointerdown", close, true);
    window.addEventListener("keydown", close, true);
    window.addEventListener("scroll", close, true);
    return () => {
      window.removeEventListener("pointerdown", close, true);
      window.removeEventListener("keydown", close, true);
      window.removeEventListener("scroll", close, true);
      window.cancelAnimationFrame(frame);
      if (menu?.contains(document.activeElement) && previousFocus?.isConnected) {
        previousFocus.focus({ preventScroll: true });
      }
    };
  }, [imageContextMenu, setImageContextMenu]);

  useEffect(() => {
    if (!selectionActionsExpanded) return;
    const menu = document.querySelector<HTMLElement>(".selection-actions-menu");
    const frame = window.requestAnimationFrame(() =>
      menu?.querySelector<HTMLElement>("button:not([disabled])")?.focus({ preventScroll: true }),
    );
    const close = (event: Event) => {
      if (event instanceof KeyboardEvent) {
        if (["ArrowDown", "ArrowUp", "Home", "End"].includes(event.key)) {
          const buttons = [...(menu?.querySelectorAll<HTMLButtonElement>("button:not([disabled])") ?? [])];
          if (buttons.length === 0) return;
          const index = buttons.findIndex((button) => button === document.activeElement);
          const next = event.key === "Home"
            ? 0
            : event.key === "End"
              ? buttons.length - 1
              : (index + (event.key === "ArrowDown" ? 1 : -1) + buttons.length) % buttons.length;
          event.preventDefault();
          event.stopPropagation();
          buttons[next].focus({ preventScroll: true });
          return;
        }
        if (event.key !== "Escape") return;
        event.preventDefault();
        event.stopPropagation();
        document.querySelector<HTMLElement>('.selection-toolbar button[aria-label="更多批量操作"]')?.focus({ preventScroll: true });
      }
      const target = event.target instanceof Element ? event.target : null;
      if (event instanceof PointerEvent && target?.closest(".selection-toolbar")) return;
      setSelectionActionsExpanded(false);
    };
    window.addEventListener("keydown", close, true);
    window.addEventListener("pointerdown", close, true);
    return () => {
      window.cancelAnimationFrame(frame);
      window.removeEventListener("keydown", close, true);
      window.removeEventListener("pointerdown", close, true);
    };
  }, [selectionActionsExpanded, setSelectionActionsExpanded]);

  return { inspectorContentMounted, browserFullscreen, toggleBrowserFullscreen };
}
