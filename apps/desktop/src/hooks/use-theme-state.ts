import { useEffect, useState } from "react";
import { syncNativePreviewTheme } from "../backend";
import type { AccentPalette, ColorScheme } from "../app-types";

export function useThemeState() {
  const [colorScheme, setColorScheme] = useState<ColorScheme>(() => {
    const stored = window.localStorage.getItem("tagger-color-scheme");
    return stored === "dark" ? "dark" : "light";
  });
  const [accentPalette, setAccentPalette] = useState<AccentPalette>(() => {
    const stored = window.localStorage.getItem("tagger-accent-palette");
    if (
      stored === "red" ||
      stored === "pink" ||
      stored === "blue" ||
      stored === "white" ||
      stored === "green"
    ) {
      return stored;
    }
    if (stored === "jade") return "green";
    if (stored === "azure") return "blue";
    if (stored === "rose") return "pink";
    return "gold";
  });

  useEffect(() => {
    document.documentElement.dataset.theme = colorScheme;
    document.documentElement.style.colorScheme = colorScheme;
    window.localStorage.setItem("tagger-color-scheme", colorScheme);
    document.documentElement.dataset.palette = accentPalette;
    window.localStorage.setItem("tagger-accent-palette", accentPalette);
    void syncNativePreviewTheme(colorScheme, accentPalette).catch(() => undefined);
  }, [accentPalette, colorScheme]);

  return {
    colorScheme,
    setColorScheme,
    accentPalette,
    setAccentPalette,
  };
}
