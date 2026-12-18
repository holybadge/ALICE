import { useCallback, useEffect, useState } from "react";
import { open } from "@tauri-apps/plugin-dialog";
import {
  FolderPlus,
  FolderSync,
  Pause,
  Play,
  RefreshCw,
  Trash2,
  TriangleAlert,
} from "lucide-react";
import {
  listWatchedDirectories,
  setWatchedDirectoryPaused,
  syncWatchedDirectoryNow,
  unwatchDirectory,
  watchDirectory,
  type WatchedDirectoryStatus,
} from "./backend";
import type { Collection } from "./app-types";
import { useUiText } from "./ui-text";

interface Props {
  collections: Collection[];
  onCountChange?: (count: number) => void;
}

export default function SettingsWatchedDirectories({ collections, onCountChange }: Props) {
  const t = useUiText();
  const [entries, setEntries] = useState<WatchedDirectoryStatus[]>([]);
  const [loading, setLoading] = useState(true);
  const [busyPath, setBusyPath] = useState<string | null>(null);
  const [adding, setAdding] = useState(false);
  const [error, setError] = useState<string | null>(null);

  const loadEntries = useCallback(async () => {
    setLoading(true);
    try {
      const list = await listWatchedDirectories();
      setEntries(list);
      onCountChange?.(list.length);
      setError(null);
    } catch (reason) {
      setError(reason instanceof Error ? reason.message : String(reason));
    } finally {
      setLoading(false);
    }
  }, [onCountChange]);

  useEffect(() => {
    void loadEntries();
  }, [loadEntries]);

  const collectionNameMap = new Map(collections.map((item) => [item.id, item.name]));

  const handleAddDirectory = async () => {
    if (adding) return;
    setError(null);
    try {
      const selected = await open({
        title: t("选择要监控的本地目录"),
        directory: true,
        multiple: false,
      });
      if (!selected || Array.isArray(selected)) return;
      setAdding(true);
      await watchDirectory(selected, null);
      await loadEntries();
    } catch (reason) {
      setError(reason instanceof Error ? reason.message : String(reason));
    } finally {
      setAdding(false);
    }
  };

  const handleTogglePaused = async (entry: WatchedDirectoryStatus) => {
    setBusyPath(entry.path);
    setError(null);
    try {
      const updated = await setWatchedDirectoryPaused(entry.path, !entry.paused);
      setEntries((current) =>
        current.map((item) => (item.path === entry.path ? updated : item)),
      );
    } catch (reason) {
      setError(reason instanceof Error ? reason.message : String(reason));
    } finally {
      setBusyPath(null);
    }
  };

  const handleSyncNow = async (entry: WatchedDirectoryStatus) => {
    setBusyPath(entry.path);
    setError(null);
    try {
      const updated = await syncWatchedDirectoryNow(entry.path);
      setEntries((current) =>
        current.map((item) => (item.path === entry.path ? updated : item)),
      );
    } catch (reason) {
      setError(reason instanceof Error ? reason.message : String(reason));
    } finally {
      setBusyPath(null);
    }
  };

  const handleRemove = async (entry: WatchedDirectoryStatus) => {
    setBusyPath(entry.path);
    setError(null);
    try {
      await unwatchDirectory(entry.path);
      setEntries((current) => {
        const next = current.filter((item) => item.path !== entry.path);
        onCountChange?.(next.length);
        return next;
      });
    } catch (reason) {
      setError(reason instanceof Error ? reason.message : String(reason));
    } finally {
      setBusyPath(null);
    }
  };

  return (
    <div className="watched-directories-panel">
      <div className="setting-row watched-directories-row">
        <span className="setting-icon" aria-hidden="true"><FolderSync size={18} /></span>
        <div className="setting-copy">
          <div className="setting-title">
            <strong>{t("已监控的本地目录")}</strong>
            <span className="setting-badge">
              {loading ? t("检查中…") : t("{0} 个目录", entries.length)}
            </span>
          </div>
          <div className="setting-description">
            {t("监控目录中的图片新增、重命名或删除会自动增量同步到索引。")}
          </div>
          {error ? (
            <span className="watched-dir-error" role="alert">
              <TriangleAlert size={13} aria-hidden="true" />
              {error}
            </span>
          ) : null}
        </div>
        <div className="setting-control">
          <div className="setting-inline-actions">
            <button
              type="button"
              className="secondary icon-text"
              disabled={adding}
              onClick={() => void handleAddDirectory()}
            >
              <FolderPlus size={15} />{t("添加监控目录")}
            </button>
          </div>
        </div>
      </div>

      {entries.length > 0 ? (
        <ul className="watched-dir-list" aria-label={t("已监控目录列表")}>
          {entries.map((entry) => {
            const collectionName = entry.collectionId
              ? collectionNameMap.get(entry.collectionId)
              : null;
            const rowBusy = busyPath === entry.path;
            const statusText = !entry.exists
              ? t("目录缺失")
              : entry.paused
                ? t("已暂停")
                : entry.pendingSync
                  ? t("等待同步")
                  : t("监控中");
            const statusTone = !entry.exists
              ? "warning"
              : entry.paused
                ? "muted"
                : "ready";
            return (
              <li key={entry.path} className="watched-dir-item">
                <div className="watched-dir-meta">
                  <div className="watched-dir-path-line">
                    <span className={`watched-status-dot is-${statusTone}`} aria-hidden="true" />
                    <span className="watched-dir-path" title={entry.path}>{entry.path}</span>
                  </div>
                  <div className="watched-dir-badges">
                    <span className={`setting-badge watched-status-${statusTone}`}>
                      {statusText}
                    </span>
                    {collectionName ? (
                      <span className="setting-badge">{t("图库：{0}", collectionName)}</span>
                    ) : null}
                    {entry.lastError ? (
                      <span className="setting-badge warning" title={entry.lastError}>
                        {t("最近同步失败")}
                      </span>
                    ) : null}
                  </div>
                </div>
                <div className="watched-dir-actions">
                  <button
                    type="button"
                    className="ghost compact icon-text"
                    disabled={rowBusy || !entry.exists}
                    onClick={() => void handleSyncNow(entry)}
                  >
                    <RefreshCw size={13} className={rowBusy ? "is-spinning" : undefined} />
                    {t("立即同步")}
                  </button>
                  <button
                    type="button"
                    className="ghost compact icon-text"
                    disabled={rowBusy || (!entry.exists && entry.paused)}
                    onClick={() => void handleTogglePaused(entry)}
                  >
                    {entry.paused ? <Play size={13} /> : <Pause size={13} />}
                    {entry.paused ? t("恢复") : t("暂停")}
                  </button>
                  <button
                    type="button"
                    className="ghost compact icon-text danger-text"
                    disabled={rowBusy}
                    onClick={() => void handleRemove(entry)}
                  >
                    <Trash2 size={13} />
                    {t("移除")}
                  </button>
                </div>
              </li>
            );
          })}
        </ul>
      ) : !loading ? (
        <div className="watched-dir-empty-state">
          <FolderSync size={20} aria-hidden="true" />
          <p>{t("当前尚未监控任何本地目录。")}</p>
          <span>{t("点击上方「添加监控目录」，或在导入图库时开启自动监控。")}</span>
        </div>
      ) : null}
    </div>
  );
}
