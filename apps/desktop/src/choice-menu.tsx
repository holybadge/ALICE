import { useCallback, useEffect, useId, useLayoutEffect, useRef, useState, type CSSProperties } from "react";
import { createPortal } from "react-dom";
import { Check, ChevronDown } from "lucide-react";
import { focusBesideTrigger, isOverlayTarget, overlayPortalAttributes } from "./dialog";

interface ChoiceOption<Value extends string> {
  value: Value;
  label: string;
}

interface Props<Value extends string> {
  ariaLabel: string;
  value: Value;
  options: readonly ChoiceOption<Value>[];
  onChange: (value: Value) => void;
  disabled?: boolean;
  autoFocus?: boolean;
  /** Fixed portal width for dense file/option lists; prevents content-driven menu growth. */
  menuWidth?: number;
}

const rowHeight = 34;

import { useUiText } from "./ui-text";

export default function ChoiceMenu<Value extends string>({ ariaLabel, value, options, onChange, disabled = false, autoFocus = false, menuWidth }: Props<Value>) {
  const t = useUiText();
  const overlayId = useId();
  const listboxId = useId();
  const [open, setOpen] = useState(false);
  const [popoverStyle, setPopoverStyle] = useState<CSSProperties>({});
  const [focusedIndex, setFocusedIndex] = useState(0);
  const [scrollTop, setScrollTop] = useState(0);
  const hostRef = useRef<HTMLDivElement>(null);
  const triggerRef = useRef<HTMLButtonElement>(null);
  const popoverRef = useRef<HTMLDivElement>(null);
  const repositionFrame = useRef<number | null>(null);
  const optionRefs = useRef<Array<HTMLButtonElement | null>>([]);
  const typeahead = useRef({ text: "", time: 0 });
  const activeIndex = Math.max(0, options.findIndex((option) => option.value === value));

  useEffect(() => {
    if (!open) return;
    const close = (event: Event) => {
      if (event instanceof KeyboardEvent) {
        if (event.key !== "Escape") return;
        event.preventDefault();
        event.stopPropagation();
      } else if (isOverlayTarget(event.target, hostRef.current)) return;
      setOpen(false);
      if (event instanceof KeyboardEvent) triggerRef.current?.focus();
    };
    window.addEventListener("keydown", close, true);
    window.addEventListener("pointerdown", close, true);
    return () => {
      window.removeEventListener("keydown", close, true);
      window.removeEventListener("pointerdown", close, true);
    };
  }, [open]);

  useEffect(() => {
    if (disabled || options.length === 0) setOpen(false);
  }, [disabled, options.length]);

  const positionPopover = useCallback(() => {
    const trigger = triggerRef.current;
    if (!trigger) return;
    const bounds = trigger.getBoundingClientRect();
    const margin = 8;
    const width = Math.min(window.innerWidth - margin * 2, Math.max(180, menuWidth ?? bounds.width));
    const estimatedHeight = Math.min(320, options.length * rowHeight + 10);
    const below = Math.max(0, window.innerHeight - bounds.bottom - margin - 4);
    const above = Math.max(0, bounds.top - margin - 4);
    const openAbove = below < estimatedHeight && above > below;
    const maxHeight = Math.min(320, openAbove ? above : below);
    const left = Math.min(window.innerWidth - width - margin, Math.max(margin, bounds.left));
    const top = openAbove ? Math.max(margin, bounds.top - Math.min(estimatedHeight, maxHeight) - 4) : bounds.bottom + 4;
    setPopoverStyle({ left, top, width, maxHeight });
  }, [menuWidth, options.length]);

  useLayoutEffect(() => {
    if (!open) return;
    positionPopover();
    const schedulePosition = () => {
      if (repositionFrame.current !== null) return;
      repositionFrame.current = window.requestAnimationFrame(() => {
        repositionFrame.current = null;
        positionPopover();
      });
    };
    window.addEventListener("resize", schedulePosition);
    window.addEventListener("scroll", schedulePosition, true);
    return () => {
      window.removeEventListener("resize", schedulePosition);
      window.removeEventListener("scroll", schedulePosition, true);
      if (repositionFrame.current !== null) window.cancelAnimationFrame(repositionFrame.current);
      repositionFrame.current = null;
    };
  }, [open, positionPopover]);

  // The windowed rows and the physical scroller must share the same offset.
  useLayoutEffect(() => {
    if (open && popoverRef.current) popoverRef.current.scrollTop = scrollTop;
  }, [open, scrollTop]);

  useLayoutEffect(() => {
    if (open) optionRefs.current[focusedIndex]?.focus({ preventScroll: true });
  }, [focusedIndex, open]);

  const focusOption = (index: number) => {
    const next = Math.max(0, Math.min(options.length - 1, index));
    const viewport = popoverRef.current;
    const height = viewport?.clientHeight || 260;
    const currentTop = viewport?.scrollTop ?? scrollTop;
    const rowTop = next * rowHeight;
    if (rowTop < currentTop || rowTop + rowHeight > currentTop + height - 10) {
      setScrollTop(Math.max(0, rowTop - (height - rowHeight - 10) / 2));
    }
    setFocusedIndex(next);
  };

  const openMenu = (index = activeIndex) => {
    if (disabled || options.length === 0) return;
    setFocusedIndex(index);
    setScrollTop(Math.max(0, index * rowHeight - 120));
    typeahead.current = { text: "", time: 0 };
    setOpen(true);
  };

  const choose = (nextValue: Value) => {
    onChange(nextValue);
    setOpen(false);
    window.requestAnimationFrame(() => triggerRef.current?.focus());
  };

  const firstVisibleIndex = Math.max(0, Math.floor(scrollTop / rowHeight) - 4);
  const lastVisibleIndex = Math.min(options.length, firstVisibleIndex + 18);
  const renderedIndices = Array.from({ length: lastVisibleIndex - firstVisibleIndex }, (_, offset) => firstVisibleIndex + offset);
  // Mouse scrolling must not unmount the keyboard focus owner.
  if (focusedIndex < options.length && !renderedIndices.includes(focusedIndex)) {
    renderedIndices.push(focusedIndex);
    renderedIndices.sort((left, right) => left - right);
  }

  return (
    <div className={`choice-menu${open ? " open" : ""}`} ref={hostRef} data-overlay-id={overlayId}>
      <button
        type="button"
        ref={triggerRef}
        className="choice-menu-trigger"
        aria-label={ariaLabel}
        aria-haspopup="listbox"
        aria-controls={open ? listboxId : undefined}
        aria-expanded={open}
        disabled={disabled || options.length === 0}
        autoFocus={autoFocus}
        onClick={() => open ? setOpen(false) : openMenu()}
        onKeyDown={(event) => {
          if (["ArrowDown", "ArrowUp", "Home", "End"].includes(event.key)) {
            event.preventDefault();
            openMenu(event.key === "Home" ? 0 : event.key === "End" ? options.length - 1 : activeIndex);
          }
        }}
      >
        <span>{options[activeIndex]?.label ?? t("可用选项列表为空")}</span><ChevronDown size={15} aria-hidden="true" />
      </button>
      {open && createPortal(
        <div ref={popoverRef} id={listboxId} {...overlayPortalAttributes(triggerRef.current)} data-overlay-owner={overlayId} className="choice-menu-popover choice-menu-portal" role="listbox" aria-label={ariaLabel} style={popoverStyle} onScroll={(event) => setScrollTop(event.currentTarget.scrollTop)} onKeyDown={(event) => {
          if (event.key === "Tab") {
            event.preventDefault();
            setOpen(false);
            focusBesideTrigger(triggerRef.current, event.shiftKey);
          } else if (event.key === "ArrowDown" || event.key === "ArrowUp") {
            event.preventDefault();
            focusOption((focusedIndex + (event.key === "ArrowDown" ? 1 : -1) + options.length) % options.length);
          } else if (event.key === "Home" || event.key === "End") {
            event.preventDefault();
            focusOption(event.key === "Home" ? 0 : options.length - 1);
          } else if (event.key === "Enter" || event.key === " ") {
            event.preventDefault();
            const option = options[focusedIndex];
            if (option) choose(option.value);
          } else if (event.key.length === 1 && !event.ctrlKey && !event.metaKey && !event.altKey) {
            event.preventDefault();
            const now = Date.now();
            const previous = now - typeahead.current.time < 700 ? typeahead.current.text : "";
            const query = `${previous}${event.key}`.toLocaleLowerCase();
            typeahead.current = { text: query, time: now };
            const index = options.findIndex((option) => option.label.toLocaleLowerCase().startsWith(query));
            if (index >= 0) focusOption(index);
          }
        }}>
          <div className="choice-menu-virtual-list" style={{ height: options.length * rowHeight }}>
            {renderedIndices.map((index) => {
              const option = options[index];
              return <button
                ref={(element) => { optionRefs.current[index] = element; }}
                key={option.value}
                type="button"
                role="option"
                tabIndex={index === focusedIndex ? 0 : -1}
                aria-selected={option.value === value}
                aria-setsize={options.length}
                aria-posinset={index + 1}
                style={{ top: index * rowHeight + 1 }}
                onFocus={() => setFocusedIndex(index)}
                onClick={() => choose(option.value)}
              >
                <span>{option.label}</span>{option.value === value && <Check size={14} aria-hidden="true" />}
              </button>;
            })}
          </div>
        </div>,
        document.body,
      )}
    </div>
  );
}
