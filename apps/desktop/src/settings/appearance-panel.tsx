import { Check, Gauge, Languages, Moon, Palette, Sun } from "lucide-react";
import type { AccentPalette, ColorScheme } from "../app-types";
import { setDesktopPreferences, useDesktopPreferences } from "../preferences";
import { useUiText } from "../ui-text";
import { SettingsCard, SettingsRow, SettingsSwitch } from "./settings-primitives";

const ACCENT_PALETTES: ReadonlyArray<{ value: AccentPalette; label: string }> = [
  { value: "gold", label: "金色" },
  { value: "red", label: "红色" },
  { value: "pink", label: "粉色" },
  { value: "blue", label: "蓝色" },
  { value: "white", label: "白色" },
  { value: "green", label: "绿色" },
];

export default function AppearancePanel({
  colorScheme,
  accentPalette,
  onColorSchemeChange,
  onAccentPaletteChange,
  visibleItems,
}: {
  colorScheme: ColorScheme;
  accentPalette: AccentPalette;
  onColorSchemeChange: (scheme: ColorScheme) => void;
  onAccentPaletteChange: (palette: AccentPalette) => void;
  visibleItems?: Set<string>;
}) {
  const t = useUiText();
  const { uiLanguage, reducedMotion } = useDesktopPreferences();
  const show = (id: string) => !visibleItems || visibleItems.has(id);

  const showThemeCard = show("appearance.theme") || show("appearance.palette");
  const showLocaleCard = show("appearance.language") || show("appearance.motion");

  const activePaletteLabel =
    ACCENT_PALETTES.find((item) => item.value === accentPalette)?.label ?? "金色";

  return (
    <div className="settings-panel-stack">
      {showThemeCard ? (
        <SettingsCard title={t("主题与配色")} titleId="appearance-theme-title">
          {show("appearance.theme") ? (
            <SettingsRow
              icon={<Palette size={18} />}
              title={t("明暗模式")}
              description={t("切换主界面与独立原图查看器的浅色或深色外观。")}
              control={
                <div className="segmented theme-segment" role="group" aria-label={t("明暗模式")}>
                  <button
                    type="button"
                    className={`icon-text${colorScheme === "light" ? " active" : ""}`}
                    aria-pressed={colorScheme === "light"}
                    onClick={() => onColorSchemeChange("light")}
                  >
                    <Sun size={14} aria-hidden="true" />
                    <span>{t("浅色")}</span>
                  </button>
                  <button
                    type="button"
                    className={`icon-text${colorScheme === "dark" ? " active" : ""}`}
                    aria-pressed={colorScheme === "dark"}
                    onClick={() => onColorSchemeChange("dark")}
                  >
                    <Moon size={14} aria-hidden="true" />
                    <span>{t("深色")}</span>
                  </button>
                </div>
              }
            />
          ) : null}

          {show("appearance.palette") ? (
            <SettingsRow
              className="palette-setting-row"
              icon={null}
              iconClassName="palette-preview"
              iconDataPalette={accentPalette}
              title={t("主题色")}
              badges={<span className="setting-badge">{t(activePaletteLabel)}</span>}
              description={t("主题色会同步应用于主界面与原图查看器。")}
              control={
                <div className="palette-options" role="group" aria-label={t("主题色")}>
                  {ACCENT_PALETTES.map(({ value, label }) => {
                    const active = accentPalette === value;
                    return (
                      <button
                        key={value}
                        type="button"
                        className={active ? "active" : ""}
                        data-palette={value}
                        aria-pressed={active}
                        onClick={() => onAccentPaletteChange(value)}
                      >
                        <span className="palette-swatch" aria-hidden="true">
                          {active ? <Check size={12} strokeWidth={2.8} /> : null}
                        </span>
                        <span className="palette-label">{t(label)}</span>
                      </button>
                    );
                  })}
                </div>
              }
            />
          ) : null}
        </SettingsCard>
      ) : null}

      {showLocaleCard ? (
        <SettingsCard title={t("语言与动效")} titleId="appearance-locale-title">
          {show("appearance.language") ? (
            <SettingsRow
              icon={<Languages size={18} />}
              title={t("界面语言")}
              description={t("仅影响界面文案，不会更改标签翻译显示方式。")}
              control={
                <div className="segmented ui-language" role="group" aria-label={t("界面语言")}>
                  {(["zh-CN", "en"] as const).map((language) => (
                    <button
                      type="button"
                      key={language}
                      lang={language}
                      className={uiLanguage === language ? "active" : ""}
                      aria-pressed={uiLanguage === language}
                      onClick={() => setDesktopPreferences({ uiLanguage: language })}
                    >
                      {language === "en" ? t("English（实验性）") : "简体中文"}
                    </button>
                  ))}
                </div>
              }
            />
          ) : null}

          {show("appearance.motion") ? (
            <SettingsRow
              icon={<Gauge size={18} />}
              title={t("减少界面动画")}
              description={t("禁用页面切换与控件过渡动效，降低视觉干扰。")}
              control={
                <SettingsSwitch
                  ariaLabel={t("减少界面动画")}
                  checked={reducedMotion}
                  onChange={(checked) => setDesktopPreferences({ reducedMotion: checked })}
                />
              }
            />
          ) : null}
        </SettingsCard>
      ) : null}
    </div>
  );
}
