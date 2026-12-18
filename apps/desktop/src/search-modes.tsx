import { useEffect, useId, useRef, useState } from "react";
import { Check, ChevronDown, FileSearch, Sparkles, Tags } from "lucide-react";
import { useUiText } from "./ui-text";

export type SearchMode = "filename" | "tags" | "semantic";

const modes = [
  { id: "filename", label: "文件名", hint: "按文件名、路径或备注筛选", Icon: FileSearch },
  { id: "tags", label: "标签", hint: "按中英文标签即时筛选", Icon: Tags },
  { id: "semantic", label: "语义", hint: "自然语言或以图搜图", Icon: Sparkles },
] as const;

export default function SearchModes({
  mode,
  semanticAvailable,
  onChange,
}: {
  mode: SearchMode;
  semanticAvailable: boolean;
  onChange: (mode: SearchMode) => void;
}) {
  const t = useUiText();
  const menuId = useId();
  const [open, setOpen] = useState(false);
  const rootRef = useRef<HTMLDivElement>(null);
  const triggerRef = useRef<HTMLButtonElement>(null);
  const menuRef = useRef<HTMLDivElement>(null);

  const visibleModes = modes.filter(
    (item) => item.id !== "semantic" || semanticAvailable,
  );
  const activeMode =
    visibleModes.find((item) => item.id === mode) ?? visibleModes[0];
  const ActiveIcon = activeMode.Icon;

  useEffect(() => {
    if (!open) return;
    const handlePointerDown = (event: Event) => {
      const target = event.target;
      if (target instanceof Node && !rootRef.current?.contains(target)) {
        setOpen(false);
      }
    };
    const handleKeyDown = (event: KeyboardEvent) => {
      if (event.key !== "Escape" || event.defaultPrevented) return;
      event.preventDefault();
      event.stopPropagation();
      setOpen(false);
      triggerRef.current?.focus({ preventScroll: true });
    };
    document.addEventListener("pointerdown", handlePointerDown, true);
    document.addEventListener("keydown", handleKeyDown);
    return () => {
      document.removeEventListener("pointerdown", handlePointerDown, true);
      document.removeEventListener("keydown", handleKeyDown);
    };
  }, [open]);

  const selectMode = (next: SearchMode) => {
    setOpen(false);
    onChange(next);
  };

  const focusOption = (index: number) => {
    const items = menuRef.current?.querySelectorAll<HTMLButtonElement>(
      '[role="menuitemradio"]',
    );
    if (!items || items.length === 0) return;
    const clamped = ((index % items.length) + items.length) % items.length;
    items[clamped]?.focus();
  };

  return (
    <div className="search-mode-dropdown" ref={rootRef}>
      <button
        ref={triggerRef}
        type="button"
        className={`search-mode-trigger${open ? " open" : ""}`}
        aria-haspopup="menu"
        aria-expanded={open}
        aria-controls={open ? menuId : undefined}
        aria-label={t("搜索方式：{0}", t(activeMode.label))}
        onClick={() => setOpen((current) => !current)}
        onKeyDown={(event) => {
          if (event.key === "ArrowDown") {
            event.preventDefault();
            setOpen(true);
            window.requestAnimationFrame(() => focusOption(0));
          }
        }}
      >
        <ActiveIcon size={14} aria-hidden="true" />
        <span>{t(activeMode.label)}</span>
        <ChevronDown size={13} className="search-mode-chevron" aria-hidden="true" />
      </button>

      {open ? (
        <div
          id={menuId}
          ref={menuRef}
          className="search-mode-menu"
          role="menu"
          aria-label={t("搜索方式")}
          onKeyDown={(event) => {
            const items = Array.from(
              menuRef.current?.querySelectorAll<HTMLButtonElement>(
                '[role="menuitemradio"]',
              ) ?? [],
            );
            const currentIndex = items.indexOf(
              document.activeElement as HTMLButtonElement,
            );
            if (event.key === "ArrowDown") {
              event.preventDefault();
              focusOption(currentIndex + 1);
            } else if (event.key === "ArrowUp") {
              event.preventDefault();
              focusOption(currentIndex - 1);
            }
          }}
        >
          {visibleModes.map(({ id, label, hint, Icon }) => {
            const selected = mode === id;
            return (
              <button
                key={id}
                type="button"
                role="menuitemradio"
                aria-checked={selected}
                className={`search-mode-option${selected ? " selected" : ""}`}
                onClick={() => selectMode(id)}
              >
                <Icon size={14} className="search-mode-option-icon" aria-hidden="true" />
                <span className="search-mode-option-copy">
                  <strong>{t(label)}</strong>
                  <small>{t(hint)}</small>
                </span>
                <span className="search-mode-option-check" aria-hidden="true">
                  {selected ? <Check size={13} /> : null}
                </span>
              </button>
            );
          })}
        </div>
      ) : null}
    </div>
  );
}
