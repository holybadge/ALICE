import { useUiText } from "./ui-text";
import { Images, LayoutDashboard, Settings, UserRound } from "lucide-react";

const productLogo = "/alice-logo.svg";

export type PrimaryView = "overview" | "collections" | "user" | "settings" | "browser";

interface Props {
  view: PrimaryView;
  hidden?: boolean;
  onNavigate: (view: Exclude<PrimaryView, "browser">) => void;
}

const entries = [
  { view: "overview" as const, label: "总览", icon: LayoutDashboard },
  { view: "collections" as const, label: "图库", icon: Images },
  { view: "user" as const, label: "用户", icon: UserRound },
];

export default function Sidebar({ view, hidden = false, onNavigate }: Props) {
  const t = useUiText();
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
