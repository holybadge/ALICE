<div align="center">
  <img src="assets/branding/alice-logo.svg" width="128" height="128" alt="ALICE Logo：翻开的魔法书与三颗金星" />
  <h1>ALICE</h1>
  <p><strong>AI-assisted Local Image Collection Explorer</strong></p>
  <p>一款本地优先、离线可用、便于收藏与分享的开源智能图库</p>
  <p>
    <a href="README.md">English</a> | <strong>简体中文</strong>
  </p>
  <p>
    <a href="https://holybadge.github.io/ALICE/">用户文档</a> ·
    <a href="docs/README.md">开发者文档</a> ·
    <a href="docs/architecture.md">系统架构</a> ·
    <a href="CONTRIBUTING.md">参与贡献</a>
  </p>
</div>

---

## 项目简介

ALICE（`0.2.1`）是一款面向本地图片收藏者与创作者的开源桌面图库。图片始终保留在本地磁盘原位，开箱即可流畅浏览与整理；需要更强的检索能力时，可按需导入本地 AI 模型，开启自动打标、中英文自然语言搜图、以图搜图与相似图片归组。

## 核心特性

- **流畅的本地图库与原生看图器**：支持瀑布流、网格与列表三种虚拟化视图及 `F11` 全屏浏览，提供多图库归属、自定义封面、目录监控、收藏、评分与备注。原图通过独立的 Rust + `wgpu` + `egui` 进程窗口渲染，支持 GPU 分块缩放、无损旋转与方向预加载。
- **多维组合筛选**：支持文件名检索、中英文标签组合筛选（`AND` / `OR` / `NOT`）、OKLab 主导色检索（最多 6 色并按颜色占比排序）、尺寸、画面比例、动图、透明通道、时间范围、重复状态与保存查询。
- **按需导入的本地 AI**：支持 `wd-eva02-large-tagger-v3` 等 ONNX 打标模型（内置 10,860 条中文标签翻译词典并支持导入自定义 CSV/TSV/JSON 词典），以及 SigLIP 2 / CLIP 语义模型，实现中英文自然语言搜图、外部参考图搜图、正负样本微调与 L3 语义相似聚类。
- **跨平台硬件加速与显存管理**：Windows 版内置 **Windows ML + DirectML**（并可在设置中按需启用厂商执行提供程序），Linux 版默认使用私有 CPU ONNX Runtime 并支持一键启用本机 NVIDIA CUDA。推理任务在独立子进程按需启动，空闲后自动退出以释放显存。
- **分享包、整库备份与 CLI**：支持内容寻址的 `.taggerpack` v3 分享包（可选是否携带原图、按分级过滤与标签冲突策略）、带 SHA-256 校验与热重载恢复的 `.alicebackup` 整库快照，以及面向脚本和本地 Agent 的版本化 `--cli` 接口。

## 用户文档与快速开始

完整的双语用户指南（安装、快速上手、模型获取与导入、硬件加速及常见问题）发布在：

- **在线用户文档（简体中文 / English）**：[https://holybadge.github.io/ALICE/](https://holybadge.github.io/ALICE/)
- **本地预览**：克隆仓库后可在 `site/` 目录启动本地文档站点预览。

### 平台分发概览

| 平台 | 分发包 | 硬件加速 | 说明 |
| --- | --- | --- | --- |
| **Windows 10 / 11 (x64)** | 未签名 Online Evergreen Windows ML NSIS 安装包 | 内置 Windows ML + DirectML，支持按需启用厂商 EP | 安装与升级时需交互接受 Microsoft 组件条款（安装器拒绝 `/S` 与 `/P` 静默参数） |
| **Linux (x64)** | `.deb` 安装包（Ubuntu x64）或源码构建 | 内置私有 CPU ONNX Runtime，支持启用本机 NVIDIA CUDA | 其他发行版可按指南从源码编译 |

> **Windows 运行库隐私说明**：ALICE 自身仅在本地运行。Windows 版依赖 Microsoft Edge WebView2（默认启用 Microsoft Defender SmartScreen）与 Windows ML（可能向 Microsoft 发送使用信息）；详情与隐私链接见 [`NOTICE`](NOTICE)。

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
| [API 与协议契约](docs/api-contracts.md) | NDJSON RPC 白名单、原生看图器 IPC、`--cli` 契约与查询协议 |
| [推理与模型](docs/inference-and-models.md) | 打标与语义向量管线、模型包规范、中文词典与执行提供程序 |
| [UI 系统](docs/ui-system.md) | 虚拟化视图、主题与对比度令牌、原生看图器界面与多语言 |
| [Linux 构建指南](docs/build-linux.md) | 系统依赖、ONNX Runtime、CMake 预设、`npm run` 入口与 `.deb` 打包 |
| [Windows 构建指南](docs/build-windows.md) | MSVC/vcpkg（`x64-windows-alice`）、Windows ML NuGet 暂存与 NSIS 打包 |
| [测试与验证](docs/testing.md) | CTest、Cargo、Python、CDP/WebKit 界面测试与推理回归工具 |
| [许可与合规](docs/licensing-and-compliance.md) | `GPL-3.0-only`、`WINDOWS-ML-EXCEPTION.txt` v1.1、动态 FFmpeg 与声明 |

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
