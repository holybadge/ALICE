import { CircleCheck, HardDrive, Images, Library, Link2, RefreshCw, TriangleAlert, UserRound } from "lucide-react";
import type { Health, UserStatistics } from "./app-types";
import { formatBytes } from "./filter-model";
import { useUiText } from "./ui-text";
import { useTagTranslations } from "./tag-translations";

export default function UserPage({
  statisticsBusy,
  health,
  connectionError,
  backendWarning,
  userStatistics,
  onRefreshStatistics,
}: {
  statisticsBusy: boolean;
  health: Health | null;
  connectionError: string | null;
  backendWarning: boolean;
  userStatistics: UserStatistics | null;
  onRefreshStatistics: () => Promise<void>;
}) {
  const t = useUiText();
  const { formatTag, formatTagTitle } = useTagTranslations();
  return (
    <main className="section-page account-page">
      <header className="section-header"><h1>{t("本地用户")}</h1><button type="button" className="secondary icon-text" disabled={statisticsBusy || !health} onClick={() => void onRefreshStatistics()}><RefreshCw className={statisticsBusy ? "is-spinning" : ""} size={15} />{statisticsBusy ? t("更新中") : t("更新统计")}</button></header>
      <section className="account-identity" aria-label={t("本地用户资料")}>
        <span className="account-avatar"><UserRound size={26} /></span>
        <div><strong>{t("本地资料")}</strong><span translate="no">ALICE Desktop</span></div>
        <span className={`service-state ${backendWarning ? "warning" : ""}`}>{backendWarning ? <TriangleAlert size={15} /> : <CircleCheck size={15} />}{health ? (health.status === "degraded" ? t("后端降级") : t("后端就绪")) : connectionError ? t("连接失败") : t("正在连接")}</span>
      </section>
      <section className="user-summary" aria-labelledby="library-statistics-title">
        <div className="panel-heading"><div><h2 id="library-statistics-title">{t("图库统计")}</h2>{userStatistics && <span>{t("更新于 {0}", new Date(userStatistics.updatedAt).toLocaleString())}</span>}</div></div>
        {userStatistics ? (
          <>
            <dl className="statistics-grid">
              <div><Images size={18} /><span><dt>{t("全部图片")}</dt><dd>{userStatistics.imageCount}</dd></span></div>
              <div><Library size={18} /><span><dt>{t("图库")}</dt><dd>{userStatistics.collectionCount}</dd></span></div>
              <div><Link2 size={18} /><span><dt>{t("成员关系")}</dt><dd>{userStatistics.membershipCount}</dd></span></div>
              <div><HardDrive size={18} /><span><dt>{t("原文件体积")}</dt><dd>{formatBytes(userStatistics.totalBytes)}</dd></span></div>
            </dl>
            <div className="statistics-details">
              <section aria-labelledby="file-statistics-title">
                <h3 id="file-statistics-title">{t("文件与画面")}</h3>
                <dl className="statistics-list">
                  <div><dt>{t("可用 / 异常")}</dt><dd>{userStatistics.availableCount} / {userStatistics.unavailableCount}</dd></div>
                  <div><dt>{t("横向 / 纵向 / 方形")}</dt><dd>{userStatistics.landscapeCount} / {userStatistics.portraitCount} / {userStatistics.squareCount}</dd></div>
                  <div><dt>{t("平均文件大小")}</dt><dd>{formatBytes(userStatistics.imageCount > 0 ? Math.round(userStatistics.totalBytes / userStatistics.imageCount) : 0)}</dd></div>
                  <div><dt>{t("导入时间范围")}</dt><dd>{userStatistics.earliestImportedAt === null ? t("尚无记录") : `${new Date(userStatistics.earliestImportedAt).toLocaleDateString()} - ${new Date(userStatistics.latestImportedAt ?? userStatistics.earliestImportedAt).toLocaleDateString()}`}</dd></div>
                </dl>
                <div className="distribution-bars" aria-label={t("图片格式分布")}>
                  {userStatistics.formatDistribution.map((item) => <div key={item.name}><span title={item.name}>{item.name.replace("image/", "").toUpperCase()}</span><i style={{ width: `${Math.max(4, item.count / Math.max(1, userStatistics.imageCount) * 100)}%` }} /><strong>{item.count}</strong></div>)}
                </div>
              </section>
              <section aria-labelledby="tag-statistics-title">
                <h3 id="tag-statistics-title">{t("标签概览")}</h3>
                <p className="statistics-caption">{t(
                  "已分析 {0} 张图片{1}，共 {2} 项有效标签，涵盖 {3} 个不同标签",
                  userStatistics.tagSampledImageCount,
                  userStatistics.tagSampledImageCount < userStatistics.imageCount ? t("（性能保护采样）") : "",
                  userStatistics.tagAssignmentCount,
                  userStatistics.uniqueTagCount,
                )}</p>
                <h4>{t("角色分布")}</h4>
                <div className="character-distribution">
                  {userStatistics.characterDistribution.length > 0 ? userStatistics.characterDistribution.map((item) => <span key={item.name} title={`${formatTagTitle(item.name)}: ${item.count}`}>{formatTag(item.name)}<strong>{item.count}</strong></span>) : <small>{t("category 4 角色标签列表为空")}</small>}
                </div>
                <h4>{t("常规标签词云")}</h4>
                <div className="tag-cloud">
                  {userStatistics.tagCloud.length > 0 ? userStatistics.tagCloud.map((item) => {
                    const maximum = userStatistics.tagCloud[0]?.count ?? 1;
                    const level = Math.min(5, Math.max(1, Math.ceil(item.count / maximum * 5)));
                    return <span key={item.name} className={`level-${level}`} title={`${formatTagTitle(item.name)}: ${item.count}`}>{formatTag(item.name)}</span>;
                  }) : <small>{t("可展示的常规标签列表为空")}</small>}
                </div>
              </section>
            </div>
          </>
        ) : <div className="empty-state"><Images size={20} /><span>{t("图库统计生成后显示")}</span></div>}
      </section>
    </main>
  );
}
