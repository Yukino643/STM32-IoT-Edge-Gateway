# STM32-IoT-Edge-Gateway

STM32F407 网关使用 FreeRTOS 采集环境数据和 RS485 Modbus RTU 温湿度，通过 LVGL 触摸屏显示，并经 4G DTU 上报到服务端供手机 App 查看。

- `APP/` 和 `hardware/` 保存采集、显示与串口通信代码。
- `ota/` 保存 A/B Bootloader、签名校验、升级逻辑及发布脚本。
- `server/` 保存 Python 遥测和 OTA 服务、systemd 单元与服务测试。

已在实机上完成连续远程升级 **B v13 → A v14 → B v15**。v15 下载 **211,920 字节，用时 39.7 秒**，设备自动确认 B 槽，重启后遥测正常。见 [OTA 构建、发布和验收](docs/OTA.md)。
