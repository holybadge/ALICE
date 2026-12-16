import { useDesktopPreferences } from "./preferences";
import { useUiText } from "./ui-text";
import { useEffect, useRef, useState } from "react";
import { FolderOpen, GripVertical, Pencil, Plus } from "lucide-react";
import { useThumbnailUrl } from "./thumbnail-store";

function CollectionCover({ coverImageId }: { coverImageId: string | null }) {
  const thumbnail = useThumbnailUrl(coverImageId);
  return (
    <span className={`collection-cover${thumbnail ? " ready" : ""}`} aria-hidden="true">
      {thumbnail
        ? <img src={thumbnail} alt="" draggable={false} />
        : <FolderOpen size={34} />}
    </span>
  );
}

interface Collection {
  id: string;
  name: string;
  createdAt: number;
  updatedAt: number;
  imageCount: number;
  coverImageId: string | null;
}

interface Props {
  collections: Collection[];
  customOrderEnabled: boolean;
  disabled: boolean;
  onCreate: () => void;
  onOpen: (id: string) => void;
  onEdit: (id: string) => void;
  onReorder: (draggedId: string, targetId: string) => void;
  selectedIds: ReadonlySet<string>;
}

export default function CollectionGrid({ collections, customOrderEnabled, disabled, onCreate, onOpen, onEdit, onReorder, selectedIds }: Props) {
  const t = useUiText();
  const english = useDesktopPreferences().uiLanguage === "en";
  const [draggedId, setDraggedId] = useState<string | null>(null);
  const draggedIdRef = useRef<string | null>(null);
  const lastTargetIdRef = useRef<string | null>(null);

  useEffect(() => {
    if (!draggedId) return;
    const move = (event: PointerEvent) => {
      const target = document.elementFromPoint(event.clientX, event.clientY)?.closest<HTMLElement>("[data-collection-id]");
      const targetId = target?.dataset.collectionId;
      if (targetId && targetId !== draggedIdRef.current && targetId !== lastTargetIdRef.current) {
        lastTargetIdRef.current = targetId;
        onReorder(draggedIdRef.current!, targetId);
      }
    };
    const finish = () => {
      draggedIdRef.current = null;
      lastTargetIdRef.current = null;
      setDraggedId(null);
    };
    window.addEventListener("pointermove", move, true);
    window.addEventListener("pointerup", finish, true);
    window.addEventListener("pointercancel", finish, true);
    window.addEventListener("blur", finish);
    return () => {
      window.removeEventListener("pointermove", move, true);
      window.removeEventListener("pointerup", finish, true);
      window.removeEventListener("pointercancel", finish, true);
      window.removeEventListener("blur", finish);
    };
  }, [draggedId, onReorder]);

  const moveWithKeyboard = (id: string, offset: number) => {
    const index = collections.findIndex((collection) => collection.id === id);
    const target = collections[index + offset];
    if (target) onReorder(id, target.id);
  };

  return (
    <section className={`collection-grid${customOrderEnabled ? " custom-order" : ""}${draggedId ? " is-reordering" : ""}`} aria-label={t("图库列表")}>
      <button type="button" className="collection-card create" disabled={disabled} onClick={() => onCreate()}>
        <Plus size={28} />
        <strong>{t("新建图库")}</strong>
      </button>
      {collections.map((collection) => (
        <article className={`collection-card${selectedIds.has(collection.id) ? " selected" : ""}${draggedId === collection.id ? " dragging" : ""}`} data-collection-id={collection.id} key={collection.id}>
          <button type="button" className="collection-card-open" aria-pressed={selectedIds.has(collection.id)} onClick={() => onOpen(collection.id)}>
            <CollectionCover coverImageId={collection.coverImageId} />
            <span className="collection-card-copy">
              <strong>{collection.name}</strong>
              <span>{english ? `${collection.imageCount} ${collection.imageCount === 1 ? "image" : "images"}` : `${collection.imageCount} 张图片`}</span>
            </span>
          </button>
          <button
            type="button"
            className="collection-edit icon-button secondary"
            title={english ? `Edit ${collection.name}` : `编辑 ${collection.name}`}
            aria-label={english ? `Edit ${collection.name}` : `编辑 ${collection.name}`}
            disabled={disabled}
            onClick={() => onEdit(collection.id)}
          >
            <Pencil size={15} />
          </button>
          {customOrderEnabled && <button
            type="button"
            className="collection-order-handle icon-button secondary"
            title={english ? `Reorder ${collection.name}` : `调整 ${collection.name} 的顺序`}
            aria-label={english ? `Reorder ${collection.name}` : `调整 ${collection.name} 的顺序`}
            disabled={disabled}
            onPointerDown={(event) => {
              if (event.button !== 0) return;
              event.preventDefault();
              event.stopPropagation();
              draggedIdRef.current = collection.id;
              lastTargetIdRef.current = null;
              setDraggedId(collection.id);
            }}
            onKeyDown={(event) => {
              if (["ArrowLeft", "ArrowUp", "ArrowRight", "ArrowDown"].includes(event.key)) {
                event.preventDefault();
                moveWithKeyboard(collection.id, event.key === "ArrowLeft" || event.key === "ArrowUp" ? -1 : 1);
              }
            }}
          ><GripVertical size={16} /></button>}
        </article>
      ))}
    </section>
  );
}
