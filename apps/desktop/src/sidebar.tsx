import { useUiText } from "./ui-text";
import {
  Bookmark,
  CopyCheck,
  Heart,
  Images,
  LayoutDashboard,
  Settings,
  Star,
  StickyNote,
  UserRound,
} from "lucide-react";
import type { AppliedFilters, FilterDraft, SavedQueryItem } from "./app-types";

const productLogo = "/alice-logo.svg";

export type PrimaryView = "overview" | "collections" | "user" | "settings" | "browser";

interface SmartPreset {
  id: string;
  label: string;
  icon: typeof Heart;
  override: Partial<FilterDraft>;
  isActive: (filters: AppliedFilters) => boolean;
}

const SMART_PRESETS: SmartPreset[] = [
  {
    id: "favorites",
    label: "已收藏",
    icon: Heart,
    override: { favorite: "true" },
    isActive: (filters) => filters.favorite === true && filters.minimumRating === undefined && filters.hasNote === undefined,
  },
  {
    id: "top-rated",
    label: "高评分 4★+",
    icon: Star,
    override: { minimumRating: "4" },
    isActive: (filters) => filters.minimumRating === 4 && filters.favorite === undefined,
  },
  {
    id: "annotated",
    label: "含备注",
    icon: StickyNote,
    override: { hasNote: "true" },
    isActive: (filters) => filters.hasNote === true && filters.favorite === undefined,
  },
  {
    id: "duplicate-candidates",
    label: "待审重复",
    icon: CopyCheck,
    override: { duplicateStatuses: ["candidate"] },
    isActive: (filters) =>
      filters.duplicateStatuses.length === 1 && filters.duplicateStatuses[0] === "candidate",
  },
];

interface Props {
  view: PrimaryView;
  hidden?: boolean;
  savedQueries?: SavedQueryItem[];
  appliedFilters?: AppliedFilters;
  onNavigate: (view: Exclude<PrimaryView, "browser">) => void;
  onApplySmartPreset?: (override: Partial<FilterDraft>, label: string) => void;
  onSelectSavedQuery?: (id: string) => void;
}

const entries = [
  { view: "overview" as const, label: "总览", icon: LayoutDashboard },
  { view: "collections" as const, label: "图库", icon: Images },
  { view: "user" as const, label: "用户", icon: UserRound },
];

export default function Sidebar({
  view,
  hidden = false,
  savedQueries = [],
  appliedFilters,
  onNavigate,
  onApplySmartPreset,
  onSelectSavedQuery,
}: Props) {
  const t = useUiText();
  const inOverview = view === "overview";
  return (
    <nav
      className="sidebar"
      aria-label={t("主导航")}
      aria-hidden={hidden || undefined}
      inert={hidden ? true : undefined}
    >
      <div className="sidebar-brand" aria-label="ALICE，AI-assisted Local Image Collection Explorer">
        <img className="sidebar-brand-mark" src={productLogo} width={38} height={38} alt="" draggable={false} />
        <span className="sidebar-brand-copy"><strong translate="no">ALICE</strong><small>LOCAL IMAGE EXPLORER</small></span>
      </div>
      <div className="sidebar-primary">
        {entries.map(({ view: target, label, icon: Icon }) => (
          <button
            type="button"
            className={view === target || (view === "browser" && target === "collections") ? "active" : ""}
            key={target}
            onClick={() => onNavigate(target)}
          >
            <Icon size={19} />
            <span>{t(label)}</span>
          </button>
        ))}
      </div>
      {onApplySmartPreset && (
        <div className="sidebar-smart-collections" role="region" aria-label={t("智能合集")}>
          <p className="sidebar-section-label">{t("智能合集")}</p>
          <div className="sidebar-smart-list">
            {SMART_PRESETS.map(({ id, label, icon: Icon, override, isActive }) => {
              const active = inOverview && Boolean(appliedFilters && isActive(appliedFilters));
              return (
                <button
                  key={id}
                  type="button"
                  className={active ? "smart-item active" : "smart-item"}
                  onClick={() => onApplySmartPreset(override, label)}
                >
                  <Icon size={15} aria-hidden="true" />
                  <span>{t(label)}</span>
                </button>
              );
            })}
            {savedQueries.map((query) => (
              <button
                key={query.id}
                type="button"
                className="smart-item saved-query-item"
                title={query.name}
                onClick={() => onSelectSavedQuery?.(query.id)}
              >
                <Bookmark size={14} aria-hidden="true" />
                <span>{query.name}</span>
              </button>
            ))}
          </div>
        </div>
      )}
      <button
        type="button"
        className={`sidebar-settings${view === "settings" ? " active" : ""}`}
        onClick={() => onNavigate("settings")}
      >
        <Settings size={19} />
        <span>{t("设置")}</span>
      </button>
    </nav>
  );
}
