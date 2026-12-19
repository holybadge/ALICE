import type {
  AccentPalette,
  Collection,
  ColorScheme,
  Health,
  InstalledModel,
  ThumbnailProfile,
  WindowsMlStatusResponse,
} from "../app-types";
import type { InferenceRuntimeStatus } from "../backend";

export type SettingsTabId =
  | "appearance"
  | "browsing"
  | "directories"
  | "ai"
  | "data"
  | "system";

export interface BackendStatus {
  id: string;
  name: string;
  hardwareAccelerated: boolean;
  available: boolean;
  reason?: string;
}

export type CudaRuntimeAction = "pick-dir" | "pick-archive" | "bundled" | { path: string };

export interface SettingsPageProps {
  colorScheme: ColorScheme;
  accentPalette: AccentPalette;
  thumbnailProfile: ThumbnailProfile;
  health: Health | null;
  connectionError: string | null;
  backendWarning: boolean;
  backendReport: BackendStatus[] | undefined;
  inferenceOptions: BackendStatus[];
  availableInferenceBackends: BackendStatus[];
  unavailableHardwareBackends: BackendStatus[];
  hardwareAccelerationAvailable: boolean;
  inferenceBackend: string;
  selectedModel: InstalledModel | undefined;
  inferenceRuntime: InferenceRuntimeStatus | null;
  windowsMlStatus?: WindowsMlStatusResponse | null;
  configuringRuntime: boolean;
  installingWindowsMl?: boolean;
  busy: boolean;
  models: InstalledModel[];
  collections: Collection[];
  diagnosticsReport: string;
  onColorSchemeChange: (scheme: ColorScheme) => void;
  onAccentPaletteChange: (palette: AccentPalette) => void;
  onThumbnailProfileChange: (profile: ThumbnailProfile) => void;
  onInferenceBackendChange: (backend: string) => void;
  onConfigureCudaRuntime: (action: CudaRuntimeAction) => Promise<void>;
  onRestartBackend: () => Promise<void>;
  onInstallWindowsMlProviders?: () => Promise<void>;
  onInstallModel: (presetDirectory?: string) => Promise<void>;
  indexingActive: boolean;
  onIndexCreated: () => void;
  onSemanticModelsChanged?: () => void;
}

export interface SettingsSectionDefinition {
  id: SettingsTabId;
  label: string;
  description: string;
}

export const SETTINGS_SECTIONS: ReadonlyArray<SettingsSectionDefinition> = [
  {
    id: "appearance",
    label: "外观与体验",
    description: "调整界面主题、配色方案、显示语言与动画效果。",
  },
  {
    id: "browsing",
    label: "浏览与标签",
    description: "定制图库默认视图、缩略图清晰度与标签翻译词典。",
  },
  {
    id: "directories",
    label: "目录与监控",
    description: "管理本地文件夹自动监控策略与实时同步状态。",
  },
  {
    id: "ai",
    label: "AI 加速与模型",
    description: "配置本地推理加速后端，管理自动打标与语义检索模型。",
  },
  {
    id: "data",
    label: "数据与迁移",
    description: "创建整库一致性快照、批量迁移根目录路径或查看数据目录。",
  },
  {
    id: "system",
    label: "系统与关于",
    description: "查看本地后端运行状态、复制诊断摘要与检查版本更新。",
  },
];

export interface SettingsSearchItem {
  id: string;
  tab: SettingsTabId;
  terms: string;
}

export const SETTINGS_SEARCH_ITEMS: ReadonlyArray<SettingsSearchItem> = [
  {
    id: "appearance.theme",
    tab: "appearance",
    terms: "明暗模式 浅色 深色 暗黑 主题 外观 theme light dark mode appearance",
  },
  {
    id: "appearance.palette",
    tab: "appearance",
    terms: "主题色 配色 颜色 色板 金色 红色 粉色 蓝色 白色 绿色 accent palette color gold red pink blue white green",
  },
  {
    id: "appearance.language",
    tab: "appearance",
    terms: "界面语言 中文 英文 language ui locale english chinese",
  },
  {
    id: "appearance.motion",
    tab: "appearance",
    terms: "减少界面动画 动效 动画 过渡 性能 reduce motion animation transition",
  },
  {
    id: "browsing.layout",
    tab: "browsing",
    terms: "默认浏览布局 瀑布流 网格 列表 视图 layout masonry grid list gallery",
  },
  {
    id: "browsing.thumbnail",
    tab: "browsing",
    terms: "缩略图质量 低耗 均衡 高画质 清晰度 内存 thumbnail quality economy balanced high",
  },
  {
    id: "browsing.tagLanguage",
    tab: "browsing",
    terms: "标签显示语言 中文优先 中英双语 仅英文 tag display language bilingual english chinese",
  },
  {
    id: "browsing.tagImportConflict",
    tab: "browsing",
    terms: "标签导入冲突 标签导入 冲突 默认动作 手动处理 覆盖 合并 图库包 tag import conflict taggerpack manual overwrite merge",
  },
  {
    id: "browsing.dictionary",
    tab: "browsing",
    terms: "标签翻译词典 导入词典 恢复默认 csv tsv json tag translation dictionary custom",
  },
  {
    id: "directories.autoWatch",
    tab: "directories",
    terms: "新导入目录自动监控 自动监控 文件夹 auto watch newly imported folders directory",
  },
  {
    id: "directories.watchedList",
    tab: "directories",
    terms: "监控目录 添加监控目录 立即同步 暂停 移除 watched folders directories sync pause remove",
  },
  {
    id: "ai.acceleration",
    tab: "ai",
    terms: "ai 加速 硬件加速 推理模式 推理后端 gpu cpu cuda cudnn onnx windows ml directml tensorrt openvino nvidia 热重载 acceleration inference runtime",
  },
  {
    id: "ai.tagger",
    tab: "ai",
    terms: "自动打标 打标模型 本地模型 在线下载 导入打标模型 wd eva02 huggingface modelscope tagging tagger model download import",
  },
  {
    id: "ai.semantic",
    tab: "ai",
    terms: "语义搜图 语义模型 向量索引 构建索引 清空向量 在线下载 siglip siglip2 clip semantic embedding vector index search model",
  },
  {
    id: "data.backup",
    tab: "data",
    terms: "整库备份与恢复 整库一致性快照 创建整库备份 从备份恢复 alicebackup sqlite sha-256 backup restore snapshot catalog",
  },
  {
    id: "data.relink",
    tab: "data",
    terms: "目录迁移与路径重链接 路径迁移 重链接 换盘符 挂载点 预览重链接 relink migrate path prefix move drive",
  },
  {
    id: "data.storage",
    tab: "data",
    terms: "数据目录与便携模式 便携模式 标准模式 portable.flag 复制路径 data directory portable storage",
  },
  {
    id: "system.backend",
    tab: "system",
    terms: "本地后端 本地服务 数据库 schema api 状态 local backend service health status version",
  },
  {
    id: "system.diagnostics",
    tab: "system",
    terms: "诊断 本地诊断摘要 复制诊断摘要 预览 diagnostics copy report troubleshooting",
  },
  {
    id: "system.about",
    tab: "system",
    terms: "关于 alice 版本 检查新版本 更新 gpl github 项目文档 问题反馈 about version check updates release docs issues",
  },
];

export function matchSettingsSearch(query: string): Map<SettingsTabId, Set<string>> {
  const tokens = query
    .trim()
    .toLowerCase()
    .split(/\s+/)
    .filter(Boolean);
  const matches = new Map<SettingsTabId, Set<string>>();
  if (tokens.length === 0) return matches;

  for (const item of SETTINGS_SEARCH_ITEMS) {
    const haystack = item.terms.toLowerCase();
    if (tokens.every((token) => haystack.includes(token))) {
      let bucket = matches.get(item.tab);
      if (!bucket) {
        bucket = new Set<string>();
        matches.set(item.tab, bucket);
      }
      bucket.add(item.id);
    }
  }
  return matches;
}
