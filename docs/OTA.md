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

## 网页管理

网页 `/ota` 用于选择已登记固件、下发、查看已写入进度和最近 30 次升级。首次使用 OTA 管理令牌登录，当前浏览器记住登录 30 天。退出登录会撤销会话。手机 App 0.7.0 的 OTA 页每 5 秒读取 `/api/ota/device?history=1`，显示已确认版本、最近成功升级时间和云端已保存的全部 OTA 任务，按发起顺序从新到旧排列。旧版 App 继续读取 `/api/ota/device`。

1. 安装 `server/gateway.py` 和 `server/ota_console.py` 到 `/opt/gateway-telemetry/`，将 `server/ota-redesign.html` 安装为同目录的 `ota.html`，并更新 `gateway.service`。在原有 `/etc/gateway-telemetry.env` 中配置独立的随机 `GATEWAY_OTA_ADMIN_TOKEN`，至少 32 个 ASCII 字符。更新服务单元后执行 `systemctl daemon-reload` 和 `systemctl restart gateway.service`。systemd 的状态目录保存 OTA SQLite 数据库。重启时如需保留内存里的遥测，可将历史和最新 RS485 快照保存为状态目录下的 `telemetry-handover.json`，键名为 `history` 和 `rs485`。服务启动时读入并移除交接文件。
2. 在已有 HTTPS 反向代理中，将 `/ota` 和 `/api/ota/` 转发到 `127.0.0.1:8080`。Nginx 示例放在已有 HTTPS `server` 块中。

   ```nginx
   location = /ota {
       proxy_pass http://127.0.0.1:8080;
   }
   location ^~ /api/ota/ {
       client_max_body_size 1m;
       proxy_pass http://127.0.0.1:8080;
   }
   ```

3. 在构建电脑设置 `GATEWAY_OTA_UPLOAD_URL`，值为 HTTPS 地址加 `/api/ota/releases`，并设置相同的 `GATEWAY_OTA_ADMIN_TOKEN`。Windows 也可以将管理令牌作为 `SecureString` 用 `Export-Clixml` 保存，再通过 `GATEWAY_OTA_ADMIN_TOKEN_FILE` 指定文件。执行 `build_flash_boot.ps1 -DualSlot` 后，已签名的包会自动登记。已有包可用 `ota/register_release.ps1 -Archive <发布包路径>` 单独登记。
4. 手动登记时，打开 `/ota`，点击「添加固件」，选择构建生成在 `MDK-ARM/build/ota-releases/` 的 `gateway-ota-v<版本>.zip`。上传只登记版本。选择版本并点击「下发 OTA」后，设备才会开始获取 A/B 包。任务完成要等设备上报已确认的目标版本，最终批次已由服务端发出时显示「等待设备确认」。设备在串口输出的具体错误原因仍由串口查看。
5. 从已验收的旧版源码构建恢复包时，在 `build_flash_boot.ps1 -DualSlot` 的现有构建参数中指定新发布号 `-Version 20` 和来源 `-RestoredFrom 18`。构建脚本须包含该参数，旧版源码也须与设备当前配置兼容。上传后，网页在固件选择、任务状态和历史中标明「恢复自 v18」。来源标记用于运维追踪，设备继续校验镜像签名，并要求新发布号高于版本门槛。

### 网页构建当前固件

在编写固件的 Windows 电脑上启动本地构建工具。沿用上面的 `GATEWAY_OTA_UPLOAD_URL` 和管理令牌配置，`$signingKeyPath` 填设备已信任的签名私钥路径：

```powershell
Set-Location -LiteralPath 'E:\CODE32\F407ZGT6_example'
pwsh -NoLogo -NoProfile -File .\ota\run_recovery_builder.ps1 -SigningKeyPath $signingKeyPath
```

保持此窗口运行。在 Keil 中保存 C 源码后，在网页点击「构建当前固件」。工具从选定工程读取已保存源码，自动分配版本号，编译 A/B 槽并签名。点击「添加固件」上传生成的 `gateway-ota-v<版本>.zip`，再选版本并点击「下发 OTA」。构建期间 STM32 可以断电。

已配置 Windows 本机启动入口的电脑，可以直接在网页「本地构建」区点击「启动本机构建器」，并在浏览器提示中选择打开。该入口只启动 Windows 任务计划中的 `STM32 Gateway OTA Builder`，不会自动创建构建或升级任务。计划任务通过 `-IdleTimeoutSeconds 600` 在 10 分钟无任务后退出，不再随登录常驻；其他电脑未配置本机入口时，仍可用上面的 PowerShell 命令启动。

需要搬迁工程或使用多个工程时，把 `run_recovery_builder.ps1` 放在独立目录，例如 `%LOCALAPPDATA%\STM32GatewayOTA`。在同一目录用 UTF-8 保存 `projects.json`：

```json
{
  "F407 网关": {
    "project_root": "E:\\CODE32\\F407ZGT6_example",
    "output_dir": "E:\\CODE32\\F407ZGT6_example\\MDK-ARM\\build\\ota-releases",
    "keil_root": "D:\\Keil_v5"
  }
}
```

启动时加上 `-ConfigPath <projects.json 路径>`。打开网页右上角齿轮，在「高级设置」选择已配置的工程并直接保存新路径。构建工具保存到本机配置后立即生效，网页会记住选择。将 ZIP 输出目录留空时，使用该工程的 `MDK-ARM/build/ota-releases/`。网页支持把已有工程迁到新的本机目录，目标目录需包含同一份构建脚本和 Keil 工程文件。新增不同工程、调整 Keil 路径或单独指定 `signing_key` 时，在本机构建配置中设置。每个工程提供 `ota/build_flash_boot.ps1`，接受现有的 A/B 构建参数并生成同格式的包。接入另一台设备时须匹配设备的 Flash 槽位、签名公钥和 OTA 协议。

### 网页一键恢复

在构建电脑上，把可恢复的版本分别归档到 `v18`、`v19` 等干净的 Git 工作树。每棵工作树保留对应版本的源码和支持 `-RestoredFrom` 的构建脚本，云端也应已登记该版本。沿用上面的上传地址和令牌配置，在构建电脑启动：

```powershell
pwsh -NoLogo -NoProfile -File ota/run_recovery_builder.ps1 -SourceRoot $sourceRoot -SigningKeyPath $signingKeyPath
```

保持该程序运行，网页的「恢复旧版本」会显示可用的来源。在下拉框选中版本并点击「恢复此版本」，本机用高于设备门槛、云端已登记版本和本地发布包的版本号编译并签名。签名密钥留在构建电脑。网页先显示构建状态，登记完成后自动进入 OTA 进度，最终以设备确认回报为准。

### 归档版本

新版网页源码为 `server/ota-redesign.html`，部署时保存为 `ota.html`。仓库内的 `server/ota.html` 保留旧版基线。

| 内容 | 归档位置 |
| --- | --- |
| v18 恢复源码 | 标签 `firmware-v18-source`，提交 `cc2a209` |
| v19 恢复源码 | 标签 `firmware-v19-source`，提交 `515ecef` |
| v20、v21 恢复包 | `releases/gateway-ota-v20.zip`、`releases/gateway-ota-v21.zip`，分别恢复自 v18、v19 |
| v22、v23、v24、v26 实机确认包 | `releases/gateway-ota-v22.zip`、`releases/gateway-ota-v23.zip`、`releases/gateway-ota-v24.zip`、`releases/gateway-ota-v26.zip` |
| v25 归档包 | `releases/gateway-ota-v25.zip`，云端无登记或实机确认记录 |

在一份完整克隆中可用 `git worktree add --detach ../ota-sources/v18 firmware-v18-source` 和 `git worktree add --detach ../ota-sources/v19 firmware-v19-source` 重建来源目录，再将 `../ota-sources` 作为 `-SourceRoot`。现有 v20、v21 包仍受设备最低版本门槛约束，重新恢复时使用当时分配的新发布号。

## 实机验收

随后网页发起的 v16–v19 升级均收到设备确认，归档时最后一次验收为 B 槽 v19。网页一键恢复的重建、签名和下发已通过隔离验证，设备端实机恢复尚未验收。

2026 年 12 月 2 日在 STM32F407 和 4G DTU 上依次完成 **B v13 → A v14 → B v15**。

| 验收项 | 结果 |
| --- | --- |
| v15 镜像 | 211,920 字节，CRC32 `9140dcfb` |
| v15 传输 | 39.7 秒，20 批偏移均符合预期 |
| 对照方案 | 每窗口 32 块，46.2 秒 |
| 启动与遥测 | DAP 确认 B 槽 v15 已自动确认，重启后云端持续收到遥测 |

4G DTU 以 115200 8N1 将数据转发到 STM32。一次下发 64 块时，实测反复只推进 33 块，其余数据等约 3 秒后重试。v15 保留每窗口 64 块的请求，服务端分两段发送，每段最多 7,936 字节，间隔 0.85 秒，让串口有时间排空。

BMP280 在 4G 下载期间曾出现 I²C 读失败。切换到 GPIO 软件 I²C 后，下载期间气压持续更新。实机对照确认了回归结果，电气层根因尚未测定。

## 离线验证的新增能力

- **OTA 失败诊断**：新版固件根据云端下发的任务编号上报验签授权、Flash 操作、镜像校验、响应超时等错误。服务端确认收到后设备才停止上报，迟到或重复的报告不会修改新任务或覆盖已有结论。升级成功依然以设备回报确认版本为准。
- **单次 OTA 传输统计**：网页当前任务和历史记录显示固件数据帧的 TCP 应用层发送字节数，以及重复发送的原始固件字节数。计数随任务存入 SQLite，已有记录保留并继续显示。应用层数字与 SIM 计费流量口径不同。
- **4G 断网补传**：设备供电时用 32 条 RAM 队列保存环境数据和 RS485 快照，两个数据源均正常采样时覆盖约 38 秒。队列满时丢最旧记录，收到匹配 ACK 才确认；服务进程内按启动标识和序号去重，采样时间按设备携带的记录等待时间估算。设备重启会清空队列，服务重启会清空去重记录。

实机发布时先更新云端程序和网页，再下发带补传功能的固件。真实 4G 掉线恢复、实机升级和重传流量仍待上板验证。

## 本地检查

```powershell
python -B -m unittest discover -s server -v
pwsh -NoLogo -NoProfile -File tests/environment/run_host_tests.ps1
```

OTA 主机用例见 `tests/ota/`。历史下载与签名探针依赖对应测试镜像，签名探针的夹具由 `ota/prepare_signature_probe.ps1` 生成。生产签名密钥、DTU 令牌、SSH 密钥、Flash 备份及构建输出应保存在仓库外或本地忽略目录。
