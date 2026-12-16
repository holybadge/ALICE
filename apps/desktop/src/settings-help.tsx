import { useUiText } from "./ui-text";
import { useState, type ReactNode } from "react";
import { CircleHelp, X } from "lucide-react";
import Dialog from "./dialog";

interface Props {
  label: string;
  children: ReactNode;
  showLabel?: boolean;
  className?: string;
}

export default function SettingsHelp({ label, children, showLabel, className }: Props) {
  const t = useUiText();
  const [open, setOpen] = useState(false);
  const close = () => setOpen(false);
  return (
    <>
      <button type="button" className="settings-help" title={label} aria-label={label}
        aria-haspopup="dialog" onClick={() => setOpen(true)}>
        <CircleHelp size={15} aria-hidden="true" />{showLabel && label}
      </button>
      {open && (
        <Dialog ariaLabel={label} className="settings-help-dialog" onClose={close}>
          <header>
            <h2>{label}</h2>
            <button type="button" className="icon-button secondary" aria-label={t("关闭说明")} onClick={close}>
              <X size={16} />
            </button>
          </header>
          <div className={className}>{children}</div>
        </Dialog>
      )}
    </>
  );
}
