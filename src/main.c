#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"
#include "driver/gpio.h"
#include "driver/uart.h"
#include "esp_log.h"
#include "esp_system.h"
#include "esp_timer.h"

#define GPIO_OUTPUT_PIN    GPIO_NUM_15
#define UART_NUM           UART_NUM_0
#define UART_BUFFER_SIZE   256
#define TIME_ADJUSTMENT_US 50  // 50µs adjustment
#define WDT_FEED_INTERVAL_US 1000000  // Feed WDT every 1 second worth of cycles

static const char* TAG = "GPIO_CONTROL";

// Operating modes
typedef enum {
    MODE_CONTINUOUS,
    MODE_SINGLE_SHOT
} operating_mode_t;

// Default timing values in microseconds
static uint32_t on_time_us = 50000;   // Default 1000ms on time
static uint32_t off_time_us = 5000;     // Default 5ms off time
static uint32_t oneshot_duration_us = 5000;  // Default 5ms one-shot duration

// Mode and configuration
static operating_mode_t current_mode = MODE_CONTINUOUS;
static bool oneshot_on_state = 0;  // HIGH by default
static bool oneshot_triggered = false;

// Task handles
static TaskHandle_t gpio_control_task_handle = NULL;

void uart_init(void) {
    uart_config_t uart_config = {
        .baud_rate = 115200,
        .data_bits = UART_DATA_8_BITS,
        .parity    = UART_PARITY_DISABLE,
        .stop_bits = UART_STOP_BITS_1,
        .flow_ctrl = UART_HW_FLOWCTRL_DISABLE,
        .source_clk = UART_SCLK_DEFAULT,
    };
    
    ESP_ERROR_CHECK(uart_driver_install(UART_NUM, UART_BUFFER_SIZE * 2, 0, 0, NULL, 0));
    ESP_ERROR_CHECK(uart_param_config(UART_NUM, &uart_config));
    ESP_ERROR_CHECK(uart_set_pin(UART_NUM, UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE, 
                                 UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE));
}

void gpio_init(void) {
    gpio_config_t io_conf = {
        .intr_type = GPIO_INTR_DISABLE,
        .mode = GPIO_MODE_OUTPUT,
        .pin_bit_mask = (1ULL << GPIO_OUTPUT_PIN),
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .pull_up_en = GPIO_PULLUP_DISABLE,
    };
    ESP_ERROR_CHECK(gpio_config(&io_conf));
    
    // Initialize GPIO to low (off state for single-shot mode)
    ESP_ERROR_CHECK(gpio_set_level(GPIO_OUTPUT_PIN, 0));
    ESP_LOGI(TAG, "GPIO %d initialized as output", GPIO_OUTPUT_PIN);
}

void oneshot_function(bool on_state, uint32_t duration_us) {
    ESP_LOGI(TAG, "One-shot triggered: state=%s, duration=%lu us", 
             on_state ? "HIGH" : "LOW", duration_us);
    
    // Set to on_state
    gpio_set_level(GPIO_OUTPUT_PIN, on_state);
    
    // Handle duration with WDT feeding
    if (duration_us >= 10000) {  // If duration >= 10ms, use vTaskDelay for most of it
        uint32_t delay_ticks = (duration_us - 1000) / (1000000 / configTICK_RATE_HZ);
        if (delay_ticks > 0) {
            vTaskDelay(delay_ticks);
        }
        // Use esp_rom_delay_us for the remainder for precision
        esp_rom_delay_us(duration_us % (1000000 / configTICK_RATE_HZ * 1000));
    } else {
        esp_rom_delay_us(duration_us);
    }
    
    // Return to off_state (opposite of on_state)
    gpio_set_level(GPIO_OUTPUT_PIN, !on_state);
}

void print_current_settings(void) {
    printf("\n=== Current Settings ===\n");
    printf("Mode: %s\n", current_mode == MODE_CONTINUOUS ? "CONTINUOUS" : "SINGLE-SHOT");
    if (current_mode == MODE_CONTINUOUS) {
        printf("On time: %lu us, Off time: %lu us\n", on_time_us, off_time_us);
    } else {
        printf("One-shot duration: %lu us, On state: %s\n", 
               oneshot_duration_us, oneshot_on_state ? "HIGH" : "LOW");
    }
    printf("=======================\n\n");
}

void uart_input_task(void *pvParameters) {
    uint8_t data[UART_BUFFER_SIZE];
    
    while (1) {
        int len = uart_read_bytes(UART_NUM, data, UART_BUFFER_SIZE - 1, 20 / portTICK_PERIOD_MS);
        
        if (len > 0) {
            data[len] = '\0';
            
            for (int i = 0; i < len; i++) {
                switch (data[i]) {
                    case 'c':
                        current_mode = MODE_CONTINUOUS;
                        printf("\n*** SWITCHED TO CONTINUOUS MODE ***\n");
                        print_current_settings();
                        break;
                        
                    case 's':
                        current_mode = MODE_SINGLE_SHOT;
                        // Set GPIO to off state when entering single-shot mode
                        gpio_set_level(GPIO_OUTPUT_PIN, !oneshot_on_state);
                        printf("\n*** SWITCHED TO SINGLE-SHOT MODE ***\n");
                        print_current_settings();
                        break;
                        
                    case 'x':
                        if (current_mode == MODE_SINGLE_SHOT) {
                            oneshot_triggered = true;
                        } else {
                            printf("One-shot only available in single-shot mode (press 's' first)\n");
                        }
                        break;
                        
                    case '+':
                        if (current_mode == MODE_CONTINUOUS) {
                            off_time_us += TIME_ADJUSTMENT_US;
                            ESP_LOGI(TAG, "Off time increased to %lu us", off_time_us);
                            printf("Off time: %lu us, On time: %lu us\n", off_time_us, on_time_us);
                        } else {
                            oneshot_duration_us += TIME_ADJUSTMENT_US;
                            ESP_LOGI(TAG, "One-shot duration increased to %lu us", oneshot_duration_us);
                            printf("One-shot duration: %lu us\n", oneshot_duration_us);
                        }
                        break;
                        
                    case '-':
                        if (current_mode == MODE_CONTINUOUS) {
                            if (off_time_us > TIME_ADJUSTMENT_US) {
                                off_time_us -= TIME_ADJUSTMENT_US;
                                ESP_LOGI(TAG, "Off time decreased to %lu us", off_time_us);
                                printf("Off time: %lu us, On time: %lu us\n", off_time_us, on_time_us);
                            } else {
                                ESP_LOGW(TAG, "Off time already at minimum");
                                printf("Off time at minimum: %lu us\n", off_time_us);
                            }
                        } else {
                            if (oneshot_duration_us > TIME_ADJUSTMENT_US) {
                                oneshot_duration_us -= TIME_ADJUSTMENT_US;
                                ESP_LOGI(TAG, "One-shot duration decreased to %lu us", oneshot_duration_us);
                                printf("One-shot duration: %lu us\n", oneshot_duration_us);
                            } else {
                                ESP_LOGW(TAG, "One-shot duration already at minimum");
                                printf("One-shot duration at minimum: %lu us\n", oneshot_duration_us);
                            }
                        }
                        break;
                }
            }
        }
        
        vTaskDelay(1 / portTICK_PERIOD_MS);
    }
}

void gpio_control_task(void *pvParameters) {
    ESP_LOGI(TAG, "Starting GPIO control task");
    
    uint64_t last_wdt_feed = 0;
    
    while (1) {
        if (current_mode == MODE_CONTINUOUS) {
            // Set GPIO high during on_time
            gpio_set_level(GPIO_OUTPUT_PIN, 1);
            
            // Handle on_time with WDT feeding
            if (on_time_us >= 10000) {
                uint32_t delay_ticks = (on_time_us - 1000) / (1000000 / configTICK_RATE_HZ);
                if (delay_ticks > 0) {
                    vTaskDelay(delay_ticks);
                }
                esp_rom_delay_us(on_time_us % (1000000 / configTICK_RATE_HZ * 1000));
            } else {
                esp_rom_delay_us(on_time_us);
            }
            
            // Set GPIO low during off_time
            gpio_set_level(GPIO_OUTPUT_PIN, 0);
            
            // Handle off_time with WDT feeding
            if (off_time_us >= 10000) {
                uint32_t delay_ticks = (off_time_us - 1000) / (1000000 / configTICK_RATE_HZ);
                if (delay_ticks > 0) {
                    vTaskDelay(delay_ticks);
                }
                esp_rom_delay_us(off_time_us % (1000000 / configTICK_RATE_HZ * 1000));
            } else {
                esp_rom_delay_us(off_time_us);
            }
            
        } else { // MODE_SINGLE_SHOT
            // Check if one-shot was triggered
            if (oneshot_triggered) {
                oneshot_triggered = false;
                oneshot_function(oneshot_on_state, oneshot_duration_us);
            }
            
            // In single-shot mode, just wait and maintain off state
            vTaskDelay(10 / portTICK_PERIOD_MS);
        }
        
        // Feed watchdog periodically
        uint64_t current_time = esp_timer_get_time();
        if (current_time - last_wdt_feed > WDT_FEED_INTERVAL_US) {
            vTaskDelay(1 / portTICK_PERIOD_MS);
            last_wdt_feed = current_time;
        }
    }
}

void app_main(void) {
    ESP_LOGI(TAG, "Starting ESP32 GPIO Control Application");
    
    // Initialize hardware
    uart_init();
    gpio_init();
    
    // Print initial configuration
    printf("\n=== ESP32 GPIO Control ===\n");
    printf("GPIO Pin: %d\n", GPIO_OUTPUT_PIN);
    printf("Commands:\n");
    printf("  'c' - Switch to CONTINUOUS mode\n");
    printf("  's' - Switch to SINGLE-SHOT mode\n");
    printf("  'x' - Trigger one-shot (single-shot mode only)\n");
    printf("  '+' - Increase time by 50µs\n");
    printf("  '-' - Decrease time by 50µs\n");
    printf("==========================\n");
    
    print_current_settings();
    
    // Create tasks
    xTaskCreate(uart_input_task, "uart_input", 2048, NULL, 5, NULL);
    xTaskCreate(gpio_control_task, "gpio_control", 2048, NULL, 10, &gpio_control_task_handle);
    
    ESP_LOGI(TAG, "Tasks created successfully");
}