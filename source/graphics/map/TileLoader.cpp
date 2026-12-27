#include "graphics/map/TileLoader.h"
#include "util/ILog.h"

#include <cstring>

// ─── Platform-specific thread spawn ──────────────────────────────────────────

#ifdef ARDUINO_ARCH_ESP32
#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"
#include "freertos/task.h"
#include <esp_heap_caps.h>

static constexpr uint32_t WORKER_STACK = 12288;
static constexpr uint32_t WORKER_EXIT_TIMEOUT_MS = 10000; // wait for worker to exit before queues die

void AsyncTileLoader::workerTask(void *arg)
{
    AsyncTileLoader *self = static_cast<AsyncTileLoader *>(arg);
    self->workerLoop();
    self->exited_ = true;
    // stop() deletes the task: one whose stack was asked for with capabilities cannot well free it itself
    for (;;)
        vTaskSuspend(nullptr);
}

void AsyncTileLoader::start(ITileService *service)
{
    if (running_)
        return;
    service_ = service;
    requestQueue_.reset();
    resultQueue_.reset();
    running_ = true;
    exited_ = false;
    // pin to core 0; LVGL runs on core 1 — keep HTTP/decode off the UI core
    // The stack comes from PSRAM: with Wi-Fi on, internal RAM often has no 8 KB left in one piece, and then no tile was
    // ever fetched. The worker writes to the card and the network, never to the flash, which would forbid it.
    BaseType_t rc = pdFAIL;
#if defined(CONFIG_FREERTOS_TASK_CREATE_ALLOW_EXT_MEM)
    withCaps_ = heap_caps_get_free_size(MALLOC_CAP_SPIRAM) > 4 * WORKER_STACK;
    if (withCaps_)
        rc = xTaskCreatePinnedToCoreWithCaps(workerTask, "tileLoader", WORKER_STACK, this, 1, &taskHandle_, 0, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
#endif
    if (rc != pdPASS) {
        withCaps_ = false;
        rc = xTaskCreatePinnedToCore(workerTask, "tileLoader", WORKER_STACK, this, 1, &taskHandle_, 0);
    }
    if (rc != pdPASS) {
        ILOG_ERROR("Failed to create async tileLoader task, %u bytes of internal RAM in one piece",
                   (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL));
        running_ = false;
        taskHandle_ = nullptr;
    }
}

void AsyncTileLoader::stop()
{
    if (!running_)
        return;
    running_ = false;
    requestQueue_.stop(); // wake blocked pop() so workerLoop() exits
    // block until worker has left loadRaw() — queues must not be destroyed first
    uint32_t waitedMs = 0;
    while (!exited_) {
        vTaskDelay(pdMS_TO_TICKS(10));
        waitedMs += 10;
        if (waitedMs == WORKER_EXIT_TIMEOUT_MS)
            ILOG_WARN("tileLoader worker slow to exit (%u ms), still waiting", (unsigned)waitedMs);
    }
    vTaskDelay(pdMS_TO_TICKS(10)); // until it has suspended itself
#if defined(CONFIG_FREERTOS_TASK_CREATE_ALLOW_EXT_MEM)
    if (withCaps_)
        vTaskDeleteWithCaps(taskHandle_);
    else
#endif
        vTaskDelete(taskHandle_);
    taskHandle_ = nullptr;
}

#else // Portduino / Linux

#include <thread>

void AsyncTileLoader::start(ITileService *service)
{
    if (running_)
        return;
    service_ = service;
    requestQueue_.reset();
    resultQueue_.reset();
    running_ = true;
    thread_ = std::thread(&AsyncTileLoader::workerLoop, this);
}

void AsyncTileLoader::stop()
{
    if (!running_)
        return;
    running_ = false;
    requestQueue_.stop();
    if (thread_.joinable())
        thread_.join();
}
#endif

// ─── UI-task API ─────────────────────────────────────────────────────────────

void AsyncTileLoader::enqueue(uint32_t hash, uint32_t generation, const char *filename)
{
    if (!filename)
        return;
    if (!running_ && service_)
        start(service_); // there was no memory for the worker; there may be now
    if (!running_) {
        // failed, not pending for ever: the map asks again later
        resultQueue_.push(Result{hash, generation, nullptr});
        return;
    }
    Request req;
    req.hash = hash;
    req.generation = generation;
    strncpy(req.filename, filename, IMG_PATH_LEN - 1);
    req.filename[IMG_PATH_LEN - 1] = '\0';
    requestQueue_.push(req);
}

void AsyncTileLoader::drainResults(std::function<void(Result &)> consumer)
{
    Result result;
    while (resultQueue_.pop(result))
        consumer(result);
}

void AsyncTileLoader::flushQueues()
{
    requestQueue_.clear();
    Result stale;
    while (resultQueue_.pop(stale)) {
        if (stale.img_dsc) {
            if (stale.img_dsc->data)
                lv_free((void *)stale.img_dsc->data);
            lv_free(stale.img_dsc);
        }
    }
}

// ─── Background worker ───────────────────────────────────────────────────────

void AsyncTileLoader::workerLoop()
{
    while (running_) {
        Request req;
        if (!requestQueue_.pop(req, 200)) // blocks up to 200 ms, then re-checks running_
            continue;
        if (!service_)
            continue;

        lv_image_dsc_t *img_dsc = service_->loadRaw(req.filename);
        Result result{req.hash, req.generation, img_dsc};
        resultQueue_.push(result);
    }
}
