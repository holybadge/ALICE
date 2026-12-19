<div align="center">
  <picture>
    <source media="(prefers-color-scheme: dark)" srcset="assets/branding/alice-banner-dark-zh.png" />
    <source media="(prefers-color-scheme: light)" srcset="assets/branding/alice-banner-light-zh.png" />
    <img src="assets/branding/alice-banner-light-zh.png" alt="ALICE — 自动化整理、查找与分享的智能本地图库" width="100%" />
  </picture>

  <p>
    <strong>简体中文</strong> | <a href="README.en.md">English</a>
  </p>
  <p>
    <a href="https://holybadge.github.io/ALICE/?lang=zh">产品展示与使用指南</a> |
    <a href="https://github.com/holybadge/ALICE/releases/latest">下载 v0.2.2</a> |
    <a href="docs/README.md">开发者文档</a> |
    <a href="docs/architecture.md">系统架构</a> |
    <a href="CONTRIBUTING.md">参与贡献</a>
  </p>
</div>

---

## 项目简介

**自动化整理、查找与分享的智能本地图库。**

以标签、语义与元数据驱动自动化分类整理，参考图秒速找回，精选图集一键分享。ALICE（`v0.2.2`）让所有原图始终留在磁盘原位，不复制、不改原名；安装即可按标签与丰富图像元数据（分辨率、宽高比、主色、体积、容器格式与 AIGC 生成参数等）高速管理海量收藏，按需导入本地 AI 模型后可离线批量自动打标、自然语言搜图与以图找图，并通过开放 CLI 无缝接入本地脚本与 Agent 工作流。

## 功能演示

[![观看 ALICE 语义查询演示：用自然语言搜索本地图库](site/assets/demos/preview.jpg)](https://holybadge.github.io/ALICE/?lang=zh&demo=semantic-search#demos)

[标签搜索 (0:09)](https://holybadge.github.io/ALICE/?lang=zh&demo=tag-search#demos) | [语义查询 (0:08)](https://holybadge.github.io/ALICE/?lang=zh&demo=semantic-search#demos) | [相似图片（语义，0:07）](https://holybadge.github.io/ALICE/?lang=zh&demo=similar-images#demos) | [AI 自动打标 (0:42)](https://holybadge.github.io/ALICE/?lang=zh&demo=auto-tagging#demos) | [图片详情侧栏 (0:08)](https://holybadge.github.io/ALICE/?lang=zh&demo=sidebar#demos)

<table>
  <tr>
    <td width="50%">
      <img src="site/assets/brand/showcase-sidebar.png" alt="ALICE 瀑布流画廊与结构化元数据侧栏" />
      <br /><sub><strong>瀑布流浏览与元数据侧栏</strong>：角色、常规与分级标签清晰归类，分辨率、体积与评分一目了然</sub>
    </td>
    <td width="50%">
      <img src="site/assets/brand/showcase-similar.png" alt="ALICE 语义相似与指纹去重" />
      <br /><sub><strong>以图找图与去重审核</strong>：一键切换语义相似与传统指纹，实时调节相似度阈值</sub>
    </td>
  </tr>
</table>

## 核心能力

- **标签体系与自动分类整理**：原图零复制索引，围绕标签高效组织整座图库；支持 `AND` / `OR` / `NOT` 组合筛选、内置 10,860 条中文标签翻译词典与自定义 CSV / TSV / JSON 词典覆盖、中英别名联想、保存常用检索，以及按需导入 `wd-eva02-large-tagger-v3` 等 ONNX 模型离线批量自动打标。
- **离线语义搜图与以图找图**：导入 SigLIP 2 / CLIP 语义模型后，输入一句话描述画面或拖入外部参考图即可毫秒级召回相似作品，支持叠加当前图库与相似度阈值精调；推理运行在独立子进程中，空闲后自动退出释放全部显存。
- **多维图像元数据精准筛选**：自动解析并联合筛选分辨率、宽高比、主色、文件体积、容器格式、星级评分以及 AIGC 生成参数（支持 WebUI / ComfyUI / NovelAI 信息解析），迅速定位指定规格的高清参考图。
- **流畅画廊与原生原图看图器**：虚拟化瀑布流、网格与列表流畅浏览，支持 `F11` 全屏与目录实时监控；双击呼出独立 Rust + `wgpu` + `egui` 原生原图查看器，提供 GPU 分块缩放、无损旋转、ICC 色彩管理、动图控制以及镜像 / 灰度参考辅助。
- **精选图集一键分享与无损迁移**：将筛选好的图集打包为便携 `.taggerpack` v3 隐私分享包与同好交流，支持带冲突保护的 LoRA `.txt` 标签伴随导出、SHA-256 校验 `.alicebackup` 整库快照、目录搬迁路径重链接，以及 SHA-256 / 视觉指纹 / 语义相似三层重复图并排审核。
- **开放受控 CLI，Agent 友好**：通过零端口一次性命令 `alice-gallery` 输出版本化 JSON 与 `--json-lines`，让本地脚本与 AI Agent 共享与桌面端完全一致的服务层和图库数据（破坏性操作需显式确认）。运行 `alice-gallery --help` 查看全部命令。

## 使用指南与支持平台

完整的双语产品展示与使用指南（快速上手、安装说明、模型获取与导入、硬件加速、命令行与常见问题）发布在：

- **在线产品页与使用指南（简体中文 / English）**：[https://holybadge.github.io/ALICE/?lang=zh](https://holybadge.github.io/ALICE/?lang=zh)
- **本地预览**：克隆仓库后可在 `site/` 目录启动本地静态服务预览。

### 支持平台

| 平台 | 安装方式 | 硬件加速 | 说明 |
| --- | --- | --- | --- |
| **Windows**（Windows 10 / 11，x64） | 从 [GitHub Releases](https://github.com/holybadge/ALICE/releases/latest) 下载 NSIS 安装包 | 内置 Windows ML + DirectML，支持在设置页按需安装 TensorRT RTX 等厂商组件 | 安装与升级时需交互接受 Microsoft 组件条款（安装器拒绝 `/S` 与 `/P` 静默参数） |
| **Linux**（x86_64） | 从 [GitHub Releases](https://github.com/holybadge/ALICE/releases/latest) 下载官方 Flatpak | 内置 CPU 推理；本机 NVIDIA CUDA 导入适用于源码或原生构建 | [安装、目录授权与迁移说明](docs/build-linux.md#5-official-linux-release-flatpak) |

> **Windows 运行库隐私说明**：ALICE 自身仅在本地运行，不收集遥测数据。Windows 版依赖 Microsoft Edge WebView2（默认启用 Microsoft Defender SmartScreen）与 Windows ML（可能向 Microsoft 发送使用信息）；详情与隐私链接见 [`NOTICE`](NOTICE)。

### 自动打标速度参考

![ALICE 自动打标速度参考](site/assets/tagger-benchmark-zh.png)

更多硬件加速说明与轻量模型选型建议见 [在线使用指南（硬件推理加速）](https://holybadge.github.io/ALICE/docs.html?lang=zh#hardware-benchmark)。

## 本地架构与开发者文档

![ALICE 本地架构](site/assets/brand/architecture-zh.png)

开发者文档以英文为主，统一维护在 [`docs/README.md`](docs/README.md)：

- **桌面客户端（`apps/desktop/`）**：React 19 + TypeScript + Tauri 2
- **原生原图查看器（`apps/desktop/src-tauri/src/native_viewer/`）**：独立 Rust + `wgpu` + `egui` 进程
- **本地后端 sidecar（`apps/local-backend/`、`libs/`）**：C++20 服务与 SQLite WAL 数据库（`schema v10`），通过私有 `stdin` / `stdout` NDJSON RPC 通信
- **独立推理子进程（`apps/inference-worker/`）**：按需启动并在空闲后自动释放显存的打标与语义向量进程

| 文档 | 内容 |
| --- | --- |
| [开发者文档索引](docs/README.md) | 全部技术文档与 SQLite 迁移文件索引（`v1`–`v10`） |
| [系统架构](docs/architecture.md) | 进程拓扑、仓库布局、数据目录与平台边界 |
| [领域模型与数据库](docs/domain-and-database.md) | 核心实体、SQLite `schema v10`、`.taggerpack` v3 与 `.alicebackup` |
| [API 与协议契约](docs/api-contracts.md) | NDJSON RPC 白名单、原生看图器 IPC、CLI 契约与查询协议 |
| [推理与模型](docs/inference-and-models.md) | 打标与语义向量管线、模型包规范、中文词典与执行提供程序 |
| [UI 系统](docs/ui-system.md) | 虚拟化视图、主题与对比度令牌、原生看图器界面与多语言 |
| [Linux 构建指南](docs/build-linux.md) | Flatpak 发布、本机打包、系统依赖与开发命令 |
| [Windows 构建指南](docs/build-windows.md) | MSVC / vcpkg（`x64-windows-alice`）、Windows ML NuGet 暂存与 NSIS 打包 |
| [测试与验证](docs/testing.md) | CTest、Cargo、Python、CDP / WebKit 界面测试与推理回归工具 |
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
