# Alibaba Cloud configuration

[简体中文](aliyun.md) · **English**

[Back to services](../README.en.md#services) · macOS and Windows

## Services and permissions

Online translation requires [Machine Translation](https://mt.console.aliyun.com/service). Cloud OCR requires [unified text recognition](https://ocr.console.aliyun.com/overview). System OCR works without a cloud OCR subscription.

Use a dedicated [RAM user](https://ram.console.aliyun.com/users) with programmatic access. Allow the operations and usage queries for the features you enable. The `FullAccess` examples grant broad permissions. Limit access to the required operations.

| Purpose | API operations | Example policy |
| --- | --- | --- |
| Translation and monthly usage | `TranslateGeneral`, `GetTranslateReport` | `AliyunMTFullAccess` |
| Unified text recognition | `RecognizeAllText` | `AliyunOCRFullAccess` |
| Monthly OCR usage | ActionTrail `LookupEvents` | `AliyunActionTrailReadOnlyAccess` |

## Luqri settings

- Settings → Providers → Alibaba Cloud (设置 → 供应商 → 阿里云) requires an `Access Key ID` and `AccessKey Secret` from the same RAM user. Keep both out of screenshots, logs, and issues.
- Enable Alibaba Cloud under Translation (翻译服务) for translation or select it under OCR (OCR 服务) for recognition.
- Luqri tracks calendar months in Beijing time (UTC+8). Its monthly limits are 1,000,000 translated characters and 200 OCR requests. Luqri may skip requests once a limit is reached. Your Alibaba Cloud bill determines actual charges.

<details>
<summary>Console screenshots (Chinese)</summary>

![General-purpose machine translation activation](aliyun.assets/aliyun-translation.png)

![OCR service activation](aliyun.assets/aliyun-ocr.png)

![New user in the RAM console](aliyun.assets/aliyun-ram-users.png)

![RAM user details and programmatic access with an AccessKey](aliyun.assets/aliyun-ram-programmatic-access.png)

![Policies for Machine Translation, OCR, and ActionTrail](aliyun.assets/aliyun-ram-permissions.png)

</details>
