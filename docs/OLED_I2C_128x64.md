# SSD1315 0.96英寸OLED移植与双屏说明

2026-11-01，STM32F407ZGT6 / ArmClang 6.23。工程：`E:/CODE32/F407ZGT6_example`。

## 1. 问题诊断表

| 检查项 | 修改前取证 | 处理结果 |
|---|---|---|
| 硬件I2C | 用户已经配置I2C2，PB10/PB11、AF4、开漏、无内部上拉，EV/ER中断均有HAL转发 | 保留引脚、硬件I2C与中断入口 |
| 总线速率 | 100000Hz；用户允许提高 | 400000Hz，DutyCycle=2，同步写入.ioc |
| 最高速率 | 本机SSD1315手册Table9-6规定周期最短2.5μs、上升/下降时间最大300ns | 400kHz为该资料上限，不按1MHz驱动 |
| 驱动目录 | hardware/oled原来为空 | 所有OLED驱动、字模放在此目录 |
| 现有框架 | bsp_system.h统一包含、APP应用、原任务表 | 新增oled_app.c/.h和oled_task，保留框架 |
| SPI编译开关 | 本次读取时CubeMX已关闭HAL_SPI_MODULE_ENABLED | 在hal_conf的USER Header区域显式启用，保留SPI3原驱动的所有权 |

资料来源均为用户本机：`E:/电赛/电赛模块资料/0.96-oled-iic/`。驱动命令与字模参考其中STM32F407ZG_IIC例程；时序和水平寻址交叉核对`01-规格书与控制芯片手册/SSD1315.pdf`（物理第33、37、39、47/48页）。字模保留供应商16像素ASCII；6像素表补齐可打印ASCII末尾四个符号。

## 2. 分步解决方案表

| 步骤 | 文件与职责 |
|---|---|
| Step 1 | Core/Src/i2c.c和.ioc：I2C2=400kHz、EV/ER优先级6；UART及其DMA维持5，可抢占屏幕IRQ |
| Step 2 | hardware/oled/oled.c/.h、oled_font.h：异步发送、静态快照、水平寻址、变化窗口与错误计数 |
| Step 3 | APP/oled_app.c/.h：三轴角度、LIVE/STALE/NO DATA、20ms目标更新、故障重试 |
| Step 4 | APP/tft_app.c/.h：深蓝星点、青色光环、双流线及移动亮点，整数运算逐行生成 |
| Step 5 | bsp_system.h汇总；main用户区初始化；原scheduler_task[]添加oled_task；Keil和EIDE源文件/include同步 |

## 3. 正式实现与使用

### 接线

| OLED引脚 | F407接线 |
|---|---|
| GND | GND，与JY901S、USB转串口共地 |
| VCC | 3V3 |
| SCL | PB10 / I2C2_SCL |
| SDA | PB11 / I2C2_SDA |

OLED为4针I2C模块，128×64，默认7位地址0x3C，HAL传参为0x78。若实际模块地址为0x3D，在`hardware/oled/oled.h`修改OLED_I2C_ADDRESS。400kHz依赖外部上拉和布线：模块若已有合适上拉无需重复叠加；没有上拉时需按电容和灌电流能力选阻值（短线可先评估约2.2kΩ～4.7kΩ到3V3），最终以实测上升沿≤300ns为准。不可依赖STM32弱内部上拉实现快速模式。

SPI屏幕继续使用原接线：PB3=SCK、PB5=MOSI、PB4=RES、PD11=CS、PD12=DC、PD13=BL、3V3/GND。JY901S TX仍接PA10；电脑USB-TTL RX仍接PA9，串口助手115200/8N1。屏幕不转发或消费串口环形缓冲区，只读JY901S应用快照。

### OLED数据流与刷新

`jy901s_task → 角度缓存 → oled_task → framebuffer → 变化矩形快照 → I2C2 IT → SSD1315`。

- OLED任务注册周期1ms，用于推进状态机；角度绘制目标周期为`OLED_ANGLE_PERIOD_MS=20`，即50Hz。任务被其它任务延迟时直接取最新角度，不补排旧帧。
- OLED使用`HAL_I2C_Master_Transmit_IT`，是中断异步发送，不是OLED DMA。原有UART的DMA+IDLE+ringbuffer保持独立。
- 初始化等待100ms，发送配置，首帧写完才AF开屏。配置参考供应商；DBh的VCOMH参数由供应商40h改为手册默认20h，避免设置保留位；将20h寻址模式改为00h水平寻址，使用21h/22h设置列、页窗口。
- framebuffer、displayed镜像各1024字节，TX快照1025字节；均为静态SRAM。异步期间不改写TX，不借用局部栈数组。
- 对比成功显示镜像，发送变化字节的最小页/列矩形。画面相同时不发送；角度数据也不会因刷新而被清除。
- 三行8×16字符显示Roll、Pitch、Yaw，有符号、两位小数、单位deg。未收到有效帧显示NO DATA和占位符；超过1s没有新角度则显示STALE及占位符。

**50Hz是数字变化场景的目标，不能理解为任何内容都能50次整屏刷新。** 400kHz下仅1024字节图像、控制字和地址ACK就需要约23.1ms，加窗口、调度和时钟拉伸更慢，整屏理论不足43帧/秒。正常三轴数字的变化区域较小，可达到更高更新频率。传感器自身输出若低于50Hz，屏幕不会创造新数据。

### 失败与恢复

- 每个发送阶段最多50ms，使用无符号差值处理HAL毫秒计数回绕；无应答、BUSY、丢失IRQ均可退出。
- 本机F4 HAL的Transmit_IT入口也会等待BUSY，驱动先检查句柄和总线，避免单主机情况下进入该忙等。总线由本模块独占，不支持另一主机或另一个任务同时操作I2C2。
- 回调仅发布完成/错误事件，主循环推进；错误后停止I2C中断源和外设，下一次初始化通过HAL DeInit/Init复位控制器；应用每1s重试。
- 不在故障时进入Error_Handler，不中断UART解析和TFT任务。诊断接口：`oled_status()`、`oled_get_errors()`、`oled_get_last_hal_error()`、`oled_get_frames()`、`oled_app_get_errors()`。
- `oled_status`的HAL_OK代表可绘制，HAL_BUSY代表初始化或发送中；失败状态保留到重试。应用status表示最近一次处理结果，不作为总线是否空闲的依据。
- 屏幕被外部硬件持续拉低SDA/SCL时，软件复位不能消除短路；本驱动会报告超时并周期重试，不执行GPIO脉冲强制清总线。

## 4. 验证方法表

| 项目 | 已执行结果 / 方法 |
|---|---|
| AC6 6.23全量Rebuild | 0错误、0警告；生成AXF/HEX；最终日志`D:/temp/f407-oled-20261101-194929/final-build.log` |
| 链接占用 | Code25272、RO3220、RW88、ZI6536字节；Flash合计28580字节，RW+ZI合计6624字节；OLED缓冲位于0x2000xxxx SRAM |
| 真实HAL头文件检查 | oled.h、oled_app.h、tft_app.h、bsp_system.h分别作为入口，AC6语法编译通过 |
| OLED主机测试 | 初始NO DATA、LIVE/STALE、ASCII边界、毫秒回绕、首帧开屏、快照生命周期、局部窗口、静止跳过传输 |
| 故障注入 | 无应答、HAL启动失败、BUSY、丢失完成中断、恢复初始化失败、其它I2C句柄回调隔离、1s重试通过 |
| 吞吐模拟 | 使用含地址/ACK及400kHz传输时长的异步模型，连续变化数字1秒完成50帧；不等价于硬件实测 |
| 双屏与串口联合回归 | 真实应用与调度器运行，50Hz角度输入、OLED异步发送、TFT每次最多4行；未新增UART接收溢出 |
| 图像检查 | 测试将真实驱动输出解码成OLED PGM、TFT PPM并渲染PNG，已目视检查字形和两个动画时刻 |
| 实物 | 尚未烧录，尚未确认实际模块应答、波形、刷新率、最坏调度延迟及显示方向 |

复现主机测试：

```powershell
pwsh -NoLogo -NoProfile -File 'E:\CODE32\F407ZGT6_example\tests\jy901s\run_host_tests.ps1' -Compiler 'D:\minGW64\mingw64\bin\gcc.exe'
```

可选设置`F407_PREVIEW_DIR`为已存在的目录，测试输出`oled.pgm`、`tft-0.ppm`、`tft-1.ppm`。模拟SPI并未计算CPU渲染/真实SPI阻塞时间，因此测试通过只能验证逻辑与错误路径，不证明裸机1ms调用期限或双屏实测帧率。

上板后先看OLED是否显示三行角度，再晃动模块并同时检查电脑输出。用逻辑分析仪观察PB10/PB11的实际SCL、ACK、上升沿和局部窗口长度，比较一秒`oled_get_frames`增量；连续运动时检查UART rx_overflows与errors增量。若400kHz异常，先核对上拉、供电、地线、连线长度及地址；确需降为100kHz时必须同步修改CubeMX/.ioc配置。

## 5. 风险与改进建议表

| 底层审查维度 | 结论与边界 |
|---|---|
| 寄存器访问 | 使用真实F4 HAL；只操作独占I2C2，失败关闭IRQ源及PE，重试由HAL完成软件复位；不触碰UART/DMA寄存器 |
| 内存模型 | 静态TX快照直到发送完成/外设停止才复用；ISR事件volatile并以DMB发布，无堆，无M7数据Cache问题 |
| 中断系统 | I2C EV/ER=6，USART/DMA=5可抢占；回调只发布事件，不绘图、不printf、不等待；TFT发送不屏蔽全局IRQ |
| 时序 | OLED每阶段50ms期限、上电100ms、失败1s重试；TFT最多4行/调用，有效负载约1.56ms，不能宣称调度表1ms就是硬实时1ms |
| 启动流程 | GPIO/DMA/USART/I2C2完成后启动显示状态机；SYSCLK168MHz、HSE8MHz和原启动/异常入口未改 |
| RTOS | 继续原scheduler_run，未启动FreeRTOS；今后每条总线指定唯一显示任务，禁止两个任务并发调用这些接口 |
| 安全性 | 绘图坐标、页数、字体、ASCII范围、长度先验证；字符串格式化检查长度；角度由校验通过的有符号定点协议转换 |
| 可移植性 | 默认SSD1315/128×64/0x3C及供应商方向；HAL地址需左移；替换面板需核对命令、方向和供电配置 |

失败反例：把整屏1024字节放进1ms任务阻塞发送，一次至少23ms；SPI屏也若一次阻塞整屏约50ms，在115200串口持续流下会延误解析并可能耗尽接收队列。当前使用OLED异步传输、变化窗口和TFT分行预算处理此问题。

修改前备份：`D:/temp/f407-oled-20261101-194929/`。JY901S驱动、UART/ringbuffer、FreeRTOS内核及配置、主时钟树都按备份哈希核对，不在本次变更范围。TFT动画说明见`TFT_SPI_128.md`。
