import { useEffect, useState } from "react";
import { writeText } from "@tauri-apps/plugin-clipboard-manager";
import { open, save } from "@tauri-apps/plugin-dialog";
import {
  Copy,
  DatabaseBackup,
  FolderOpen,
  FolderSync,
  HardDrive,
  HardDriveDownload,
  ShieldCheck,
  TriangleAlert,
} from "lucide-react";
import {
  createCatalogBackup,
  getStorageModeInfo,
  inspectCatalogBackup,
  relinkCatalogPathPrefix,
  restoreCatalogBackup,
  type CatalogBackupInfo,
  type PathRelinkResult,
  type StorageModeInfo,
} from "../backend";
import { formatBytes } from "../filter-model";
import SettingsHelp from "../settings-help";
import { useUiText } from "../ui-text";
import { SettingsCard, SettingsCollapsible, SettingsRow } from "./settings-primitives";

export default function DataMigrationPanel({
  busy,
  visibleItems,
  forceExpandRelink = false,
}: {
  busy: boolean;
  visibleItems?: Set<string>;
  forceExpandRelink?: boolean;
}) {
  const t = useUiText();
  const [backupBusy, setBackupBusy] = useState(false);
  const [statusMessage, setStatusMessage] = useState<string | null>(null);
  const [errorMessage, setErrorMessage] = useState<string | null>(null);
  const [pendingRestore, setPendingRestore] = useState<CatalogBackupInfo | null>(null);
  const [storageInfo, setStorageInfo] = useState<StorageModeInfo | null>(null);
  const [storageCopyStatus, setStorageCopyStatus] = useState<string | null>(null);

  const [relinkExpanded, setRelinkExpanded] = useState(false);
  const [oldPrefix, setOldPrefix] = useState("");
  const [newPrefix, setNewPrefix] = useState("");
  const [relinkBusy, setRelinkBusy] = useState(false);
  const [relinkPreview, setRelinkPreview] = useState<PathRelinkResult | null>(null);
  const [relinkStatus, setRelinkStatus] = useState<string | null>(null);
  const [relinkError, setRelinkError] = useState<string | null>(null);

  const show = (id: string) => !visibleItems || visibleItems.has(id);

  useEffect(() => {
    let active = true;
    void getStorageModeInfo().then((info) => {
      if (active && info) setStorageInfo(info);
    });
    return () => {
      active = false;
    };
  }, []);

  const pickDirectoryInto = async (setter: (value: string) => void, title: string) => {
    try {
      const selected = await open({ title, directory: true, multiple: false });
      if (typeof selected === "string" && selected.trim()) {
        setter(selected);
        setRelinkPreview(null);
      }
    } catch (reason) {
      setRelinkError(reason instanceof Error ? reason.message : String(reason));
    }
  };

  const handlePreviewRelink = async () => {
    if (busy || relinkBusy) return;
    if (!oldPrefix.trim() || !newPrefix.trim()) {
      setRelinkError(t("请同时填写原根目录与新根目录的绝对路径。"));
      return;
    }
    setRelinkError(null);
    setRelinkStatus(null);
    setRelinkBusy(true);
    try {
      const preview = await relinkCatalogPathPrefix({
        oldPrefix: oldPrefix.trim(),
        newPrefix: newPrefix.trim(),
        dryRun: true,
        verifyDisk: true,
        sampleLimit: 6,
      });
      setRelinkPreview(preview);
      if (preview.matchedCount === 0) {
        setRelinkStatus(t("未匹配到该旧路径前缀下的已索引图片。"));
      }
    } catch (reason) {
      setRelinkPreview(null);
      setRelinkError(reason instanceof Error ? reason.message : String(reason));
    } finally {
      setRelinkBusy(false);
    }
  };

  const handleApplyRelink = async () => {
    if (busy || relinkBusy || !relinkPreview) return;
    setRelinkError(null);
    setRelinkStatus(null);
    setRelinkBusy(true);
    try {
      const applied = await relinkCatalogPathPrefix({
        oldPrefix: oldPrefix.trim(),
        newPrefix: newPrefix.trim(),
        dryRun: false,
        verifyDisk: true,
        sampleLimit: 6,
      });
      setRelinkPreview(null);
      setRelinkStatus(
        t(
          "已完成路径重链接：更新 {0} 条记录（磁盘存在 {1}，缺失 {2}，冲突跳过 {3}）。",
          applied.updatedCount.toLocaleString(),
          applied.existingTargetCount.toLocaleString(),
          applied.missingTargetCount.toLocaleString(),
          applied.conflictCount.toLocaleString(),
        ),
      );
    } catch (reason) {
      setRelinkError(reason instanceof Error ? reason.message : String(reason));
    } finally {
      setRelinkBusy(false);
    }
  };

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
        t(
          "已生成一致性整库备份：{0} 张图片、{1} 个图库（{2}，SHA-256 {3}…）。",
          info.imageCount.toLocaleString(),
          info.collectionCount,
          formatBytes(info.fileSize),
          info.databaseSha256.slice(0, 12),
        ),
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
        t(
          "已恢复整库快照（{0} 张图片、{1} 个图库），后端已热重载；原库已留存安全副本。",
          info.imageCount.toLocaleString(),
          info.collectionCount,
        ),
      );
    } catch (reason) {
      setErrorMessage(reason instanceof Error ? reason.message : String(reason));
    } finally {
      setBackupBusy(false);
    }
  };

  const isRelinkOpen = relinkExpanded || forceExpandRelink || Boolean(relinkPreview || relinkStatus || relinkError);

  return (
    <div className="settings-panel-stack">
      {show("data.backup") ? (
        <SettingsCard title={t("整库备份与恢复")} titleId="backup-settings-title">
          <SettingsRow
            icon={<DatabaseBackup size={18} />}
            title={t("本机整库一致性快照")}
            help={
              <SettingsHelp label={t("整库备份说明")}>
                {t("使用 SQLite VACUUM INTO 生成含 SHA-256 校验清单的")} <code>.alicebackup</code>{" "}
                {t("快照，完整保留全部图库、标签、人工审核、收藏备注与重复判定；适合本机灾备与换机迁移。")}
              </SettingsHelp>
            }
            description={t("打包完整图库索引、标签、审核与备注为单文件快照，支持完整性校验与无损恢复。")}
            control={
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
            }
          />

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
        </SettingsCard>
      ) : null}

      {show("data.relink") ? (
        <SettingsCard title={t("路径迁移")} titleId="relink-settings-title">
          <SettingsCollapsible
            icon={<FolderSync size={18} />}
            title={t("目录迁移与路径重链接")}
            summary={t("换盘符、改挂载点或搬迁原图目录后，批量重定向索引路径并保留全部标注数据。")}
            help={
              <SettingsHelp label={t("路径重链接说明")}>
                {t("当原图所在磁盘换盘符、改挂载点或整个目录搬迁后，可批量将数据库中的旧路径前缀重定向至新目录，无损保留全部标签、向量、收藏、评分与备注。")}
              </SettingsHelp>
            }
            expanded={isRelinkOpen}
            onToggle={() => setRelinkExpanded((open) => !open)}
          >
            <div className="relink-panel-body">
              <div className="relink-form">
                <label className="relink-field">
                  <span>{t("原根目录路径")}</span>
                  <div className="relink-input-row">
                    <input
                      type="text"
                      value={oldPrefix}
                      onChange={(event) => {
                        setOldPrefix(event.target.value);
                        setRelinkPreview(null);
                      }}
                      placeholder={t("原根目录路径（如 D:\\Illusts 或 /mnt/old/art）")}
                      aria-label={t("原根目录路径")}
                    />
                    <button
                      type="button"
                      className="secondary compact icon-text"
                      disabled={busy || relinkBusy}
                      onClick={() => void pickDirectoryInto(setOldPrefix, t("选择原根目录"))}
                    >
                      <FolderOpen size={14} />{t("浏览")}
                    </button>
                  </div>
                </label>

                <label className="relink-field">
                  <span>{t("新根目录路径")}</span>
                  <div className="relink-input-row">
                    <input
                      type="text"
                      value={newPrefix}
                      onChange={(event) => {
                        setNewPrefix(event.target.value);
                        setRelinkPreview(null);
                      }}
                      placeholder={t("新根目录路径（如 E:\\Illusts 或 /mnt/nas/art）")}
                      aria-label={t("新根目录路径")}
                    />
                    <button
                      type="button"
                      className="secondary compact icon-text"
                      disabled={busy || relinkBusy}
                      onClick={() => void pickDirectoryInto(setNewPrefix, t("选择新根目录"))}
                    >
                      <FolderOpen size={14} />{t("浏览")}
                    </button>
                  </div>
                </label>
              </div>

              <div className="relink-submit-row">
                <button
                  type="button"
                  className="secondary icon-text"
                  disabled={busy || relinkBusy || !oldPrefix.trim() || !newPrefix.trim()}
                  onClick={() => void handlePreviewRelink()}
                >
                  <FolderSync size={15} />{relinkBusy ? t("正在校验…") : t("预览重链接")}
                </button>
              </div>
            </div>

            {relinkStatus ? (
              <div className="backup-feedback success" role="status">
                <ShieldCheck size={15} aria-hidden="true" />
                <span>{relinkStatus}</span>
              </div>
            ) : null}

            {relinkError ? (
              <div className="backup-feedback error" role="alert">
                <TriangleAlert size={15} aria-hidden="true" />
                <span>{relinkError}</span>
              </div>
            ) : null}

            {relinkPreview && relinkPreview.matchedCount > 0 ? (
              <div className="backup-restore-preview relink-preview" role="region" aria-label={t("路径重链接预览")}>
                <div className="backup-restore-preview-copy">
                  <strong>{t("重链接预览（共匹配 {0} 条索引记录）", relinkPreview.matchedCount.toLocaleString())}</strong>
                  <div className="backup-restore-meta">
                    <span>{t("目标文件存在 {0}", relinkPreview.existingTargetCount.toLocaleString())}</span>
                    <span>{t("目标缺失 {0}", relinkPreview.missingTargetCount.toLocaleString())}</span>
                    {relinkPreview.conflictCount > 0 ? (
                      <span>{t("路径冲突将跳过 {0}", relinkPreview.conflictCount.toLocaleString())}</span>
                    ) : null}
                  </div>
                  {relinkPreview.samples.length > 0 ? (
                    <ul className="relink-sample-list">
                      {relinkPreview.samples.map((sample) => (
                        <li key={sample.imageId}>
                          <span className={`relink-badge ${sample.targetExists ? "ok" : "miss"}`}>
                            {sample.targetExists ? t("已找到") : t("缺失")}
                          </span>
                          <code title={`${sample.oldPath} -> ${sample.newPath}`}>
                            {sample.oldPath} → {sample.newPath}
                          </code>
                        </li>
                      ))}
                    </ul>
                  ) : null}
                </div>
                <div className="setting-inline-actions">
                  <button
                    type="button"
                    className="secondary compact"
                    disabled={relinkBusy}
                    onClick={() => setRelinkPreview(null)}
                  >
                    {t("取消")}
                  </button>
                  <button
                    type="button"
                    className="compact"
                    disabled={relinkBusy || relinkPreview.matchedCount <= relinkPreview.conflictCount}
                    onClick={() => void handleApplyRelink()}
                  >
                    {relinkBusy ? t("正在重链接…") : t("确认执行重链接")}
                  </button>
                </div>
              </div>
            ) : null}
          </SettingsCollapsible>
        </SettingsCard>
      ) : null}

      {show("data.storage") && storageInfo ? (
        <SettingsCard title={t("存储位置")} titleId="storage-settings-title">
          <SettingsRow
            icon={<HardDrive size={18} />}
            title={t("数据目录与便携模式")}
            badges={
              <span className="setting-badge">
                {storageInfo.portable ? t("便携模式") : t("标准模式")}
              </span>
            }
            description={
              <>
                <code className="storage-path-pill" title={storageInfo.dataDir}>
                  {storageInfo.dataDir}
                </code>
                <span className="storage-portable-tip">
                  {t("在程序同级目录创建 portable.flag 文件（或设置 ALICE_PORTABLE_DIR 环境变量）并重启即可启用免安装便携模式。")}
                </span>
              </>
            }
            control={
              <div className="setting-inline-actions">
                <button
                  type="button"
                  className="secondary compact icon-text"
                  onClick={() => {
                    void writeText(storageInfo.dataDir).then(() => {
                      setStorageCopyStatus(t("已复制数据目录路径。"));
                    });
                  }}
                >
                  <Copy size={14} />{t("复制路径")}
                </button>
              </div>
            }
          />
          {storageCopyStatus ? (
            <div className="backup-feedback success" role="status">
              <ShieldCheck size={15} aria-hidden="true" />
              <span>{storageCopyStatus}</span>
            </div>
          ) : null}
        </SettingsCard>
      ) : null}
    </div>
  );
}
