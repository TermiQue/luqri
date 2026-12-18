# 火山引擎配置要求

**简体中文** · [English](volcengine.en.md)

[返回服务配置](../README.md#服务配置) · macOS 和 Windows

## 服务与权限

- 在线翻译需开通[机器翻译](https://console.volcengine.com/translate)，云端 OCR 需开通[多语种 OCR](https://console.volcengine.com/ai/ability/info/78)。使用系统 OCR 无需开通云端 OCR。
- 火山引擎账户需有支持编程访问的专用[用户](https://console.volcengine.com/iam/identitymanage/user)，按启用的服务授予业务调用和用量查询权限。`FullAccess` 策略范围较广，授权以实际所需接口为限。

| 用途 | 客户端调用 | 对应策略示例 |
| --- | --- | --- |
| 机器翻译 | `TranslateText` | `TranslateFullAccess` |
| 翻译月用量 | 费用中心 `ListBillDetail` | `BillingCenterReadOnlyAccess` |
| 多语种 OCR | `MultiLanguageOCR` | `CVFullAccess` |
| OCR 累计用量 | 操作审计 `LookupEvents` | `CloudTrailReadOnlyAccess` |

## 客户端配置

- 「设置 → 供应商 → 火山引擎」需保存同一用户的 `Access Key ID` 和 `Secret Access Key`。密钥不得出现在截图、日志或 Issue 中。
- 使用火山引擎翻译时须在「翻译服务」中启用该供应商。使用火山引擎识别时须在「OCR 服务」中选中该供应商。
- 翻译用量按北京时间（UTC+8）的自然月统计，内置月额度为 200 万字符。OCR 内置额度为累计 5,000 次，不按月重置。达到额度时客户端可能跳过请求。实际费用以账户账单为准。

<details>
<summary>控制台截图</summary>

![在火山引擎控制台购买并开通机器翻译](volcengine.assets/volcengine-translation.png)

![在火山引擎控制台完成实名认证并开通多语种 OCR](volcengine.assets/volcengine-ocr.png)

![在火山引擎访问控制的用户列表中新建用户](volcengine.assets/volcengine-users.png)

![在火山引擎选择通过用户名创建](volcengine.assets/volcengine-user-creation-method.png)

![填写火山引擎用户名并勾选编程访问](volcengine.assets/volcengine-user-programmatic-access.png)

![为火山引擎用户直接添加四项权限策略](volcengine.assets/volcengine-user-permissions.png)

![在火山引擎用户详情中创建 Access Key](volcengine.assets/volcengine-user-access-keys.png)

</details>
