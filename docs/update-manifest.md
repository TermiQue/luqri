# Luqri 自动检查更新与热更新规范（`latest.json`）

本文档定义 Luqri Windows 客户端自动检查更新与热更新所读取的 GitHub Releases 清单文件 `latest.json` 的格式要求、安全校验规则，以及便携版（Portable）与安装版（Setup）的双形态运行机制。

---

## 1. 清单拉取地址

客户端默认通过系统内置 WinHTTP（自动跟随 GitHub 302 CDN 重定向）拉取最新正式版 Release 中的 `latest.json` 资产：

```text
https://github.com/TermiQue/luqri/releases/latest/download/latest.json
```

- 每次发布新版本时，将构建生成的 `latest.json`、便携单文件 `Luqri.exe`（或 `Luqri-{arch}.exe`）与安装包 `Luqri-Setup-{arch}.exe` 一并上传为该 GitHub Release 的附件（Release Assets）即可。
- 本地联调或自建镜像测试时，可通过环境变量 `LUQRI_UPDATE_URL` 覆盖清单地址（正式环境强制要求 `https://`；仅当 `LUQRI_UPDATE_URL` 显式指向 `http://127.0.0.1` 或 `http://localhost` 时允许回环 HTTP 调试）。

---

## 2. `latest.json` 标准格式示例

文件编码必须为 **UTF-8（无 BOM）**：

```json
{
  "schemaVersion": 1,
  "version": "1.0.3",
  "tag": "v1.0.3",
  "publishedAt": "2026-12-12T00:00:00Z",
  "releaseUrl": "https://github.com/TermiQue/luqri/releases/tag/v1.0.3",
  "notes": "1. 支持自动检查更新与双形态无感热更新\n2. 支持便携版与启动目录 Luqri.lnk 自愈式开机自启\n3. 优化全局滚轮与触控板平滑滚动",
  "minSupportedVersion": "1.0.0",
  "windows": {
    "x64": {
      "portable": {
        "url": "https://github.com/TermiQue/luqri/releases/download/v1.0.3/Luqri.exe",
        "sha256": "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855",
        "size": 1247744
      },
      "setup": {
        "url": "https://github.com/TermiQue/luqri/releases/download/v1.0.3/Luqri-Setup-x64.exe",
        "sha256": "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef",
        "size": 1482910
      }
    },
    "arm64": {
      "portable": {
        "url": "https://github.com/TermiQue/luqri/releases/download/v1.0.3/Luqri-arm64.exe",
        "sha256": "fedcba9876543210fedcba9876543210fedcba9876543210fedcba9876543210",
        "size": 1210000
      },
      "setup": {
        "url": "https://github.com/TermiQue/luqri/releases/download/v1.0.3/Luqri-Setup-arm64.exe",
        "sha256": "89abcdef0123456789abcdef0123456789abcdef0123456789abcdef01234567",
        "size": 1450000
      }
    }
  }
}
```

---

## 3. 字段规范与校验要求

### 3.1 顶层字段

| 字段名 | 类型 | 必填 | 说明与校验规则 |
| :--- | :--- | :---: | :--- |
| `schemaVersion` | `integer` | 否 | 清单结构版本号，默认且当前固定为 `1`。若大于客户端已知版本，客户端将安全终止自动热更并引导用户打开 `releaseUrl` 手动下载。 |
| `version` | `string` | **是** | 最新语义化版本号（SemVer 2.0.0，如 `"1.0.3"` 或 `"1.1.0-beta.1"`，兼容前导 `"v"`）。客户端按 `MAJOR.MINOR.PATCH[-prerelease]` 严格比较，仅当远端版本大于本地编译版本时判定有更新。 |
| `tag` | `string` | 否 | 对应的 Git 标签名（如 `"v1.0.3"`）。 |
| `publishedAt` | `string` | 否 | 发布时间（推荐 ISO-8601 UTC 格式，如 `"2026-12-12T00:00:00Z"`）。 |
| `releaseUrl` | `string` | 否 | 该版本发布详情页地址（必须为 `https://`）。未填写时回退至 `https://github.com/TermiQue/luqri/releases/latest`。 |
| `notes` | `string` | 否 | 更新说明摘要（支持 `\n` 换行），用于在「设置 → 关于」卡片内展示。 |
| `minSupportedVersion` | `string` | 否 | 允许直接执行热更新的最低本地版本（SemVer）。若本地版本低于该版本，客户端不会执行自动热更新，而是提示前往发布页下载升级。 |
| `windows` | `object` | **是** | Windows 平台各处理器架构下的更新包映射对象，支持 `"x64"` 与 `"arm64"`。 |

### 3.2 架构与版本形态对象（`windows.<arch>.<edition>`）

- `<arch>`：客户端在编译期自动匹配 `"x64"` 或 `"arm64"`。
- `<edition>`：客户端在运行期自动按当前运行形态匹配：
  - `"portable"`：便携版更新包（支持标准 DEFLATE/STORED `.zip` 压缩包如 `Luqri-Portable-x64.zip`，也兼容直接提供单文件 `Luqri.exe`）。
  - `"setup"`：安装版更新包（Inno Setup 安装程序，如 `Luqri-Setup-x64.exe`）。

每个形态对象的字段要求如下：

| 字段名 | 类型 | 必填 | 说明与校验规则 |
| :--- | :--- | :---: | :--- |
| `url` | `string` | **是** | 更新包直链下载地址，生产环境必须使用 `https://`。 |
| `sha256` | `string` | **是** | 更新包文件的 **64 位十六进制 SHA-256 摘要**（大小写不敏感，兼容可选 `"sha256:"` 前缀）。客户端使用系统 BCrypt 计算完整下载字节的 SHA-256，校验不一致将立即中止热更新。 |
| `size` | `integer` | 否 | 更新包精确字节数（`> 0`）。若提供，客户端在计算哈希前先校验字节长度，并在无 `Content-Length` 响应头时用于计算下载进度百分比。 |

---

## 4. 便携版与安装版双形态机制（仿 Everything）

### 4.1 形态判别与统一配置目录
- **安装版（Setup）**：由 `Luqri-Setup-{arch}.exe` 安装，程序目录内包含 `.installed` 标记文件（同时兼容检测 `unins000.exe`）。
- **便携版（Portable）**：解压 `Luqri-Portable-{arch}.zip` 即用，程序目录无 `.installed` 与 `unins000.exe`，不在程序所在目录生成额外配置文件夹。
- **配置不随可执行文件移动**：两种形态的配置文件 `settings.json`、DPAPI 密钥 `*.bin`、额度缓存及临时更新目录均统一存储在系统用户目录 `%LOCALAPPDATA%\Luqri` 下。便携版可执行文件无论移动到桌面、下载目录或任意工具目录，程序同级目录始终保持干净，且原有配置与密钥不会因移动文件而丢失。

### 4.2 自愈式开机自启（零注册表读写）
- 两种形态统一通过 COM `IShellLinkW` + `IPersistFile` 在用户启动文件夹（`FOLDERID_Startup\Luqri.lnk`）创建携带 `--startup` 参数的快捷方式，新版主程序与安装包均完全不读写 `HKCU\Software\Microsoft\Windows\CurrentVersion\Run` 注册表。
- 旧版本（`.NET/WPF` 版或早期过渡版）的残留文件卸载清理、注册表开机自启迁移及旧版配置/密钥结构转换，已完全拆分至独立工具 `Luqri-Migrate-{arch}.exe`（源码位于 `Windows/tools/migrate/`），与新版运行逻辑彻底解耦。
- 依赖 Windows NTFS 快捷方式分布式链接跟踪（Distributed Link Tracking），即使便携版文件夹被挪动后未曾手动打开便直接重启系统，Windows 仍能自动追踪启动 `Luqri.exe`；程序启动后 `StartupRegistration::ReconcileOnLaunch()` 会按需比对快捷方式目标路径与工作目录，仅在路径变化时静默自愈重写 `Luqri.lnk`。

### 4.3 更新提示与热更新替换策略
- **按需触发热更新**：后台检测发现新版本后不会静默自动安装，仅在设置界面左下角显示更新图标按钮（并在「设置 → 关于」展示新版本状态）；用户点击左下角更新按钮或「立即热更新」后即刻下载、校验并完成替换重启。
- **便携版原地原子热替换**：下载并校验 `portable` 包的 `size` 与 `sha256` 后，在内存中零外部依赖解压出 `Luqri.exe`（及 `Lucide-LICENSE.txt`），进一步校验 PE 签名与当前 CPU 架构（`0x8664` / `0xAA64`）；随后利用 Windows 允许在线重命名运行中映像的特性，将当前 `Luqri.exe` 改名为 `Luqri.exe.old`，将新版本原子提升为 `Luqri.exe`（失败自动回滚），拉起新进程 `--startup --wait-pid <oldPid>` 并在旧进程退出后自动清理 `Luqri.exe.old`，全程零黑框闪烁。
- **安装版静默覆盖升级**：下载并校验 `setup` 安装包的 `size`、`sha256` 与 PE 头后，携带 `/VERYSILENT /SUPPRESSMSGBOXES /NORESTART /CLOSEAPPLICATIONS /DIR="<当前安装目录>" /LUQRI_HOTUPDATE=1` 参数拉起安装程序并立即退出旧常驻进程，完成文件覆盖、Windows「已安装的应用」版本号同步刷新与后台自动重启。

---

## 5. 一键打包与构建产物规范

执行 `Windows\scripts\package-windows.ps1` 会自动编译便携单文件与安装包，并在打包完成后自动清理所有中间编译目录与多余文件，仅在 `Windows\.build\` 下保留单文件可执行程序与安装包（旧版迁移工具通过 `Windows\scripts\build-migrate.ps1` 按需独立编译）：

```powershell
# 默认一键构建并清理中间产物，仅保留 Windows\.build\Luqri.exe 与 Windows\.build\Luqri-Setup-x64.exe
powershell -ExecutionPolicy Bypass -File Windows\scripts\package-windows.ps1

# 发布版本时额外生成 latest.json 清单文件
powershell -ExecutionPolicy Bypass -File Windows\scripts\package-windows.ps1 -Manifest -Notes "版本更新说明"

# 按需独立编译旧版清理与配置迁移工具
powershell -ExecutionPolicy Bypass -File Windows\scripts\build-migrate.ps1
```
