/* Author: R.E. van Eekelen. Real host threads exercise production output locks. */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <assert.h>
#include <stdio.h>
#include "AppConfig.h"
#include "DigitalOutputs.h"
#include "I2CBus.h"
#include "freertos/semphr.h"
static CRITICAL_SECTION critical;
static __declspec(thread) int critical_depth;
static LONG entered, exited, writes;
static bool no_mutex, inhibited;
static LONG fail_write;
static uint8_t output_latch;
static uint8_t registers[256], images[256];
static HANDLE write_started, release_write;
static LONG pause_write;
static int64_t fake_time_us = 1000;
void Host_EnterCritical(portMUX_TYPE *lock)
{
    (void)lock;
    EnterCriticalSection(&critical);
    critical_depth++;
    InterlockedIncrement(&entered);
}
void Host_ExitCritical(portMUX_TYPE *lock)
{
    (void)lock;
    assert(critical_depth == 1);
    critical_depth--;
    InterlockedIncrement(&exited);
    LeaveCriticalSection(&critical);
}
SemaphoreHandle_t xSemaphoreCreateMutex(void)
{
    return no_mutex ? NULL : CreateMutex(NULL, FALSE, NULL);
}
/* The serialization test raises the wait so host scheduling jitter cannot hit
 * the production bound; the bounded-wait test uses the production value. */
static DWORD lock_wait_floor_ms;
BaseType_t xSemaphoreTake(SemaphoreHandle_t mutex, TickType_t wait)
{
    if (wait < lock_wait_floor_ms)
        wait = lock_wait_floor_ms;
    return WaitForSingleObject(mutex, wait) == WAIT_OBJECT_0 ? pdTRUE : pdFALSE;
}
BaseType_t xSemaphoreGive(SemaphoreHandle_t mutex)
{
    return ReleaseMutex(mutex) ? pdTRUE : pdFALSE;
}
bool SafetyIO_Inhibited(void)
{
    return inhibited;
}
bool I2CBus_Write(uint8_t address, const uint8_t *data, size_t size)
{
    assert(critical_depth == 0 && address == BOARD_DO_I2C_ADDRESS && size == 2);
    LONG n = InterlockedIncrement(&writes);
    assert(n <= 256);
    registers[n - 1] = data[0];
    images[n - 1] = data[1];
    if (InterlockedCompareExchange(&pause_write, 0, 1) == 1)
    {
        SetEvent(write_started);
        assert(WaitForSingleObject(release_write, 5000) == WAIT_OBJECT_0);
    }
    if (n != fail_write && data[0] == 1)
        output_latch = data[1];
    return n != fail_write;
}
int64_t esp_timer_get_time(void)
{
    return fake_time_us;
}
bool I2CBus_WriteObserved(uint8_t a, const uint8_t *d, size_t n, I2CTransactionEvent *e)
{
    bool ok = I2CBus_Write(a, d, n);
    *e = (I2CTransactionEvent){.timestamp_us = (uint64_t)esp_timer_get_time(),
                               .duration_us = 123,
                               .driver_error = ok ? 0 : 77,
                               .result = ok ? I2C_RESULT_OK : I2C_RESULT_DRIVER};
    return ok;
}
static bool vfd_on(uint8_t image)
{
    return !!(image & (1u << VFD_ENABLE_DO_BIT)) == (VFD_ENABLE_ACTIVE_LEVEL != 0);
}
static DWORD WINAPI enable_thread(LPVOID unused)
{
    (void)unused;
    assert(DigitalOutputs_Set(true, (StatusIndicator){0}));
    return 0;
}
static DWORD WINAPI disable_thread(LPVOID unused)
{
    (void)unused;
    assert(DigitalOutputs_Set(false, (StatusIndicator){0}));
    return 0;
}
static LONG holder_result = -1;
static DWORD WINAPI holder_thread(LPVOID unused)
{
    (void)unused;
    InterlockedExchange(&holder_result, DigitalOutputs_Set(true, (StatusIndicator){.red = true}));
    return 0;
}
/* P3-08: the writer mutex wait is bounded. A timeout reports failure, still
 * writes the DO1 de-energise image, drops an energise request, and the writer
 * that held the lock does not report its image as acknowledged. */
static void test_writer_lock_timeout(void)
{
    DigitalOutputStatus s;
    assert(DigitalOutputs_Set(false, (StatusIndicator){0}));
    write_started = CreateEvent(NULL, TRUE, FALSE, NULL);
    release_write = CreateEvent(NULL, TRUE, FALSE, NULL);
    InterlockedExchange(&pause_write, 1);
    HANDLE holder = CreateThread(NULL, 0, holder_thread, NULL, 0, NULL);
    assert(WaitForSingleObject(write_started, 5000) == WAIT_OBJECT_0);
    const LONG holder_write = writes;
    const DWORD started = GetTickCount();
    assert(!DigitalOutputs_Set(false, (StatusIndicator){0}));
    assert(GetTickCount() - started < 1000u); /* bounded, not portMAX_DELAY */
    assert(writes == holder_write + 1 && registers[writes - 1] == 1);
    assert(!vfd_on(images[writes - 1]));
    DigitalOutputs_GetStatus(&s);
    assert(!s.confirmed_valid && !s.write_ack_valid && !s.vfd_acknowledged && !s.vfd_requested);
    assert(s.last_event.reason == OUTPUT_ACK_MISSING);
    /* An energise request is dropped while the lock is unavailable. */
    const LONG before_energise = writes;
    assert(!DigitalOutputs_Set(true, (StatusIndicator){0}));
    assert(writes == before_energise + (SAFETY_IO_COMMISSIONED ? 0 : 1));
    SetEvent(release_write);
    assert(WaitForSingleObject(holder, 5000) == WAIT_OBJECT_0);
    assert(holder_result == 0);
    DigitalOutputs_GetStatus(&s);
    assert(!s.confirmed_valid && !s.vfd_acknowledged && !s.vfd_requested);
    CloseHandle(holder);
    CloseHandle(write_started);
    CloseHandle(release_write);
    /* The next uncontended call rewrites and confirms the safe image. */
    const LONG before_recovery = writes;
    assert(DigitalOutputs_Set(false, (StatusIndicator){0}) && writes == before_recovery + 1);
    DigitalOutputs_GetStatus(&s);
    assert(s.confirmed_valid && !s.vfd_requested && !vfd_on(s.confirmed_image));
}
int main(void)
{
    InitializeCriticalSection(&critical);
    const unsigned bits[] = {VFD_ENABLE_DO_BIT,       GREEN_INDICATOR_DO_BIT, RED_INDICATOR_DO_BIT,
                             YELLOW_INDICATOR_DO_BIT, SPARE_DO5_BIT,          SPARE_DO6_BIT,
                             SPARE_DO7_BIT,           SPARE_DO8_BIT};
    for (unsigned i = 0; i < 8; i++)
    {
        assert(bits[i] == i);
        for (unsigned j = 0; j < i; j++)
            assert(bits[i] != bits[j]);
    }
    assert(VFD_ENABLE_DO_BIT == 0 && GREEN_INDICATOR_DO_BIT == 1 && RED_INDICATOR_DO_BIT == 2 &&
           YELLOW_INDICATOR_DO_BIT == 3);
    DigitalOutputStatus s;
    no_mutex = true;
    assert(!DigitalOutputs_Init());
    no_mutex = false;
    assert(DigitalOutputs_Init());
    assert(writes == 2 && registers[0] == 1 && registers[1] == 3 && images[1] == 0);
    assert(!vfd_on(images[0]) && images[0] == 0xffu);
    DigitalOutputs_GetStatus(&s);
    assert(s.initialized && s.confirmed_valid && !s.vfd_requested && !s.vfd_acknowledged);
    assert(DigitalOutputs_Set(true, (StatusIndicator){0}));
    DigitalOutputs_GetStatus(&s);
    assert(s.vfd_requested == (SAFETY_IO_COMMISSIONED != 0));
    assert(s.vfd_acknowledged == (SAFETY_IO_COMMISSIONED != 0) && s.confirmed_valid);
    assert(vfd_on(s.confirmed_image) == (SAFETY_IO_COMMISSIONED != 0));
    assert((s.confirmed_image & 0xfeu) == 0xfeu);
    assert(DigitalOutputs_Set(false, (StatusIndicator){0}));
    DigitalOutputs_GetStatus(&s);
    assert(!s.vfd_requested && !s.vfd_acknowledged && !vfd_on(s.confirmed_image));
    assert(s.confirmed_image == 0xffu);
    assert(DigitalOutputs_Set(false, (StatusIndicator){.red = true, .amber = true}));
    DigitalOutputs_GetStatus(&s);
    assert(s.confirmed_image == 0xf3u);
    assert(DigitalOutputs_Set(false, (StatusIndicator){.green = true}));
    DigitalOutputs_GetStatus(&s);
    assert(s.confirmed_image == 0xfdu);
    // A concurrent disable waits for the current I2C image write to finish.
    lock_wait_floor_ms = 5000;
    write_started = CreateEvent(NULL, TRUE, FALSE, NULL);
    release_write = CreateEvent(NULL, TRUE, FALSE, NULL);
    InterlockedExchange(&pause_write, 1);
    HANDLE enable = CreateThread(NULL, 0, enable_thread, NULL, 0, NULL);
    assert(WaitForSingleObject(write_started, 5000) == WAIT_OBJECT_0);
    DigitalOutputs_GetStatus(&s);
    assert(!s.vfd_requested && !s.vfd_acknowledged && s.confirmed_valid &&
           s.requested_image == 0xfdu && s.confirmed_image == 0xfdu);
    HANDLE disable = CreateThread(NULL, 0, disable_thread, NULL, 0, NULL);
    SetEvent(release_write);
    assert(WaitForSingleObject(enable, 5000) == WAIT_OBJECT_0 &&
           WaitForSingleObject(disable, 5000) == WAIT_OBJECT_0);
    DigitalOutputs_GetStatus(&s);
    assert(!s.vfd_requested && !vfd_on(s.confirmed_image));
    assert(s.confirmed_image == 0xffu);
    lock_wait_floor_ms = 0;
    CloseHandle(enable);
    CloseHandle(disable);
    CloseHandle(write_started);
    CloseHandle(release_write);
    inhibited = true;
    assert(DigitalOutputs_Set(true, (StatusIndicator){0}));
    DigitalOutputs_GetStatus(&s);
    assert(!s.vfd_requested && !vfd_on(s.confirmed_image));
    assert(s.confirmed_image == 0xffu);
    inhibited = false;
    fail_write = writes + 1;
    assert(!DigitalOutputs_Set(true, (StatusIndicator){.red = true}));
    DigitalOutputs_GetStatus(&s);
    assert(!s.confirmed_valid && !s.vfd_acknowledged && s.write_errors == 1);
    assert(s.last_event.reason == OUTPUT_I2C_FAILURE && s.last_event.driver_error == 77);
    assert(s.last_event.operation == OUTPUT_OP_WRITE && s.last_event.duration_us == 123);
    assert(s.last_event.last_written_valid && !s.last_event.ack_valid);
    assert(s.last_event.confirmed_image == s.confirmed_image);
    const OutputDiagnosticEvent original_failure = s.last_unhealthy_event;
    fail_write = 0;
    assert(DigitalOutputs_Set(false, (StatusIndicator){0}));
    DigitalOutputs_GetStatus(&s);
    assert(s.confirmed_valid && !vfd_on(s.confirmed_image));
    assert(s.last_unhealthy_event.sequence == original_failure.sequence);
    LONG before = writes;
    const uint64_t last_ack_us = s.last_ack_us;
    for (int i = 0; i < 100; i++)
        assert(DigitalOutputs_Set(false, (StatusIndicator){0}));
    DigitalOutputs_GetStatus(&s);
    assert(writes == before && s.last_ack_us == last_ack_us);
    fake_time_us += (int64_t)OUTPUT_ACK_HEARTBEAT_MS * 1000 - 1;
    assert(DigitalOutputs_Set(false, (StatusIndicator){0}) && writes == before);
    fake_time_us++;
    assert(DigitalOutputs_Set(false, (StatusIndicator){0}) && writes == before + 1);
    DigitalOutputs_GetStatus(&s);
    assert(s.last_ack_us == (uint64_t)fake_time_us);
    fake_time_us += (int64_t)OUTPUT_ACK_TIMEOUT_MS * 1000;
    DigitalOutputs_GetStatus(&s);
    assert(!s.confirmed_valid && !s.write_ack_valid && !s.vfd_acknowledged);
    before = writes;
    assert(DigitalOutputs_Set(false, (StatusIndicator){0}) && writes == before + 1);
    for (unsigned transition = 0; transition < 20; transition++)
    {
        assert(DigitalOutputs_Set(true, (StatusIndicator){0}));
        DigitalOutputs_GetStatus(&s);
        assert(s.confirmed_valid && s.write_ack_valid &&
               s.vfd_requested == (SAFETY_IO_COMMISSIONED != 0) &&
               s.vfd_acknowledged == s.vfd_requested);
        assert(DigitalOutputs_Set(false, (StatusIndicator){0}));
        DigitalOutputs_GetStatus(&s);
        assert(s.confirmed_valid && s.write_ack_valid && !s.vfd_requested && !s.vfd_acknowledged);
    }
    assert(DigitalOutputs_Set(true, (StatusIndicator){0}));
    fake_time_us += (int64_t)OUTPUT_ACK_HEARTBEAT_MS * 1000;
    fail_write = writes + 1;
    assert(!DigitalOutputs_Set(true, (StatusIndicator){0}));
    DigitalOutputs_GetStatus(&s);
    assert(!s.confirmed_valid && !s.write_ack_valid && !s.vfd_acknowledged);
    assert(s.last_unhealthy_event.reason == OUTPUT_I2C_FAILURE &&
           s.last_unhealthy_event.requested_image == s.requested_image &&
           !s.last_unhealthy_event.ack_valid);
    fail_write = 0;
    assert(DigitalOutputs_Set(false, (StatusIndicator){0}));
    DigitalOutputs_GetStatus(&s);
    assert(s.confirmed_valid && !s.vfd_requested && !s.vfd_acknowledged &&
           !vfd_on(s.confirmed_image));
    test_writer_lock_timeout();
    // Failing direction setup never publishes initialized/confirmed outputs.
    fail_write = writes + 2;
    assert(!DigitalOutputs_Init());
    DigitalOutputs_GetStatus(&s);
    assert(!s.initialized && !s.confirmed_valid && s.write_errors == 1 &&
           !DigitalOutputs_Set(true, (StatusIndicator){0}));
    assert(entered == exited && entered > 20);
    puts("PASS pin uniqueness, inactive output startup, DO1-only authorization, unassigned "
         "DO2-DO4, serialized requests, initialization/write failures, bounded writer lock");
    return 0;
}
