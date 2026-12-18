import { open } from "@tauri-apps/plugin-dialog";
import { callBackend, type JsonObject } from "./backend";

interface InstalledSemanticModel extends JsonObject {
  modelId: string;
  modelRevision: string;
  displayName: string;
  supportsTextSearch: boolean;
}

export function installSemanticModelFromDirectory(
  directory: string,
  preset = "auto",
) {
  return callBackend<InstalledSemanticModel>("embeddings.models.install", {
    sourceDirectory: directory,
    preset,
    overwrite: true,
  });
}

export async function importSemanticModel(preset: string, title: string) {
  const directory = await open({
    title,
    multiple: false,
    directory: true,
  });
  if (!directory || Array.isArray(directory)) return null;
  return installSemanticModelFromDirectory(directory, preset);
}

interface EmbeddingIndexResponse extends JsonObject {
  alreadyIndexed: boolean;
  missingCount: number;
}

export function buildSemanticIndex(
  { modelId, modelRevision }: { modelId: string; modelRevision: string },
  inferenceBackend: string,
) {
  const params: JsonObject = { schemaVersion: 1, modelId, modelRevision, batchSize: 8 };
  if (["windowsMl", "onnxCuda", "onnxCpu"].includes(inferenceBackend)) {
    params.requestedBackend = inferenceBackend;
  }
  return callBackend<EmbeddingIndexResponse>("embeddings.index", params);
}
