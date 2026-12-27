/***************************************************************************//**
 * @file
 * @brief uLogger Bluetooth demo for the ESP32 Arduino core.
 *
 * Sets up uLogger and runs the application from loop(): the single task that
 * logs, moves logs and core dumps to the BLE host, and applies log
 * configuration pushed from uLogger Cloud.
 ******************************************************************************/
#include <Arduino.h>
#include <esp_mac.h>
#include <esp_timer.h>

#include <ulogger.h>

#include "app.h"
#include "ble_transfer.h"
#include "git_config.h"

#if APPLICATION_ID == 12345
#error "APPLICATION_ID has not been configured"
#endif

// The button that generates the demo logs and the crash. BOOT_PIN is the BOOT
// button of the Espressif DevKit boards: GPIO0 on ESP32 and ESP32-S3, GPIO9 on
// ESP32-C3 and ESP32-C6.
#define BUTTON_PIN  BOOT_PIN

// A LED to blink once a second. Leave LED_PIN undefined if the board has none.
#if defined(LED_BUILTIN)
#define LED_PIN     LED_BUILTIN
#elif CONFIG_IDF_TARGET_ESP32
#define LED_PIN     2
#endif

#define DEBOUNCE_MS          20
#define LED_TOGGLE_MS        1000
#define TRANSFER_TICK_MS     2000
#define APP_EVENT_QUEUE_LEN  16
#define EVENT_WAIT_MS        50

static QueueHandle_t app_event_queue;

// ---------------------------------------------------------------------------
// Log config: saved defaults and the time to go back to them
// ---------------------------------------------------------------------------
static ulogger_flags_level_t saved_default_flags_level;
static bool    config_revert_pending;
static int64_t config_revert_time_us;

// ============================================================================
// ULogger Configuration
// ============================================================================

#define PRETRIG_BUF_SIZE 300
// Not zeroed at startup, so it survives the reboot that follows a panic. On the
// next boot uLogger writes the most recent lines still in it to flash, whatever
// their level, as its fault handler does on other chips.
static __NOINIT_ATTR uint8_t pretrigger_buf[PRETRIG_BUF_SIZE];

static char device_serial[13]; // "AABBCCDDEEFF" + null

static uint32_t get_tick_ms(void)
{
  return (uint32_t)millis();
}

// fault_reboot_cb and stack_top_address_cb stay unset: on ESP32 the crash is
// captured and the reboot performed by the core's panic handler (see core_dump.c).
static ulogger_config_t config = {
    .flags_level = {
        .flags = 0xFFFFFFFF,  // Enable all modules initially
        .level = ULOG_ERROR,  // Store errors, plus the pretrigger logs before them
    },
    .pretrigger_log_count = 5,
    .pretrigger_buffer = pretrigger_buf,
    .pretrigger_buffer_size = PRETRIG_BUF_SIZE,

    .get_tick = get_tick_ms,
    .tick_rate_hz = 1000,

    // Crash dump header metadata
    .application_id = APPLICATION_ID,
    .git_hash = GIT_HASH,
    .device_type = ULOGGER_DEVICE_TYPE,
    .device_serial = device_serial,
    .version_string = GIT_VERSION,
};

// ---------------------------------------------------------------------------
// Event posting (Bluetooth task / button interrupt -> loop())
// ---------------------------------------------------------------------------

bool app_post_event(const app_event_t *evt)
{
  return xQueueSend(app_event_queue, evt, 0) == pdTRUE;
}

// Button interrupt -- hand the press to loop()
static void ARDUINO_ISR_ATTR button_isr(void)
{
  const app_event_t evt = {.type = APP_EVT_BUTTON};
  BaseType_t woken = pdFALSE;
  xQueueSendFromISR(app_event_queue, &evt, &woken);
  portYIELD_FROM_ISR(woken);
}

// ---------------------------------------------------------------------------
// Build the config characteristic payload.
//
// Payload layout (mirrors what bluetooth.py expects):
//   Bytes 0-3 : APP_ID (uint32_t little-endian)
//   Bytes 4+  : null-terminated strings in order:
//               device_serial, device_type, git_version, git_hash
// ---------------------------------------------------------------------------
static size_t build_config_payload(uint8_t *buf, size_t buf_size)
{
  size_t pos = 0;

  buf[pos++] = (uint8_t)( APPLICATION_ID        & 0xFFu);
  buf[pos++] = (uint8_t)((APPLICATION_ID >>  8) & 0xFFu);
  buf[pos++] = (uint8_t)((APPLICATION_ID >> 16) & 0xFFu);
  buf[pos++] = (uint8_t)((APPLICATION_ID >> 24) & 0xFFu);

  const char *strings[] = {device_serial, ULOGGER_DEVICE_TYPE, GIT_VERSION, GIT_HASH};
  for (size_t i = 0; i < sizeof(strings) / sizeof(strings[0]); i++) {
    size_t n = strlen(strings[i]) + 1;  // including the null byte
    if (pos + n <= buf_size) {
      memcpy(buf + pos, strings[i], n);
      pos += n;
    }
  }
  return pos;
}

// ---------------------------------------------------------------------------
// Log config pushed from uLogger Cloud through the Python host
// ---------------------------------------------------------------------------
static void apply_log_config(uint8_t level, uint32_t flags, uint32_t timeout_seconds)
{
  log_local("Log config received: level=%u flags=0x%08lX timeout=%lus",
            level, (unsigned long)flags, (unsigned long)timeout_seconds);
  ulogger_flags_level_t new_cfg = {.flags = flags, .level = level};
  ulogger_set_flags_level(&new_cfg);
  config_revert_time_us = esp_timer_get_time() + (int64_t)timeout_seconds * 1000000LL;
  config_revert_pending = true;
}

// ---------------------------------------------------------------------------
// Deliberately crash the firmware to demonstrate uLogger's crash monitoring.
//
// This function recursively calls itself a few times to build up a non-trivial
// call stack, then writes to an invalid memory address (0x00000000) to raise a
// CPU exception.  The panic handler saves a core dump (registers, the stack of
// every task, etc.) to flash and reboots; after the reboot the dump is
// transferred over BLE and published to the uLogger cloud for analysis.
//
// In a real application you would never do this intentionally — this exists
// solely to exercise and showcase the crash monitoring pipeline.
// ---------------------------------------------------------------------------
static unsigned int g_index = 0;
// Read at run time so the compiler cannot see that the write below is invalid.
static volatile uintptr_t g_invalid_address = 0x00000000;

static void test_func_1(void)
{
  unsigned int i = g_index++;
  while (i++ < 3) {
    test_func_1();
  }
  // Trigger the crash by writing to address 0x0
  *(volatile uint32_t *)g_invalid_address = 0xDEADBEEF;
}

// Called from loop() for every falling edge -- confirm the pin is still low
// once the contacts have settled
static void handle_button_event(void)
{
  delay(DEBOUNCE_MS);
  if (digitalRead(BUTTON_PIN) == LOW) {
    ulogger_log(MAIN_MODULE, ULOG_INFO, "button event");
    generate_test_logs();
    test_func_1();
  }
}

static void handle_event(const app_event_t &evt)
{
  switch (evt.type) {
    case APP_EVT_BLE_CONNECTED:
      ble_transfer_on_connection_opened(evt.conn_handle);
      break;

    case APP_EVT_BLE_DISCONNECTED:
      ble_transfer_on_connection_closed();
      break;

    // ACK received from the Python host — delegate to the transfer module.
    case APP_EVT_BLE_ACK:
      ble_transfer_handle_ack(evt.ack_offset);
      break;

    case APP_EVT_BLE_LOG_CONFIG:
      apply_log_config(evt.log_config.level, evt.log_config.flags,
                       evt.log_config.timeout_seconds);
      break;

    case APP_EVT_BUTTON:
      handle_button_event();
      break;
  }
}

void setup()
{
  // printf() in the C files of this sketch writes to the same port.
  Serial.begin(115200);

  app_event_queue = xQueueCreate(APP_EVENT_QUEUE_LEN, sizeof(app_event_t));
  configASSERT(app_event_queue);

  init_local_logging();

  // The Bluetooth address doubles as the device serial number.
  uint8_t address[6];
  ESP_ERROR_CHECK(esp_read_mac(address, ESP_MAC_BT));
  log_local("Bluetooth Address: %02X:%02X:%02X:%02X:%02X:%02X",
            address[0], address[1], address[2], address[3], address[4], address[5]);
  snprintf(device_serial, sizeof(device_serial), "%02X%02X%02X%02X%02X%02X",
           address[0], address[1], address[2], address[3], address[4], address[5]);

  if (!init_flash(&config)) {
    log_local("Log partition \"%s\" not found -- logs will not be stored", ULOGGER_LOG_PARTITION_LABEL);
  }
  ulogger_init(&config);

  // Snapshot defaults before any cloud config can override them
  saved_default_flags_level = config.flags_level;

  // Pick up the core dump the panic handler saved if the previous run crashed.
  core_dump_offer();

  // Populate the config characteristic with device identification
  // so the Python host can read app_id, serial, type and firmware version.
  uint8_t config_payload[128];
  size_t config_len = build_config_payload(config_payload, sizeof(config_payload));
  if (!ble_gatt_init(config_payload, config_len)) {
    log_local("Bluetooth failed to start");
  }

#ifdef LED_PIN
  pinMode(LED_PIN, OUTPUT);
#endif
  // Button pulls low when pressed; interrupt on the falling edge
  pinMode(BUTTON_PIN, INPUT_PULLUP);
  attachInterrupt(digitalPinToInterrupt(BUTTON_PIN), button_isr, FALLING);

  generate_init_logs_local();
}

// The only task that calls into uLogger
void loop()
{
  static uint32_t last_transfer_tick_ms;
  app_event_t evt;

  if (xQueueReceive(app_event_queue, &evt, pdMS_TO_TICKS(EVENT_WAIT_MS)) == pdTRUE) {
    handle_event(evt);
  }

  uint32_t now = millis();

  // Periodic transfer polling
  if (now - last_transfer_tick_ms >= TRANSFER_TICK_MS) {
    last_transfer_tick_ms = now;
    ble_transfer_timer_tick();
  }

  if (config_revert_pending && esp_timer_get_time() >= config_revert_time_us) {
    config_revert_pending = false;
    log_local("Log config timeout expired -- reverting to default");
    ulogger_set_flags_level(&saved_default_flags_level);
  }

#ifdef LED_PIN
  static uint32_t last_led_toggle_ms;
  static bool led_on;

  if (now - last_led_toggle_ms >= LED_TOGGLE_MS) {
    last_led_toggle_ms = now;
    led_on = !led_on;
    digitalWrite(LED_PIN, led_on);
  }
#endif
}
