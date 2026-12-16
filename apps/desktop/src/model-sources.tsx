import { useState } from "react";
import { openUrl } from "@tauri-apps/plugin-opener";
import { useUiText } from "./ui-text";

const tagger = [
  { name: "WD EVA02 Large v3", hf: "SmilingWolf/wd-eva02-large-tagger-v3", ms: "fireicewolf/wd-eva02-large-tagger-v3" },
];
const semantic = [
  { name: "SigLIP 2 Base 256", hf: "onnx-community/siglip2-base-patch16-256-ONNX" },
  { name: "SigLIP 2 Base 224", hf: "onnx-community/siglip2-base-patch16-224-ONNX" },
  { name: "SigLIP 2 So400m 384", hf: "onnx-community/siglip2-so400m-patch14-384-ONNX" },
  { name: "CLIP ViT-B/32", hf: "Xenova/clip-vit-base-patch32" },
].map(model => ({ ...model, ms: model.hf }));

export default function ModelSources({ kind }: { kind: "tagger" | "semantic" }) {
  const t = useUiText();
  const [failedUrl, setFailedUrl] = useState("");
  const sources = kind === "tagger" ? tagger : semantic;
  return (
    <div className="model-sources">
      <p>{t("若无法访问 Hugging Face，可从 ModelScope 下载。请从同一仓库的同一版本获取所需文件。")}</p>
      {kind === "semantic" && (
        <p>{t("保留仓库目录名和 onnx/ 子目录，导入时选择仓库根目录。下载 vision_model.onnx 和 text_model.onnx，So400m 请改用 text_model_int8.onnx。tokenizer.json 放在根目录。原版 SigLIP 与 SigLIP 2 不可混用，不能直接导入 .safetensors。")}</p>
      )}
      {sources.map(({ name, hf, ms }) => (
        <div key={hf} className="model-source-links">
          <strong>{name}</strong>
          {[["Hugging Face", `https://huggingface.co/${hf}`], ["ModelScope", `https://modelscope.cn/models/${ms}`]].map(([label, url]) => (
            <a key={url} href={url} aria-label={`${name} · ${label}`} onClick={event => {
              event.preventDefault();
              setFailedUrl("");
              void openUrl(url).catch(() => setFailedUrl(url));
            }}>{label}</a>
          ))}
        </div>
      ))}
      {failedUrl && <p role="alert">{t("无法打开浏览器，请复制网址访问：{0}", failedUrl)}</p>}
    </div>
  );
}
