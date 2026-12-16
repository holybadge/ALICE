import { FileSearch, Sparkles, Tags } from "lucide-react";
import { useUiText } from "./ui-text";

export type SearchMode = "filename" | "tags" | "semantic";

const modes = [
  { id: "filename", label: "文件名", Icon: FileSearch },
  { id: "tags", label: "标签", Icon: Tags },
  { id: "semantic", label: "语义", Icon: Sparkles },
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
  return (
    <div className="search-modes" role="group" aria-label={t("搜索方式")}>
      {modes.map(({ id, label, Icon }) =>
        id === "semantic" && !semanticAvailable ? null : (
          <button
            key={id}
            type="button"
            aria-pressed={mode === id}
            onClick={() => onChange(id)}
          >
            <Icon size={14} aria-hidden="true" />
            <span>{t(label)}</span>
          </button>
        ),
      )}
    </div>
  );
}
