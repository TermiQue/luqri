# 阿里云配置要求

**简体中文** · [English](aliyun.en.md)

[返回服务配置](../README.md#服务配置) · macOS 和 Windows

## 服务与权限

- 在线翻译需开通[机器翻译](https://mt.console.aliyun.com/service)，云端 OCR 需开通[OCR 统一识别](https://ocr.console.aliyun.com/overview)。使用系统 OCR 无需开通云端 OCR。
- 阿里云账户需有支持编程访问的专用[用户](https://ram.console.aliyun.com/users)，按启用的服务授予业务调用和用量查询权限。`FullAccess` 策略范围较广，授权以实际所需接口为限。

| 用途 | 客户端调用 | 对应策略示例 |
| --- | --- | --- |
| 翻译与月用量 | `TranslateGeneral`、`GetTranslateReport` | `AliyunMTFullAccess` |
| OCR 统一识别 | `RecognizeAllText` | `AliyunOCRFullAccess` |
| OCR 月用量 | 操作审计 `LookupEvents` | `AliyunActionTrailReadOnlyAccess` |

## 客户端配置

- 「设置 → 供应商 → 阿里云」需保存同一用户的 `Access Key ID` 和 `AccessKey Secret`。密钥不得出现在截图、日志或 Issue 中。
- 使用阿里云翻译时须在「翻译服务」中启用该供应商。使用阿里云识别时须在「OCR 服务」中选中该供应商。
- 翻译与 OCR 用量均按北京时间（UTC+8）的自然月统计，内置月额度分别为 100 万字符和 200 次。达到额度时客户端可能跳过请求。实际费用以账户账单为准。

<details>
<summary>控制台截图</summary>

![在阿里云控制台开通机器翻译通用版](aliyun.assets/aliyun-translation.png)

![在阿里云控制台的服务管理与开通页面开通 OCR](aliyun.assets/aliyun-ocr.png)

![在阿里云 RAM 用户列表中新建用户](aliyun.assets/aliyun-ram-users.png)

![填写阿里云 RAM 用户信息并选择 AccessKey 访问](aliyun.assets/aliyun-ram-programmatic-access.png)

![阿里云 RAM 用户的机器翻译、文字识别和操作审计权限策略](aliyun.assets/aliyun-ram-permissions.png)

</details>
