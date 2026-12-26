/* USER CODE BEGIN Header */
/**
  ******************************************************************************
  * @file           : main.c
  * @brief          : Main program body
  ******************************************************************************
  * @attention
  *
  * Copyright (c) 2026 STMicroelectronics.
  * All rights reserved.
  *
  * This software is licensed under terms that can be found in the LICENSE file
  * in the root directory of this software component.
  * If no LICENSE file comes with this software, it is provided AS-IS.
  *
  ******************************************************************************
  */
/* USER CODE END Header */
/* Includes ------------------------------------------------------------------*/
#include "main.h"
#include "dma.h"
#include "i2c.h"
#include "usart.h"
#include "gpio.h"

/* Private includes ----------------------------------------------------------*/
/* USER CODE BEGIN Includes */
#include "bsp_system.h"
#include "uart_app.h"
#include "dtu_app.h"
#include "environment_app.h"
#include "rs485_app.h"

/* USER CODE END Includes */

/* Private typedef -----------------------------------------------------------*/
/* USER CODE BEGIN PTD */

/* USER CODE END PTD */

/* Private define ------------------------------------------------------------*/
/* USER CODE BEGIN PD */

/* USER CODE END PD */

/* Private macro -------------------------------------------------------------*/
/* USER CODE BEGIN PM */

/* USER CODE END PM */

/* Private variables ---------------------------------------------------------*/

/* USER CODE BEGIN PV */
static TaskHandle_t key_handle;
static TaskHandle_t led_handle;
static TaskHandle_t tft_handle;
static TaskHandle_t uart_handle;
static TaskHandle_t dtu_handle;
static TaskHandle_t environment_handle;
static TaskHandle_t rs485_handle;

typedef struct {
    UBaseType_t key_stack_words;
    UBaseType_t led_stack_words;
    UBaseType_t tft_stack_words;
    UBaseType_t uart_stack_words;
    UBaseType_t dtu_stack_words;
    UBaseType_t environment_stack_words;
    UBaseType_t rs485_stack_words;
    size_t min_free_heap_bytes;
    uint32_t samples;
} freertos_resources_t;

/* 供调试器查看。samples 递增表示已完成一轮采样。 */
volatile freertos_resources_t freertos_resources;

/* USER CODE END PV */

/* Private function prototypes -----------------------------------------------*/
void SystemClock_Config(void);
/* USER CODE BEGIN PFP */

/* USER CODE END PFP */

/* Private user code ---------------------------------------------------------*/
/* USER CODE BEGIN 0 */

/* USER CODE END 0 */

/**
  * @brief  The application entry point.
  * @retval int
  */
int main(void)
{

  /* USER CODE BEGIN 1 */

  /* USER CODE END 1 */

  /* MCU Configuration--------------------------------------------------------*/

  /* Reset of all peripherals, Initializes the Flash interface and the Systick. */
  HAL_Init();

  /* USER CODE BEGIN Init */

  /* USER CODE END Init */

  /* Configure the system clock */
  SystemClock_Config();

  /* USER CODE BEGIN SysInit */

  /* USER CODE END SysInit */

  /* Initialize all configured peripherals */
  MX_GPIO_Init();
  MX_DMA_Init();
  MX_USART1_UART_Init();
  MX_USART2_UART_Init();
  MX_I2C1_Init();
  /* USER CODE BEGIN 2 */
  /* 屏幕故障只影响显示，环境采集与串口继续运行。 */
  tft_app_init();
  key_app_init();
  led_app_init();
  if (uart_app_init() != HAL_OK)
  {
    Error_Handler();
  }
  if (dtu_app_init() != HAL_OK)
  {
    Error_Handler();
  }
  if (rs485_app_init() != HAL_OK)
  {
    Error_Handler();
  }

  if (xTaskCreate(key_rtos_task, "key_task", 256U, NULL, 2U, &key_handle) != pdPASS) 
  {
    Error_Handler();
  }
  if (xTaskCreate(led_rtos_task, "led_task", 256U, NULL, 2U, &led_handle) != pdPASS) 
  {
    Error_Handler();
  }
  if (xTaskCreate(tft_rtos_task, "tft_task", 2048U, NULL, 1U, &tft_handle) != pdPASS)
  {
    Error_Handler();
  }
  if (xTaskCreate(uart_rtos_task, "uart_task", 512U, NULL, 2U, &uart_handle) != pdPASS)
  {
    Error_Handler();
  }
#ifdef GATEWAY_OTA_REMOTE_SOURCE
  /* The DTU task verifies the signed release and hashes the Flash readback. */
  const configSTACK_DEPTH_TYPE dtu_stack_words = 2048U;
#else
  const configSTACK_DEPTH_TYPE dtu_stack_words = 512U;
#endif
  if (xTaskCreate(dtu_rtos_task, "dtu_task", dtu_stack_words, NULL, 2U, &dtu_handle) != pdPASS)
  {
    Error_Handler();
  }
  if (xTaskCreate(environment_rtos_task, "environment", 512U, NULL, 1U, &environment_handle) != pdPASS)
  {
    Error_Handler();
  }
  if (xTaskCreate(rs485_rtos_task, "rs485_task", 256U, NULL, 1U, &rs485_handle) != pdPASS)
  {
    Error_Handler();
  }

  vTaskStartScheduler();

  /* Cortex-M上正常启动后不应返回。 */
  Error_Handler();

  /* USER CODE END 2 */

  /* Infinite loop */
  /* USER CODE BEGIN WHILE */
  while (1)
  {
    /* USER CODE END WHILE */

    /* USER CODE BEGIN 3 */
  }
  /* USER CODE END 3 */
}

/**
  * @brief System Clock Configuration
  * @retval None
  */
void SystemClock_Config(void)
{
  RCC_OscInitTypeDef RCC_OscInitStruct = {0};
  RCC_ClkInitTypeDef RCC_ClkInitStruct = {0};

  /** Configure the main internal regulator output voltage
  */
  __HAL_RCC_PWR_CLK_ENABLE();
  __HAL_PWR_VOLTAGESCALING_CONFIG(PWR_REGULATOR_VOLTAGE_SCALE1);

  /** Initializes the RCC Oscillators according to the specified parameters
  * in the RCC_OscInitTypeDef structure.
  */
  RCC_OscInitStruct.OscillatorType = RCC_OSCILLATORTYPE_HSE;
  RCC_OscInitStruct.HSEState = RCC_HSE_ON;
  RCC_OscInitStruct.PLL.PLLState = RCC_PLL_ON;
  RCC_OscInitStruct.PLL.PLLSource = RCC_PLLSOURCE_HSE;
  RCC_OscInitStruct.PLL.PLLM = 8;
  RCC_OscInitStruct.PLL.PLLN = 336;
  RCC_OscInitStruct.PLL.PLLP = RCC_PLLP_DIV2;
#ifdef GATEWAY_OTA_AB
  RCC_OscInitStruct.PLL.PLLQ = 7; /* 336 MHz / 7 为 RNG 提供 48 MHz 时钟。 */
#else
  RCC_OscInitStruct.PLL.PLLQ = 4;
#endif
  if (HAL_RCC_OscConfig(&RCC_OscInitStruct) != HAL_OK)
  {
    Error_Handler();
  }

  /** Initializes the CPU, AHB and APB buses clocks
  */
  RCC_ClkInitStruct.ClockType = RCC_CLOCKTYPE_HCLK|RCC_CLOCKTYPE_SYSCLK
                              |RCC_CLOCKTYPE_PCLK1|RCC_CLOCKTYPE_PCLK2;
  RCC_ClkInitStruct.SYSCLKSource = RCC_SYSCLKSOURCE_PLLCLK;
  RCC_ClkInitStruct.AHBCLKDivider = RCC_SYSCLK_DIV1;
  RCC_ClkInitStruct.APB1CLKDivider = RCC_HCLK_DIV4;
  RCC_ClkInitStruct.APB2CLKDivider = RCC_HCLK_DIV2;

  if (HAL_RCC_ClockConfig(&RCC_ClkInitStruct, FLASH_LATENCY_5) != HAL_OK)
  {
    Error_Handler();
  }
}

/* USER CODE BEGIN 4 */
void freertos_sample_resources(void)
{
  static TickType_t last_sample;
  const TickType_t now = xTaskGetTickCount();

  if ((TickType_t)(now - last_sample) < pdMS_TO_TICKS(1000U)) {
    return;
  }

  last_sample = now;
  freertos_resources.key_stack_words = uxTaskGetStackHighWaterMark(key_handle);
  freertos_resources.led_stack_words = uxTaskGetStackHighWaterMark(led_handle);
  freertos_resources.tft_stack_words = uxTaskGetStackHighWaterMark(tft_handle);
  freertos_resources.uart_stack_words = uxTaskGetStackHighWaterMark(uart_handle);
  freertos_resources.dtu_stack_words = uxTaskGetStackHighWaterMark(dtu_handle);
  freertos_resources.environment_stack_words = uxTaskGetStackHighWaterMark(environment_handle);
  freertos_resources.rs485_stack_words = uxTaskGetStackHighWaterMark(rs485_handle);
  freertos_resources.min_free_heap_bytes = xPortGetMinimumEverFreeHeapSize();
  ++freertos_resources.samples;
}

/* 调试器可直接查看：reason=1 栈溢出，2 堆不足，3 内核断言。
 * 只保存指针，不解引用可能受损的任务名，也不依赖 printf/堆/中断。 */
volatile unsigned long freertos_fault_reason;
volatile unsigned long freertos_fault_line;
const char * volatile freertos_fault_file;
const char * volatile freertos_fault_task_name;
TaskHandle_t volatile freertos_fault_task;

static void freertos_halt(unsigned long reason)
{
  __disable_irq();
  freertos_fault_reason = reason;
  __DSB();
  __ISB();
  for (;;) {
    __NOP();
  }
}

void vApplicationStackOverflowHook(TaskHandle_t task, char *task_name)
{
  __disable_irq();
  freertos_fault_task = task;
  freertos_fault_task_name = task_name;
  freertos_halt(1UL);
}

void vApplicationMallocFailedHook(void)
{
  freertos_halt(2UL);
}

void vApplicationAssert(const char *file, unsigned long line)
{
  __disable_irq();
  freertos_fault_file = file;
  freertos_fault_line = line;
  freertos_halt(3UL);
}
/* USER CODE END 4 */

/**
  * @brief  This function is executed in case of error occurrence.
  * @retval None
  */
void Error_Handler(void)
{
  /* USER CODE BEGIN Error_Handler_Debug */
  /* User can add his own implementation to report the HAL error return state */
  __disable_irq();
  while (1)
  {
  }
  /* USER CODE END Error_Handler_Debug */
}
#ifdef USE_FULL_ASSERT
/**
  * @brief  Reports the name of the source file and the source line number
  *         where the assert_param error has occurred.
  * @param  file: pointer to the source file name
  * @param  line: assert_param error line source number
  * @retval None
  */
void assert_failed(uint8_t *file, uint32_t line)
{
  /* USER CODE BEGIN 6 */
  /* User can add his own implementation to report the file name and line number,
     ex: printf("Wrong parameters value: file %s on line %d\r\n", file, line) */
  /* USER CODE END 6 */
}
#endif /* USE_FULL_ASSERT */
