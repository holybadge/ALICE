import type { JsonObject } from "./backend";

export interface TagSearchItem {
  tagId: string;
  name: string;
  category: number;
  sourceCount: number;
}

export interface TagSearchResponse extends JsonObject {
  tags: TagSearchItem[];
}

export interface ManualTagResponse extends JsonObject {
  imageCount: number;
  tagCount: number;
  pairCount: number;
}

export type ManualOperation = "accept" | "reject" | "removeManualDecision";

export const categoryName = (category: number): string => {
  if (category === 0) return "常规";
  if (category === 4) return "角色";
  if (category === 9) return "分级";
  return `类别 ${category}`;
};
