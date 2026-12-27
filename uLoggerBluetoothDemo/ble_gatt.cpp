/***************************************************************************//**
 * @file
 * @brief uLogger GATT service and advertising on the Arduino BLE library.
 *
 * Service and characteristic UUIDs are the ones bluetooth.py looks for.
 * Callbacks here run on the Bluetooth stack's task, so they only post events
 * to loop() and never call uLogger directly.
 ******************************************************************************/
#include <Arduino.h>
#include <BLE.h>

#include "app.h"

// Advertised name. bluetooth.py finds the device by this name.
#define DEVICE_NAME "uLogger ESP32"

// Largest ATT MTU to agree to; the host asks for more than the default 23 bytes
// so each notification carries a full chunk.
#define PREFERRED_MTU 247

static const BLEUUID ULOGGER_SERVICE_UUID("691fe31f-1a06-4c7c-88c7-0993ec53f40c");
static const BLEUUID LOG_DATA_UUID("1828e769-1420-4363-ab28-04037d9ff755");
static const BLEUUID LOG_ACK_UUID("3828e769-1420-4363-ab28-04037d9ff755");
static const BLEUUID CORE_DUMP_DATA_UUID("15b0fba5-59f9-4f25-bbd4-dd70ba04c6da");
static const BLEUUID CONFIG_UUID("3ad8119d-8f9d-4297-9302-aa56f2283a72");
static const BLEUUID LOG_CONFIG_UUID("5828e769-1420-4363-ab28-04037d9ff755");
static const BLEUUID RSSI_UUID("7828e769-1420-4363-ab28-04037d9ff755");

// One service declaration, two attributes per characteristic and one
// subscription descriptor for each of the three that notify.
#define SERVICE_ATTRIBUTE_COUNT (1 + 6 * 2 + 3)

static BLEServer server;
static BLECharacteristic log_data_chr;
static BLECharacteristic core_dump_data_chr;

// ---------------------------------------------------------------------------
// RSSI of the connection as the device sees it
// ---------------------------------------------------------------------------

// What the Bluetooth stack gives when it has no measurement. A real link never
// measures 0 dBm.
#define RSSI_UNKNOWN 0

#if BLE_BLUEDROID
#include <esp_gap_ble_api.h>

// The Bluedroid stack (classic ESP32) reports RSSI in a later event, so a read
// returns the last measurement and asks for the next one. The first is taken
// when the connection opens.
static volatile int8_t last_rssi;

static void request_rssi(const BLEConnInfo &conn)
{
  esp_bd_addr_t peer;
  conn.getAddress().toEspBdAddr(peer);
  esp_ble_gap_read_rssi(peer);
}

static int on_gap_event(void *event, void *arg)
{
  esp_gap_ble_cb_event_t type = *static_cast<esp_gap_ble_cb_event_t *>(event);
  const esp_ble_gap_cb_param_t *param = static_cast<const esp_ble_gap_cb_param_t *>(arg);

  if (type == ESP_GAP_BLE_READ_RSSI_COMPLETE_EVT) {
    last_rssi = (param->read_rssi_cmpl.status == ESP_BT_STATUS_SUCCESS)
                    ? param->read_rssi_cmpl.rssi
                    : RSSI_UNKNOWN;
  }
  return 0;
}

static int8_t connection_rssi(const BLEConnInfo &conn)
{
  int8_t rssi = last_rssi;
  request_rssi(conn);
  return rssi;
}
#else
static int8_t connection_rssi(const BLEConnInfo &conn)
{
  return conn.getRSSI();
}
#endif

// ---------------------------------------------------------------------------
// Writes from the Python host
// ---------------------------------------------------------------------------

// ACK from the Python host: next expected offset (uint16 little-endian)
static void on_log_ack_write(BLECharacteristic &chr, const BLEConnInfo &conn)
{
  (void)conn;
  size_t len = 0;
  const uint8_t *buf = chr.getValue(&len);

  if (buf != nullptr && len >= 2) {
    app_event_t evt = {};
    evt.type = APP_EVT_BLE_ACK;
    evt.ack_offset = (uint16_t)(buf[0] | (buf[1] << 8));
    app_post_event(&evt);
  }
}

// Log config pushed from the Python host (9-byte binary header)
// Byte 0:   log_level     (uint8)  0=DEBUG 1=INFO 2=WARNING 3=ERROR 4=CRITICAL
// Bytes 1-4: module_flags (uint32 little-endian)
// Bytes 5-8: timeout_secs (uint32 little-endian)
static void on_log_config_write(BLECharacteristic &chr, const BLEConnInfo &conn)
{
  (void)conn;
  size_t len = 0;
  const uint8_t *buf = chr.getValue(&len);

  if (buf != nullptr && len >= 9) {
    app_event_t evt = {};
    evt.type = APP_EVT_BLE_LOG_CONFIG;
    evt.log_config.level = buf[0];
    evt.log_config.flags = (uint32_t)buf[1] | ((uint32_t)buf[2] << 8) |
                           ((uint32_t)buf[3] << 16) | ((uint32_t)buf[4] << 24);
    evt.log_config.timeout_seconds = (uint32_t)buf[5] | ((uint32_t)buf[6] << 8) |
                                     ((uint32_t)buf[7] << 16) | ((uint32_t)buf[8] << 24);
    app_post_event(&evt);
  }
}

// ---------------------------------------------------------------------------
// Notifications (called from loop())
// ---------------------------------------------------------------------------

uint16_t ble_gatt_max_notify_len(uint16_t conn_handle)
{
  uint16_t mtu = server.getPeerMTU(conn_handle);
  return (mtu > 3) ? (uint16_t)(mtu - 3) : 0;   // 3 bytes of ATT notification header
}

bool ble_gatt_notify_log_data(uint16_t conn_handle, const uint8_t *data, uint16_t len)
{
  return (bool)log_data_chr.notify(conn_handle, data, len);
}

bool ble_gatt_notify_core_dump_data(uint16_t conn_handle, const uint8_t *data, uint16_t len)
{
  return (bool)core_dump_data_chr.notify(conn_handle, data, len);
}

// ---------------------------------------------------------------------------
// Service, connection events and advertising
// ---------------------------------------------------------------------------

bool ble_gatt_init(const uint8_t *config_payload, size_t config_len)
{
  if (!BLE.begin(DEVICE_NAME)) {
    return false;
  }
  BLE.setMTU(PREFERRED_MTU);

  server = BLE.createServer();
  if (!server) {
    return false;
  }

  server.onConnect([](BLEServer &srv, const BLEConnInfo &conn) {
    (void)srv;
#if BLE_BLUEDROID
    last_rssi = RSSI_UNKNOWN;
    request_rssi(conn);
#endif
    app_event_t evt = {};
    evt.type = APP_EVT_BLE_CONNECTED;
    evt.conn_handle = conn.getHandle();
    app_post_event(&evt);
  });
  server.onDisconnect([](BLEServer &srv, const BLEConnInfo &conn, uint8_t reason) {
    (void)srv;
    (void)conn;
    (void)reason;
    app_event_t evt = {};
    evt.type = APP_EVT_BLE_DISCONNECTED;
    app_post_event(&evt);
  });
  // Restart advertising after the client has disconnected.
  server.advertiseOnDisconnect(true);

  BLEService service = server.createService(ULOGGER_SERVICE_UUID, SERVICE_ATTRIBUTE_COUNT);
  if (!service) {
    return false;
  }

  log_data_chr = service.createCharacteristic(LOG_DATA_UUID, BLEProperty::Notify, BLEPermission::None);
  BLECharacteristic log_ack_chr = service.createCharacteristic(
      LOG_ACK_UUID, BLEProperty::Write | BLEProperty::WriteNR, BLEPermission::WriteOpen);
  core_dump_data_chr = service.createCharacteristic(CORE_DUMP_DATA_UUID, BLEProperty::Notify, BLEPermission::None);
  BLECharacteristic config_chr = service.createCharacteristic(
      CONFIG_UUID, BLEProperty::Read | BLEProperty::Notify, BLEPermission::ReadOpen);
  BLECharacteristic log_config_chr = service.createCharacteristic(
      LOG_CONFIG_UUID, BLEProperty::Write | BLEProperty::WriteNR, BLEPermission::WriteOpen);
  BLECharacteristic rssi_chr = service.createCharacteristic(RSSI_UUID, BLEProperty::Read, BLEPermission::ReadOpen);
  if (!log_data_chr || !log_ack_chr || !core_dump_data_chr || !config_chr || !log_config_chr || !rssi_chr) {
    return false;
  }

  // Device identification, read by the Python host after it connects.
  config_chr.setValue(config_payload, config_len);

  log_ack_chr.onWrite(on_log_ack_write);
  log_config_chr.onWrite(on_log_config_write);

  // RSSI of this connection as the device sees it: 1 signed byte, in dBm.
  // The Python host reads it once a minute and publishes it as a metric. With
  // no measurement the value is empty, and the host leaves the metric out.
  rssi_chr.onRead([](BLECharacteristic &chr, const BLEConnInfo &conn) {
    int8_t rssi = connection_rssi(conn);
    chr.setValue((const uint8_t *)&rssi, (rssi != RSSI_UNKNOWN) ? sizeof(rssi) : 0);
  });

#if BLE_BLUEDROID
  BLE.setCustomGapHandler(on_gap_event);
#endif

  if (!server.start()) {
    return false;
  }

  // Connectable, general discoverable, 100 ms interval.
  BLEAdvertising advertising = BLE.getAdvertising();
  advertising.setName(DEVICE_NAME);
  advertising.setInterval(100, 100);
  return (bool)advertising.start();
}
