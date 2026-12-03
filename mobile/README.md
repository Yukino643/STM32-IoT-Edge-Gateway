# 工业边缘网关 Android App

当前版本为 `0.7.0+4007`。下载 [ARM64 APK](../releases/gateway-app-0.7.0-arm64.apk) 安装，或从此目录构建。APK 使用 Android 调试签名，适合项目演示。

在已配置 Android SDK 和 Java 17 的环境中，使用 Flutter 3.44.4 / Dart 3.12.2 执行：

```powershell
flutter pub get
flutter analyze
flutter test
flutter build apk --release --target-platform android-arm64 --dart-define="GATEWAY_API_BASE_URL=$gatewayApiBaseUrl"
```

在构建前，将 `$gatewayApiBaseUrl` 设为网关服务的 HTTPS 根地址，例如 `https://gateway.example`。省略 `GATEWAY_API_BASE_URL` 时，App 进入演示模式。

OTA 页面读取网关确认的版本和云端历史。固件选择、上传和下发在电脑网页完成。
