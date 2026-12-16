import { useDesktopPreferences } from "./preferences";
import { modelEnglish } from "./model-english";
import { settingsEnglish } from "./settings-english";
import { browserEnglish } from "./browser-english";
import { dialogEnglish } from "./dialog-english";
import { detailEnglish } from "./detail-english";
import { resultsEnglish } from "./results-english";
import { notificationEnglish } from "./notification-english";

// Only translate interface copy. File names, collection names and tags are data.
const english = new Map<string, string>(Object.entries({
  主导航: "Main navigation",
  总览: "Overview",
  图库: "Collections",
  用户: "Profile",
  设置: "Settings",
  所有图库: "All collections",
  图库排序: "Sort collections",
  图库排序方式: "Sort by",
  创建时间: "Date created",
  名称: "Name",
  图片数量: "Image count",
  自定义: "Custom",
  当前升序: "Ascending",
  当前降序: "Descending",
  切换为降序: "Sort descending",
  切换为升序: "Sort ascending",
  "正在加载图库…": "Loading collections…",
  图库列表: "Collections",
  新建图库: "New collection",
  应用设置: "Settings",
  外观: "Appearance",
  "English（实验性）": "English (experimental)",
  界面语言: "Interface language",
  界面语言说明: "About interface language",
  "英文界面仍在完善，未翻译的内容显示为中文。标签语言单独设置。": "Untranslated sections still appear in Chinese. Tag language is set separately.",
  明暗模式: "Theme",
  浅色: "Light",
  深色: "Dark",
  主题色: "Accent color",
  主题色说明: "About accent colors",
  "主题色会同步应用于主界面与原图查看器。": "The main window and image viewer share the same accent color.",
  金色: "Gold", 红色: "Red", 粉色: "Pink", 蓝色: "Blue", 白色: "White", 绿色: "Green",
  缩略图质量: "Thumbnail quality",
  缩略图质量说明: "About thumbnail quality",
  "低耗：384 px，JPEG 50；均衡：640 px，JPEG 58；高画质：768 px，JPEG 70。网格布局会按列数自动选择，瀑布流会优先保证清晰度。": "Economy: 384 px, JPEG 50. Balanced: 640 px, JPEG 58. High: 768 px, JPEG 70. Grid adjusts to the column count. Masonry favors sharpness.",
  低耗: "Economy", 均衡: "Balanced", 高画质: "High",
  浏览与导入: "Browsing and import",
  默认浏览布局: "Default layout",
  默认浏览布局说明: "About the default layout",
  "首次打开图库时使用此布局。已打开的图库保留各自的布局。": "Applies when you first open a collection. Previously opened collections keep their layouts.",
  瀑布流: "Masonry", 网格: "Grid", 列表: "List",
  标签显示语言: "Tag language",
  标签显示语言说明: "About tag language",
  "仅影响标签显示。存储与导出仍使用英文标准标签。": "Only affects displayed tags. Stored and exported tags keep their original English names.",
  中文优先: "Chinese first", 中英双语: "Bilingual", 仅英文: "English only",
  标签翻译词典: "Tag dictionary",
  标签翻译词典说明: "About tag dictionaries",
  "导入 CSV、TSV 或 JSON 词典可覆盖内置翻译。恢复默认会移除自定义翻译。": "Import a CSV, TSV or JSON dictionary to override built-in translations. Reset removes custom translations.",
  标签翻译词典操作: "Dictionary actions",
  导入词典: "Import dictionary", 恢复默认: "Reset",
  "导入标签翻译词典（CSV / TSV / JSON）": "Import tag dictionary (CSV / TSV / JSON)",
  "已恢复内置中文翻译词典。": "Built-in Chinese dictionary restored.",
  减少界面动画: "Reduce motion",
  减少界面动画说明: "About reduced motion",
  "减少界面过渡、按钮涟漪和滚动动画。系统的减少动态效果偏好始终优先。": "Reduce transitions, button ripples and scrolling animations. The system’s reduced motion preference takes priority.",
  新导入目录自动监控: "Watch newly imported folders",
  新导入目录自动监控说明: "About folder monitoring",
  "关闭后新目录仅扫描一次，不再跟踪后续变化。已监控的目录不受影响。": "When off, new folders are scanned only once. Folders already being watched are not affected.",
  关闭说明: "Close help",
  复制失败: "Copy failed", 诊断: "Diagnostics", 本地诊断摘要: "Local diagnostics", 预览将复制的内容: "Preview", 复制诊断摘要: "Copy diagnostics",
  "已复制诊断摘要。": "Diagnostics copied.",
  ...settingsEnglish,
  ...modelEnglish,
  ...browserEnglish,
  ...dialogEnglish,
  ...detailEnglish,
  ...resultsEnglish,
  ...notificationEnglish,
}));

// Substitute once so braces in file names and other user data stay literal.
function format(text: string, values: (string | number)[]) {
  return values.length ? text.replace(/\{(\d+)\}/g, (token, index) => String(values[Number(index)] ?? token)) : text;
}

const translateEnglish = (source: string, ...values: (string | number)[]) => format(english.get(source) ?? source, values);
const original = (source: string, ...values: (string | number)[]) => format(source, values);

export function useUiText() {
  return useDesktopPreferences().uiLanguage === "en" ? translateEnglish : original;
}
