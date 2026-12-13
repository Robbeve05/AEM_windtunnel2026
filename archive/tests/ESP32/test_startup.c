/*
 * test_startup.c
 * Verifies creation order and real task readiness paths without hardware.
 * Author: R.E. van Eekelen
 */
#include "../../../ESP32/src/ApplicationTasks.c"
#include "../../../ESP32/src/InputHandlerTask.c"
#include "../../../ESP32/src/SensorTask.c"
#include "../../../ESP32/src/TaskQueues.c"
#include <assert.h>
#include <setjmp.h>
#include <stdio.h>
#include <string.h>

static Queue queues[8];
static EventBits_t groups[4];
static unsigned queue_count, group_count, task_count, watchdog_calls;
static unsigned hardware_stage;
static bool output_ok = true, sensor_init_ok = true;
static unsigned sensor_failures_remaining;
static bool calibration_initialized;
static bool retry_output;
static bool lose_ack;
static unsigned ack_loss_passes, output_writes;
static unsigned recovery_passes;
static jmp_buf task_finished;

/* Synthetic values only; host tests cannot measure the ESP32 heap. */
size_t heap_caps_get_free_size(unsigned caps) {
  (void)caps;
  return 65536;
}
size_t heap_caps_get_largest_free_block(unsigned caps) {
  (void)caps;
  return 32768;
}

void SafetyIO_Init(void) {
  assert(hardware_stage == 0);
  hardware_stage = 1;
}
bool I2CBus_Init(void) {
  assert(hardware_stage == 1);
  hardware_stage = 2;
  return output_ok;
}
/* P3-02: every queue and the STOP_REQUEST group come from static storage. */
QueueHandle_t xQueueCreateStatic(unsigned length, unsigned size,
                                 uint8_t *storage, StaticQueue_t *buffer) {
  assert(hardware_stage == 2 && queue_count < 8 && task_count == 0);
  assert(length == (queue_count == 2 ? TASK_QUEUE_COMMANDS_LENGTH
                                     : TASK_QUEUE_LATEST_VALUE_LENGTH));
  assert(length == (queue_count == 2 ? 16u : 1u) && storage != NULL &&
         buffer != NULL);
  Queue *q = &queues[queue_count++];
  q->size = size;
  return q;
}
QueueHandle_t xQueueCreate(unsigned length, unsigned size) {
  (void)length;
  (void)size;
  assert(!"queues are statically allocated");
  return NULL;
}
EventGroupHandle_t xEventGroupCreateStatic(StaticEventGroup_t *buffer) {
  assert(buffer != NULL && queue_count == 8 && group_count == 0 &&
         task_count == 0);
  return &groups[group_count++];
}
EventGroupHandle_t xEventGroupCreate(void) {
  assert(queue_count == 8 && group_count >= 1 && group_count < 4 &&
         task_count == 0);
  return &groups[group_count++];
}
BaseType_t xTaskCreatePinnedToCore(void (*task)(void *), const char *name,
                                   unsigned stack, void *argument,
                                   unsigned priority, TaskHandle_t *handle,
                                   int core) {
  assert(queue_count == 8 && group_count == 4 && task_count < 9 &&
         argument == NULL);
  assert(calibration_initialized);
  assert(commands && pitot_samples && pressure_taps && motor_requests &&
         motor_status && telemetry && safety_status && pi_heartbeat);
  assert(events && handle_ButtonEventGroup && handle_ThreadEventGroup &&
         handle_SystemEventGroup);
  const unsigned stacks[] = {3072, 4096, 4096,
                             6144, 8192, HEARTBEAT_STACK_BYTES,
                             8192, 3072, 4096},
                 priorities[] = {5, 3, 6, 4, 2, 1, 1, 1, 1};
  const int cores[] = {0, 0, 1, 1, 0, 0, 0, 0, 0};
  void (*tasks[])(void *) = {
      InputHandlerTask, SensorTask,          ModbusTask,
      ControlTask,      PiCommunicationTask, HeartbeatTask,
      OtaUpdateTask,    OtaMarkValidTask,    FaultDiagnosticsTask};
  const char *names[] = {"InputHandler", "SensorTask",      "ModbusTask",
                         "ControlTask",  "PiCommunication", "Heartbeat",
                         "OTA",          "OTAValid",        "FaultDiagnostics"};
  assert(stack == stacks[task_count] && priority == priorities[task_count] &&
         core == cores[task_count]);
  assert(task == tasks[task_count] && strcmp(name, names[task_count]) == 0);
  if (handle)
    *handle = (void *)1;
  task_count++;
  return pdPASS;
}
void FaultDiagnosticsTask(void *p) { (void)p; }
void HeartbeatTask(void *p) { (void)p; }
void OtaUpdateTask(void *p) { (void)p; }
void OtaMarkValidTask(void *p) { (void)p; }
uint32_t ulTaskNotifyTake(int clear, TickType_t wait) {
  (void)clear;
  (void)wait;
  static unsigned calls;
  if (++calls % 2 == 0)
    longjmp(task_finished, 1);
  return 1;
}
void ModbusTask(void *argument) { (void)argument; }
void ControlTask(void *argument) { (void)argument; }
void PiCommunicationTask(void *argument) { (void)argument; }
TickType_t xTaskGetTickCount(void) { return 100; }
int esp_task_wdt_add(void *argument) {
  (void)argument;
  return ESP_OK;
}
int esp_task_wdt_reset(void) {
  watchdog_calls++;
  return ESP_OK;
}
void vTaskDelayUntil(TickType_t *wake, TickType_t period) {
  (void)wake;
  assert(period == 10 || period == SENSOR_PERIOD_MS);
  if (retry_output && recovery_passes++ == 0) {
    output_ok = true;
    return;
  }
  /* After a successful pass, the next DO write is not acknowledged. */
  if (lose_ack && ack_loss_passes++ == 0) {
    output_ok = false;
    return;
  }
  longjmp(task_finished, 1);
}
int xQueuePeek(QueueHandle_t q, void *data, TickType_t wait) {
  assert(wait == 0);
  if (!q->count)
    return pdFALSE;
  memcpy(data, q->data, q->size);
  return pdTRUE;
}
int xQueueOverwrite(QueueHandle_t q, const void *data) {
  memcpy(q->data, data, q->size);
  q->count = 1;
  return pdTRUE;
}
EventBits_t xEventGroupSetBits(EventGroupHandle_t group, EventBits_t bits) {
  return *group |= bits;
}
SafetySnapshot SafetyIO_Read(void) { return (SafetySnapshot){.tick_ms = 100}; }
bool SafetyIO_Inhibited(void) { return true; }
void vTaskDelay(TickType_t ticks) { (void)ticks; }
void DigitalOutputs_GetStatus(DigitalOutputStatus *s) {
  *s = (DigitalOutputStatus){.initialized = true};
}
bool DigitalOutputs_Set(bool enabled, StatusIndicator indicators) {
  assert(!enabled); /* DO1 de-energise image is still requested. */
  (void)indicators;
  output_writes++;
  return output_ok;
}
void SafetyIO_PublishButtonEvents(const SafetySnapshot *current,
                                  const SafetySnapshot *previous) {
  (void)previous;
  SafetySnapshot published;
  assert(xQueuePeek(safety_status, &published, 0));
  assert(published.tick_ms == current->tick_ms);
}
bool PressureSensors_Init(void) {
  if (sensor_failures_remaining) {
    sensor_failures_remaining--;
    return false;
  }
  return sensor_init_ok;
}
bool FanCalibration_Init(void) {
  assert(hardware_stage == 2 && task_count == 0);
  calibration_initialized = true;
  return false;
}
bool PressureSensors_PitotStep(PitotSample *s) {
  *s = (PitotSample){.valid = false};
  return true;
}
bool PressureSensors_TapsStep(PressureTapSample *s) {
  *s = (PressureTapSample){.sequence = 1, .taps_valid = 1};
  return true;
}

int main(void) {
  assert(!TaskQueues_Verify());
  StartApplicationTasks();
  assert(TaskQueues_Verify());
  assert(task_count == 9 && *handle_ThreadEventGroup == 0);
  const unsigned sizes[] = {sizeof(SafetySnapshot),    sizeof(PiHeartbeat),
                            sizeof(PiCommand),         sizeof(PitotSample),
                            sizeof(PressureTapSample), sizeof(MotorRequest),
                            sizeof(MotorStatus),       sizeof(Telemetry)};
  for (unsigned i = 0; i < 8; i++)
    assert(queues[i].size == sizes[i]);
  if (!setjmp(task_finished))
    InputHandlerTask(NULL);
  assert((*handle_ThreadEventGroup & EVT_INPUT_TASK_READY) &&
         watchdog_calls == 1);
  *handle_ThreadEventGroup = 0;
  output_ok = false;
  if (!setjmp(task_finished))
    InputHandlerTask(NULL);
  assert(!(*handle_ThreadEventGroup & EVT_INPUT_TASK_READY));
  retry_output = true;
  recovery_passes = 0;
  if (!setjmp(task_finished))
    InputHandlerTask(NULL);
  assert((*handle_ThreadEventGroup & EVT_INPUT_TASK_READY) && output_ok);
  retry_output = false;
  /* Owner decision 2026-12-09: with OUTPUT_ACK_INTERLOCK_ENABLED 0 a missing
   * DO ACK after initialization keeps the safety snapshot healthy (no 0303);
   * with 1 it marks it unhealthy. The DO write is attempted either way. */
  lose_ack = true;
  output_writes = 0;
  if (!setjmp(task_finished))
    InputHandlerTask(NULL);
  SafetySnapshot after_ack_loss;
  assert(xQueuePeek(safety_status, &after_ack_loss, 0));
  assert(output_writes == 2 && !output_ok);
  assert(after_ack_loss.outputs_ok == !OUTPUT_ACK_INTERLOCK_ENABLED);
  lose_ack = false;
  output_ok = true;
  if (!setjmp(task_finished))
    SensorTask(NULL);
  assert(*handle_ThreadEventGroup & EVT_SENSOR_TASK_READY);
  PressureTapSample taps;
  assert(xQueuePeek(pressure_taps, &taps, 0) && taps.sequence == 1);
  assert(!pitot_samples->count); /* SensorTask never publishes Pitot. */
  assert(*handle_SystemEventGroup & EVT_SENSOR_UPDATED);
  puts("PASS queue/event creation before tasks; unchanged scheduling; "
       "successful local "
       "initialization only");
  puts("PASS readiness independent of sensor calibration and physical health; "
       "failed init "
       "remains inhibited");
  printf("PASS missing DO ACK after init: outputs_ok=%d "
         "(OUTPUT_ACK_INTERLOCK_ENABLED=%d), "
         "DO write still attempted\n",
         (int)!OUTPUT_ACK_INTERLOCK_ENABLED, (int)OUTPUT_ACK_INTERLOCK_ENABLED);
  return 0;
}
