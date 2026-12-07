#include "system_info.h"

#include <freertos/task.h>
#include <cstring>
#include <string>
#include <vector>
#include <esp_log.h>
#include <esp_flash.h>
#include <esp_mac.h>
#include <esp_system.h>
#include <esp_partition.h>
#include <esp_app_desc.h>
#include <esp_ota_ops.h>
#include <esp_pm.h>
#if CONFIG_IDF_TARGET_ESP32P4 && !CONFIG_XIAOZHI_NETWORK_ETHERNET
#include "esp_wifi_remote.h"
#endif

#define TAG "SystemInfo"

size_t SystemInfo::GetFlashSize() {
    uint32_t flash_size;
    if (esp_flash_get_size(NULL, &flash_size) != ESP_OK) {
        ESP_LOGE(TAG, "Failed to get flash size");
        return 0;
    }
    return (size_t)flash_size;
}

size_t SystemInfo::GetMinimumFreeHeapSize() {
    return esp_get_minimum_free_heap_size();
}

size_t SystemInfo::GetFreeHeapSize() {
    return esp_get_free_heap_size();
}

std::string SystemInfo::GetMacAddress() {
    uint8_t mac[6];
#if CONFIG_XIAOZHI_NETWORK_ETHERNET
    esp_read_mac(mac, ESP_MAC_ETH);
#elif CONFIG_IDF_TARGET_ESP32P4
    esp_wifi_get_mac(WIFI_IF_STA, mac);
#else
    esp_read_mac(mac, ESP_MAC_WIFI_STA);
#endif
    char mac_str[18];
    snprintf(mac_str, sizeof(mac_str), "%02x:%02x:%02x:%02x:%02x:%02x", mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
    return std::string(mac_str);
}

std::string SystemInfo::GetChipModelName() {
    return std::string(CONFIG_IDF_TARGET);
}

std::string SystemInfo::GetUserAgent() {
    auto app_desc = esp_app_get_description();
    auto user_agent = std::string(BOARD_NAME "/") + app_desc->version;
    return user_agent;
}

esp_err_t SystemInfo::PrintTaskCpuUsage(TickType_t xTicksToWait) {
    #define ARRAY_SIZE_OFFSET 5
    TaskStatus_t *start_array = NULL, *end_array = NULL;
    UBaseType_t start_array_size, end_array_size;
    configRUN_TIME_COUNTER_TYPE start_run_time, end_run_time;
    esp_err_t ret;
    uint32_t total_elapsed_time;

    //Allocate array to store current task states
    start_array_size = uxTaskGetNumberOfTasks() + ARRAY_SIZE_OFFSET;
    start_array = (TaskStatus_t*)malloc(sizeof(TaskStatus_t) * start_array_size);
    if (start_array == NULL) {
        ret = ESP_ERR_NO_MEM;
        goto exit;
    }
    //Get current task states
    start_array_size = uxTaskGetSystemState(start_array, start_array_size, &start_run_time);
    if (start_array_size == 0) {
        ret = ESP_ERR_INVALID_SIZE;
        goto exit;
    }

    vTaskDelay(xTicksToWait);

    //Allocate array to store tasks states post delay
    end_array_size = uxTaskGetNumberOfTasks() + ARRAY_SIZE_OFFSET;
    end_array = (TaskStatus_t*)malloc(sizeof(TaskStatus_t) * end_array_size);
    if (end_array == NULL) {
        ret = ESP_ERR_NO_MEM;
        goto exit;
    }
    //Get post delay task states
    end_array_size = uxTaskGetSystemState(end_array, end_array_size, &end_run_time);
    if (end_array_size == 0) {
        ret = ESP_ERR_INVALID_SIZE;
        goto exit;
    }

    //Calculate total_elapsed_time in units of run time stats clock period.
    total_elapsed_time = (end_run_time - start_run_time);
    if (total_elapsed_time == 0) {
        ret = ESP_ERR_INVALID_STATE;
        goto exit;
    }

    printf("| Task | Run Time | Percentage\n");
    //Match each task in start_array to those in the end_array
    for (int i = 0; i < start_array_size; i++) {
        int k = -1;
        for (int j = 0; j < end_array_size; j++) {
            if (start_array[i].xHandle == end_array[j].xHandle) {
                k = j;
                //Mark that task have been matched by overwriting their handles
                start_array[i].xHandle = NULL;
                end_array[j].xHandle = NULL;
                break;
            }
        }
        //Check if matching task found
        if (k >= 0) {
            uint32_t task_elapsed_time = end_array[k].ulRunTimeCounter - start_array[i].ulRunTimeCounter;
            uint32_t percentage_time = (task_elapsed_time * 100UL) / (total_elapsed_time * CONFIG_FREERTOS_NUMBER_OF_CORES);
            printf("| %-16s | %8lu | %4lu%%\n", start_array[i].pcTaskName, task_elapsed_time, percentage_time);
        }
    }

    //Print unmatched tasks
    for (int i = 0; i < start_array_size; i++) {
        if (start_array[i].xHandle != NULL) {
            printf("| %s | Deleted\n", start_array[i].pcTaskName);
        }
    }
    for (int i = 0; i < end_array_size; i++) {
        if (end_array[i].xHandle != NULL) {
            printf("| %s | Created\n", end_array[i].pcTaskName);
        }
    }
    ret = ESP_OK;

exit:    //Common return path
    free(start_array);
    free(end_array);
    return ret;
}

void SystemInfo::PrintTaskList() {
    char buffer[1000];
    vTaskList(buffer);
    ESP_LOGI(TAG, "Task list: \n%s", buffer);
}

void SystemInfo::PrintHeapStats() {
    int free_sram = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
    int min_free_sram = heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL);
    ESP_LOGI(TAG, "free sram: %u minimal sram: %u", free_sram, min_free_sram);
}

// 各任务在两次调用之间占用的 CPU（相对单个核心的百分比）。
// IDLE0 / IDLE1 是两个核心各自的空闲比例：哪个核心的 IDLE 接近 0，哪个核心就满载了。
void SystemInfo::PrintTaskCpuSummary() {
#if CONFIG_FREERTOS_GENERATE_RUN_TIME_STATS && CONFIG_FREERTOS_USE_TRACE_FACILITY
    struct Previous {
        UBaseType_t number;
        uint32_t counter;
    };
    static std::vector<Previous> previous;

    const UBaseType_t capacity = uxTaskGetNumberOfTasks() + 4;
    std::vector<TaskStatus_t> tasks(capacity);
    const UBaseType_t count = uxTaskGetSystemState(tasks.data(), capacity, nullptr);
    if (count == 0) {
        return;
    }

    // 每个核心任一时刻都在运行某个任务（含空闲任务），所以全部任务的运行时间增量之和
    // 等于“核心数 x 经过的时间”，用它做分母就不依赖计数器的单位。
    std::vector<uint32_t> deltas(count, 0);
    uint64_t total = 0;
    const bool first_call = previous.empty();
    for (UBaseType_t i = 0; i < count; ++i) {
        const uint32_t now = static_cast<uint32_t>(tasks[i].ulRunTimeCounter);
        uint32_t before = 0;
        for (const auto& p : previous) {
            if (p.number == tasks[i].xTaskNumber) {
                before = p.counter;
                break;
            }
        }
        deltas[i] = now - before;  // 无符号减法，计数器回绕时结果仍然正确
        total += deltas[i];
    }

    std::vector<Previous> current(count);
    for (UBaseType_t i = 0; i < count; ++i) {
        current[i] = {tasks[i].xTaskNumber, static_cast<uint32_t>(tasks[i].ulRunTimeCounter)};
    }
    previous.swap(current);
    if (first_call || total == 0) {
        return;  // 第一次调用只建立基线
    }

#ifdef CONFIG_FREERTOS_UNICORE
    const uint64_t cores = 1;
#else
    const uint64_t cores = 2;
#endif
    std::string line;
    char item[40];
    for (UBaseType_t i = 0; i < count; ++i) {
        const unsigned percent = static_cast<unsigned>(deltas[i] * 100ULL * cores / total);
        const bool is_idle = strncmp(tasks[i].pcTaskName, "IDLE", 4) == 0;
        if (percent < 2 && !is_idle) {
            continue;
        }
        snprintf(item, sizeof(item), " %s=%u%%", tasks[i].pcTaskName, percent);
        line += item;
    }
    ESP_LOGI(TAG, "cpu:%s", line.c_str());
#endif
}

void SystemInfo::PrintPmLocks() {
    esp_pm_dump_locks(stdout);
}
