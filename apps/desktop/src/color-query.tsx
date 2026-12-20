import { useUiText } from "./ui-text";
import { useState } from "react";
import { Plus, X } from "lucide-react";

export type ColorTerm = { bucket: number } | { rgb: number; tolerance: number };
export type ColorGroup = "all" | "any" | "none";
export type ColorFilter = Record<ColorGroup, ColorTerm[]>;
export const emptyColors = (): ColorFilter => ({ all: [], any: [], none: [] });
export const colorGroups = [["all", "全部包含"], ["any", "任一包含"], ["none", "排除"]] as const;
export const colorBuckets = [
  ["红", "#d65353"], ["橙", "#d77d43"], ["黄", "#c5a83c"],
  ["黄绿", "#88a842"], ["绿", "#43a160"], ["青绿", "#3e9b86"],
  ["青", "#3c9da8"], ["天蓝", "#448bb7"], ["蓝", "#526fc0"],
  ["紫", "#765dba"], ["洋红", "#a653a8"], ["粉红", "#c9527c"], ["中性", "#8c9093"],
] as const;
export const colorTermKey = (term: ColorTerm) => "bucket" in term ? `b${term.bucket}` : `r${term.rgb}/${term.tolerance}`;
export const colorTermLabel = (term: ColorTerm, t?: ReturnType<typeof useUiText>) => {
  if ("bucket" in term) {
    const label = colorBuckets[term.bucket][0];
    return t ? t("{0}色系", t(label)) : `${label}色系`;
  }
  const hex = `#${term.rgb.toString(16).padStart(6, "0").toUpperCase()}`;
  const percent = Math.round(term.tolerance * 100);
  return t ? t("{0}（容差 {1}%）", hex, percent) : `${hex}（容差 ${percent}%）`;
};
export const cloneColors = (colors: ColorFilter): ColorFilter => ({
  all: colors.all.map((term) => ({ ...term })),
  any: colors.any.map((term) => ({ ...term })),
  none: colors.none.map((term) => ({ ...term })),
});
export const isColorFilter = (value: unknown): value is ColorFilter => {
  if (!value || typeof value !== "object") return false;
  const record = value as Record<string, unknown>;
  return Object.keys(record).every((key) => ["all", "any", "none"].includes(key)) &&
    colorGroups.every(([group]) => Array.isArray(record[group]) && record[group].every((term: unknown) => {
      if (!term || typeof term !== "object") return false;
      const t = term as Record<string, unknown>;
      if ("bucket" in t) return Object.keys(t).length === 1 && Number.isInteger(t.bucket) && Number(t.bucket) >= 0 && Number(t.bucket) <= 12;
      return Object.keys(t).length === 2 && Number.isInteger(t.rgb) && Number(t.rgb) >= 0 && Number(t.rgb) <= 0xffffff &&
        typeof t.tolerance === "number" && Number.isFinite(t.tolerance) && t.tolerance >= 0 && t.tolerance <= 1;
    })) && colorGroups.reduce((count, [group]) => count + (record[group] as unknown[]).length, 0) <= 24;
};

export default function ColorQuery({ value, onChange }: { value: ColorFilter; onChange: (value: ColorFilter) => void }) {
  const [hex, setHex] = useState("#808080");
  const [tolerance, setTolerance] = useState("10");
  const t = useUiText();
  const [error, setError] = useState<string | null>(null);
  const add = (term: ColorTerm) => {
    // Dominant-color selections are deliberately conjunctive. Keeping one
    // destination also makes a multi-color query predictable: every selected
    // color must be present in the image palette.
    if (value.all.some((item) => colorTermKey(item) === colorTermKey(term))) return;
    if (value.all.length + value.any.length + value.none.length >= 24) {
      setError("最多添加 24 个颜色条件。");
      return;
    }
    setError(null);
    onChange({ ...value, all: [...value.all, term], any: [], none: [] });
  };
  const remove = (term: ColorTerm) => onChange({
    ...value, all: value.all.filter((item) => colorTermKey(item) !== colorTermKey(term)), any: [], none: [],
  });
  const addCustom = () => {
    if (!/^#?[0-9a-f]{6}$/i.test(hex.trim())) { setError("请输入 6 位 HEX 颜色，例如 #336699。"); return; }
    const percent = Number(tolerance);
    if (!tolerance.trim() || !Number.isFinite(percent) || percent < 0 || percent > 100) { setError("颜色容差应在 0–100% 之间。"); return; }
    add({ rgb: Number.parseInt(hex.trim().replace(/^#/, ""), 16), tolerance: percent / 100 });
  };
  return <>
    <strong className="color-filter-heading">{t("主导色")}</strong>
    <div className="color-filter-swatches">{colorBuckets.map(([label, color], bucket) => {
      const selected = value.all.some((term) => "bucket" in term && term.bucket === bucket);
      return <button type="button" key={bucket} className={selected ? "active" : ""} aria-pressed={selected} title={t(label)} aria-label={t(label)} onClick={() => selected ? remove({ bucket }) : add({ bucket })}><i style={{ backgroundColor: color }} /></button>;
    })}</div>
    <div className="custom-color-filter">
      <label className="custom-color-picker"><span>{t("自定义颜色")}</span><input type="color" aria-label={t("选择自定义颜色")} value={/^#?[0-9a-f]{6}$/i.test(hex) ? `#${hex.replace(/^#/, "")}` : "#808080"} onChange={(event) => setHex(event.target.value)} /></label>
      <input type="text" aria-label={t("自定义颜色十六进制值")} value={hex} maxLength={7} spellCheck={false} onChange={(event) => setHex(event.target.value)} />
      <label className="color-tolerance-input"><span>{t("容差 %")}</span><input type="number" aria-label={t("自定义颜色容差百分比")} min="0" max="100" value={tolerance} onChange={(event) => setTolerance(event.target.value)} /></label>
      <button type="button" className="secondary compact" onClick={addCustom}><Plus size={14} />{t("添加颜色")}</button>
    </div>
    {error && <p className="detail-error" role="alert">{t(error)}</p>}
    {value.all.length > 0 && <div className="color-condition-group">
      <strong>{t("已选 {0}", value.all.length)}</strong><div>{value.all.map((term) => {
        const label = colorTermLabel(term, t);
        return <button type="button" key={colorTermKey(term)} className="secondary compact" aria-label={t("移除{0}", label)} onClick={() => remove(term)}>
        <i aria-hidden="true" style={{ background: "bucket" in term ? colorBuckets[term.bucket][1] : `#${term.rgb.toString(16).padStart(6, "0")}` }} />{label}<X size={12} />
      </button>;
      })}</div>
    </div>}
  </>;
}
