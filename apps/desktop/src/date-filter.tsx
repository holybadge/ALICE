import { useCallback, useEffect, useId, useLayoutEffect, useMemo, useRef, useState, type CSSProperties } from "react";
import { createPortal } from "react-dom";
import { CalendarDays, X } from "lucide-react";
import ChoiceMenu from "./choice-menu";
import { focusBesideTrigger, isOverlayTarget, overlayPortalAttributes, visibleFocusableElements } from "./dialog";
import { useUiText } from "./ui-text";

interface Props {
  ariaLabel: string;
  value: string;
  onChange: (value: string) => void;
}

const parseParts = (value: string) => {
  const match = /^(\d{4})-(\d{2})-(\d{2})$/.exec(value);
  const fallback = new Date();
  return match
    ? { year: Number(match[1]), month: Number(match[2]), day: Number(match[3]) }
    : { year: fallback.getFullYear(), month: fallback.getMonth() + 1, day: fallback.getDate() };
};

export default function DateFilter({ ariaLabel, value, onChange }: Props) {
  const t = useUiText();
  const overlayId = useId();
  const popoverId = useId();
  const root = useRef<HTMLDivElement>(null);
  const triggerRef = useRef<HTMLButtonElement>(null);
  const popoverRef = useRef<HTMLDivElement>(null);
  const [open, setOpen] = useState(false);
  const [popoverStyle, setPopoverStyle] = useState<CSSProperties>({});
  const [parts, setParts] = useState(() => parseParts(value));
  const currentYear = new Date().getFullYear();
  const years = useMemo(() => {
    const first = Math.max(currentYear + 1, parts.year);
    const last = Math.min(currentYear - 119, parts.year);
    return Array.from({ length: first - last + 1 }, (_, index) => first - index);
  }, [currentYear, parts.year]);
  const dayCount = new Date(parts.year, parts.month, 0).getDate();
  const safeDay = Math.min(parts.day, dayCount);

  const close = useCallback(() => {
    setOpen(false);
    triggerRef.current?.focus();
  }, []);

  useEffect(() => {
    if (!open) return;
    const closeOutside = (event: PointerEvent) => {
      if (!isOverlayTarget(event.target, root.current)) setOpen(false);
    };
    const closeOnEscape = (event: KeyboardEvent) => {
      if (event.key !== "Escape" || event.defaultPrevented) return;
      event.preventDefault();
      event.stopPropagation();
      close();
    };
    document.addEventListener("pointerdown", closeOutside, true);
    document.addEventListener("keydown", closeOnEscape);
    return () => {
      document.removeEventListener("pointerdown", closeOutside, true);
      document.removeEventListener("keydown", closeOnEscape);
    };
  }, [close, open]);

  useLayoutEffect(() => {
    if (!open) return;
    const position = () => {
      const bounds = triggerRef.current?.getBoundingClientRect();
      if (!bounds) return;
      const width = Math.min(310, window.innerWidth - 16);
      const height = popoverRef.current?.offsetHeight || 150;
      const below = window.innerHeight - bounds.bottom - 8;
      const top = below >= height || bounds.top < height + 8 ? bounds.bottom + 5 : bounds.top - height - 5;
      setPopoverStyle({ position: "fixed", width, left: Math.max(8, Math.min(bounds.left, window.innerWidth - width - 8)), top: Math.max(8, Math.min(top, window.innerHeight - height - 8)), maxHeight: window.innerHeight - 16, overflowY: "auto" });
    };
    position();
    const frame = window.requestAnimationFrame(() => visibleFocusableElements(popoverRef.current!)[0]?.focus());
    window.addEventListener("resize", position);
    window.addEventListener("scroll", position, true);
    return () => {
      window.cancelAnimationFrame(frame);
      window.removeEventListener("resize", position);
      window.removeEventListener("scroll", position, true);
    };
  }, [open]);

  const commit = () => {
    onChange(`${parts.year.toString().padStart(4, "0")}-${parts.month.toString().padStart(2, "0")}-${safeDay.toString().padStart(2, "0")}`);
    close();
  };

  return (
    <div className="date-filter" ref={root} data-overlay-id={overlayId} onKeyDown={(event) => {
      if (open && event.key === "Escape" && !event.defaultPrevented) {
        event.preventDefault();
        event.stopPropagation();
        close();
      }
    }}>
      <button ref={triggerRef} type="button" className="date-filter-trigger secondary" aria-label={ariaLabel} aria-haspopup="dialog" aria-controls={open ? popoverId : undefined} aria-expanded={open} onClick={() => {
        if (open) close();
        else { setParts(parseParts(value)); setOpen(true); }
      }}>
        <CalendarDays size={15} aria-hidden="true" />
        <span>{value || t("选择日期")}</span>
      </button>
      {value && <button type="button" className="date-filter-clear icon-button secondary" title={t("清除{0}", ariaLabel)} aria-label={t("清除{0}", ariaLabel)} onClick={() => onChange("")}><X size={13} aria-hidden="true" /></button>}
      {open && createPortal(
        <div ref={popoverRef} id={popoverId} data-overlay-id={popoverId} {...overlayPortalAttributes(triggerRef.current)} data-overlay-owner={overlayId} className="date-filter-popover" role="dialog" aria-label={ariaLabel} style={popoverStyle} onKeyDown={(event) => {
          if (event.key !== "Tab" || event.defaultPrevented) return;
          const elements = visibleFocusableElements(popoverRef.current!);
          if ((event.shiftKey && document.activeElement === elements[0]) || (!event.shiftKey && document.activeElement === elements.at(-1))) {
            event.preventDefault();
            setOpen(false);
            focusBesideTrigger(triggerRef.current, event.shiftKey);
          }
        }}>
          <div className="date-filter-parts">
            <label><span>{t("年")}</span><ChoiceMenu ariaLabel={t("年份")} value={String(parts.year)} options={years.map((year) => ({ value: String(year), label: String(year) }))} onChange={(year) => setParts((current) => ({ ...current, year: Number(year) }))} /></label>
            <label><span>{t("月")}</span><ChoiceMenu ariaLabel={t("月份")} value={String(parts.month)} options={Array.from({ length: 12 }, (_, index) => ({ value: String(index + 1), label: t("{0} 月", index + 1) }))} onChange={(month) => setParts((current) => ({ ...current, month: Number(month) }))} /></label>
            <label><span>{t("日")}</span><ChoiceMenu ariaLabel={t("日期")} value={String(safeDay)} options={Array.from({ length: dayCount }, (_, index) => ({ value: String(index + 1), label: t("{0} 日", index + 1) }))} onChange={(day) => setParts((current) => ({ ...current, day: Number(day) }))} /></label>
          </div>
          <div className="date-filter-actions"><button type="button" className="secondary compact" onClick={close}>{t("取消")}</button><button type="button" className="compact" onClick={commit}>{t("完成")}</button></div>
        </div>,
        document.body,
      )}
    </div>
  );
}
