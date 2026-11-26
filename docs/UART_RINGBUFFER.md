# UART DMA、IDLE 与环形缓冲区（2026-11-01）

详细修复记录和 FreeRTOS 原理见 [FREERTOS_DMA_NOTES.md](FREERTOS_DMA_NOTES.md)。

## 当前数据流

JY901S TX → PA10/USART1_RX → DMA2_Stream2/Channel4/Circular → HT/TC/IDLE 回调 → APP/ringbuffer 的 256 字节 FIFO → jy901s_task → 11 字节协议与校验 → 角度缓存 → uart_proc / oled_task（TFT独立显示动画）。

USART1 为 115200/8N1；PA9 通过 USB-TTL 向电脑输出文本。TX 保持原 IT 异步发送，不把二进制传感器原包打印成字符串。USART2 保留硬件配置，本次未注册接收应用。

| 文件 | 职责 |
|---|---|
| APP/ringbuffer.c/.h | 原有通用 FIFO，未移动也未改写；批量读写全成或全败 |
| APP/uart_app.c/.h | 串口注册、DMA/IT 回调、队列保护、错误恢复、统计和异步发送 |
| APP/jy901s_app.c | 使用 uart_rx_init_dma 注册 DMA，消费字节并维护角度 |
| hardware/jy901s | 传感器协议 |
| Core/Src/usart.c | 外设配置与用户已建立的 128 字节 DMA 缓冲区 |

## 接收规则

1. 外设初始化只配置硬件；jy901s_app_init 在 FIFO 初始化完成后启动 Circular DMA。同一 UART 不同时启动 IT 和 DMA RX。
2. HAL_UARTEx_RxEventCallback 读取当前 NDTR，与上次已搬运位置计算新增区间；回绕时分两段拷贝，不把 Size 当新增长度。
3. Circular 模式保留 HT/TC/IDLE；数组不清零，每次 IRQ 不重启 DMA。
4. 全部共享 FIFO 操作经 uart_app 的短 PRIMASK 临界区；恢复原屏蔽状态，不依靠 volatile 代替互斥。
5. 队列溢出标记断流，消费前丢弃受损半帧；UART/DMA 故障由任务恢复。DMA Abort 不在关中断区等待。
6. 多路 UART 的队列、状态、TX 缓冲独立；初始化须在调度前，单路仅一个消费/恢复上下文。

ringbuffer_init(rb, storage, capacity) 绑定存储；ringbuffer_write/read 返回 RB_OK/RB_FULL/RB_EMPTY/RB_INVALID_ARGUMENT 等状态。二进制数据可以包含 0x00，不补字符串结束符。输入输出不能与 FIFO 存储重叠。原接口 uart_rx_init_it 保留用于独立串口，本次 JY901S 不再调用它。

## 时间与内存边界

| 项目 | 当前约束 |
|---|---|
| DMA 存储 | 128 字节、4 字节对齐、普通 SRAM，不放 CCM |
| DMA 半区 | 115200/8N1 下 64 字节约 5.56ms；IRQ 响应加搬运必须明显小于此值 |
| 软件队列 | 256 字节满速约 22.22ms，必须持续消费 |
| 角度输出 | 每 200ms，TX 驱动持有最多 128 字节的异步缓冲；500ms 超时恢复 |
| 角度过期 | 1000ms 无有效更新标记 STALE；它不是协议帧边界 |
| 调度 | 原 scheduler_task[] 中 jy901s_task、uart_proc、oled_task、tft_task 均为名义1ms，实际执行受任务耗时影响；FreeRTOS 未启动 |

NDTR 不能识别无限期屏蔽中断后已经覆盖了多少整圈，不能承诺无条件无损；板上最坏服务时间须实测。

## 教程差异

用户提供的 STM32_Xifeng 是 G4/Normal 示例；当前为 F407/Circular。Normal 在 IDLE 后停收，Circular 不停收，不能把它们的清零与重启规则混用。资料原版 FIFO 只有一次满/空判断，批量越限会覆盖未读数据；当前 FIFO 已有完整边界检查，继续使用，不另加 ringbuffer 文件。

## 验证

AC6 6.23 全量构建 0 错误/0 警告。主机回归覆盖 FIFO 30000 操作、协议与噪声、12800 字节无 IDLE DMA 流、回绕与重复通知、UART 恢复和屏幕联合调度。此次 DMA 变更未烧录；先前用户确认的 IT 版实物成功不能替代本次 DMA 实物验证。

```powershell
pwsh -NoLogo -NoProfile -File 'E:\CODE32\F407ZGT6_example\tests\jy901s\run_host_tests.ps1' -Compiler 'D:\minGW64\mingw64\bin\gcc.exe'
```

本次修改前备份和日志：D:/temp/f407-dma-freertos-20261101-181700。
