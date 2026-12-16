import { useEffect, useId, useRef, useState, type ReactNode } from "react";
import { createPortal } from "react-dom";

interface Props {
  ariaLabel: string;
  children: ReactNode;
  onClose: () => void;
  busy?: boolean;
  alert?: boolean;
  className?: string;
}

const focusableSelector = [
  "button:not([disabled])", "input:not([disabled])", "select:not([disabled])",
  "textarea:not([disabled])", "[href]", "[tabindex]:not([tabindex='-1'])",
].join(",");
const modalStack: HTMLElement[] = [];

export const visibleFocusableElements = (root: ParentNode): HTMLElement[] =>
  [...root.querySelectorAll<HTMLElement>(focusableSelector)].filter((element) =>
    element.tabIndex >= 0 && element.getClientRects().length > 0 &&
    getComputedStyle(element).visibility === "visible" && !element.closest("[inert]"));

/** A body portal belongs to its trigger's overlay, including nested date/select menus. */
export function isOverlayTarget(target: EventTarget | null, root: HTMLElement | null): boolean {
  if (!(target instanceof Node) || !root) return false;
  if (root.contains(target)) return true;
  let portal = (target instanceof Element ? target : target.parentElement)?.closest<HTMLElement>("[data-overlay-owner]");
  const visited = new Set<string>();
  while (portal?.dataset.overlayOwner && !visited.has(portal.dataset.overlayOwner)) {
    const ownerId = portal.dataset.overlayOwner;
    visited.add(ownerId);
    const owner = document.querySelector<HTMLElement>(`[data-overlay-id="${CSS.escape(ownerId)}"]`);
    if (!owner) return false;
    if (root.contains(owner)) return true;
    portal = owner.closest<HTMLElement>("[data-overlay-owner]");
  }
  return false;
}

export function overlayPortalAttributes(trigger: HTMLElement | null) {
  return {
    "data-overlay-owner": trigger?.closest<HTMLElement>("[data-overlay-id]")?.dataset.overlayId,
    "data-modal-portal": trigger?.closest("[aria-modal='true'], [data-modal-portal='true']") ? "true" : undefined,
  };
}

/** Tab from a portaled menu continues beside its trigger, not at the end of body. */
export function focusBesideTrigger(trigger: HTMLElement | null, backwards: boolean) {
  if (!trigger) return;
  const scope = trigger.closest<HTMLElement>("[role='dialog'], [role='alertdialog']") ?? document;
  const elements = visibleFocusableElements(scope).filter((element) => {
    const portal = element.closest("[data-overlay-owner]");
    return !portal || portal === scope;
  });
  const index = elements.indexOf(trigger);
  const next = elements[(index + (backwards ? -1 : 1) + elements.length) % elements.length];
  (next ?? trigger).focus();
}

export default function Dialog({ ariaLabel, children, onClose, busy = false, alert = false, className = "" }: Props) {
  const overlayId = useId();
  const dialogRef = useRef<HTMLElement>(null);
  const [restoreFocus] = useState(() => document.activeElement instanceof HTMLElement ? document.activeElement : null);

  useEffect(() => {
    const dialog = dialogRef.current;
    if (!dialog) return;
    modalStack.push(dialog);
    const preferred = dialog.querySelector<HTMLElement>("[data-autofocus], [autofocus]");
    const initial = preferred && !preferred.matches(":disabled") ? preferred : visibleFocusableElements(dialog)[0] ?? dialog;
    const frame = window.requestAnimationFrame(() => initial.focus());
    const containFocus = (event: FocusEvent) => {
      if (modalStack.at(-1) !== dialog || isOverlayTarget(event.target, dialog)) return;
      (visibleFocusableElements(dialog)[0] ?? dialog).focus();
    };
    document.addEventListener("focusin", containFocus);
    return () => {
      window.cancelAnimationFrame(frame);
      document.removeEventListener("focusin", containFocus);
      const index = modalStack.indexOf(dialog);
      if (index >= 0) modalStack.splice(index, 1);
      if (restoreFocus?.isConnected) restoreFocus.focus();
    };
  }, [restoreFocus]);

  return createPortal(
    <div className="modal-backdrop" role="presentation" onMouseDown={(event) => {
      if (event.target === event.currentTarget && !busy) onClose();
    }}>
      <section
        ref={dialogRef}
        data-overlay-id={overlayId}
        className={`modal${className ? ` ${className}` : ""}`}
        role={alert ? "alertdialog" : "dialog"}
        aria-modal="true"
        aria-label={ariaLabel}
        aria-busy={busy || undefined}
        tabIndex={-1}
        onKeyDown={(event) => {
          if (event.defaultPrevented || modalStack.at(-1) !== dialogRef.current) return;
          if (event.key === "Escape") {
            event.preventDefault();
            event.stopPropagation();
            if (!busy) onClose();
            return;
          }
          if (event.key !== "Tab") return;
          const focusable = visibleFocusableElements(dialogRef.current!);
          const first = focusable[0];
          const last = focusable.at(-1);
          if (!first) {
            event.preventDefault();
            dialogRef.current?.focus();
          } else if (event.shiftKey && (document.activeElement === first || document.activeElement === dialogRef.current)) {
            event.preventDefault();
            last?.focus();
          } else if (!event.shiftKey && document.activeElement === last) {
            event.preventDefault();
            first.focus();
          }
        }}
      >
        {children}
      </section>
    </div>,
    document.body,
  );
}
