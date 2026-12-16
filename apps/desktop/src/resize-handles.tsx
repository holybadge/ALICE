import { getCurrentWindow } from "@tauri-apps/api/window";

const appWindow = getCurrentWindow();
type ResizeDirection = Parameters<typeof appWindow.startResizeDragging>[0];
const directions: ResizeDirection[] = [
  "North",
  "NorthEast",
  "East",
  "SouthEast",
  "South",
  "SouthWest",
  "West",
  "NorthWest",
];

export default function ResizeHandles() {
  return (
    <div className="resize-handles" aria-hidden="true">
      {directions.map((direction) => (
        <div
          key={direction}
          className={`resize-handle resize-${direction.toLowerCase()}`}
          onMouseDown={(event) => {
            if (event.button === 0) void appWindow.startResizeDragging(direction);
          }}
        />
      ))}
    </div>
  );
}
