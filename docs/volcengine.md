# 火山引擎

[返回项目说明](../README.md#服务供应商-api-获取)

共需要开通 2 项服务，创建 1 个用户并赋予 4 项权限。

1. [机器翻译](https://console.volcengine.com/translate)

   ![在火山引擎控制台购买并开通机器翻译](volcengine.assets/volcengine-translation.png)

2. [多语种 OCR](https://console.volcengine.com/ai/ability/info/78)

   ![在火山引擎控制台完成实名认证并开通多语种 OCR](volcengine.assets/volcengine-ocr.png)

3. [创建用户](https://console.volcengine.com/iam/identitymanage/user)

   ![在火山引擎访问控制的用户列表中新建用户](volcengine.assets/volcengine-users.png)

   ![在火山引擎选择通过用户名创建](volcengine.assets/volcengine-user-creation-method.png)

   ![填写火山引擎用户名并勾选编程访问](volcengine.assets/volcengine-user-programmatic-access.png)

4. 授予权限：`TranslateFullAccess` 机器翻译、`CVFullAccess` 智能视觉、`BillingCenterReadOnlyAccess` 费用中心、`CloudTrailReadOnlyAccess` 操作审计

   ![为火山引擎用户直接添加四项权限策略](volcengine.assets/volcengine-user-permissions.png)

5. 获取密钥并配置：在用户详情的「密钥」页创建访问密钥。回到 Luqri 设置，在「访问密钥」中选择火山引擎并保存。

   ![在火山引擎用户详情中创建 Access Key](volcengine.assets/volcengine-user-access-keys.png)
