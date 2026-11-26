# ST7735S 128×128 屏幕移植

2026-11-01。目标：`E:/CODE32/F407ZGT6_example`。参考：用户提供的智能门锁第七讲工程 `Driver/lcd.c`、`lcd.h`、`font_ascii_16x8.h`。

## 1. 问题诊断

| 项目 | 本机取证与处理 |
|---|---|
| 原驱动平台 | CH32V30x 标准库，不能直接调用于 STM32F407 HAL |
| 屏幕参数 | ST7735S，128×128，RGB565，模式0，MSB first；保留参考方向1的 MADCTL=0xC8、列+2/行+3偏移 |
| 现有框架 | 直接补全预留的 hardware/tft_spi/tft_spi.c/.h；APP 使用 bsp_system.h 统一引用及原有 scheduler_task[] |
| 同时接收 JY901S | 阻塞整屏刷新会推迟串口任务；初始化按毫秒推进，每次任务最多写四条扫描线 |

## 2. 分步实现

| 步骤 | 实现位置与职责 |
|---|---|
| Step 1 | hardware/tft_spi/tft_spi.c/.h：SPI3、GPIO、复位、初始化命令、扫描线与RGB565输出 |
| Step 2 | hardware/tft_spi/font_ascii_16x8.h：从参考文件原样提取95个ASCII字模，每字8×16；没有复制门锁图片和业务 |
| Step 3 | 同目录 stm32f4xx_hal_spi.c/.h：来自本机 STM32Cube_FW_F4_V1.28.3，与当前HAL包一致，保留ST版权头 |
| Step 4 | APP/tft_app.c/.h：整数正弦表生成星点、光环、双流线和移动亮点，SPI失败记录错误并每秒重试 |
| Step 5 | bsp_system.h汇总tft_app.h；scheduler_task[]加入 {tft_task, 1U, 0U}；main用户区调用tft_app_init |

## 3. 接线与运行

| 屏幕引脚 | STM32F407接线 | 含义 |
|---|---|---|
| VCC | 3V3 | 按3.3V模块接线 |
| GND | GND | 与开发板和JY901S共地 |
| SCL / SCK / CLK | PB3 | SPI3 SCK |
| SDA / DIN / MOSI | PB5 | SPI3 MOSI，屏幕上的SDA是SPI数据，并非I2C |
| CS | PD11 | 片选，低有效 |
| DC / A0 / RS | PD12 | 命令/数据选择 |
| BL / BLK / LED | PD13 | 参考模块背光高有效；这里假定模块自带限流/驱动，不用于直接驱动裸LED |
| RES / RST | PB4 | 复位，低有效 |

引脚已经由用户确认。PB3/PB5和PD11/PD12/PD13沿用该核心板LCD接口布局，PB4作为外接RES。屏幕MISO不用接；PB4不配置为SPI MISO。JY901S仍接PA10，电脑USB-TTL RX仍接PA9。

SPI3/APB1=42MHz，8分频，SCK=5.25MHz。驱动内部持有SPI句柄，独占SPI3；不另建Core/spi.c、不新增SPI中断或DMA。GPIO/SPI初始化集中在tft_spi.c，串口和时钟设置保持原样；本轮OLED将既有I2C2提高到400kHz。若以后在CubeMX分配这些引脚或启用SPI3，需与本驱动协调所有权，避免重复初始化；HAL_SPI_MODULE_ENABLED已放在hal_conf的USER Header区域，避免CubeMX因未管理SPI3而关闭此开关；仍需保留main用户区调用。

当前显示深蓝星点背景、青色椭圆光环、青色/粉色流线和移动亮点。角度移至0.96英寸OLED显示，接线与设计见[OLED移植说明](OLED_I2C_128x64.md)。动画使用256项int8正弦表，不引入LVGL、浮点三角函数或整屏缓存。

> 2026-11-12 更新：动画已改由 LVGL 9 绘制（`Middlewares/lvgl`，`LV_MEM_SIZE=32 KB`，单缓冲 8 行、RGB565 部分刷新）。本节及第 5 节里"不引入 LVGL""每次任务最多四行、一帧 32 次调用"的描述只反映 2026-11-01 的裸机版本，现行刷新路径见第 6 节。

启动先保持背光关闭。复位低100ms、高200ms，退出休眠等待120ms，再逐条发送初始化命令。首帧128条扫描线全部写完才打开背光，完成初始化和首帧后可见。每次任务最多四行，一帧需要32次有效渲染调用；帧内固定同一phase，完成后开始最新时刻的新帧，不补排旧帧。SPI5.25MHz仅整帧像素负载就约50ms，实际帧率还受窗口命令、CPU渲染和中断影响，需上板测量。

TFT动画与传感器数据无耦合。OLED负责三轴角度及LIVE/STALE/NO DATA状态，电脑串口文字输出保持原流程。

SPI失败会关闭背光、释放CS并记录状态，每1秒重新启动初始化；不会执行Error_Handler停止其他任务。调试器可调用/观察`tft_app_get_status()`和`tft_app_get_errors()`。tft_app_get_frames()累计完成帧数；初始化期间状态为HAL_BUSY，首帧成功后为HAL_OK；错误次数在应用初始化后累计。SPI写屏无应答，因此HAL_OK不证明屏幕存在、方向正确或背光硬件已正常。

## 4. 验证

| 检查 | 结果或复现方式 |
|---|---|
| Keil ArmClang 6.23 全量Rebuild | 0错误、0警告，生成AXF/HEX；本轮日志 `D:/temp/f407-oled-20261101-194929/final-build.log` |
| 真实HAL头文件入口编译 | bsp_system、tft_spi、tft_app、jy901s_app、uart_app、ringbuffer、scheduler、jy901s均单独包含通过 |
| 主机模拟 | 初始化/收发失败与重试、RGB565字节序、边界、偏移、毫秒回绕、首帧背光、每任务最多四条扫描线 |
| 联合回归 | 运行真实JY901S回调、调度器、屏幕驱动和应用；刷屏期间50Hz角度持续更新，未新增RX溢出，OLED异步发送与TFT动画共存通过 |
| 实物 | 尚未烧录亮屏；需要确认供电、模块引脚、扫描方向、颜色、最坏任务延迟及串口同时输出 |

复现：

```powershell
pwsh -NoLogo -NoProfile -File 'E:\CODE32\F407ZGT6_example\tests\jy901s\run_host_tests.ps1' -Compiler 'D:\minGW64\mingw64\bin\gcc.exe'
```

## 5. 底层审查与边界

| 维度 | 结论 |
|---|---|
| 寄存器 | GPIO/RCC/SPI通过本机HAL；只复位独占的SPI3，不修改UART与I2C寄存器 |
| 内存 | 静态256字节扫描线缓冲、256字节只读正弦表，无整屏缓存、无堆；SPI同步发送，不存在异步引用栈变量 |
| 中断 | 驱动不屏蔽全局中断，JY901S RX和SysTick保持运行；接口仅限主循环 |
| 时序 | 正常一条扫描线数据256字节，在5.25MHz下数据线耗时约0.39ms，加窗口命令和软件开销；每次最多4行，有效负载约1.56ms；每次HAL传输设置2ms超时，首个失败立即返回。真实最坏耗时需板测，不承诺硬实时1ms |
| 启动 | HSE=8MHz、SYSCLK目标168MHz不变；屏幕初始化只启动状态机，不用HAL_Delay阻塞传感器初始化 |
| RTOS | 原工程裸机协作调度，接口不支持多任务并发访问SPI3 |
| 安全性 | y、指针、像素数量、文本长度均校验；动画计算使用有界整数；CS在失败路径释放 |
| 可移植性 | 去除WCH专用中断属性、寄存器与Delay_Ms；保留屏幕命令与字模；ST库文件不改API |

失败场景：在主循环一口气写完整屏幕并等待数百毫秒，会延误协议解析并耗尽256字节接收队列。因此显示采用分行刷新，复位等待采用状态机，不能改成任务里整屏清空再阻塞重画。

白屏、图像偏移或颜色异常时，先核对是否为与参考工程相同的ST7735S模块。当前没有自动探测面板型号；不同128×128模块可能需要另一套窗口偏移、扫描方向或反色设置，不应通过修改串口/时钟碰运气。

移植前备份：`D:/temp/f407-st7735-port-20261101-155728/`。本次保留用户框架、ringbuffer位置、JY901S解析和串口收发；MSPM0参考工程和门锁参考工程均未修改。

## 6. LVGL 刷新路径修复（2026-11-12）

### 6.1 现象

烧录后约 0.5 s，SPI 屏全黑（连背光都没有）、OLED 停在最后一帧角度、LED 不再闪烁，串口也停止输出。整机像"跑飞"，但复位后每次都一样。

### 6.2 根因：`flush_cb` 只登记不发送，LVGL 单缓冲等待把自己锁死

| 环节 | 代码位置 | 行为 |
|---|---|---|
| 单缓冲 | `APP/tft_app.c` `lv_display_set_buffers(display, draw_buffer, NULL, ...)` | `buf_2 == NULL`，`lv_display_is_double_buffered()` 为假 |
| 登记而非发送 | 旧 `flush_cb` | 只把 `area/pixels` 存进 `static tft_flush_t flush`，直接返回，不调用 `lv_display_flush_ready()` |
| LVGL 置位 | `lv_refr.c` `draw_buf_flush()` | 先 `disp->flushing = 1`，再调用 `flush_cb` |
| 画下一块前等待 | `lv_refr.c` `lv_refr_area_part()` | 单缓冲时调用 `wait_for_flushing()` |
| 空转 | `lv_refr.c` `wait_for_flushing()` | 没有 `flush_wait_cb` 时就是 `while(disp->flushing);` |

`disp->flushing` 只能由 `lv_display_flush_ready()` 清零，而旧代码把它放在 `tft_task()` 里、位于 `lv_timer_handler()` 之后。于是 `tft_task()` 卡在 `lv_timer_handler()` 内部，永远走不到那行——自己等自己。`LV_USE_OS=LV_OS_NONE`，这个 `while` 不让出 CPU，所以是彻底卡死而不是变慢。

背光也解释了"全黑"：`tft_spi_init()` 先把 BL 拉低，`backlight_pending` 只在整个 flush 完成后才清，因此首帧永远开不了背光。

### 6.3 修改内容

| 文件 | 改动 |
|---|---|
| `APP/tft_app.c` | `flush_cb` 改为同步：按 `TFT_AREA_MAX_ROWS`(4 行) 分块循环调用 `tft_spi_write_area_rows()`，第一块成功后开背光，**无论成功/失败都在返回前调用 `lv_display_flush_ready()`**；屏幕未就绪时直接丢弃该帧再通知 |
| `APP/tft_app.c` | 删除 `tft_flush_t`、`static tft_flush_t flush`、`TFT_FLUSH_ROWS_PER_TASK` 及 `tft_task()` 里的分行状态机；`record_failure()` 不再触碰 flush 状态（旧实现在重入时会提前 `flush_ready`，等于把未发送的像素判成已发完） |
| `hardware/tft_spi/tft_spi.h` | 新增 `TFT_AREA_MAX_ROWS 4U`，作为驱动转换区行数与调用方分块大小的唯一来源 |
| `hardware/tft_spi/tft_spi.c` | 内部 `TFT_MAX_AREA_ROWS` 改用头文件的 `TFT_AREA_MAX_ROWS` |
| `APP/tft_app.h` | 任务注释改为同步刷新的实际行为 |

### 6.4 行为变化与代价

- 一次 LVGL 刷新必须在一次 `tft_task()` 调用内完成。整屏重绘（开机首帧、按键切场景）128×128×2 B = 32 KB，5.25 MHz 下像素负载约 50 ms，加窗口命令和渲染约 50~60 ms，期间 OLED/LED/JY901S 任务顺延执行。
- 动画帧只重绘移动的小对象，刷新区域小，不触发整屏重绘。
- 背光在第一条 8 行带写完后点亮，比"整屏完成再亮"早约 50 ms，首帧会出现短暂半屏，属正常。

### 6.5 验证

| 检查 | 结果 |
|---|---|
| `armclang` 按工程原参数单独编译 `tft_app.c`、`tft_spi.c` | 通过，0 警告 |
| EIDE 全量 rebuild（`unify_builder --rebuild`） | 0 error / 0 warning，耗时 9 s |
| 链接统计 | Code 140212、RO 17732、RW 112、ZI 42680；RAM 41.8 KB / 128 KB |
| 输出 | `MDK-ARM/build/F407ZGT6_example/F407ZGT6_example.hex`（2026-11-12） |

### 6.6 上板需观察与未处理项

| 项 | 说明 |
|---|---|
| `rx_overflows` | USART1 为 115200，DMA 128 B + 环形缓冲 256 B ≈ 22 ms 连续字节流余量。整屏重绘阻塞 50~60 ms 时，若 JY901S 输出速率很高可能出现丢字节并触发解析器复位（角度短暂 STALE）。可在 `tests`/调试器里观察 `jy901s_app_get_stats()` 的 `rx_overflows`；若增长，再加大 `uart_rx_dma_buffer` 或环形缓冲 |
| 主栈 | `startup_stm32f407xx.s` 仍是 `Stack_Size 0x400`。LVGL 软件渲染 + `snprintf` 调用深度较大，建议后续提到 `0x800`~`0x1000`（本轮未改） |
| 帧率 | 需要在实物上测；整屏重绘受 SPI 5.25 MHz 限制，动画帧率取决于脏区面积 |
