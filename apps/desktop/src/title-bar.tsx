import { useEffect, useState } from "react";
import { getCurrentWindow } from "@tauri-apps/api/window";
import { Copy, Minus, Square, X } from "lucide-react";
import { useUiText } from "./ui-text";

const appWindow = getCurrentWindow();

export default function TitleBar() {
  const t = useUiText();
  const [maximized, setMaximized] = useState(false);

  useEffect(() => {
    let active = true;
    const refresh = async () => {
      const value = await appWindow.isMaximized();
      if (active) setMaximized(value);
    };
    void refresh();
    const unlisten = appWindow.onResized(() => { void refresh(); });
    return () => {
      active = false;
      void unlisten.then((stop) => stop());
    };
  }, []);

  const toggleMaximize = async () => {
    await appWindow.toggleMaximize();
    setMaximized(await appWindow.isMaximized());
  };

  return (
    <header className="title-bar" data-tauri-drag-region>
      <span className="title-bar-name" data-tauri-drag-region translate="no">ALICE</span>
      <div className="window-controls">
        <button type="button" title={t("最小化")} aria-label={t("最小化")} onClick={() => void appWindow.minimize()}>
          <Minus size={15} />
        </button>
        <button type="button" title={maximized ? t("还原") : t("最大化")} aria-label={maximized ? t("还原") : t("最大化")} onClick={() => void toggleMaximize()}>
          {maximized ? <Copy size={13} /> : <Square size={12} />}
        </button>
        <button type="button" className="window-close" title={t("关闭")} aria-label={t("关闭")} onClick={() => void appWindow.close()}>
          <X size={16} />
        </button>
      </div>
    </header>
  );
}
