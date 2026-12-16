import { useSyncExternalStore } from "react";

type Listener = () => void;

/**
 * Per-image external thumbnail store.
 *
 * Unlike keeping a single Record<string, string> in React state (which triggers
 * a top-level App re-render and full object shallow copy on every batch),
 * subscriptions are keyed by imageId so only cards whose thumbnail URL actually
 * changed re-render.
 */
export class ThumbnailStore {
  private readonly entries = new Map<string, string>();
  private readonly listeners = new Map<string, Set<Listener>>();

  get(imageId: string | null | undefined): string | undefined {
    if (!imageId) return undefined;
    return this.entries.get(imageId);
  }

  has(imageId: string): boolean {
    return this.entries.has(imageId);
  }

  touch(imageIds: ReadonlyArray<string>): void {
    for (const id of imageIds) {
      const existing = this.entries.get(id);
      if (existing === undefined) continue;
      this.entries.delete(id);
      this.entries.set(id, existing);
    }
  }

  setBatch(
    updates: Readonly<Record<string, string>>,
    limit: number,
    protectedIds: ReadonlySet<string>,
  ): void {
    const changed = new Set<string>();
    for (const [id, url] of Object.entries(updates)) {
      const previous = this.entries.get(id);
      this.entries.delete(id);
      this.entries.set(id, url);
      if (previous !== url) changed.add(id);
    }
    while (this.entries.size > limit) {
      let evicted: string | undefined;
      for (const candidate of this.entries.keys()) {
        if (!protectedIds.has(candidate)) {
          evicted = candidate;
          break;
        }
      }
      if (!evicted) break;
      this.entries.delete(evicted);
      changed.add(evicted);
    }
    for (const id of changed) this.notify(id);
  }

  clear(): void {
    if (this.entries.size === 0) return;
    const previousIds = Array.from(this.entries.keys());
    this.entries.clear();
    for (const id of previousIds) this.notify(id);
  }

  subscribe(imageId: string | null | undefined, listener: Listener): () => void {
    if (!imageId) return () => {};
    let bucket = this.listeners.get(imageId);
    if (!bucket) {
      bucket = new Set();
      this.listeners.set(imageId, bucket);
    }
    bucket.add(listener);
    return () => {
      const current = this.listeners.get(imageId);
      if (!current) return;
      current.delete(listener);
      if (current.size === 0) this.listeners.delete(imageId);
    };
  }

  private notify(imageId: string): void {
    const bucket = this.listeners.get(imageId);
    if (!bucket) return;
    for (const listener of bucket) listener();
  }
}

export const thumbnailStore = new ThumbnailStore();

export function useThumbnailUrl(imageId: string | null | undefined): string | undefined {
  return useSyncExternalStore(
    (onStoreChange) => thumbnailStore.subscribe(imageId, onStoreChange),
    () => thumbnailStore.get(imageId),
    () => undefined,
  );
}
