# F407：DMA + IDLE + ringbuffer 与 FreeRTOS 修复说明

核查日期：2026-11-01。依据当前工程、用户给出的 PDF、两份串口 Markdown 手册和 STM32_Xifeng 参考工程。FreeRTOS 保留用户课程版本 V11.1.0；编译器为 AC6 / ArmClang 6.23。

本次按用户确认：修复编译及配置，保留 scheduler_task[]、scheduler_init/run，不启动 FreeRTOS，不移动 ringbuffer，不增加串口封装文件。参考资料与内核源码保持只读。

## 1. 问题诊断表

| 发现的问题 | 根因与实际后果 | 处理 |
|---|---|---|
| 屏幕驱动 13 个编译错误 | 当前 hal_conf 关闭了 HAL_SPI_MODULE_ENABLED，SPI_HandleTypeDef、HAL_SPI_Init 等声明被条件编译屏蔽 | 恢复 HAL SPI 开关；SPI 驱动文件继续位于 hardware/tft_spi |
| 上次链接报 Undefined symbol vApplicationStackOverflowHook | configCHECK_FOR_STACK_OVERFLOW=2 让 tasks.c 调用应用钩子，工程只有声明，没有实现 | 在 main.c 的 USER CODE 4 实现钩子，保留栈溢出检查 |
| heap_4.c 的常量截断警告 | 64 位 TickType_t 的 portMAX_DELAY 被用作 32 位 size_t 的初值 | 配置为 32 位 Tick；不修改第三方 heap_4.c |
| configMAX_SYSCALL_INTERRUPT_PRIORITY=0 | BASEPRI=0 代表不屏蔽中断，不能构成内核临界区；该端口启动时会断言 | 使用逻辑阈值 5，按 4 个有效优先级位左移得到 0x50 |
| 串口、DMA IRQ 优先级全是 0 | 当前没有调用 RTOS API，所以不是当前裸机故障；但优先级 0 的 ISR 将来不得调用 FromISR API | USART1/2 和对应 RX DMA IRQ 同设 5，保留 NVIC_PRIORITYGROUP_4，并同步 IOC |
| DMA 与旧 IT 接收同时启动 | MX_USART1_UART_Init 启动 DMA 后，jy901s_app_init 又请求 HAL_UART_Receive_IT；同一 UART 的 RxState 已 BUSY_RX，后者会失败 | 外设初始化只配置硬件；应用注册 FIFO 后统一启动 ReceiveToIdle DMA |
| 没有 DMA 到 ringbuffer 的回调 | DMA 只把字节写到暂存数组，旧 HAL_UART_RxCpltCallback 的单字节路径无法消费这些字节 | 在现有 APP/uart_app.c 实现 HAL_UARTEx_RxEventCallback |
| Circular 模式却套用 Normal 的重武装方式 | 循环 DMA 在 IDLE 后保持运行，再启动通常返回 HAL_BUSY；不能把 Size 当每次新增长度 | 删除每次 UART IRQ 后的重启；根据当前 NDTR 与上次位置计算增量 |
| 关闭了半传输 HT 通知 | 连续流没有 IDLE 时，只靠全满才通知，数据覆盖的处理余量更小 | Circular 模式保留 HT、TC 和 IDLE |
| DMA 错误恢复若在关中断区调用 Abort | HAL_DMA_Abort 可能等待 DMA 停止，其超时依赖 HAL tick；屏蔽 SysTick 会破坏超时保证 | 故障回调只标记，单一消费任务中恢复；等待硬件期间保持中断可运行 |
| my_printf 可能越界读取栈 | vsnprintf 返回的是所需长度，不是截断后实际长度；将超长返回值直接给 UART 会越过 512 字节数组 | 检查参数、格式化长度与 HAL 发送返回值；截断或发送失败返回 -1 |

用户已经把 configCPU_CLOCK_HZ 改成 168000000，本次保留该值。AC6、单精度 FPU、GCC/ARM_CM4F 端口、src/inc/配置头文件搜索路径均正确，无须换内核或编译器。

## 2. 分步解决方案表

| 步骤 | 具体动作 |
|---|---|
| Step 1 | 备份当前源码、配置、Keil 工程、测试和说明；记录修改前编译结果 |
| Step 2 | 保留既有 Circular DMA，修复初始化顺序、增量搬运、错误恢复和 IRQ 优先级 |
| Step 3 | 在现有 FreeRTOSConfig.h 中适配 Tick、优先级和诊断配置；main.c 实现故障钩子 |
| Step 4 | 恢复 SPI HAL 开关，全量 AC6 编译，检查 AXF/HEX 和主机联合回归 |
| Step 5 | 记录下一阶段启动 FreeRTOS 所需的异常路由、时基及任务所有权，不提前替换原调度器 |

## 3. 正式实现与原理

### 3.1 最终文件职责

| 文件 | 职责 |
|---|---|
| APP/ringbuffer.c/.h | 现有通用字节队列，原文件未改；满/空边界检查、批量全部成功或全部失败 |
| APP/uart_app.c/.h | 接收注册、DMA/IT 回调、ringbuffer 访问、恢复、统计及原有 IT 异步发送 |
| APP/jy901s_app.c | 注册 USART1 的 DMA 接收，仍通过 uart_read_byte 向现有协议状态机喂字节 |
| Core/Src/usart.c | DMA2_Stream2 / Channel4 / Circular 配置；原有 128 字节 DMA 缓冲区，4 字节对齐 |
| Core/Src/stm32f4xx_it.c | 调用 HAL_UART_IRQHandler/HAL_DMA_IRQHandler；USART1 IRQ 后不再重启 DMA |
| Core/Src/dma.c、IOC | DMA 时钟和 IRQ，优先级与实际代码一致 |
| Core/Inc/FreeRTOSConfig.h | FreeRTOS 编译配置，当前不是启动入口 |
| Core/Src/main.c | 原初始化与协作调度流程；USER CODE 4 增加诊断钩子 |

USART1 仍为 115200、8N1，PA10 接 JY901S TX，PA9 输出三轴文本给 USB-TTL RX，共地。USART2 保留原硬件配置，本次没有替它启动应用接收。

### 3.2 DMA、IDLE、ringbuffer 分别干什么

```text
JY901S TX -> PA10 / USART1_RX
                  |
                  v
      DMA2_Stream2 / Channel4
      uart_rx_dma_buffer[128]，硬件循环写入
                  |
          HT / TC / IDLE 通知
                  v
      HAL_UARTEx_RxEventCallback
      当前写位置减去上次已搬位置，最多分两段复制
                  |
                  v
      APP/ringbuffer，256 字节
                  |
       jy901s_task，原调度表每 1ms 服务
                  v
      原 11 字节 WIT 协议解析、校验、角度缓存
                  |
                  v
      uart_proc 每 200ms 输出；oled_task 显示角度，tft_task 显示动画
```

DMA 负责寄存器到内存的搬运，CPU 不再为每个 RX 字节进入一次接收 ISR。这里仍有 ISR 到 ringbuffer 的一次复制，并非完全零复制。

IDLE 只表示 RX 线路停顿了大约一个串口字符时间。115200/8N1 下，一个字符为 10 位，约 86.8 微秒。它可能发生在业务帧中间，也可能一次包含多帧，所以回调不能代表“一整帧”。

ringbuffer 是软件排队区，把中断生产数据与任务消费数据分开。DMA 缓冲区循环写满后会覆盖旧数据，它不具备软件队列的未读保护；两级缓冲区职责不同。

JY901S 依然通过 0x55 帧头、0x53 角度类型、11 字节长度和累加校验识别角度。分包、粘包都交给已有字节流状态机，不给二进制数据补字符串结束符，也不把 100ms 静默当作角度帧边界。

### 3.3 Circular 模式怎样算新增区间

NDTR 是 DMA 尚未传输的数量；128 - NDTR 是当前写位置。位置 128 与位置 0 表示相同的循环边界。

```c
/* 示意核心计算，完整错误检查与复制见 APP/uart_app.c。 */
position = (dma_size - remaining) % dma_size;
count = position >= previous
    ? position - previous
    : dma_size - previous + position;
```

| 上次位置 | 当前位置 | 新增数据 |
|---|---|---|
| 0 | 11 | [0,11)，共 11 字节 |
| 11 | 33 | [11,33)，共 22 字节，不重抄前 11 字节 |
| 120 | 8 | [120,128) 与 [0,8)，共 16 字节 |
| 64 | 64 | 无新增，不因重复通知再写入一次 |

回调参数 Size 是触发事件时的缓冲区终点，不是新增长度。DMA HT 与 UART IDLE 来自不同 IRQ，旧 HT 通知可能在较新的 IDLE 后才被处理。因此实现对 Size 做范围检查，但统一采样当前 NDTR 决定复制终点，避免用落后的 HT 位置误判成一次回绕。

同一 USART 的 UART IRQ 与 DMA IRQ 设为同一抢占优先级 5，避免互相嵌套。所有共享队列操作仍使用已有的短 PRIMASK 临界区，并保存、恢复进入前状态；没有把“加 volatile”当作互斥替代品。DMA 在 CPU 关中断时仍会继续工作，因此临界区必须有界且足够短。

Circular DMA 运行期间不能 memset 接收数组：CPU 清零会与 DMA 写入竞争。数据是否有效由位置和长度决定，与数组是否清零无关。

### 3.4 为什么保留半满 HT

128 字节 DMA 缓冲区的半区为 64 字节。没有任何 IDLE 的连续流也会在半满和全满时通知搬运。HT 是数据分段通知，不是“半包垃圾”；是否完整业务帧由协议解析器判断。

115200/8N1 的理论接收速度为 11520 字节/秒：

| 项目 | 满速时间窗口 |
|---|---|
| 64 字节半区 | 约 5.56ms |
| 128 字节 DMA 一圈 | 约 11.11ms |
| 256 字节软件队列 | 约 22.22ms，实际剩余余量取决于已排队数据 |

保证条件是：IRQ 的响应延迟加搬运时间应明显小于半区时间，消费任务长期处理速度不能低于生产速度。NDTR 只能描述圈内位置，若中断被长期屏蔽、DMA 已经完整覆盖一圈，仅凭这个位置无法重建丢掉的历史数据。不能把 DMA 方案说成无条件“不丢字节”。本次主机测试不能测出真实板上的最坏 IRQ 延迟。

### 3.5 错误和断流怎么恢复

软件 FIFO 空间不足：记录 rx_overflows，标记 stream_broken，下一次 jy901s_task 先丢弃队列中的断流数据并重置协议半帧，再接收新的有效帧。这样不会把缺口前后的两个片段拼成看似完整的角度包。

UART 的 ORE/FE/NE 或 DMA 错误：HAL 错误回调记录统计并设置 recovery_required。消费任务中的 uart_poll 执行 Abort、清错、重新启动 Circular DMA；失败会累加 rx_restart_errors，并在后续任务重试。Abort 的等待过程不放在全局关中断区，保证 HAL tick 超时有效。

同一 UART 的接收模式只有一个所有者。uart_rx_init_it 保留给其他独立串口或原接口使用；JY901S 改用 uart_rx_init_dma，不会同时启动两套 RX。注册与初始化在调度开始前完成，消费与恢复也只允许一个任务/主循环上下文负责。

### 3.6 FreeRTOS 链接错误：为什么必须写钩子

configCHECK_FOR_STACK_OVERFLOW=2 使内核编译进栈边界检查。检测到异常后，内核调用 vApplicationStackOverflowHook；这是内核要求应用实现的接口，声明不等于函数定义。缺少实现时会在链接阶段报 L6218E。

本次保留检查，在 main.c 的用户区实现钩子。还开启了分配失败钩子，并让 configASSERT 记录发生文件、行号。故障处理停止系统并保留现场，不能在栈可能损坏、堆不足或中断关闭时再调用 printf、申请内存或等待串口。

| 调试器变量 | 用途 |
|---|---|
| freertos_fault_reason | 0=尚无故障；1=任务栈溢出；2=内核分配失败；3=内核断言 |
| freertos_fault_task / freertos_fault_task_name | 栈溢出任务句柄和任务名指针，仅保存指针，不在故障路径解引用 |
| freertos_fault_file / freertos_fault_line | 断言所在文件和行号 |

栈溢出检查不是完整的内存保护，严重栈破坏可能先触发 HardFault，不能保证每次都进入钩子。

### 3.7 64 位 Tick 的警告怎样产生

本版 GCC/ARM_CM4F 同时支持 16/32/64 位 Tick。原来选 64 位本身合法，但 heap_4.c 的统计函数用 portMAX_DELAY 初始化 size_t；F407 的 size_t 为 32 位，赋入 64 位最大值会产生截断警告。

本次选择 32 位 Tick，符合当前 32 位 MCU 的常用配置，避免该警告；不修改课程提供的 heap_4.c 和 portmacro.h。100Hz tick 下，32 位计数约 497 天回绕，内核使用自身的延时与溢出处理。现有 HAL_GetTick 仍是独立的 1ms 语义，原任务表的时间计算没有改变。

### 3.8 优先级与 BASEPRI 的原理

F407 实现 4 位中断优先级，HAL_NVIC_SetPriority 接受 0..15 的逻辑值。数值越小越紧急。BASEPRI 接受寄存器中的左移值，因此配置必须区分这两类数。

```c
#define configPRIO_BITS                              4U
#define configLIBRARY_LOWEST_INTERRUPT_PRIORITY      15U
#define configLIBRARY_MAX_SYSCALL_INTERRUPT_PRIORITY  5U
#define configKERNEL_INTERRUPT_PRIORITY              (15U << 4U) /* 0xF0 */
#define configMAX_SYSCALL_INTERRUPT_PRIORITY         (5U << 4U)  /* 0x50 */
```

BASEPRI=0 的意义是不屏蔽任何可配置优先级中断，不能保护内核临界区；当前端口在启动时也会断言检查该值非零。

逻辑优先级 0..4 的 ISR 可以用于更紧急的硬件服务，但不能调用 FreeRTOS API；优先级 5..15 的 ISR 将来可以按约束调用适用的 FromISR API，不能调用普通任务 API。DMA 硬件的 DMA_PRIORITY_HIGH 与 NVIC 优先级是不同概念：前者决定 DMA 请求仲裁，后者决定 CPU 处理 IRQ 的先后。

原来 IRQ=0 在没有调用 FreeRTOS 的裸机应用中并非天然错误。本次设置为 5 是为将来的 FromISR 接口留出合规边界，目前 DMA 回调仍不调用 RTOS API。

### 3.9 通用模板中哪些开关只是清理

configENABLE_TRUSTZONE、configRUN_FREERTOS_SECURE_ONLY、configENABLE_MVE 以及 MPU 端口开关来自跨平台模板。F407 的当前端口是普通 ARM_CM4F，不能靠这些开关变成 TrustZone、MVE 或 MPU 隔离端口。本次关闭无关选项，保留 FPU。它们不是本次链接错误的根因。

configUSE_TIME_SLICING=0 是合法策略，本次没有替用户改调度策略。configTOTAL_HEAP_SIZE=4096 也保留；由于尚未创建任务，不能据此证明未来栈和队列够用。以后须按实际任务与控件预算，而非任意增大堆。

### 3.10 为什么这次没有接管 SVC/PendSV/SysTick

用户选择“先修复并保留现有调度器”。因此 main 仍执行 scheduler_init 和 scheduler_run，没有调用 vTaskStartScheduler。

启动 FreeRTOS 还需要完成以下衔接，这是下一阶段工作，不是本次已完成的功能：

| 项目 | 作用与要求 |
|---|---|
| SVC | 首次恢复任务上下文，进入第一个任务；向量须正确连到本端口处理函数 |
| PendSV | 保存当前任务寄存器、选择下一任务并恢复；应处于最低紧急程度，避免与高优先级 ISR 冲突 |
| SysTick | 推进内核 Tick、解除到期阻塞并请求调度；避免与 HAL tick 重复或比例错误 |
| HAL 时基 | 当前 HAL 1ms，而内核配置 100Hz=10ms；将每次 RTOS tick 直接 HAL_IncTick 会让 HAL 时间慢 10 倍。下一阶段建议 HAL 改用独立硬件定时器，再由 SysTick 专供内核 |
| 入口与任务 | 建立唯一任务调用原调度器；不能让 main 和 RTOS 任务同时运行同一组应用 |
| 栈与堆 | 当前启动文件主栈 0x400=1KB；未来各任务有独立栈，F407 的栈深单位为 32 位 word。测量高水位和堆剩余后定尺寸 |
| 所有权 | UART 协议消费、错误恢复和 SPI 显示各有唯一拥有者；GUI/LVGL 以后也由一个 GUI 任务调用 |

当前 configCHECK_HANDLER_INSTALLATION=1 保留。以后若错误地启动内核而没有接好 SVC/PendSV，断言会尽早暴露问题，而不会通过关闭检查掩盖接线错误。

## 4. 验证方法表

| 检查 | 本次结果 |
|---|---|
| Keil AC6 全量 Rebuild | 0 Error(s)、0 Warning(s)，生成 AXF/HEX |
| 源文件与搜索路径 | src/inc/Core/Inc 有效；课程 V11.1.0 内核文件未修改 |
| FIFO 回归 | 30000 次批量操作、非 2 次幂容量、回绕、二进制数据和边界 |
| 协议回归 | 有符号角度、拆帧、帧内 0x55、错误校验、丢字节、1000 次噪声恢复 |
| DMA 回归 | 12800 字节连续无 IDLE 流、位置回绕、重复/落后通知、非法 NDTR、错误恢复、不重复重启 |
| 应用回归 | 初始失败重试、TX 缓冲生命周期、发送超时、离线、溢出、ORE、重启失败与恢复 |
| 原调度器与屏幕联合回归 | 毫秒回绕、双串口隔离、屏幕刷新期间角度接收、ONLINE/STALE 和首帧背光 |
| 实物验证 | 本次未烧录；没有把主机模拟当作 DMA/NVIC 硅片实测或 FreeRTOS 启动实测 |

复现主机回归：

```powershell
pwsh -NoLogo -NoProfile -File 'E:\CODE32\F407ZGT6_example	ests\jy901sun_host_tests.ps1' -Compiler 'D:\minGW64\mingw64in\gcc.exe'
```

实物下一步：烧录本次 HEX，串口助手 115200/8N1 无流控，晃动模块确认角度连续变化；用调试器观察 rx_bytes 增长、rx_overflows/uart_errors/rx_restart_errors 不持续增长。再做连续流压力测试，并用逻辑分析仪或 DWT 测量最坏 IRQ 响应和搬运耗时。不要在满速接收过程中长时间打断点，否则 DMA 可能继续写内存，形成测试本身造成的覆盖。

备份和日志：D:/temp/f407-dma-freertos-20261101-181700。before-build.log 为修改前 13 错误/1 警告；after-build.log 为修改后 0 错误/0 警告。

## 5. 风险与改进建议表

| 项目 | 边界与后续动作 |
|---|---|
| 资料中的 Normal 示例 | 适用于该示例的缓冲与重武装流程；“Circular 一定算错”不是普遍结论。当前 F4 HAL 明确支持 Circular 下 HT/TC/IDLE 不停止接收 |
| G4 到 F4 的差异 | 不拷贝 G4 的 DMA1_Channel1；F407 USART1_RX 使用本工程 DMA2_Stream2/Channel4，SR/DR 清标志与 HAL 实现以 F4 源码为准 |
| 生成代码一致性 | 只在必要的生成参数位置修改优先级并同步 IOC；用户代码保存在 USER CODE 区。HAL SPI 开关受 CubeMX 生成配置控制，下次生成后必须复查；本次故障说明不能漏查 |
| 中断服务时间 | 必须满足 DMA 半区时间预算；软件队列溢出有计数，但不能依靠 NDTR 检测任意长的整圈覆盖 |
| 内存可见性 | RX 数组位于普通 SRAM，不放不可被 DMA 访问的 CCM；F407 无 Cortex-M7 式数据缓存，本次无需 D-cache 清理 |
| 多任务 | 目前单消费上下文；以后不允许多个任务抢读同一字节队列或直接同时调用 UART HAL，需明确所有权或同步 |
| my_printf | 已修复超长发送越界；仍为阻塞接口且局部缓冲 512 字节，不用于 ISR，不与同一 UART 异步发送并发使用。当前角度输出继续使用原有有界异步发送 |
| FreeRTOS 验证边界 | 当前只能证明内核能参与编译链接；真正的任务切换、FPU 上下文、栈余量和 Tick 精度需在启动阶段板测 |

### 底层逐项审查

| 维度 | 审查结论 |
|---|---|
| 寄存器 | 使用当前 ST HAL 的 IRQ/清错/启动接口；NDTR 只读，不手写有副作用的标志清除 |
| 内存模型 | 对齐静态 DMA 存储；短 PRIMASK 临界区与 DMB；不清零正在接收的 DMA 数组 |
| 中断系统 | UART 与 DMA 同级 5；回调仅有界搬运/统计；保留 HT/TC/IDLE；恢复在任务上下文 |
| 时序 | 启动顺序 FIFO 在前、DMA 在后；Abort 等待保留 tick；给出 5.56ms/22.22ms 边界，板上耗时尚待测量 |
| 启动流程 | 保持 8MHz HSE、168MHz SYSCLK、原向量表和调度入口，未启动 RTOS |
| RTOS | 合法 BASEPRI 阈值、钩子和断言已配置；异常路由、HAL 时基和任务建立明确留到下一阶段 |
| 安全性 | DMA 长度/计数校验、双段写入先判总空间、断流丢半帧、格式化结果检查、错误可统计 |
| 可移植性 | AC6 使用课程 GCC/ARM_CM4F 文件；第三方内核未改；共享队列并非多核无锁结构 |
