# 阿里云

[返回项目说明](../README.md#服务供应商-api-获取)

共需要开通 2 项服务，创建 1 个用户并赋予 3 项权限。

1. [机器翻译](https://mt.console.aliyun.com/service)

   ![在阿里云控制台开通机器翻译通用版](aliyun.assets/aliyun-translation.png)

2. [文字识别](https://ocr.console.aliyun.com/overview)

   ![在阿里云控制台的服务管理与开通页面开通 OCR](aliyun.assets/aliyun-ocr.png)

3. [创建用户](https://ram.console.aliyun.com/users)

   ![在阿里云 RAM 用户列表中新建用户](aliyun.assets/aliyun-ram-users.png)

   ![填写阿里云 RAM 用户信息并选择 AccessKey 访问](aliyun.assets/aliyun-ram-programmatic-access.png)

4. 授予权限：AliyunMTFullAccess 机器翻译、AliyunOCRFullAccess 文字识别、AliyunActionTrailReadOnlyAccess 操作审计

   ![阿里云 RAM 用户的机器翻译、文字识别和操作审计权限策略](aliyun.assets/aliyun-ram-permissions.png)

5. 获取密钥并配置：创建用户完成后保存页面显示的 AccessKey。在 Luqri 设置的「访问密钥」中选择阿里云，填入并保存。
