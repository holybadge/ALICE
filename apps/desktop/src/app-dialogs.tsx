import { useEffect, useState } from "react";
import { invoke } from "@tauri-apps/api/core";
import { CheckCheck, FolderInput, FolderOpen, FolderPlus, ImagePlus, Pencil, Plus, Shield, Trash2, X } from "lucide-react";
import { useThumbnailUrl } from "./thumbnail-store";
import type {
  Collection,
  CollectionTransferAction,
  CollectionTransferMode,
  DuplicateDetectionStandard,
  ImageSummary,
  CollectionImportSource,
  InstalledModel,
  PhysicalDeleteConfirmation,
  SavedQueryItem,
  TaggerpackImportReview,
} from "./app-types";
import type { ExportPrivacyOptions, TagConflictPolicy, TagExchangeDetail } from "./backend";
import { useUiText } from "./ui-text";
import { useTagTranslations } from "./tag-translations";
import { tagConfidenceLabel, tagStateLabel } from "./data-exchange";
import ChoiceMenu from "./choice-menu";
import Dialog from "./dialog";

export interface CollectionDialogState {
  mode: "create" | "edit";
  id: string | null;
}

export function CollectionDialog({
  state,
  name,
  busy,
  coverChoice,
  coverCandidates,
  automaticCoverImageId,
  localCover,
  importSources,
  pickerOpen,
  onNameChange,
  onCoverChoiceChange,
  onChooseLocalCover,
  onChooseContent,
  onClearContent,
  onRemoveContent,
  watchCoverThumbnail,
  onClose,
  onDelete,
  onSubmit,
}: {
  state: CollectionDialogState;
  name: string;
  busy: boolean;
  coverChoice: string;
  coverCandidates: ImageSummary[];
  automaticCoverImageId?: string | null;
  localCover: { path: string; preview: string } | null;
  importSources: Record<CollectionImportSource, string[]>;
  pickerOpen: boolean;
  onNameChange: (value: string) => void;
  onCoverChoiceChange: (value: string) => void;
  onChooseLocalCover: () => void;
  onChooseContent: (source: CollectionImportSource) => void;
  onClearContent: (source: CollectionImportSource) => void;
  onRemoveContent: (source: CollectionImportSource, path: string) => void;
  watchCoverThumbnail: (imageId: string) => () => void;
  onClose: () => void;
  onDelete: (collectionId: string) => void;
  onSubmit: () => void;
}) {
  const t = useUiText();
  const previewId = localCover ? null : coverChoice || automaticCoverImageId;
  const thumbnail = useThumbnailUrl(previewId);
  const coverThumbnail = localCover?.preview ?? thumbnail;
  useEffect(() => {
    if (previewId && !thumbnail) return watchCoverThumbnail(previewId);
  }, [previewId, thumbnail, watchCoverThumbnail]);
  const isCreate = state.mode === "create";
  return (
    <Dialog className="collection-dialog" ariaLabel={isCreate ? t("新建图库") : t("编辑图库")} busy={busy} onClose={onClose}>
      <form className="collection-dialog-form" onSubmit={(event) => { event.preventDefault(); onSubmit(); }}>
        <header className="collection-dialog-heading">
          <div className="collection-dialog-title-group">
            <span className="collection-dialog-badge" aria-hidden="true">
              {isCreate ? <FolderPlus size={18} /> : <Pencil size={17} />}
            </span>
            <h2>{isCreate ? t("新建图库") : t("编辑图库")}</h2>
          </div>
        </header>

        <label className="collection-name-field">
          <span className="collection-field-label">
            <span>{t("图库名称")}</span>
            {name.length > 0 ? <small className="collection-name-length">{name.length}/128</small> : null}
          </span>
          <input
            autoFocus
            maxLength={128}
            placeholder={t("例如：旅行照片、角色设定")}
            value={name}
            onChange={(event) => onNameChange(event.target.value)}
          />
        </label>

        {!isCreate && (
          <div className="collection-cover-field">
            <span className="collection-field-label">{t("图库封面")}</span>
            <div className="collection-cover-picker">
              <div className="collection-cover-preview">
                {coverThumbnail ? <img src={coverThumbnail} alt={t("当前封面")} draggable={false} /> : <FolderOpen size={22} aria-hidden="true" />}
              </div>
              <div className="collection-cover-controls">
                <ChoiceMenu
                  ariaLabel={t("图库封面")}
                  menuWidth={280}
                  value={localCover ? "local" : coverChoice}
                  disabled={busy || (!localCover && coverCandidates.length === 0)}
                  options={[...(localCover ? [{ value: "local", label: t("本地图片") }] : []), { value: "", label: t("自动选择首张图片") }, ...coverCandidates.map((image) => ({ value: image.imageId, label: image.displayName }))]}
                  onChange={(imageId) => { if (imageId !== "local") onCoverChoiceChange(imageId); }}
                />
                <div className="collection-cover-local-row">
                  <button type="button" className="secondary compact" disabled={busy} onClick={onChooseLocalCover}>{t("选择本地图片")}</button>
                  {localCover && <span className="local-cover-name" title={localCover.path}>{localCover.path.split(/[\\/]/).pop()}</span>}
                </div>
              </div>
            </div>
          </div>
        )}

        <fieldset className="collection-sources">
          <legend className="collection-field-label">{isCreate ? t("初始内容") : t("追加内容")}</legend>
          <p className="collection-sources-hint">{t("可同时添加图片和目录，也可分多次选择。")}</p>
          {(["files", "directories"] as const).map((source) => {
            const files = source === "files";
            const paths = importSources[source];
            const label = files ? t("图片文件") : t("目录");
            return (
              <div key={source} className="collection-source" role="group" aria-label={label}>
                <div className="collection-source-row">
                  <span className="collection-source-icon" aria-hidden="true">
                    {files ? <ImagePlus size={17} /> : <FolderInput size={17} />}
                  </span>
                  <div className="collection-source-label">
                    <strong>{label}</strong>
                    <small role="status">{paths.length ? t("已选择 {0} 项", paths.length) : t("未选择")}</small>
                  </div>
                  <button type="button" className="secondary compact" disabled={busy || pickerOpen} onClick={() => onChooseContent(source)}>
                    <Plus size={14} aria-hidden="true" />{files ? t("添加图片") : t("添加目录")}
                  </button>
                </div>
                {paths.length > 0 && (
                  <div className="collection-source-selection">
                    <ul className="collection-source-paths">
                      {paths.map((path) => (
                        <li key={path}>
                          <span title={path} dir="auto">{path}</span>
                          <button type="button" className="icon-button" aria-label={t("移除「{0}」", path)}
                            title={t("移除")} disabled={busy || pickerOpen} onClick={() => onRemoveContent(source, path)}
                          ><X size={14} aria-hidden="true" /></button>
                        </li>
                      ))}
                    </ul>
                    {paths.length > 1 && (
                      <button type="button" className="secondary compact" disabled={busy || pickerOpen} onClick={() => onClearContent(source)}>
                        {t("清除")}
                      </button>
                    )}
                  </div>
                )}
              </div>
            );
          })}
        </fieldset>

        <div className="modal-actions">
          {!isCreate && state.id && (
            <button type="button" className="danger modal-delete" disabled={busy} onClick={() => onDelete(state.id!)}>
              <Trash2 size={15} />{t("删除图库")}
            </button>
          )}
          <button type="button" className="secondary" disabled={busy} onClick={onClose}>{t("取消")}</button>
          <button type="submit" disabled={busy || pickerOpen || !name.trim()}>
            {busy ? t("保存中…") : isCreate ? t("创建图库") : t("保存修改")}
          </button>
        </div>
      </form>
    </Dialog>
  );
}

export type SavedQueryDialogState =
  | { mode: "create" }
  | { mode: "rename" | "delete"; id: string }
  | null;

export function SavedQueryDialog({
  state,
  savedQueries,
  name,
  busy,
  onNameChange,
  onClose,
  onDelete,
  onSubmit,
}: {
  state: NonNullable<SavedQueryDialogState>;
  savedQueries: SavedQueryItem[];
  name: string;
  busy: boolean;
  onNameChange: (value: string) => void;
  onClose: () => void;
  onDelete: (id: string) => void;
  onSubmit: () => void;
}) {
  const t = useUiText();
  return (
    <Dialog ariaLabel={state.mode === "delete" ? t("删除保存查询") : state.mode === "create" ? t("保存当前查询") : t("重命名保存查询")} alert={state.mode === "delete"} busy={busy} onClose={onClose}>
      {state.mode === "delete" ? (
        <section className="destructive-confirmation">
          <h2>{t("删除保存查询")}</h2>
          <p>{t("确定删除“{0}”？不会删除图库或图片。", savedQueries.find((item) => item.id === state.id)?.name ?? t("该查询"))}</p>
          <div className="modal-actions"><button type="button" className="secondary" disabled={busy} onClick={onClose}>{t("取消")}</button><button type="button" className="danger" disabled={busy} onClick={() => onDelete(state.id)}>{t("删除")}</button></div>
        </section>
      ) : (
        <form onSubmit={(event) => { event.preventDefault(); onSubmit(); }}>
          <h2>{state.mode === "create" ? t("保存当前查询") : t("重命名保存查询")}</h2>
          <label><span>{t("查询名称")}</span><input autoFocus maxLength={128} value={name} onChange={(event) => onNameChange(event.target.value)} /></label>
          <div className="modal-actions"><button type="button" className="secondary" disabled={busy} onClick={onClose}>{t("取消")}</button><button type="submit" disabled={busy || !name.trim()}>{t("保存")}</button></div>
        </form>
      )}
    </Dialog>
  );
}

export function CollectionTransferDialog({
  action,
  imageIds,
  collections,
  selectedCollection,
  mode,
  targetId,
  name,
  busy,
  onModeChange,
  onTargetIdChange,
  onNameChange,
  onClose,
  onSubmit,
}: {
  action: CollectionTransferAction;
  imageIds: string[];
  collections: Collection[];
  selectedCollection: string | null;
  mode: CollectionTransferMode;
  targetId: string;
  name: string;
  busy: boolean;
  onModeChange: (mode: CollectionTransferMode) => void;
  onTargetIdChange: (id: string) => void;
  onNameChange: (name: string) => void;
  onClose: () => void;
  onSubmit: () => void;
}) {
  const t = useUiText();
  return (
    <Dialog className="collection-transfer-modal" ariaLabel={action === "copy" ? t("复制到图库") : t("移动到图库")} busy={busy} onClose={onClose}>
      <form onSubmit={(event) => { event.preventDefault(); onSubmit(); }}>
        <h2>{action === "copy" ? t("复制到图库") : t("移动到图库")}</h2>
        <p>{t("已选 {0} 张图片", imageIds.length)}</p>
        <fieldset className="transfer-mode-choice">
          <legend>{t("目标")}</legend>
          <label><input type="radio" name="transfer-mode" checked={mode === "existing"} disabled={collections.every((collection) => collection.id === selectedCollection)} onChange={() => onModeChange("existing")} />{t("已有图库")}</label>
          <label><input type="radio" name="transfer-mode" checked={mode === "new"} onChange={() => onModeChange("new")} />{t("新建图库")}</label>
        </fieldset>
        {mode === "existing" ? (
          <label><span>{t("选择图库")}</span><ChoiceMenu autoFocus ariaLabel={t("选择图库")} value={targetId} disabled={busy} options={collections.filter((collection) => collection.id !== selectedCollection).map((collection) => ({ value: collection.id, label: collection.name }))} onChange={onTargetIdChange} /></label>
        ) : (
          <label><span>{t("图库名称")}</span><input autoFocus maxLength={128} value={name} disabled={busy} onChange={(event) => onNameChange(event.target.value)} /></label>
        )}
        <div className="modal-actions"><button type="button" className="secondary" disabled={busy} onClick={onClose}>{t("取消")}</button><button type="submit" disabled={busy || (mode === "existing" ? !targetId : !name.trim())}>{busy ? t("处理中…") : action === "copy" ? t("复制到图库") : t("移动到图库")}</button></div>
      </form>
    </Dialog>
  );
}

export function PhysicalDeleteDialog({
  confirmation,
  busy,
  onClose,
  onTrash,
  onConfirm,
}: {
  confirmation: PhysicalDeleteConfirmation;
  busy: boolean;
  onClose: () => void;
  onTrash: (imageIds: string[]) => void;
  onConfirm: (imageIds: string[]) => void;
}) {
  const t = useUiText();
  const [permanent, setPermanent] = useState(false);
  const [trashAvailable, setTrashAvailable] = useState<boolean | null>(null);
  useEffect(() => {
    let cancelled = false;
    void invoke<boolean>("system_trash_available").then(
      (available) => { if (!cancelled) setTrashAvailable(available); },
      () => { if (!cancelled) setTrashAvailable(false); },
    );
    return () => { cancelled = true; };
  }, []);
  const remainingCount = Math.max(0, confirmation.imageIds.length - confirmation.sampleNames.length);
  return (
    <Dialog className="destructive-confirmation" ariaLabel={t("删除本地文件")} alert busy={busy} onClose={onClose}>
      <h2>{permanent ? t("永久删除文件") : trashAvailable ? t("移至系统回收站") : t("删除本地文件")}</h2>
      <p>
        {permanent
          ? t("确定永久删除 {0} 个本地文件？此操作跳过回收站且无法撤销。", confirmation.imageIds.length)
          : trashAvailable
            ? t("将 {0} 个本地文件移至系统回收站，并从 ALICE 索引中移除。你可以在系统回收站中还原这些文件。", confirmation.imageIds.length)
            : trashAvailable === false
              ? t("系统回收站不可用。可取消并使用「从索引删除」保留原文件，或明确选择永久删除。")
              : null}
      </p>
      <dl className="confirmation-details">
        <div>
          <dt>{t("操作范围")}</dt>
          <dd>{t(confirmation.scopeLabel)}</dd>
        </div>
        <div>
          <dt>{t("目标数量")}</dt>
          <dd>{t("{0} 个文件", confirmation.imageIds.length)}</dd>
        </div>
      </dl>
      {confirmation.sampleNames.length > 0 ? (
        <ul className="destructive-file-samples" aria-label={t("待删除文件样例")}>
          {confirmation.sampleNames.map((name, index) => (
            <li key={`${index}-${name}`} title={name}>{name}</li>
          ))}
          {remainingCount > 0 ? (
            <li className="destructive-file-samples-more">{t("… 以及另外 {0} 个文件", remainingCount)}</li>
          ) : null}
        </ul>
      ) : null}
      <label className="permanent-delete-optin">
        <input
          type="checkbox"
          checked={permanent}
          disabled={busy}
          onChange={(event) => setPermanent(event.target.checked)}
        />
        <span>{t("跳过回收站，永久删除（不可恢复）")}</span>
      </label>
      <div className="modal-actions">
        <button type="button" className="secondary" disabled={busy} onClick={onClose}>{t("取消")}</button>
        {permanent ? (
          <button
            type="button"
            className="danger"
            disabled={busy}
            onClick={() => {
              onClose();
              onConfirm(confirmation.imageIds);
            }}
          >
            {t("永久删除")}
          </button>
        ) : trashAvailable ? (
          <button
            type="button"
            className="danger"
            disabled={busy}
            onClick={() => {
              onClose();
              onTrash(confirmation.imageIds);
            }}
          >
            {t("移至回收站")}
          </button>
        ) : null}
      </div>
    </Dialog>
  );
}

export function InferenceDialog({
  open,
  busy,
  imageCount,
  models,
  selectedModelKey,
  selectedModel,
  onModelChange,
  onClose,
  onSubmit,
}: {
  open: boolean;
  busy: boolean;
  imageCount: number;
  models: InstalledModel[];
  selectedModelKey: string;
  selectedModel: InstalledModel | undefined;
  onModelChange: (key: string) => void;
  onClose: () => void;
  onSubmit: () => void;
}) {
  const t = useUiText();
  if (!open) return null;
  return (
    <Dialog ariaLabel={t("确认本地推理")} busy={busy} onClose={onClose}>
      <h2>{t("开始本地推理")}</h2>
      <dl className="confirmation-details"><div><dt>{t("候选图片")}</dt><dd>{t("{0} 张", imageCount)}</dd></div><div><dt>{t("模型")}</dt><dd>{selectedModel?.modelId ?? t("待选择")}</dd></div><div><dt>{t("修订")}</dt><dd>{selectedModel?.revision.slice(0, 12) ?? "—"}</dd></div></dl>
      <ChoiceMenu ariaLabel={t("推理模型")} value={selectedModelKey} options={models.map((model) => ({ value: `${model.modelId}:${model.revision}`, label: `${model.modelId} (${model.revision.slice(0, 12)})` }))} onChange={onModelChange} />
      <div className="modal-actions"><button type="button" className="secondary" disabled={busy} onClick={onClose}>{t("取消")}</button><button type="button" disabled={busy || !selectedModel} onClick={onSubmit}>{busy ? t("创建任务…") : t("开始推理")}</button></div>
    </Dialog>
  );
}

export function DuplicateDetectionDialog({
  open,
  busy,
  standard,
  selectedCount,
  onStandardChange,
  onClose,
  onSubmit,
}: {
  open: boolean;
  busy: boolean;
  standard: DuplicateDetectionStandard;
  selectedCount: number;
  onStandardChange: (standard: DuplicateDetectionStandard) => void;
  onClose: () => void;
  onSubmit: () => void;
}) {
  const t = useUiText();
  if (!open) return null;
  return (
    <Dialog className="duplicate-standard-modal" ariaLabel={t("选择重复检测标准")} busy={busy} onClose={onClose}>
      <h2>{t("选择重复检测标准")}</h2>
      <p>{t("仅生成待审核列表，不会删除图片。")}</p>
      <fieldset className="duplicate-standard-options">
        <label className={standard === "strict" ? "active" : ""}><input type="radio" name="duplicate-standard" checked={standard === "strict"} onChange={() => onStandardChange("strict")} /><span><strong>{t("严格重复")}</strong><small>{t("内容相同，分辨率、编码或水印不同。")}</small></span></label>
        <label className={standard === "variants" ? "active" : ""}><input type="radio" name="duplicate-standard" checked={standard === "variants"} onChange={() => onStandardChange("variants")} /><span><strong>{t("相似变体")}</strong><small>{t("主体相同，表情、服装或局部细节不同。")}</small></span></label>
      </fieldset>
      <dl className="confirmation-details"><div><dt>{t("候选图片")}</dt><dd>{t("{0} 张", selectedCount)}</dd></div><div><dt>{t("结果")}</dt><dd>{t("需要人工审核")}</dd></div></dl>
      <div className="modal-actions"><button type="button" className="secondary" disabled={busy} onClick={onClose}>{t("取消")}</button><button type="button" disabled={busy || selectedCount < 2 || selectedCount > 10000} onClick={onSubmit}>{t("开始检测")}</button></div>
    </Dialog>
  );
}

function TaggerpackTagDetail({ tag }: { tag: TagExchangeDetail }) {
  const t = useUiText();
  const category = tag.category === 0 ? t("常规")
    : tag.category === 4 ? t("角色")
    : tag.category === 9 ? t("分级")
    : t("类别 {0}", tag.category);
  const { formatTag, formatTagTitle } = useTagTranslations();
  return <li className="taggerpack-tag-detail">
    <div className="taggerpack-tag-name"><strong title={formatTagTitle(tag.name)}>{formatTag(tag.name)}</strong><span>{category}</span></div>
    <dl><div><dt>{t("置信度")}</dt><dd>{tagConfidenceLabel(tag.confidence)}</dd></div><div><dt>{t("来源")}</dt><dd>{tag.source}</dd></div><div><dt>{t("状态")}</dt><dd>{t(tagStateLabel(tag.state))}</dd></div></dl>
  </li>;
}

function TaggerpackTagColumn({ title, tags, emptyLabel }: { title: string; tags: TagExchangeDetail[]; emptyLabel: string }) {
  const t = useUiText();
  return <section className="taggerpack-tag-column" aria-label={title}>
    <header><strong>{title}</strong><span>{t("{0} 个标签", tags.length)}</span></header>
    {tags.length > 0 ? <ul>{tags.map((tag, index) => <TaggerpackTagDetail key={`${tag.name}:${index}`} tag={tag} />)}</ul> : <p className="taggerpack-tag-empty">{emptyLabel}</p>}
  </section>;
}

export function ShareExportDialog({
  open,
  busy,
  scopeLabel,
  onClose,
  onSubmit,
}: {
  open: boolean;
  busy: boolean;
  scopeLabel: string;
  onClose: () => void;
  onSubmit: (includeOriginals: boolean, privacy: ExportPrivacyOptions) => void;
}) {
  const t = useUiText();
  const [includeOriginals, setIncludeOriginals] = useState(true);
  const [stripPrivateMetadata, setStripPrivateMetadata] = useState(true);
  const [ratingPreset, setRatingPreset] = useState<"all" | "general" | "safe">("all");
  if (!open) return null;

  const allowedRatings = ratingPreset === "general"
    ? ["general"]
    : ratingPreset === "safe"
      ? ["general", "sensitive"]
      : null;

  return (
    <Dialog className="share-export-dialog" ariaLabel={t("分享包导出（隐私预设）")} busy={busy} onClose={onClose}>
      <h2><Shield size={18} style={{ verticalAlign: "-3px", marginRight: 6 }} />{t("分享包导出（.taggerpack v3）")}</h2>
      <p>
        {t("范围：")}<strong>{scopeLabel}</strong>{t("。默认不含本机路径、来源库标识和重复审核记录。")}
      </p>
      <fieldset className="duplicate-standard-options">
        <label className={includeOriginals ? "active" : ""}>
          <input type="radio" name="share-pack-mode" checked={includeOriginals} onChange={() => setIncludeOriginals(true)} />
          <span><strong>{t("含原图分享包")}</strong><small>{t("包含图片文件和标签。")}</small></span>
        </label>
        <label className={!includeOriginals ? "active" : ""}>
          <input type="radio" name="share-pack-mode" checked={!includeOriginals} onChange={() => setIncludeOriginals(false)} />
          <span><strong>{t("仅元数据分享包")}</strong><small>{t("仅含内容哈希、图库名和标签。")}</small></span>
        </label>
      </fieldset>
      <div className="share-privacy-controls">
        <label className="share-privacy-check">
          <input
            type="checkbox"
            checked={stripPrivateMetadata}
            onChange={(event) => setStripPrivateMetadata(event.target.checked)}
          />
          <span>{t("剥离个人收藏、评分与私有备注（推荐对外分享时开启）")}</span>
        </label>
        <div className="share-rating-filter">
          <span>{t("分级过滤预设")}</span>
          <div className="segmented" role="group" aria-label={t("分享分级过滤")}>
            {([
              ["all", t("不过滤")],
              ["safe", t("全年龄 + 敏感")],
              ["general", t("仅全年龄")],
            ] as const).map(([value, label]) => (
              <button
                key={value}
                type="button"
                className={ratingPreset === value ? "active" : ""}
                aria-pressed={ratingPreset === value}
                onClick={() => setRatingPreset(value)}
              >
                {label}
              </button>
            ))}
          </div>
        </div>
      </div>
      <div className="modal-actions">
        <button type="button" className="secondary" disabled={busy} onClick={onClose}>{t("取消")}</button>
        <button
          type="button"
          disabled={busy}
          onClick={() => onSubmit(includeOriginals, { stripPrivateMetadata, allowedRatings })}
        >
          {t("选择保存位置并导出")}
        </button>
      </div>
    </Dialog>
  );
}

export function TaggerpackConflictDialog({
  review,
  busy,
  onClose,
  onSetDecision,
  onSetConflictPolicy,
  onOverwriteAll,
  onContinue,
}: {
  review: TaggerpackImportReview | null;
  busy: boolean;
  onClose: () => void;
  onSetDecision: (hash: string, overwrite: boolean) => void;
  onSetConflictPolicy: (policy: TagConflictPolicy) => void;
  onOverwriteAll: () => void;
  onContinue: () => void;
}) {
  const t = useUiText();
  if (!review) return null;
  const policyLabel = review.conflictPolicy === "merge"
    ? t("保留本地独有标签，同名标签使用包内状态")
    : review.conflictPolicy === "overwrite"
      ? t("将覆盖全部 {0} 项标签", review.preview.conflicts.length)
      : t("当前已选择覆盖 {0} 项，其余保留本地标签", review.overwriteHashes.size);
  return (
    <Dialog className="taggerpack-conflict-dialog" ariaLabel={t("审核图库包标签冲突")} busy={busy} onClose={onClose}>
      <header className="taggerpack-conflict-heading">
        <div><h2>{t("发现标签冲突")}</h2><p>{t("已匹配 {0} 张图片。", review.preview.hashMatches)}</p></div>
        <div className="taggerpack-conflict-summary"><strong>{review.preview.conflicts.length}</strong><span>{t("项待决定")}</span></div>
      </header>
      <div className="taggerpack-conflict-toolbar">
        <span>{policyLabel}</span>
        <div className="segmented" role="group" aria-label={t("标签冲突处理策略")}>
          <button type="button" className={review.conflictPolicy === "skip" ? "active" : ""} aria-pressed={review.conflictPolicy === "skip"} disabled={busy} onClick={() => onSetConflictPolicy("skip")}>{t("跳过")}</button>
          <button type="button" className={review.conflictPolicy === "merge" ? "active" : ""} aria-pressed={review.conflictPolicy === "merge"} disabled={busy} onClick={() => onSetConflictPolicy("merge")}>{t("合并")}</button>
          <button type="button" className={review.conflictPolicy === "overwrite" ? "active" : ""} aria-pressed={review.conflictPolicy === "overwrite"} disabled={busy} onClick={onOverwriteAll}><CheckCheck size={14} />{t("覆盖全部")}</button>
        </div>
      </div>
      <div className="taggerpack-conflict-list">
        {review.preview.conflicts.map((conflict) => {
          const overwrite = review.conflictPolicy === "overwrite" || review.overwriteHashes.has(conflict.contentSha256);
          const merged = review.conflictPolicy === "merge";
          return <article className="taggerpack-conflict-card" key={conflict.contentSha256}>
            <header>
              <div><strong>{conflict.existingDisplayName}</strong><span className="taggerpack-conflict-arrow">→</span><strong>{conflict.importedDisplayName}</strong></div>
              <code title={conflict.contentSha256}>{conflict.contentSha256.slice(0, 16)}…</code>
            </header>
            <div className="taggerpack-tag-columns">
              <TaggerpackTagColumn title={t("当前标签")} tags={conflict.currentTags} emptyLabel={t("当前没有有效标签")} />
              <TaggerpackTagColumn title={t("导入标签")} tags={conflict.importedTags} emptyLabel={t("导入包没有有效标签")} />
            </div>
            <footer className="taggerpack-conflict-actions">
              <span>{merged ? t("将合并标签") : overwrite ? t("将覆盖当前标签") : t("将保留当前标签")}</span>
              <div role="group" aria-label={t("{0} 的标签处理方式", conflict.existingDisplayName)}>
                <button type="button" className={`secondary compact${!overwrite && !merged ? " active" : ""}`} aria-pressed={!overwrite && !merged} disabled={busy} onClick={() => onSetDecision(conflict.contentSha256, false)}>{t("保留当前")}</button>
                <button type="button" className={`compact${overwrite ? " active" : ""}`} aria-pressed={overwrite} disabled={busy} onClick={() => onSetDecision(conflict.contentSha256, true)}>{t("覆盖当前")}</button>
              </div>
            </footer>
          </article>;
        })}
      </div>
      <footer className="modal-actions taggerpack-review-footer">
        <button type="button" className="secondary" disabled={busy} onClick={onClose}>{t("取消导入")}</button>
        <button type="button" disabled={busy} onClick={onContinue}>{busy ? t("导入中…") : t("继续导入")}</button>
      </footer>
    </Dialog>
  );
}
