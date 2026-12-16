import { useUiText } from "./ui-text";
import { ArrowDown, ArrowUp } from "lucide-react";
import type { Collection, CollectionSort, Health } from "./app-types";
import ChoiceMenu from "./choice-menu";
import CollectionGrid from "./collection-grid";

export default function CollectionsPage({
  galleryTransition,
  collections,
  loadingCollections,
  collectionSort,
  collectionSortDirection,
  sortedCollections,
  busy,
  health,
  selectedCollectionCardIds,
  onCollectionSortChange,
  onToggleSortDirection,
  onCreate,
  onOpen,
  onEdit,
  onReorder,
}: {
  galleryTransition: "open" | "back";
  collections: Collection[];
  loadingCollections: boolean;
  collectionSort: CollectionSort;
  collectionSortDirection: "asc" | "desc";
  sortedCollections: Collection[];
  busy: boolean;
  health: Health | null;
  selectedCollectionCardIds: Set<string>;
  onCollectionSortChange: (sort: CollectionSort) => void;
  onToggleSortDirection: () => void;
  onCreate: () => void;
  onOpen: (id: string) => void;
  onEdit: (id: string) => void;
  onReorder: (draggedId: string, targetId: string) => void;
}) {
  const t = useUiText();
  return (
    <main className={`section-page collections-page gallery-route-${galleryTransition}`}>
      <header className="section-header">
        <h1>{t("所有图库")}</h1>
        <div className="collection-sort-tools" aria-label={t("图库排序")}>
          <ChoiceMenu<CollectionSort>
            ariaLabel={t("图库排序方式")}
            value={collectionSort}
            options={[
              { value: "createdAt", label: t("创建时间") },
              { value: "name", label: t("名称") },
              { value: "imageCount", label: t("图片数量") },
              { value: "custom", label: t("自定义") },
            ]}
            onChange={onCollectionSortChange}
          />
          <button type="button" className="icon-button secondary" title={collectionSortDirection === "asc" ? t("当前升序") : t("当前降序")} aria-label={collectionSortDirection === "asc" ? t("切换为降序") : t("切换为升序")} disabled={collectionSort === "custom"} onClick={onToggleSortDirection}>
            {collectionSortDirection === "asc" ? <ArrowUp size={17} /> : <ArrowDown size={17} />}
          </button>
        </div>
      </header>
      {loadingCollections && collections.length === 0 ? <p role="status">{t("正在加载图库…")}</p> : null}
      <CollectionGrid collections={sortedCollections} customOrderEnabled={collectionSort === "custom"} disabled={busy || !health} onCreate={onCreate} onOpen={onOpen} onEdit={onEdit} onReorder={onReorder} selectedIds={selectedCollectionCardIds} />
    </main>
  );
}
