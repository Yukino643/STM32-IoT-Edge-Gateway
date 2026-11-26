# JY901S 串口角度观察

> 最新：USART1 已改为 Circular DMA + HT/TC/IDLE 接收；见 [FREERTOS_DMA_NOTES.md](FREERTOS_DMA_NOTES.md)。FreeRTOS 仅修复配置与链接，仍运行原协作调度器。

> 2026-11-01：ringbuffer.c/.h 位于 APP，串口回调与收发保留在已有 uart_app.c/.h，不另设串口封装文件。已按核心板原理图将 HSE 从误设的 25 MHz 修正为 8 MHz，PLLM=8、PLLN=336、PLLP=2，目标 SYSCLK=168 MHz。当前文件职责、构建验证与DMA配置差异以 [UART_RINGBUFFER.md](UART_RINGBUFFER.md) 为准。

## 1. 问题诊断

| 原状态 | 影响 | 已完成的处理 |
|---|---|---|
| USART1 已配置 115200、8N1，PA9 TX / PA10 RX，IRQ 已启用 | 可直接使用，但尚未启动接收 | 启动 DMA + IDLE 接收，保留现有波特率与引脚 |
| `jy901s.c`、`jy901s_app.c` 是空框架 | 无法解析和显示角度 | 移植库中接收协议，补齐 STM32 HAL 适配 |
| 调度器任务表为空，main 未调用 scheduler_init | 模块任务不会执行 | 注册 1 ms 的 jy901s_task，并补上初始化 |
| 调度器用 now >= last + period 判断到期 | HAL 毫秒计数回绕时可能判断错误 | 使用无符号差值，延误后不连续补跑 |

时钟依据：`E:/电赛/电赛模块资料/stm32f407zgt6/原理图及尺寸/STM32F407ZG-P1核心板原理图.pdf` 第 1 页将主晶振 X1 标为 8 MHz；配套 HAL 串口打印例程与 CubeMX 配置同样使用 8 MHz。MSPM0 成功案例 `E:/电赛/进度/MSPM0_Car - 副本` 使用 115200、11 字节 WIT 帧、0x53 欧拉角、累加和及 raw×180/32768 换算，与本工程的角度协议一致。该核心板 Type-C 直接连 PA11/PA12，没有板载 USB 转串口电路；当前 USART1 输出需外接 USB-TTL。

资料依据：用户提供的 `E:/电赛/库/jy901s_drive.c/.h`、`JY901S产品规格书.pdf` 第 4～7 页、WitMotion 配置中 `RegEditor/JY901.xml` 的角度换算，以及本工程 STM32F4 HAL UART 源码。规格书出厂值是 9600；本机模块波特率由用户确认为 **115200**，本实现沿用 115200。

## 2. 分步方案

| 步骤 | 实现 |
|---|---|
| Step 1 | uart_app 的 RX 回调调用 APP/ringbuffer，将原始字节放入 256 字节环形队列，实际容量 256 字节 |
| Step 2 | 主循环任务每 1 ms 处理队列，校验 11 字节帧，只发布有效 0x53 角度帧 |
| Step 3 | 每 200 ms 通过 USART1 的中断发送输出 Roll、Pitch、Yaw |
| Step 4 | UART 出错或队列溢出后丢弃缺口附近数据并重新同步；连续 1 秒无角度则标记无数据/过期 |

正常数据流：模块 TX → PA10 → USART1 RX IRQ → uart_app 接收回调 → APP/ringbuffer → jy901s_task → jy901s.c → 三轴角度 → uart_proc → uart_app 中断发送 → USART1 TX IRQ → PA9 → USB 转串口 RX → 电脑。

框架沿用参考工程：模块 `.c` 包含自己的 `.h`，各模块 `.h` 引入 `bsp_system.h`，由统一头文件集中汇总标准库、STM32 外设和应用模块。JY901S 共享类型在汇入统一头文件之前定义，避免应用接口先于驱动类型出现。调度器采用参考工程的 `task_num` 和 `scheduler_task[]`，保留毫秒回绕处理和 JY901S 任务注册。

## 3. 正式实现与使用

### 接线

| 设备端 | 连接 |
|---|---|
| JY901S VCC | 开发板 3.3V；规格书允许 3.3～5V，先采用 3.3V 供电 |
| JY901S GND | 开发板 GND |
| JY901S TX | STM32 PA10（USART1_RX） |
| JY901S RX | 本次被动接收方案不连接 |
| USB 转 TTL RX | STM32 PA9（USART1_TX） |
| USB 转 TTL GND | 开发板 GND |
| USB 转 TTL TX / VCC | 本次不连接 |

使用 TTL 串口适配器，不是 RS-232 电平。板上若已有 USB 转串口桥接到 PA9/PA10，需要避免该桥的 TX 与模块 TX 同时驱动 PA10。ST-Link 只有在板上已接好虚拟串口时才能直接观察；本工程没有配置 USB CDC。

电脑串口工具：115200、8 数据位、1 停止位、无校验、无流控，使用文本显示并关闭 HEX 显示。

输出示例（格式示例，不代表已完成实物测量）：

```text
Roll(X)=+12.34 Pitch(Y)=-5.67 Yaw(Z)=+89.01 deg
```

Roll 是绕 X 轴的横滚角，Pitch 是绕 Y 轴的俯仰角，Yaw 是绕 Z 轴的航向角。正负方向以模块板载坐标标记为准。慢慢分别绕三个轴转动观察；在 -180° 与 +180° 附近的数值跳变是角度表示的环绕。

帧结构为 `55 53 ROLL_L ROLL_H PITCH_L PITCH_H YAW_L YAW_H VERSION_L VERSION_H SUM`。三轴原始值按有符号小端 16 位数解释，角度单位为度，换算为 `raw * 180 / 32768`。前 10 字节累加低 8 位必须等于 SUM。

### 初始化与调度

main 已在 USART1 初始化后调用以下代码：

```c
if (jy901s_app_init() != HAL_OK)
{
    Error_Handler();
}
uart_app_init();
scheduler_init();
```

调度器中已加入这一行，不要重复添加：

```c
{jy901s_task, 1U, 0U},
{uart_proc, 1U, 0U},
```

`jy901s_task()` 的 1 ms 周期用于及时处理接收队列；打印周期由 `jy901s_app.h` 的 `JY901S_PRINT_PERIOD_MS` 控制，当前 200 ms。不要把任务周期改成 200 ms 来降低打印速率。

### 接口约定

| 接口 | 使用条件与结果 |
|---|---|
| jy901s_app_init | USART1 已初始化，调度启动前调用；HAL_OK 成功，重复初始化 HAL_BUSY，其余状态为接收启动失败 |
| jy901s_task | 主循环调用；处理数量有界，不等待串口传输完成 |
| jy901s_app_get_angle | 主循环调用；输出指针不能为空；OK 为新鲜缓存，NO_DATA 为从未收到，STALE 为超过 1 秒未更新 |
| jy901s_app_get_stats | 主循环调用；返回接收量、队列溢出、UART 错误、重启失败、TX 错误和协议统计 |
| HAL UART 接收及错误回调 | 由 APP/uart_app.c 提供，按已注册句柄分发；不能在其他文件重复定义同名函数 |

本应用独占 USART1 的接收和文本发送。模块 RX 没有连接，所以不会向模块发送配置、校准或保存命令；保留模块当前配置。

## 4. 验证方法

| 检查 | 覆盖与结果 |
|---|---|
| Keil / Arm Compiler 6.23 全量 Rebuild | 已通过，0 Error(s)、0 Warning(s)，生成 AXF/HEX |
| GCC 13.1 主机测试 | 已通过；C11、Wall/Wextra/Werror/pedantic、O2 |
| 协议回归 | 正负角与边界、分段输入、载荷 0x55、错误校验、丢字节、混合非角度帧、1000 次噪声恢复 |
| 应用层 HAL 模拟 | 接收启动失败与重试、异步 TX 缓冲区寿命、500 ms TX 超时、角度过期、环形队列溢出、ORE 恢复、接收重启失败与重试 |
| 调度器 | 毫秒计数跨 UINT32_MAX 后继续调度，返回的 PRIMASK 正确恢复 |
| 实物 | 尚未烧录和接线验证；软件测试不能代替实物串口、电气和姿态精度验证 |

复现主机测试（PowerShell 7）：

```powershell
pwsh -NoLogo -NoProfile -File 'E:\CODE32\F407ZGT6_example\tests\jy901s\run_host_tests.ps1' -Compiler 'D:\minGW64\mingw64\bin\gcc.exe'
```

上板顺序：按上表接线 → 下载本工程 HEX → 打开正确 COM 口 → 设置 115200/8N1 → 复位 MCU → 观察输出 → 缓慢转动三个轴 → 断开模块 TX，确认 1 秒后显示 STALE → 重新连接，确认有效帧到达后恢复角度输出。

| 串口现象 | 定位方法 |
|---|---|
| 无任何文字 | 检查 MCU 是否运行、板载 8 MHz HSE 是否起振、是否已烧录时钟修正后的程序、PA9 到适配器 RX、共地和 COM 口 |
| NO_DATA 且 rx=0 | 检查模块供电、模块 TX→PA10、USART1 接收中断 |
| rx 增长但无角度 | 检查模块是否输出标准 WIT 二进制角度帧；使用厂家上位机检查输出内容 |
| crc/uart 增长 | 检查双方是否都为 115200/8N1，以及共地、电平和接线质量 |
| STALE | 曾有角度，但最近 1 秒没有新的有效角度帧；检查掉线或输出频率 |
| drop 增长 | 主循环被其他任务阻塞或吞吐不足；115200 连续字节流下 256 字节约缓存 22.2 ms |

## 5. 风险、边界与底层审查

| 审查维度 | 结论 |
|---|---|
| 寄存器访问 | UART 操作走本机 HAL；清 ORE 使用 HAL 的 SR/DR 读取宏，恢复时明确丢弃已损坏字节流 |
| 内存模型 | uart_app 持有接收存储和中断状态，FIFO操作仅调用 APP/ringbuffer；共享访问受短PRIMASK临界区和DMB保护；角度只由主循环读写 |
| 中断系统 | 沿用 USART1 IRQ；回调只入队/重新挂接接收/置故障标志，不格式化、不打印、不做浮点运算；恢复原 PRIMASK，不无条件开启中断 |
| 时序 | 任务 1 ms、输出 200 ms、数据过期 1000 ms、TX 超时 500 ms；发送使用 IT；任务处理最多 256 个字节；时间比较使用无符号差值 |
| 启动流程 | 保留原时钟树、向量表、链接配置；外设初始化完成后启动接收，接着初始化调度器；main 的统一头文件移到文件作用域 |
| RTOS | 当前为裸机协作式调度，无 RTOS 队列或任务；接口不是多线程通用接口，后续迁移 RTOS 需要明确所有权 |
| 安全性 | 固定容量队列，无堆分配；溢出可计数并重同步；固定长度帧校验；snprintf 返回值和截断检查；异步 TX 缓冲区为静态存储 |
| 可移植性 | 模块按参考工程经 bsp_system.h 统一引入 STM32 依赖；协议实现采用显式小端拼接与符号扩展、固定宽度计数类型；HAL适配在已有uart_app，最多两路，当前仅注册USART1；主机模拟不证明真实中断延迟和电气行为 |

失败场景：如果其他任务使用 HAL_Delay 或长时间屏蔽中断，队列可能溢出，或硬件先发生 ORE。因此不能在中断中用阻塞 printf 代替当前发送方案。当前已改为 UART DMA + IDLE 接收；保留 HT/TC，并按新增区间入队。IRQ 响应加搬运应明显小于约 5.56ms 的半区时间，不能长期屏蔽中断。

航向角精度还取决于模块算法设置、磁场校准和环境磁干扰。本次先验证通信和三轴变化，不自动清零、不自动校准、不写模块 Flash。
