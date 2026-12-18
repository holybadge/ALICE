import { FolderSearch } from "lucide-react";
import type { Collection } from "../app-types";
import { setDesktopPreferences, useDesktopPreferences } from "../preferences";
import SettingsWatchedDirectories from "../settings-watched-directories";
import { useUiText } from "../ui-text";
import { SettingsCard, SettingsRow, SettingsSwitch } from "./settings-primitives";

export default function DirectoriesPanel({
  collections,
  visibleItems,
  onWatchedCountChange,
}: {
  collections: Collection[];
  visibleItems?: Set<string>;
  onWatchedCountChange?: (count: number) => void;
}) {
  const t = useUiText();
  const { autoWatchDirectories } = useDesktopPreferences();
  const show = (id: string) => !visibleItems || visibleItems.has(id);

  return (
    <div className="settings-panel-stack">
      {show("directories.autoWatch") ? (
        <SettingsCard title={t("自动监控策略")} titleId="directories-policy-title">
          <SettingsRow
            icon={<FolderSearch size={18} />}
            title={t("新导入目录自动监控")}
            description={t("导入本地目录时自动加入实时监控，新增或删除图片后自动同步索引。")}
            control={
              <SettingsSwitch
                ariaLabel={t("新导入目录自动监控")}
                checked={autoWatchDirectories}
                onChange={(checked) => setDesktopPreferences({ autoWatchDirectories: checked })}
              />
            }
          />
        </SettingsCard>
      ) : null}

      {show("directories.watchedList") ? (
        <SettingsCard title={t("监控目录")} titleId="directories-list-title">
          <SettingsWatchedDirectories
            collections={collections}
            onCountChange={onWatchedCountChange}
          />
        </SettingsCard>
      ) : null}
    </div>
  );
}
