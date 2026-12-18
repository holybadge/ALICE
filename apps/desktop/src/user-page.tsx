import {
  CircleCheck,
  CopyCheck,
  FolderPlus,
  HardDrive,
  Heart,
  Images,
  Library,
  RefreshCw,
  Settings,
  Share2,
  Sparkles,
  Star,
  StickyNote,
  TriangleAlert,
  UserRound,
} from "lucide-react";
import { callBackend } from "./backend";
import type {
  FilterDraft,
  Health,
  SelectedTag,
  UserStatistics,
  UserStatisticsTagEntry,
} from "./app-types";
import type { JsonObject } from "./backend";

interface TagSearchPayload extends JsonObject {
  tags: SelectedTag[];
}
import { formatBytes } from "./filter-model";
import { useUiText } from "./ui-text";
import { useTagTranslations } from "./tag-translations";

interface UserPageProps {
  statisticsBusy: boolean;
  health: Health | null;
  connectionError: string | null;
  backendWarning: boolean;
  userStatistics: UserStatistics | null;
  collectionsCount: number;
  onRefreshStatistics: () => Promise<void>;
  onApplySmartPreset: (override: Partial<FilterDraft>, label?: string) => void;
  onOpenSettings: () => void;
  onImportDirectory: () => void;
  onOpenShareExport: () => void;
  onOpenDuplicateReview: () => void;
}

export default function UserPage({
  statisticsBusy,
  health,
  connectionError,
  backendWarning,
  userStatistics,
  collectionsCount,
  onRefreshStatistics,
  onApplySmartPreset,
  onOpenSettings,
  onImportDirectory,
  onOpenShareExport,
  onOpenDuplicateReview,
}: UserPageProps) {
  const t = useUiText();
  const { formatTag, formatTagTitle } = useTagTranslations();

  const filterByTagEntry = async (entry: UserStatisticsTagEntry) => {
    let selected: SelectedTag | null =
      entry.tagId !== undefined && entry.category !== undefined
        ? { tagId: entry.tagId, name: entry.name, category: entry.category }
        : null;
    if (!selected) {
      try {
        const res = await callBackend<TagSearchPayload>("tags.search", {
          schemaVersion: 1,
          names: [entry.name],
          limit: 1,
        });
        const matched = res.tags[0];
        if (matched) {
          selected = { tagId: matched.tagId, name: matched.name, category: matched.category };
        }
      } catch {
        return;
      }
    }
    if (!selected) return;
    onApplySmartPreset({ requiredTags: [selected] }, formatTag(selected.name));
  };

  const taggedCoverage =
    userStatistics && userStatistics.tagSampledImageCount > 0 && userStatistics.taggedCount !== undefined
      ? Math.round((userStatistics.taggedCount / userStatistics.tagSampledImageCount) * 100)
      : null;

  return (
    <main className="section-page account-page">
      <header className="section-header">
        <h1>{t("本地用户")}</h1>
        <button
          type="button"
          className="secondary icon-text"
          disabled={statisticsBusy || !health}
          onClick={() => void onRefreshStatistics()}
        >
          <RefreshCw className={statisticsBusy ? "is-spinning" : ""} size={15} />
          {statisticsBusy ? t("更新中") : t("更新统计")}
        </button>
      </header>

      <section className="account-identity" aria-label={t("本地用户资料")}>
        <span className="account-avatar"><UserRound size={26} /></span>
        <div>
          <strong>{t("本地图库工作台")}</strong>
          <span>
            {t("纯离线工作区 · 无需云账号 · Schema v{0}", health?.catalogSchemaVersion ?? 10)}
          </span>
        </div>
        <span className={`service-state ${backendWarning ? "warning" : ""}`}>
          {backendWarning ? <TriangleAlert size={15} /> : <CircleCheck size={15} />}
          {health
            ? (health.status === "degraded" ? t("后端降级") : t("后端就绪"))
            : connectionError
              ? t("连接失败")
              : t("正在连接")}
        </span>
      </section>

      <section className="workbench-actions" aria-label={t("常用快捷操作")}>
        <button type="button" className="secondary icon-text" disabled={!health} onClick={onImportDirectory}>
          <FolderPlus size={15} />{t("导入图片目录")}
        </button>
        <button type="button" className="secondary icon-text" disabled={!health} onClick={onOpenDuplicateReview}>
          <CopyCheck size={15} />{t("重复与相似审核")}
        </button>
        <button type="button" className="secondary icon-text" disabled={!health} onClick={onOpenShareExport}>
          <Share2 size={15} />{t("导出分享包")}
        </button>
        <button type="button" className="secondary icon-text" onClick={onOpenSettings}>
          <Settings size={15} />{t("备份与设置")}
        </button>
      </section>

      <section className="user-summary" aria-labelledby="workbench-shortcuts-title">
        <div className="panel-heading">
          <div>
            <h2 id="workbench-shortcuts-title">{t("资产直达与待办整理")}</h2>
            <span>{t("点击卡片立即跳转到对应筛选视图")}</span>
          </div>
        </div>
        <div className="workbench-shortcuts">
          <button
            type="button"
            className="workbench-shortcut-card"
            onClick={() => onApplySmartPreset({ favorite: "true" }, t("已收藏"))}
          >
            <Heart size={17} />
            <div>
              <strong>{t("收藏精选")}</strong>
              <span>{userStatistics?.favoriteCount !== undefined ? t("{0} 张", userStatistics.favoriteCount) : t("点击查看")}</span>
            </div>
          </button>
          <button
            type="button"
            className="workbench-shortcut-card"
            onClick={() => onApplySmartPreset({ minimumRating: "4" }, t("4 星及以上"))}
          >
            <Star size={17} />
            <div>
              <strong>{t("高分作品 (4★+)")}</strong>
              <span>{userStatistics?.highRatedCount !== undefined ? t("{0} 张", userStatistics.highRatedCount) : t("点击查看")}</span>
            </div>
          </button>
          <button
            type="button"
            className="workbench-shortcut-card"
            onClick={() => onApplySmartPreset({ hasGenerationMetadata: "true" }, t("AIGC 作品"))}
          >
            <Sparkles size={17} />
            <div>
              <strong>{t("AIGC 作品")}</strong>
              <span>{userStatistics?.aigcCount !== undefined ? t("{0} 张", userStatistics.aigcCount) : t("点击查看")}</span>
            </div>
          </button>
          <button
            type="button"
            className="workbench-shortcut-card"
            onClick={() => onApplySmartPreset({ hasNote: "true" }, t("含备注"))}
          >
            <StickyNote size={17} />
            <div>
              <strong>{t("有备注记录")}</strong>
              <span>{userStatistics?.notedCount !== undefined ? t("{0} 张", userStatistics.notedCount) : t("点击查看")}</span>
            </div>
          </button>
          <button
            type="button"
            className={`workbench-shortcut-card ${userStatistics && userStatistics.unavailableCount > 0 ? "is-warning" : ""}`}
            onClick={() =>
              onApplySmartPreset(
                { availability: ["missing", "permission_denied", "corrupt"] },
                t("缺失 / 异常文件"),
              )
            }
          >
            <TriangleAlert size={17} />
            <div>
              <strong>{t("缺失 / 异常文件")}</strong>
              <span>
                {userStatistics
                  ? (userStatistics.unavailableCount > 0
                    ? t("{0} 张待处理", userStatistics.unavailableCount)
                    : t("全部可用"))
                  : t("刷新统计后检测")}
              </span>
            </div>
          </button>
          <button
            type="button"
            className="workbench-shortcut-card"
            onClick={onOpenDuplicateReview}
          >
            <CopyCheck size={17} />
            <div>
              <strong>{t("重复与差分清理")}</strong>
              <span>{t("精确哈希 / 相似候选")}</span>
            </div>
          </button>
        </div>
      </section>

      <section className="user-summary" aria-labelledby="library-statistics-title">
        <div className="panel-heading">
          <div>
            <h2 id="library-statistics-title">{t("图库统计与资产画像")}</h2>
            {userStatistics && (
              <span>{t("更新于 {0}", new Date(userStatistics.updatedAt).toLocaleString())}</span>
            )}
          </div>
        </div>

        {userStatistics ? (
          <>
            <dl className="statistics-grid">
              <div><Images size={18} /><span><dt>{t("全部图片")}</dt><dd>{userStatistics.imageCount}</dd></span></div>
              <div><Library size={18} /><span><dt>{t("图库")}</dt><dd>{userStatistics.collectionCount}</dd></span></div>
              <div><HardDrive size={18} /><span><dt>{t("原文件体积")}</dt><dd>{formatBytes(userStatistics.totalBytes)}</dd></span></div>
              <div>
                <Sparkles size={18} />
                <span>
                  <dt>{t("近 7 日新增")}</dt>
                  <dd>{userStatistics.recentImportsCount ?? "—"}</dd>
                </span>
              </div>
            </dl>

            <div className="statistics-details">
              <section aria-labelledby="file-statistics-title">
                <h3 id="file-statistics-title">{t("文件与画面")}</h3>
                <dl className="statistics-list">
                  <div><dt>{t("可用 / 异常")}</dt><dd>{userStatistics.availableCount} / {userStatistics.unavailableCount}</dd></div>
                  <div><dt>{t("横向 / 纵向 / 方形")}</dt><dd>{userStatistics.landscapeCount} / {userStatistics.portraitCount} / {userStatistics.squareCount}</dd></div>
                  <div><dt>{t("平均文件大小")}</dt><dd>{formatBytes(userStatistics.imageCount > 0 ? Math.round(userStatistics.totalBytes / userStatistics.imageCount) : 0)}</dd></div>
                  <div><dt>{t("成员关系")}</dt><dd>{userStatistics.membershipCount}</dd></div>
                  {taggedCoverage !== null && (
                    <div>
                      <dt>{t("标签覆盖率")}</dt>
                      <dd>{taggedCoverage}% ({userStatistics.taggedCount}/{userStatistics.tagSampledImageCount})</dd>
                    </div>
                  )}
                  <div>
                    <dt>{t("导入时间范围")}</dt>
                    <dd>
                      {userStatistics.earliestImportedAt === null
                        ? t("尚无记录")
                        : `${new Date(userStatistics.earliestImportedAt).toLocaleDateString()} - ${new Date(userStatistics.latestImportedAt ?? userStatistics.earliestImportedAt).toLocaleDateString()}`}
                    </dd>
                  </div>
                </dl>

                <h4>{t("图片格式分布")}</h4>
                <div className="distribution-bars" aria-label={t("图片格式分布")}>
                  {userStatistics.formatDistribution.map((item) => (
                    <div key={item.name}>
                      <span title={item.name}>{item.name.replace("image/", "").toUpperCase()}</span>
                      <i style={{ width: `${Math.max(4, item.count / Math.max(1, userStatistics.imageCount) * 100)}%` }} />
                      <strong>{item.count}</strong>
                    </div>
                  ))}
                </div>

                {userStatistics.ratingDistribution && userStatistics.ratingDistribution.length > 0 && (
                  <>
                    <h4>{t("评分分布")}</h4>
                    <div className="distribution-bars" aria-label={t("评分分布")}>
                      {userStatistics.ratingDistribution.map((item) => (
                        <div key={item.name}>
                          <span>{item.name}</span>
                          <i style={{ width: `${Math.max(4, item.count / Math.max(1, userStatistics.ratedCount ?? 1) * 100)}%` }} />
                          <strong>{item.count}</strong>
                        </div>
                      ))}
                    </div>
                  </>
                )}
              </section>

              <section aria-labelledby="tag-statistics-title">
                <h3 id="tag-statistics-title">{t("标签与角色画像")}</h3>
                <p className="statistics-caption">
                  {t(
                    "已分析 {0} 张图片{1}，共 {2} 项有效标签，涵盖 {3} 个不同标签",
                    userStatistics.tagSampledImageCount,
                    userStatistics.tagSampledImageCount < userStatistics.imageCount ? t("（性能保护采样）") : "",
                    userStatistics.tagAssignmentCount,
                    userStatistics.uniqueTagCount,
                  )}
                </p>
                <h4>{t("角色分布")}</h4>
                <div className="character-distribution">
                  {userStatistics.characterDistribution.length > 0
                    ? userStatistics.characterDistribution.map((item) => (
                      <button
                        key={item.name}
                        type="button"
                        className="character-chip-btn"
                        title={`${formatTagTitle(item.name)}: ${item.count}`}
                        onClick={() => void filterByTagEntry(item)}
                      >
                        {formatTag(item.name)}<strong>{item.count}</strong>
                      </button>
                    ))
                    : <small>{t("category 4 角色标签列表为空")}</small>}
                </div>
                <h4>{t("常规标签词云")}</h4>
                <div className="tag-cloud">
                  {userStatistics.tagCloud.length > 0
                    ? userStatistics.tagCloud.map((item) => {
                      const maximum = userStatistics.tagCloud[0]?.count ?? 1;
                      const level = Math.min(5, Math.max(1, Math.ceil(item.count / maximum * 5)));
                      return (
                        <button
                          key={item.name}
                          type="button"
                          className={`tag-cloud-btn level-${level}`}
                          title={`${formatTagTitle(item.name)}: ${item.count}`}
                          onClick={() => void filterByTagEntry(item)}
                        >
                          {formatTag(item.name)}
                        </button>
                      );
                    })
                    : <small>{t("可展示的常规标签列表为空")}</small>}
                </div>
              </section>
            </div>
          </>
        ) : (
          <div className="empty-state workbench-empty-state">
            <Images size={20} />
            <span>
              {collectionsCount === 0
                ? t("当前工作区尚无图片，先导入目录或生成统计快照。")
                : t("点击下方按钮生成当前图库的本地资产统计快照。")}
            </span>
            <div className="workbench-empty-actions">
              <button
                type="button"
                className="primary icon-text"
                disabled={statisticsBusy || !health}
                onClick={() => void onRefreshStatistics()}
              >
                <RefreshCw className={statisticsBusy ? "is-spinning" : ""} size={15} />
                {t("立即生成统计")}
              </button>
              {collectionsCount === 0 && (
                <button type="button" className="secondary icon-text" disabled={!health} onClick={onImportDirectory}>
                  <FolderPlus size={15} />{t("导入图片目录")}
                </button>
              )}
            </div>
          </div>
        )}
      </section>
    </main>
  );
}
