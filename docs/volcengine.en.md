# Volcengine configuration

[简体中文](volcengine.md) · **English**

[Back to services](../README.en.md#services) · macOS and Windows

## Services and permissions

Online translation requires [Machine Translation](https://console.volcengine.com/translate). Cloud OCR requires [multilingual OCR](https://console.volcengine.com/ai/ability/info/78). System OCR works without a cloud OCR subscription.

Use a dedicated [IAM user](https://console.volcengine.com/iam/identitymanage/user) with programmatic access. Allow the operations and usage queries for the features you enable. The `FullAccess` examples grant broad permissions. Limit access to the required operations.

| Purpose | API operation | Example policy |
| --- | --- | --- |
| Machine translation | `TranslateText` | `TranslateFullAccess` |
| Monthly translation usage | Billing `ListBillDetail` | `BillingCenterReadOnlyAccess` |
| Multilingual OCR | `MultiLanguageOCR` | `CVFullAccess` |
| Cumulative OCR usage | CloudTrail `LookupEvents` | `CloudTrailReadOnlyAccess` |

## Luqri settings

- Settings → Providers → Volcengine (设置 → 供应商 → 火山引擎) requires an `Access Key ID` and `Secret Access Key` from the same IAM user. Keep both out of screenshots, logs, and issues.
- Enable Volcengine under Translation (翻译服务) for translation or select it under OCR (OCR 服务) for recognition.
- Luqri allows 2,000,000 translated characters per calendar month in Beijing time (UTC+8). The OCR limit of 5,000 requests is cumulative and does not reset monthly. Luqri may skip requests once a limit is reached. Your Volcengine bill determines actual charges.

<details>
<summary>Console screenshots (Chinese)</summary>

![Machine translation activation](volcengine.assets/volcengine-translation.png)

![Identity verification and multilingual OCR activation](volcengine.assets/volcengine-ocr.png)

![New user in the access management console](volcengine.assets/volcengine-users.png)

![User creation by username](volcengine.assets/volcengine-user-creation-method.png)

![User details and programmatic access](volcengine.assets/volcengine-user-programmatic-access.png)

![Four example policies assigned directly to the user](volcengine.assets/volcengine-user-permissions.png)

![Access key creation in the user details](volcengine.assets/volcengine-user-access-keys.png)

</details>
