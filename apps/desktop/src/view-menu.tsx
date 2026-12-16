import { ArrowDown, ArrowUp, Check, Columns3, Grid3X3, List, SlidersHorizontal } from "lucide-react";
import ChoiceMenu from "./choice-menu";
import ToolbarMenu from "./toolbar-menu";
import type { GalleryMode } from "./virtual-gallery";
import { useUiText } from "./ui-text";

const sortOptions = [
  { value: "importedAt", label: "导入时间" }, { value: "modifiedAt", label: "修改时间" },
  { value: "filename", label: "文件名" }, { value: "width", label: "宽度" },
  { value: "height", label: "高度" }, { value: "fileSize", label: "文件大小" },
  { value: "hue", label: "主色相" }, { value: "lightness", label: "明度" },
  { value: "random", label: "随机" },
  { value: "colorSimilarity", label: "颜色相似度" }, { value: "colorWeight", label: "匹配颜色占比" },
] as const;
export type SortField = typeof sortOptions[number]["value"];
export type SortDirection = "asc" | "desc";
const baseSortOptions = sortOptions.filter(({ value }) => value !== "colorSimilarity" && value !== "colorWeight");
const layouts = [
  { value: "masonry", label: "瀑布流", Icon: Columns3 },
  { value: "grid", label: "网格", Icon: Grid3X3 },
  { value: "list", label: "列表", Icon: List },
] as const;
const directionLabels: Record<SortField, readonly [string, string]> = {
  importedAt: ["最近优先", "最早优先"], modifiedAt: ["最近优先", "最早优先"],
  filename: ["Z → A", "A → Z"], width: ["从宽到窄", "从窄到宽"],
  height: ["从高到低", "从低到高"], fileSize: ["从大到小", "从小到大"],
  hue: ["色相降序", "色相升序"], lightness: ["从亮到暗", "从暗到亮"],
  colorSimilarity: ["相似度高优先", "相似度低优先"], colorWeight: ["占比高优先", "占比低优先"],
  random: ["降序", "升序"],
};

interface Props {
  galleryMode: GalleryMode;
  galleryScale: number;
  gridColumns: 6 | 10 | 16;
  sortField: SortField;
  sortDirection: SortDirection;
  hasColorFilter: boolean;
  onLayoutChange: (value: GalleryMode) => void;
  onScaleChange: (value: number) => void;
  onColumnsChange: (value: 6 | 10 | 16) => void;
  onSortChange: (field: SortField, direction: SortDirection) => void;
}

export default function ViewMenu({ galleryMode, galleryScale, gridColumns, sortField, sortDirection,
  hasColorFilter, onLayoutChange, onScaleChange, onColumnsChange, onSortChange }: Props) {
  const t = useUiText();
  const options = (hasColorFilter ? sortOptions : baseSortOptions).map(({ value, label }) => ({ value, label: t(label) }));
  return <ToolbarMenu label={t("视图")} icon={SlidersHorizontal} fixedWidth contentRole="dialog" popoverWidth={344} popoverClassName="view-menu-popover">
    {(close) => <div className="view-menu-content">
      <header className="view-menu-heading">
        <strong>{t("视图")}</strong><span>{t("更改即时生效")}</span>
      </header>
      <section className="view-layout-section" aria-label={t("布局与大小")}>
        <span className="view-section-label">{t("浏览布局")}</span>
        <div className="menu-layout" role="group" aria-label={t("浏览布局")}>
          {layouts.map(({ value, label, Icon }) => <button type="button" className="secondary view-option" key={value} aria-pressed={galleryMode === value} onClick={() => onLayoutChange(value)}>
            <Icon size={22} strokeWidth={1.5} aria-hidden="true" /><span>{t(label)}</span>
            {galleryMode === value ? <Check className="view-option-check" size={12} aria-hidden="true" /> : null}
          </button>)}
        </div>
        {galleryMode !== "list" ? <div className="view-size-row">
          <span className="view-section-label">{galleryMode === "grid" ? t("缩略图大小") : t("图片缩放")}</span>
          {galleryMode === "grid" ? <div className="menu-size" role="group" aria-label={t("网格大小")}>
            {([[16, "小"], [10, "中"], [6, "大"]] as const).map(([columns, label]) => <button key={columns} type="button" className="secondary view-option" aria-pressed={gridColumns === columns} onClick={() => onColumnsChange(columns)}>{t(label)}</button>)}
          </div> : <div className="menu-size" role="group" aria-label={t("瀑布流缩放")}>
            {([0.7, 0.85, 1, 1.15, 1.3] as const).map((scale) => <button key={scale} type="button" className="secondary view-option" aria-pressed={galleryScale === scale} onClick={() => onScaleChange(scale)}>{Math.round(scale * 100)}%</button>)}
          </div>}
        </div> : null}
      </section>
      <section className="view-sort-section" aria-label={t("图片排序")}>
        <span className="view-section-label">{t("排序依据")}</span>
        <ChoiceMenu ariaLabel={t("排序依据")} value={sortField} options={options} onChange={(field) => onSortChange(field, sortDirection)} />
        {sortField !== "random" ? <div className="menu-direction" role="group" aria-label={t("排序方向")}>
          {(["desc", "asc"] as const).map((direction, index) => <button type="button" key={direction} className="secondary view-option" aria-label={t("{0}（{1}）", t(directionLabels[sortField][index]), t(direction === "desc" ? "降序" : "升序"))} aria-pressed={sortDirection === direction} onClick={() => onSortChange(sortField, direction)}>
            {direction === "desc" ? <ArrowDown size={14} aria-hidden="true" /> : <ArrowUp size={14} aria-hidden="true" />}{t(directionLabels[sortField][index])}
          </button>)}
        </div> : null}
      </section>
      <footer className="view-menu-footer"><button type="button" className="secondary" aria-label={t("关闭视图菜单")} onClick={close}>{t("完成")}</button></footer>
    </div>}
  </ToolbarMenu>;
}
