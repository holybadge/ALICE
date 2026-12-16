import type { Collection, CollectionSort } from "./app-types";

export function sortCollections(
  collections: Collection[],
  customOrder: string[],
  sort: CollectionSort,
  direction: "asc" | "desc",
): Collection[] {
  const customRank = new Map(customOrder.map((id, index) => [id, index]));
  const sortDirection = direction === "asc" ? 1 : -1;
  return [...collections].sort((left, right) => {
    if (sort === "custom") {
      return (customRank.get(left.id) ?? Number.MAX_SAFE_INTEGER) -
        (customRank.get(right.id) ?? Number.MAX_SAFE_INTEGER) || left.createdAt - right.createdAt;
    }
    if (sort === "name") {
      return sortDirection * left.name.localeCompare(right.name, "zh-CN", { numeric: true, sensitivity: "base" });
    }
    if (sort === "imageCount") {
      return sortDirection * (left.imageCount - right.imageCount) || left.name.localeCompare(right.name, "zh-CN");
    }
    return sortDirection * (left.createdAt - right.createdAt) || left.name.localeCompare(right.name, "zh-CN");
  });
}

export function reorderCustomCollectionOrder(
  current: string[],
  collections: Collection[],
  draggedId: string,
  targetId: string,
  persist: (order: string[]) => void,
): string[] {
  const availableIds = collections.map((collection) => collection.id);
  const availableSet = new Set(availableIds);
  const currentSet = new Set(current);
  const normalized = [
    ...current.filter((id) => availableSet.has(id)),
    ...availableIds.filter((id) => !currentSet.has(id)),
  ];
  const from = normalized.indexOf(draggedId);
  const to = normalized.indexOf(targetId);
  if (from < 0 || to < 0 || from === to) return current;
  const next = [...normalized];
  next.splice(to, 0, next.splice(from, 1)[0]);
  persist(next);
  return next;
}
