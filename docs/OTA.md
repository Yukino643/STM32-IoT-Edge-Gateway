# A/B 远程升级

电脑构建并签名发布包，经 SSH 上传到服务端。STM32 通过 4G DTU 查询版本，验证 Ed25519 签名后将镜像写入非运行槽，读回校验镜像摘要，然后重启。新固件通过本机健康检查后自动确认。试运行未确认时，Bootloader 在下次启动时回退到已确认槽。手机 App 继续读取遥测，发布操作在电脑完成。

| Flash 区域 | 起始地址 |
| --- | --- |
| Bootloader | `0x08000000` |
| A/B 状态记录 | `0x08004000` / `0x08008000` |
| 本地 DTU 凭据 | `0x08010000` |
| A 槽（384 KiB） | `0x08020000` |
| B 槽（384 KiB） | `0x08080000` |

## 构建与发布

以下步骤适用于已经安装 A/B Bootloader、配置好 DTU 凭据且正常上报的设备。历史迁移脚本的 `Install` 动作用于特定旧版固件迁移。

1. 在仓库根目录使用 PowerShell 7，准备 Keil MDK（Arm Compiler 6）、OpenSSL 和 Python。使用与设备已信任公钥对应的本地 Ed25519 签名密钥。新发布的版本号必须高于设备当前版本和最低允许版本。

   ```powershell
   # 将 $version 和 $signingKeyPath 设为本次发布的版本号和本地签名密钥路径。
   pwsh -NoLogo -NoProfile -File ota/build_flash_boot.ps1 -DualSlot -Version $version -SigningKeyPath $signingKeyPath
   ```

   脚本分别构建 A、B 槽镜像，签名并验签，生成 `MDK-ARM/build/ota-dual-v<版本>/gateway-ota-release.zip`。Keil 默认路径为 `D:\Keil_v5`，可用 `-KeilRoot` 指定。

2. 在服务器上将 `server/gateway.py` 安装至 `/opt/gateway-telemetry/`，将 `server/gateway.service` 安装为 systemd 的 `gateway.service`。在 `/etc/gateway-telemetry.env` 设置与设备匹配的 `GATEWAY_DTU_TOKEN`，默认 DTU 端口为 `9000`，本机 HTTP API 端口为 `8080`。服务启动后可检查 `curl -fsS http://127.0.0.1:8080/health`。

3. 从电脑发布。脚本校验服务器上的压缩包 SHA-256，再原子替换发布文件。运行中的服务会在后续设备请求时读取新包。

   ```powershell
   # 将 $server 设为发布账号与主机，将 $identityFile 设为本地 SSH 密钥路径。
   pwsh -NoLogo -NoProfile -File ota/publish_release.ps1 -Version $version -Server $server -IdentityFile $identityFile
   ```

4. 通过 `journalctl -u gateway.service -f` 确认升级后的设备上报 `running slot=… version=… floor=…`，并检查后续遥测。连接 CMSIS-DAP 时，可在电脑运行只读查询。

   ```powershell
   pwsh -NoLogo -NoProfile -File ota/run_ab_migration.ps1 -Action Status
   ```

## 实机验收

2026 年 12 月 2 日在 STM32F407 和 4G DTU 上依次完成 **B v13 → A v14 → B v15**。

| 验收项 | 结果 |
| --- | --- |
| v15 镜像 | 211,920 字节，CRC32 `9140dcfb` |
| v15 传输 | 39.7 秒，20 批偏移均符合预期 |
| 对照方案 | 每窗口 32 块，46.2 秒 |
| 启动与遥测 | DAP 确认 B 槽 v15 已自动确认，重启后云端持续收到遥测 |

4G DTU 以 115200 8N1 将数据转发到 STM32。一次下发 64 块时，实测反复只推进 33 块，其余数据等约 3 秒后重试。v15 保留每窗口 64 块的请求，服务端分两段发送，每段最多 7,936 字节，间隔 0.85 秒，让串口有时间排空。

BMP280 在 4G 下载期间曾出现 I²C 读失败。切换到 GPIO 软件 I²C 后，下载期间气压持续更新。实机对照确认了回归结果，电气层根因尚未测定。

## 本地检查

```powershell
python -B -m unittest discover -s server -v
pwsh -NoLogo -NoProfile -File tests/environment/run_host_tests.ps1
```

OTA 主机用例见 `tests/ota/`。历史下载与签名探针依赖对应测试镜像，签名探针的夹具由 `ota/prepare_signature_probe.ps1` 生成。生产签名密钥、DTU 令牌、SSH 密钥、Flash 备份及构建输出应保存在仓库外或本地忽略目录。
