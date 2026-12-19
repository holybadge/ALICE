<div align="center">
  <img src="assets/branding/alice-logo.svg" width="128" height="128" alt="ALICE Logo" />
  <h1>ALICE</h1>
  <p><strong>AI-assisted Local Image Collection Explorer</strong></p>
  <p>告别手动归档与大海捞针——用标签、色彩与本地 AI 秒速定位每张收藏</p>
  <p>
    <strong>简体中文</strong> | <a href="README.en.md">English</a>
  </p>
  <p>
    <a href="https://holybadge.github.io/ALICE/">使用指南</a> |
    <a href="docs/README.md">开发者文档</a> |
    <a href="docs/architecture.md">系统架构</a> |
    <a href="CONTRIBUTING.md">参与贡献</a>
  </p>
</div>

---

## 项目简介

记住画面就够了，不必再翻找文件名。ALICE（`0.2.1`）是一款标签导向的开源本地智能图库：原图始终保留在磁盘原位，安装即可围绕标签与 OKLab 主导色高效整理与秒速找图；按需导入本地 AI 模型即可解锁离线自动打标与中英文语义搜图，同时开放结构化 CLI 供脚本与 Agent 直接调用。

## 功能演示

[![观看 ALICE 语义查询演示：用自然语言搜索本地图库](site/assets/demos/preview.jpg)](https://holybadge.github.io/ALICE/?lang=zh&demo=semantic-search#demos)

[语义查询 (0:08)](https://holybadge.github.io/ALICE/?lang=zh&demo=semantic-search#demos) | [相似图片（语义，0:07）](https://holybadge.github.io/ALICE/?lang=zh&demo=similar-images#demos) | [标签搜索 (0:09)](https://holybadge.github.io/ALICE/?lang=zh&demo=tag-search#demos) | [AI 自动打标 (0:42)](https://holybadge.github.io/ALICE/?lang=zh&demo=auto-tagging#demos) | [图片详情侧栏 (0:08)](https://holybadge.github.io/ALICE/?lang=zh&demo=sidebar#demos)

## 核心能力

- **标签导向图库管理**：围绕标签组织整座图库，支持 `AND` / `OR` / `NOT` 组合筛选、内置 10,860 条中文标签翻译词典与自定义 CSV/TSV/JSON 词典覆盖、中英别名联想、一键复制标准英文标签、保存查询，以及最多 6 色 OKLab 主导色按颜色占比检索。
- **离线本地 AI（自动打标与语义搜索）**：按需导入 `wd-eva02-large-tagger-v3` 等 ONNX 打标模型批量补全标签，导入 SigLIP 2 / CLIP 语义模型实现中英自然语言搜图、外部参考图以图搜图与正负样本微调；推理在独立子进程中按需运行，空闲后自动退出释放显存。
- **开放 CLI 接口，Agent 友好**：通过 `alice-gallery` 提供版本化 JSON 与 `--json-lines` 输出，让本地脚本与 AI Agent 轻松完成查询、检索与受控批量管理（指定破坏性操作需显式确认）。运行 `alice-gallery --help` 查看命令，无需打开图库。
- **流畅本地看图与文件管理**：原图零复制索引、多图库归属、自定义封面、目录监控、虚拟化瀑布流/网格/列表视图与 `F11` 全屏浏览；内置独立 Rust + `wgpu` + `egui` 原生原图查看器，支持 GPU 分块缩放与无损旋转，并配套 `.taggerpack` v3 隐私分享包与 SHA-256 校验的 `.alicebackup` 整库快照。
- **重复图片审核**：在同一审核视图中并排比对 SHA-256 精确重复、dHash/aHash 视觉指纹变体及可选 L3 语义相似图片，轻松保留最佳版本。
- **近乎开箱即用，简易配置**：无需注册登录、无云端依赖。Windows 端开箱内置 **Windows ML + DirectML** 跨厂商 GPU 加速（设置页可按需启用厂商 EP），Linux 端内置即用型 CPU 推理并支持一键接入本机 NVIDIA CUDA，AI 模型通过设置页向导导入。

## 使用指南与支持平台

完整的双语使用指南（快速上手、安装说明、模型获取与导入、硬件加速、命令行与常见问题）发布在：

- **在线使用指南（简体中文 / English）**：[https://holybadge.github.io/ALICE/](https://holybadge.github.io/ALICE/)
- **本地预览**：克隆仓库后可在 `site/` 目录启动本地静态服务预览。

### 支持平台

| 平台 | 安装方式 | 硬件加速 | 说明 |
| --- | --- | --- | --- |
| **Windows**（Windows 10 / 11） | 当前用户级桌面安装包 | 内置 Windows ML + DirectML，支持按需启用厂商 EP | 安装与升级时需交互接受 Microsoft 组件条款（安装器拒绝 `/S` 与 `/P` 静默参数） |
| **Linux**（x86_64） | 从 [GitHub Releases](https://github.com/holybadge/ALICE/releases) 下载官方 Flatpak | 内置 CPU 推理；本机 CUDA 导入仅适用于源码或原生包 | [安装、目录授权与迁移](docs/build-linux.md#5-official-linux-release-flatpak) |

> **Windows 运行库隐私说明**：ALICE 自身仅在本地运行。Windows 版依赖 Microsoft Edge WebView2（默认启用 Microsoft Defender SmartScreen）与 Windows ML（可能向 Microsoft 发送使用信息）；详情与隐私链接见 [`NOTICE`](NOTICE)。

### 自动打标速度参考

![ALICE 自动打标速度参考](site/assets/tagger-benchmark-zh.png)

更多硬件加速说明与模型选择建议见 [在线使用指南（硬件推理加速）](https://holybadge.github.io/ALICE/docs.html?lang=zh#hardware-benchmark)。

## 架构与开发者文档

开发者文档以英文为主，统一维护在 [`docs/README.md`](docs/README.md)：

- **桌面客户端（`apps/desktop/`）**：React 19 + TypeScript + Tauri 2
- **原生原图查看器（`apps/desktop/src-tauri/src/native_viewer/`）**：独立 Rust + `wgpu` + `egui` 进程
- **本地后端 sidecar（`apps/local-backend/`、`libs/`）**：C++20 服务与 SQLite WAL 数据库（`schema v8`），通过私有 `stdin`/`stdout` NDJSON RPC 通信
- **独立推理子进程（`apps/inference-worker/`）**：按需启动并自动释放显存的打标与语义向量进程

| 文档 | 内容 |
| --- | --- |
| [开发者文档索引](docs/README.md) | 全部技术文档与 SQLite 迁移文件索引（`v1`–`v8`） |
| [系统架构](docs/architecture.md) | 进程拓扑、仓库布局、数据目录与平台边界 |
| [领域模型与数据库](docs/domain-and-database.md) | 核心实体、SQLite `schema v8`、`.taggerpack` v3 与 `.alicebackup` |
| [API 与协议契约](docs/api-contracts.md) | NDJSON RPC 白名单、原生看图器 IPC、CLI 契约与查询协议 |
| [推理与模型](docs/inference-and-models.md) | 打标与语义向量管线、模型包规范、中文词典与执行提供程序 |
| [UI 系统](docs/ui-system.md) | 虚拟化视图、主题与对比度令牌、原生看图器界面与多语言 |
| [Linux 构建指南](docs/build-linux.md) | Flatpak 发布、本机打包、系统依赖与开发命令 |
| [Windows 构建指南](docs/build-windows.md) | MSVC/vcpkg（`x64-windows-alice`）、Windows ML NuGet 暂存与 NSIS 打包 |
| [测试与验证](docs/testing.md) | CTest、Cargo、Python、CDP/WebKit 界面测试与推理回归工具 |
| [许可与合规](docs/licensing-and-compliance.md) | `GPL-3.0-only`、`WINDOWS-ML-EXCEPTION.txt` v1.1、动态 FFmpeg 与声明 |
| [路线图](docs/roadmap.md) | 产品边界、阶段里程碑主干（`0.2.2`–`0.5.0+`）与发布质量门禁 |

### 从源码构建

```bash
# 检查本地工具链
npm run doctor

# 启动桌面开发模式（自动构建并暂存 C++ sidecar + 启动 Tauri）
npm run dev

# 运行全栈校验
npm run check
```

更多说明请参阅 [CONTRIBUTING.md](CONTRIBUTING.md)、[Linux 构建指南](docs/build-linux.md) 与 [Windows 构建指南](docs/build-windows.md)。

## 开源许可

- **ALICE 自有源码、标志与内置中文标签词典**：采用 [`GPL-3.0-only`](LICENSE)。
- **Windows 组件链接例外**：Windows 发行版适用 [`WINDOWS-ML-EXCEPTION.txt`](WINDOWS-ML-EXCEPTION.txt)（v1.1，GPLv3 第 7 条附加许可），仅用于与指定的未修改 Windows ML、MSVC CRT 及 WebView2 组件组合。
- **Windows 动态链接 FFmpeg**：按 LGPL-2.1-or-later 动态链接 FFmpeg（`notices/ffmpeg.txt`），支持在关闭应用后替换为 ABI 兼容的修改版本。
- **第三方声明**：完整依赖、模型与运行库声明见 [`NOTICE`](NOTICE) 与 [许可与合规](docs/licensing-and-compliance.md)。
