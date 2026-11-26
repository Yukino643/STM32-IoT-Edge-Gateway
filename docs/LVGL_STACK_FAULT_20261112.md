# LVGL 黑屏与全任务停止：主栈越界修复记录

日期：2026-11-12。目标：STM32F407ZGTx，Arm Compiler 6.23，LVGL 9.6，原 scheduler 基础调度器。

## 1. 问题诊断表

| 本次本机实测证据 | 结论 |
| --- | --- |
| PC=0x08002C90；Keil map 对应 HardFault_Handler；xPSR=0x61000003 | 本次观测确实进入 HardFault，不能用此前短时采样的 scheduler_run 判断持续正常 |
| CFSR=0x00008200，HFSR=0x40000000，BFAR=0x2054A34C | 精确数据总线访问故障升级为 HardFault，BFAR 有效 |
| 原 STACK=0x2000A328..0x2000A728，1024 字节；现场 MSP=0x2000A2A8 | 主栈指针已越过栈底 128 字节，覆盖相邻静态变量 |
| uwTick=536912729（0x2000A359），last_toggle_ms=404，last_angle_ms=428，动画计数=1 | 系统 tick 被破坏，调度和各任务已无法正常继续 |
| 链接器 callgraph：Maximum Stack Usage=1220 bytes + Unknown(Cycles, Untraceable Function Pointers) | 已知调用链就超过原 1024 字节；递归、回调和中断开销还需另外预留 |

异常栈帧也已受损，因此没有将其中不可信的 PC 当成故障指令地址继续解释。结论来自栈边界、相邻变量损坏、静态栈分析和修复后板上对照验证。

原先把发送推迟到下一次 scheduler 调用的 flush 实现，存在等待后续分块而阻塞当前 LVGL 刷新的问题；当前 tft_app.c 已由此前修复改成同步完成发送，本次保留该版本。不能笼统认为所有 LVGL 单缓冲方案都禁止异步发送：由 DMA/中断独立完成并及时通知 flush_ready 的方案可以成立。

## 2. 分步解决方案表

| 步骤 | 处理 |
| --- | --- |
| Step 1 | 读取真实 HardFault 状态、主栈边界及链接器调用图 |
| Step 2 | 只将启动文件 Stack_Size 从 0x400 改为 0x2000，分配 8 KB 主栈 |
| Step 3 | CMSIS-DAP 时钟由 10 MHz 调为 1 MHz；保留校验 |
| Step 4 | 构建、下载、逐字节比对 Flash，并在板上观察三个动画及其他任务 |
| Step 5 | EIDE 使用相同启动源码重新汇编和链接，更新其 AXF/HEX/S19，避免残留旧栈配置的输出 |

## 3. 正式实现

MDK-ARM/startup_stm32f407xx.s，第 32 行：

```asm
Stack_Size      EQU     0x2000
```

MDK-ARM/F407ZGT6_example.uvoptx：CMSIS_AGDI 项内 -TC、-TT 调为 1000000，DbgClock 调为 1000000。

APP/hardware 目录、bsp_system.h 统一头文件方式、scheduler_task[]、LVGL 精简文件清单均保持原样。未启动 FreeRTOS。LVGL 内存池与主栈是不同资源，本次没有调整 LV_MEM_SIZE，也没有调整 FreeRTOS 任务栈。

修改前文件和 Keil 构建日志保存在 backups/lvgl-stack-20261112/。

## 4. 验证方法表

| 验证 | 本次结果 |
| --- | --- |
| Keil 构建 | 0 Error(s), 0 Warning(s)，Code=140212，RO-data=17728，RW-data=112，ZI-data=49848 |
| EIDE 启动汇编、重新链接、HEX/S19 生成 | 成功；STACK=8192；初始 SP=0x2000C328 |
| 下载方式 | pyOCD 0.46.1，使用本机 Keil STM32F4xx_DFP 3.1.1 的 STM32F407ZGTx 算法，1 MHz，CMSIS-DAP 单包限制；CLI 开启 prefer_v1，但未将该选项等同于已验证实际 USB 传输类型 |
| 独立读回 Keil HEX 的全部有效数据 | 158056 字节，mismatches=0 |
| 约 16 秒连续采样 | tick=1302→15634，动画回调计数=26→437，TFT/OLED 驱动 errors 均为 0 |
| 三动画切换 | 通过调试器设置既有 requested_animation：0→1→2→0，持续运行；没有改动按键代码，未把此项当成人工物理按键测试 |
| OLED | 发送完成计数 1→5；相同画面使用差分发送，静止时不强制增加计数 |
| LED | PC13 输出多次高低翻转，last_toggle_ms=1211→15627 |
| JY901S | last_angle_ms=1296→15633，持续收到有效角度 |
| 故障状态 | 所有采样 CFSR=0、HFSR=0；TFT screen_ready=1、status=HAL_OK，PD13 背光输出为高 |
| 主栈填充测量 | 当前分配 8192 字节，底部仍有 5260 字节填充值；本次覆盖到的栈深约 2932 字节 |

采样基于实际 SWD 读取，不等同于光学确认屏幕像素。结束后已恢复 CPU 运行，返回默认动画 0。

Keil 命令行下载停在加载镜像后，本次结束了由本次检查创建的该进程。pyOCD 初始传输也出现 USB 超时；使用 CLI 预先设置单包限制等选项后完成下载及完整读回。此前两条 Verify Failed 日志不能推导“20% 失败率”，也不足以单独认定杜邦线或供电故障。

## 5. 风险与改进建议表

| 项目 | 结论 |
| --- | --- |
| 栈安全性 | 8 KB 对本次三个场景有明显余量；2932 是本次覆盖深度，不是所有未来代码的绝对上限；新增嵌套容器、字体或回调后需再测 |
| 寄存器访问 | 固件本次只调整栈保留大小；调试读取 GPIO ODR、SCB 故障寄存器；未改变外设配置 |
| 内存模型 | 保留现有 UART DMA 和缓冲所有权；栈扩展增加 7168 字节静态 RAM，链接成功且位于内部 SRAM |
| 中断与时序 | 保留原中断配置；测量中已运行实际 UART/I2C/SysTick 中断；同步刷屏仍会占用协作调度时间 |
| 启动 | 同一启动文件供 Keil/EIDE 使用；初始 SP 随栈区扩展同步调整，不需要手写更改向量表 |
| RTOS | 当前仍为协作式 scheduler；以后启动 FreeRTOS，必须分别预算任务 PSP 栈和异常 MSP 栈 |
| 可移植性 | 本次是 Arm assembler 启动文件；换成 GCC/其他启动脚本时，应在对应启动/链接配置中设置栈，不能只照搬这一行 |
| 验证边界 | 已完成有限时长实机观察和三场景覆盖，未宣称长时间压力测试或人工目视验收 |
