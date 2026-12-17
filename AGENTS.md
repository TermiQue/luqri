# AGENTS.md

**简体中文** · [English](AGENTS.en.md)

Luqri 是一个轻量级的原生 macOS 和原生 Windows 菜单栏翻译和文本识别工具，支持单词选择翻译，屏幕截图 OCR 和屏幕截图翻译。

## 核心准则

项目核心为轻量与原生，严格维持一个简易工具的标准

## 仓库布局

```
.gitignore
.git/
README.md
AGENTS.md
LICENSE
docs/
macOS/
Windows/
video/
README.assets/
```

## 协作要求

- git 提交规范：[提交类型(English)]: [描述(Chinese)]
- 仅对当前所处系统部分（macOS 或 Windows）进行开发
- 应以一个功能点为提交的最小范围

## 打包要求

- 打包范围：macOS-arm64.dmg、Windows-arm64.exe、Windows-x64.exe、Setup-Windows-arm64.exe、Setup-Windows-x64.exe
- 命名规范：`Luqri-[版本][-Setup]-[操作系统]-[架构].[文件类型]`

## 分支与合并

项目拥有 main 分支作为主分支

每次发布时需要更新 release 分支作为 latest 版本的分支

main 与 release 分支不允许在其上进行开发

开发分支命名要求：[系统]-[类型]-[描述]（例如: windows-fixed-something, mac-docs-something）

## PR 要求

开发分支应通过 PR 合并到主仓库

```markdown
## 背景与目标
<!-- 简述本次变更的背景、解决的问题或实现的需求 -->
- 关联 Issue / 需求单：Closes #123

## 变更内容
<!-- 按模块或逻辑分点列出核心改动，无需逐行复述代码 -->
- 新增：...
- 修改：...
- 移除：...

## 变更类型
- [ ] feat：新功能
- [ ] fix：Bug 修复
- [ ] refactor：代码重构（无功能变化）
- [ ] perf：性能优化
- [ ] docs：仅文档修改
- [ ] chore：构建、依赖或工具配置调整
- [ ] BREAKING CHANGE：包含破坏性变更
```

## RELEASES 要求

发布内容：latest.json、mac 端的 dmg、windows 端两个架构下的 Setup

```markdown
|平台|安装包|
|----|----|
|macOS-arm64|链接|
|Windows-x64|链接|
|Windows-arm64|链接|

## 新增功能
- 新增某功能
## 问题修复
- 修复某问题
## 其他变更
- 优化了某部分性能
```

## 相关文档

- 项目介绍文档：[README.md](README.md)
- 协议：[LICENSE](LICENSE)
- 阿里云配置要求：[aliyun.md](docs/aliyun.md)
- 火山引擎配置要求：[volcengine.md](docs/volcengine.md)
- 自动更新：[auto-update.md](docs/auto-update.md)
- macOS 技术文档：[README.md](macOS/README.md)
- Windows 技术文档：[README.md](Windows/README.md)
