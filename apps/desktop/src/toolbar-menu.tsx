import { createPortal } from "react-dom";
import { useCallback, useEffect, useId, useLayoutEffect, useRef, useState, type CSSProperties, type ReactNode } from "react";
import { ChevronDown, type LucideIcon } from "lucide-react";
import { focusBesideTrigger, isOverlayTarget, overlayPortalAttributes, visibleFocusableElements } from "./dialog";

interface Props {
  label: string;
  icon?: LucideIcon;
  children: (close: () => void) => ReactNode;
  disabled?: boolean;
  fixedWidth?: boolean;
  align?: "start" | "end";
  contentRole?: "menu" | "dialog";
  popoverWidth?: number;
  popoverClassName?: string;
}

export default function ToolbarMenu({ label, icon: Icon, children, disabled = false, fixedWidth = false, align = "end", contentRole = "menu", popoverWidth, popoverClassName = "" }: Props) {
  const overlayId = useId();
  const menuId = useId();
  const [open, setOpen] = useState(false);
  const rootRef = useRef<HTMLDivElement>(null);
  const triggerRef = useRef<HTMLButtonElement>(null);
  const popoverRef = useRef<HTMLDivElement>(null);
  const initialFocus = useRef<"first" | "last">("first");
  const [popoverStyle, setPopoverStyle] = useState<CSSProperties>({});

  const positionPopover = useCallback(() => {
    const trigger = triggerRef.current;
    if (!trigger) return;
    const bounds = trigger.getBoundingClientRect();
    const width = Math.min(window.innerWidth - 16, popoverWidth ?? (fixedWidth ? 104 : 230));
    const left = align === "start" ? bounds.left : bounds.right - width;
    const below = Math.max(0, window.innerHeight - bounds.bottom - 13);
    const above = Math.max(0, bounds.top - 13);
    const desired = Math.min(520, popoverRef.current?.scrollHeight || 320);
    const openAbove = below < desired && above > below;
    const maxHeight = Math.min(520, openAbove ? above : below);
    setPopoverStyle({
      top: openAbove ? bounds.top - Math.min(desired, maxHeight) - 5 : bounds.bottom + 5,
      left: Math.max(8, Math.min(window.innerWidth - width - 8, left)),
      width,
      maxHeight,
    });
  }, [align, fixedWidth, popoverWidth]);

  useEffect(() => {
    if (!open) return;
    const close = (event: Event) => {
      if (event instanceof KeyboardEvent) {
        if (event.key !== "Escape") return;
        const nestedPortal = event.target instanceof Element ? event.target.closest<HTMLElement>("[data-overlay-owner]") : null;
        if (nestedPortal && nestedPortal.dataset.overlayOwner !== overlayId) return;
        event.preventDefault();
        event.stopPropagation();
        triggerRef.current?.focus();
      } else if (isOverlayTarget(event.target, rootRef.current)) return;
      setOpen(false);
    };
    window.addEventListener("keydown", close, true);
    window.addEventListener("pointerdown", close, true);
    return () => {
      window.removeEventListener("keydown", close, true);
      window.removeEventListener("pointerdown", close, true);
    };
  }, [open, overlayId]);

  useEffect(() => {
    if (disabled) setOpen(false);
  }, [disabled]);

  useLayoutEffect(() => {
    if (!open) return;
    positionPopover();
    const frame = window.requestAnimationFrame(() => {
      const items = visibleFocusableElements(popoverRef.current!);
      (initialFocus.current === "last" ? items.at(-1) : items[0])?.focus();
    });
    window.addEventListener("resize", positionPopover);
    window.addEventListener("scroll", positionPopover, true);
    const observer = new ResizeObserver(positionPopover);
    if (popoverRef.current?.firstElementChild) observer.observe(popoverRef.current.firstElementChild);
    return () => {
      window.cancelAnimationFrame(frame);
      observer.disconnect();
      window.removeEventListener("resize", positionPopover);
      window.removeEventListener("scroll", positionPopover, true);
    };
  }, [open, positionPopover]);

  const close = () => {
    setOpen(false);
    // Focus before an action can open a dialog so that dialog restores the trigger.
    triggerRef.current?.focus();
  };

  return (
    <div ref={rootRef} data-overlay-id={overlayId} className={`toolbar-menu${open ? " open" : ""}${fixedWidth ? " fixed-width" : ""}`}>
      <button
        ref={triggerRef}
        type="button"
        className="secondary toolbar-menu-trigger"
        aria-haspopup={contentRole}
        aria-controls={open ? menuId : undefined}
        aria-expanded={open}
        disabled={disabled}
        onClick={() => { initialFocus.current = "first"; setOpen((current) => !current); }}
        onKeyDown={(event) => {
          if (event.key !== "ArrowDown" && event.key !== "ArrowUp") return;
          event.preventDefault();
          initialFocus.current = event.key === "ArrowUp" ? "last" : "first";
          setOpen(true);
        }}
      >
        {Icon ? <Icon size={15} aria-hidden="true" /> : null}
        <span>{label}</span>
        <ChevronDown size={13} aria-hidden="true" />
      </button>
      {open ? createPortal(
        <div ref={popoverRef} id={menuId} {...overlayPortalAttributes(triggerRef.current)} data-overlay-owner={overlayId} className={`toolbar-menu-popover toolbar-menu-portal align-${align}${fixedWidth ? " fixed-width-popover" : ""} ${popoverClassName}`} role={contentRole} aria-label={label} style={popoverStyle} onKeyDown={(event) => {
          if (event.defaultPrevented) return;
          if (contentRole === "dialog" && (event.ctrlKey || event.metaKey) && event.key.toLowerCase() === "a" &&
              !(event.target instanceof Element && event.target.closest("input, textarea, [contenteditable='true']"))) {
            event.preventDefault();
            return;
          }
          if (event.key === "Tab") {
            if (contentRole === "dialog") {
              const items = visibleFocusableElements(popoverRef.current!);
              const boundary = event.shiftKey ? items[0] : items.at(-1);
              if (document.activeElement !== boundary) return;
            }
            event.preventDefault();
            setOpen(false);
            focusBesideTrigger(triggerRef.current, event.shiftKey);
            return;
          }
          if (contentRole === "dialog") return;
          if (!["ArrowDown", "ArrowUp", "Home", "End"].includes(event.key) || event.target instanceof HTMLInputElement) return;
          event.preventDefault();
          const items = visibleFocusableElements(popoverRef.current!);
          const index = items.indexOf(document.activeElement as HTMLElement);
          const next = event.key === "Home" ? 0 : event.key === "End" ? items.length - 1
            : (index + (event.key === "ArrowDown" ? 1 : -1) + items.length) % items.length;
          items[next]?.focus();
        }}>
          {children(close)}
        </div>,
        document.body,
      ) : null}
    </div>
  );
}
