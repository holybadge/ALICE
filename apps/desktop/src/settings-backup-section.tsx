import { useUiText } from "./ui-text";
import SettingsHelp from "./settings-help";
import { useState } from "react";
import { open, save } from "@tauri-apps/plugin-dialog";
import { DatabaseBackup, HardDriveDownload, ShieldCheck, TriangleAlert } from "lucide-react";
import {
  createCatalogBackup,
  inspectCatalogBackup,
  restoreCatalogBackup,
  type CatalogBackupInfo,
} from "./backend";
import { formatBytes } from "./filter-model";

interface Props {
  busy: boolean;
}

export default function SettingsBackupSection({ busy }: Props) {
  const t = useUiText();
  const [backupBusy, setBackupBusy] = useState(false);
  const [statusMessage, setStatusMessage] = useState<string | null>(null);
  const [errorMessage, setErrorMessage] = useState<string | null>(null);
  const [pendingRestore, setPendingRestore] = useState<CatalogBackupInfo | null>(null);

  const handleCreateBackup = async () => {
    if (busy || backupBusy) return;
    setErrorMessage(null);
    setStatusMessage(null);
    try {
      const stamp = new Date().toISOString().slice(0, 10);
      const destination = await save({
        title: t("保存整库快照备份"),
        defaultPath: `alice-catalog-${stamp}.alicebackup`,
        filters: [{ name: t("ALICE 整库备份"), extensions: ["alicebackup"] }],
      });
      if (!destination) return;
      setBackupBusy(true);
      const info = await createCatalogBackup(destination);
      setStatusMessage(
        t("已生成一致性整库备份：{0} 张图片、{1} 个图库（{2}，SHA-256 {3}…）。",
          info.imageCount.toLocaleString(), info.collectionCount, formatBytes(info.fileSize), info.databaseSha256.slice(0, 12)),
      );
    } catch (reason) {
      setErrorMessage(reason instanceof Error ? reason.message : String(reason));
    } finally {
      setBackupBusy(false);
    }
  };

  const handlePickRestore = async () => {
    if (busy || backupBusy) return;
    setErrorMessage(null);
    setStatusMessage(null);
    try {
      const selected = await open({
        title: t("选择整库备份快照"),
        multiple: false,
        directory: false,
        filters: [{ name: t("ALICE 整库备份"), extensions: ["alicebackup"] }],
      });
      if (!selected || Array.isArray(selected)) return;
      setBackupBusy(true);
      const info = await inspectCatalogBackup(selected);
      setPendingRestore(info);
    } catch (reason) {
      setPendingRestore(null);
      setErrorMessage(reason instanceof Error ? reason.message : String(reason));
    } finally {
      setBackupBusy(false);
    }
  };

  const handleConfirmRestore = async () => {
    if (!pendingRestore || busy || backupBusy) return;
    setErrorMessage(null);
    setStatusMessage(null);
    setBackupBusy(true);
    try {
      const info = await restoreCatalogBackup(pendingRestore.path);
      setPendingRestore(null);
      setStatusMessage(
        t("已恢复整库快照（{0} 张图片、{1} 个图库），后端已热重载；原库已留存安全副本。",
          info.imageCount.toLocaleString(), info.collectionCount),
      );
    } catch (reason) {
      setErrorMessage(reason instanceof Error ? reason.message : String(reason));
    } finally {
      setBackupBusy(false);
    }
  };

  return (
    <section className="settings-group" aria-labelledby="backup-settings-title">
      <h2 id="backup-settings-title">{t("整库备份与恢复")}</h2>
      <div className="setting-row">
        <span className="setting-icon"><DatabaseBackup size={19} /></span>
        <div className="setting-copy">
          <div className="setting-title">
            <strong>{t("本机整库一致性快照")}</strong>
            <SettingsHelp label={t("整库备份说明")}>
              {t("使用 SQLite VACUUM INTO 生成含 SHA-256 校验清单的")} <code>.alicebackup</code> {t("快照，完整保留全部图库、标签、人工审核、收藏备注与重复判定；适合本机灾备与换机迁移。")}
            </SettingsHelp>
          </div>
        </div>
        <div className="setting-inline-actions" aria-label={t("整库备份操作")}>
          <button
            type="button"
            className="secondary icon-text"
            disabled={busy || backupBusy}
            onClick={() => void handleCreateBackup()}
          >
            <HardDriveDownload size={15} />{t("创建整库备份")}
          </button>
          <button
            type="button"
            className="secondary icon-text"
            disabled={busy || backupBusy}
            onClick={() => void handlePickRestore()}
          >
            <DatabaseBackup size={15} />{t("从备份恢复")}
          </button>
        </div>
      </div>

      {statusMessage ? (
        <div className="backup-feedback success" role="status">
          <ShieldCheck size={15} aria-hidden="true" />
          <span>{statusMessage}</span>
        </div>
      ) : null}

      {errorMessage ? (
        <div className="backup-feedback error" role="alert">
          <TriangleAlert size={15} aria-hidden="true" />
          <span>{errorMessage}</span>
        </div>
      ) : null}

      {pendingRestore ? (
        <div className="backup-restore-preview" role="region" aria-label={t("待恢复备份校验结果")}>
          <div className="backup-restore-preview-copy">
            <strong>{t("备份完整性校验通过（Schema v{0}）", pendingRestore.schemaVersion)}</strong>
            <div className="backup-restore-meta">
              <span>{t("{0} 张图片", pendingRestore.imageCount.toLocaleString())}</span>
              <span>{t("{0} 个图库", pendingRestore.collectionCount)}</span>
              <span>{t("数据库 {0}", formatBytes(pendingRestore.databaseSize))}</span>
              <span>{t("创建于 {0}", new Date(pendingRestore.createdAt).toLocaleString())}</span>
            </div>
            <small>
              {t("恢复前会自动保留当前数据库副本，并热重载本地图库服务；原图文件位置不会被修改。")}
            </small>
          </div>
          <div className="setting-inline-actions">
            <button
              type="button"
              className="secondary compact"
              disabled={backupBusy}
              onClick={() => setPendingRestore(null)}
            >
              {t("取消")}
            </button>
            <button
              type="button"
              className="compact"
              disabled={backupBusy}
              onClick={() => void handleConfirmRestore()}
            >
              {backupBusy ? t("正在恢复…") : t("确认恢复此备份")}
            </button>
          </div>
        </div>
      ) : null}
    </section>
  );
}
