import type { ReactNode } from "react";
import { ChevronDown, Info, ShieldCheck, TriangleAlert } from "lucide-react";

export function SettingsCard({
  title,
  titleId,
  badge,
  action,
  className,
  children,
}: {
  title?: string;
  titleId?: string;
  badge?: ReactNode;
  action?: ReactNode;
  className?: string;
  children: ReactNode;
}) {
  return (
    <section
      className={`settings-group${className ? ` ${className}` : ""}`}
      aria-labelledby={title && titleId ? titleId : undefined}
    >
      {title ? (
        <header className="settings-card-header">
          <div className="settings-card-title-wrap">
            <h2 id={titleId}>{title}</h2>
            {badge}
          </div>
          {action ? <div className="settings-card-action">{action}</div> : null}
        </header>
      ) : null}
      <div className="settings-card-body">{children}</div>
    </section>
  );
}

export function SettingsRow({
  icon,
  iconClassName,
  iconDataPalette,
  title,
  badges,
  help,
  description,
  control,
  extra,
  className,
  stacked = false,
}: {
  icon?: ReactNode;
  iconClassName?: string;
  iconDataPalette?: string;
  title: ReactNode;
  badges?: ReactNode;
  help?: ReactNode;
  description?: ReactNode;
  control?: ReactNode;
  extra?: ReactNode;
  className?: string;
  stacked?: boolean;
}) {
  return (
    <div className={`setting-row${stacked ? " is-stacked" : ""}${className ? ` ${className}` : ""}`}>
      {icon !== undefined ? (
        <span
          className={`setting-icon${iconClassName ? ` ${iconClassName}` : ""}`}
          data-palette={iconDataPalette}
          aria-hidden="true"
        >
          {icon}
        </span>
      ) : null}
      <div className="setting-copy">
        <div className="setting-title">
          <strong>{title}</strong>
          {badges}
          {help}
        </div>
        {description ? <div className="setting-description">{description}</div> : null}
      </div>
      {control ? <div className="setting-control">{control}</div> : null}
      {extra}
    </div>
  );
}

export function SettingsSwitch({
  checked,
  ariaLabel,
  disabled = false,
  onChange,
}: {
  checked: boolean;
  ariaLabel: string;
  disabled?: boolean;
  onChange: (checked: boolean) => void;
}) {
  return (
    <label className={`setting-checkboxes settings-switch${checked ? " is-checked" : ""}${disabled ? " is-disabled" : ""}`}>
      <input
        type="checkbox"
        role="switch"
        aria-label={ariaLabel}
        checked={checked}
        disabled={disabled}
        onChange={(event) => onChange(event.target.checked)}
      />
    </label>
  );
}

export function SettingsCollapsible({
  icon,
  title,
  summary,
  badge,
  help,
  expanded,
  onToggle,
  children,
}: {
  icon: ReactNode;
  title: string;
  summary?: string;
  badge?: ReactNode;
  help?: ReactNode;
  expanded: boolean;
  onToggle: () => void;
  children: ReactNode;
}) {
  return (
    <div className={`settings-collapsible${expanded ? " is-expanded" : ""}`}>
      <div className="settings-collapsible-header">
        <button
          type="button"
          className="settings-collapsible-trigger"
          aria-expanded={expanded}
          onClick={onToggle}
        >
          <span className="setting-icon" aria-hidden="true">{icon}</span>
          <span className="setting-copy">
            <span className="setting-title">
              <strong>{title}</strong>
              {badge}
            </span>
            {summary ? <span className="setting-description">{summary}</span> : null}
          </span>
          <ChevronDown size={16} className="settings-collapsible-chevron" aria-hidden="true" />
        </button>
        {help ? <div className="settings-collapsible-help">{help}</div> : null}
      </div>
      {expanded ? <div className="settings-collapsible-content">{children}</div> : null}
    </div>
  );
}

export function SettingsBanner({
  tone,
  role,
  className,
  children,
}: {
  tone: "info" | "success" | "warning" | "error";
  role?: "status" | "alert";
  className?: string;
  children: ReactNode;
}) {
  const Icon =
    tone === "success"
      ? ShieldCheck
      : tone === "warning" || tone === "error"
        ? TriangleAlert
        : Info;
  return (
    <div
      className={`settings-banner is-${tone}${className ? ` ${className}` : ""}`}
      role={role ?? (tone === "error" || tone === "warning" ? "alert" : "status")}
    >
      <Icon size={15} aria-hidden="true" />
      <div className="settings-banner-content">{children}</div>
    </div>
  );
}
