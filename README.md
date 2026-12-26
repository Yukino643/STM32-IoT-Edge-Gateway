# STM32-IoT-Edge-Gateway

STM32F407 网关使用 FreeRTOS 采集环境数据和 RS485 Modbus RTU 温湿度，通过 LVGL 触摸屏显示，并经 4G DTU 上报到服务端供手机 App 查看。

- `APP/` 和 `hardware/` 保存采集、显示与串口通信代码。
- [F407 网关扩展板 PCB 工程](hardware/expansion-board/)保存嘉立创 EDA 专业版 `.epro2` 源文件。
- `ota/` 保存 A/B Bootloader、签名校验、升级逻辑及发布脚本。
- `server/` 保存 Python 遥测和 OTA 服务、systemd 单元与服务测试。
- [`mobile/`](mobile/) 保存 Android App 的 Flutter 源码、构建配置及测试。
- [`releases/`](releases/) 保存 App 0.7.0 ARM64 安装包和已签名的 v15–v21 OTA 包。

本次归档的运行固件源码对应 v19。实机已确认 v16–v19 连续升级，最后一次验收为 **B 槽 v19**。v20、v21 是分别恢复自 v18、v19 的签名发布包。见 [OTA 构建、发布和验收](docs/OTA.md)。

电脑端通过 `/ota` 上传、选择和下发签名固件，查看写入进度、设备确认结果及历史记录。部署用的新版网页是 [`server/ota-redesign.html`](server/ota-redesign.html)。手机 App 显示设备已确认版本和带时间的升级历史。见 [网页管理](docs/OTA.md#网页管理)。
