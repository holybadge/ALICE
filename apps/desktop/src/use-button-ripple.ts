import { useCallback, useEffect, type KeyboardEvent as ReactKeyboardEvent, type PointerEvent as ReactPointerEvent } from "react";
import { prefersReducedMotion } from "./preferences";

export default function useButtonRipple() {
  const addButtonRipple = useCallback((target: HTMLElement, clientX?: number, clientY?: number) => {
    if (prefersReducedMotion() || (target instanceof HTMLButtonElement && target.disabled) ||
        target.matches(".image-card-action, .collection-card-open") ||
        target.closest("[role='menu'], [role='listbox']")) return;
    const bounds = target.getBoundingClientRect();
    if (bounds.width <= 0 || bounds.height <= 0) return;
    document.querySelectorAll<HTMLElement>(".button-ripple-host").forEach((host) => host.remove());
    const computed = window.getComputedStyle(target);
    const x = clientX === undefined ? bounds.width / 2 : clientX - bounds.left;
    const y = clientY === undefined ? bounds.height / 2 : clientY - bounds.top;
    const radius = Math.max(
      Math.hypot(x, y),
      Math.hypot(bounds.width - x, y),
      Math.hypot(x, bounds.height - y),
      Math.hypot(bounds.width - x, bounds.height - y),
    );
    const ripple = document.createElement("span");
    ripple.className = "button-ripple";
    ripple.style.left = `${x - radius}px`;
    ripple.style.top = `${y - radius}px`;
    ripple.style.width = `${radius * 2}px`;
    ripple.style.height = `${radius * 2}px`;
    const host = document.createElement("span");
    host.className = "button-ripple-host";
    host.style.left = `${bounds.left}px`;
    host.style.top = `${bounds.top}px`;
    host.style.width = `${bounds.width}px`;
    host.style.height = `${bounds.height}px`;
    host.style.borderRadius = computed.borderRadius;
    host.style.color = computed.color;
    let cleanupTimer = 0;
    let targetFrame = 0;
    const cleanup = () => {
      window.clearTimeout(cleanupTimer);
      window.cancelAnimationFrame(targetFrame);
      host.remove();
    };
    const watchTarget = () => {
      if (!target.isConnected) {
        cleanup();
        return;
      }
      const current = target.getBoundingClientRect();
      if (Math.abs(current.left - bounds.left) > 1 || Math.abs(current.top - bounds.top) > 1 ||
          Math.abs(current.width - bounds.width) > 1 || Math.abs(current.height - bounds.height) > 1) {
        cleanup();
        return;
      }
      const topElement = document.elementFromPoint(
        current.left + current.width / 2,
        current.top + current.height / 2,
      );
      if (topElement && topElement !== target && !target.contains(topElement)) {
        cleanup();
        return;
      }
      targetFrame = window.requestAnimationFrame(watchTarget);
    };
    cleanupTimer = window.setTimeout(cleanup, 650);
    ripple.addEventListener("animationend", cleanup, { once: true });
    host.append(ripple);
    document.body.append(host);
    targetFrame = window.requestAnimationFrame(watchTarget);
  }, []);

  const handleRipplePointerDown = useCallback((event: ReactPointerEvent<HTMLDivElement>) => {
    if (event.button !== 0) return;
    const target = event.target instanceof Element
      ? event.target.closest("button, [role='button'].tag-focus-target")
      : null;
    if (target instanceof HTMLElement) addButtonRipple(target, event.clientX, event.clientY);
  }, [addButtonRipple]);

  const handleRippleKeyDown = useCallback((event: ReactKeyboardEvent<HTMLDivElement>) => {
    if (event.repeat || (event.key !== "Enter" && event.key !== " ")) return;
    const target = event.target instanceof Element
      ? event.target.closest("button, [role='button'].tag-focus-target")
      : null;
    if (target instanceof HTMLElement) addButtonRipple(target);
  }, [addButtonRipple]);

  useEffect(() => () => {
    document.querySelectorAll<HTMLElement>(".button-ripple-host").forEach((host) => host.remove());
  }, []);

  return { handleRipplePointerDown, handleRippleKeyDown };
}
