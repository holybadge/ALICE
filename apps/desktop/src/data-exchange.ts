import type { ImportFailure } from "./app-types";

export function tagStateLabel(state: string | null): string {
  if (state === "accepted") return "已接受";
  if (state === "rejected") return "已拒绝";
  return "未标记人工状态";
}

export function tagConfidenceLabel(confidence: number | null): string {
  return confidence === null ? "—" : `${(confidence * 100).toFixed(1)}%`;
}

export function importFailureReason(failure: ImportFailure): string {
  const reasons: Record<string, string> = {
    missing_local_original: "仅数据包不含原图，且本地图库未找到匹配的图片。请先导入原图，或改用含原图的图库包。",
    file_not_found: "原文件缺失，请选择有效文件后重试",
    permission_denied: "原文件读取权限不足，请检查文件权限",
    source_read_failed: "原文件读取异常，请检查路径和读取权限",
    unsupported_format: "图片格式需要转换后导入",
    file_too_large: "文件超过导入大小限制",
    invalid_image_header: "图片文件头异常，请检查文件是否损坏",
    dimension_limit_exceeded: "图片尺寸超过导入限制",
    pixel_limit_exceeded: "图片像素总量超过导入限制",
    memory_limit_exceeded: "解码图片所需内存超过限制",
    image_decode_failed: "图片解码异常，请检查文件是否损坏",
    decode_failed: "图片解码异常，请检查文件是否损坏",
    invalid_source_path: "原图路径异常，请使用完整路径",
    invalid_image_id: "图片标识异常，请重新导入图片",
    invalid_collection_id: "目标图库标识异常，请重新选择图库",
    collection_add_failed: "图片加入目标图库失败，请确认图库仍然存在",
    collection_add_response_invalid: "后台图库成员关系响应异常，请重试",
    import_request_failed: "导入请求失败，请检查文件和后台状态后重试",
    import_response_invalid: "后台导入结果异常，请重试",
    attributes_update_failed: "收藏、评分或备注保存异常，请重试",
    tag_update_failed: "标签保存异常，请重试",
    tag_not_found: "本地词表中缺少标签，请安装对应模型后重试",
    invalid_tags: "标签数据格式有误，请检查交换文件",
  };
  return reasons[failure.code] ?? (failure.message || (failure.stage === "tags" ? "标签保存异常，请重试" : "导入异常，请检查文件后重试"));
}

export function taggerpackExportName(scope: string, includeOriginals: boolean, date = new Date()): string {
  const safeScope = Array.from(scope.replace(/[<>:"/\\|?*\p{Cc}]/gu, "-").replace(/\s+/g, "-"))
    .slice(0, 40).join("").replace(/^[.-]+|[.-]+$/g, "") || "collection";
  const pad = (value: number) => String(value).padStart(2, "0");
  const day = `${date.getFullYear()}${pad(date.getMonth() + 1)}${pad(date.getDate())}`;
  const time = `${pad(date.getHours())}${pad(date.getMinutes())}${pad(date.getSeconds())}`;
  return `ALICE_${safeScope}_${includeOriginals ? "with-originals" : "data-only"}_${day}-${time}.taggerpack`;
}
