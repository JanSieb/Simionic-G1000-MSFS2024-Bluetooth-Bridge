/*
  SHB1000 BLE emulator for the MSFS Bluetooth bridge.

  Arduino IDE: install "esp32 by Espressif Systems", version 3.3.7, select a
  BLE-capable ESP32 board, and upload this sketch. ESP32-S2 has no BLE.
  Open Serial Monitor at 115200 baud with "Newline" or "Both NL & CR".
  The built-in ESP32 BLE library is used; no other library is needed.

  ESP32-S3 onboard RGB LED: GPIO48 by default. Some ESP32-S3-DevKitC-1
  revisions use GPIO38 instead; change RGB_LED_GPIO below if needed.
  Disconnect other hardware from the chosen GPIO before using it.

  Commands:
    help                       Show commands
    status                     Show connection and subscription state
    send 9C                    Send one hexadecimal byte
    press 9C 9D 100            Send press, then release after 100 ms
    press 4E 4F 1200           Test a long press
    burst 44 5 100             Send five encoder events, 100 ms apart
    combo                      Send VS + FLC and their releases
    cancel                     Cancel a running timed sequence
    disconnect                 Disconnect; advertising resumes automatically

  Bytes are hexadecimal; counts and times are decimal milliseconds. The
  emulator reports notifications submitted to the BLE stack, not delivery to
  the bridge. See ESP32_SHB1000_EMULATOR_SPEC.md for the test procedure.
*/

#include <Arduino.h>
#include <BLEDevice.h>
#include <BLEServer.h>
#include <BLEUtils.h>
#include <esp_mac.h>
#include <atomic>
#include <ctype.h>
#include <stdlib.h>
#include <string.h>

#if defined(CONFIG_BLUEDROID_ENABLED)
#include <BLE2902.h>
#endif

#if !defined(CONFIG_BLUEDROID_ENABLED) && !defined(CONFIG_NIMBLE_ENABLED)
#error "This sketch requires a BLE-capable ESP32 with the ESP32 BLE library enabled."
#endif

static const char *SERVICE_UUID = "c8ad063d-cc77-4d98-997f-dc796450b209";
static const char *CHARACTERISTIC_UUID = "f62a9f56-f29e-48a8-a317-47ee37a58999";

#if defined(CONFIG_IDF_TARGET_ESP32S3)
static const uint8_t RGB_LED_GPIO = 48;  // Use 38 for ESP32-S3-DevKitC-1 v1.1.
static std::atomic<int> pendingLedBrightness(-1);
#endif

static BLEServer *server = nullptr;
static BLECharacteristic *characteristic = nullptr;
static BLEAdvertising *advertising = nullptr;
#if defined(CONFIG_BLUEDROID_ENABLED)
static BLE2902 *cccd = nullptr;
static std::atomic<int> gattsInterface(ESP_GATT_IF_NONE);

static void onGattServerEvent(esp_gatts_cb_event_t event, esp_gatt_if_t interfaceId,
                              esp_ble_gatts_cb_param_t *param) {
  if (event == ESP_GATTS_REG_EVT && param->reg.status == ESP_GATT_OK) {
    gattsInterface.store(interfaceId);
  }
}
#endif
static String deviceName;
static std::atomic<bool> connected(false);
static std::atomic<bool> subscribed(false);
static std::atomic<uint32_t> connectionGeneration(0);

enum class SequenceKind { None, Press, Burst, Combo };
static bool beginSequence(SequenceKind kind, uint8_t first, uint8_t second,
                          uint16_t count, uint32_t interval);
struct Sequence {
  SequenceKind kind = SequenceKind::None;
  uint8_t first = 0;
  uint8_t second = 0;
  uint16_t remaining = 0;
  uint8_t step = 0;
  uint32_t interval = 0;
  uint32_t due = 0;
  uint32_t generation = 0;
};
static Sequence sequence;

static void logPrefix() {
  Serial.printf("[%lu ms] ", static_cast<unsigned long>(millis()));
}

class ServerCallbacks : public BLEServerCallbacks {
  void onConnect(BLEServer *) override {
    subscribed.store(false);
    connected.store(true);
    connectionGeneration.fetch_add(1);
#if defined(CONFIG_BLUEDROID_ENABLED)
    const uint8_t disabled[] = {0, 0};
    cccd->setValue(disabled, sizeof(disabled));
#endif
    logPrefix();
    Serial.println("Connected; waiting for notification subscription.");
  }

  void onDisconnect(BLEServer *) override {
    connected.store(false);
    subscribed.store(false);
    connectionGeneration.fetch_add(1);
    logPrefix();
    Serial.println("Disconnected; advertising will restart.");
  }
};

class CharacteristicCallbacks : public BLECharacteristicCallbacks {
  void onWrite(BLECharacteristic *c) override {
    const String value = c->getValue();
    logPrefix();
    Serial.printf("Brightness write, length=%u, bytes=", static_cast<unsigned>(value.length()));
    for (size_t i = 0; i < value.length(); ++i) {
      Serial.printf("%s%02X", i ? " " : "", static_cast<uint8_t>(value[i]));
    }
    if (value.length() != 1) {
      Serial.print(" [ERROR: expected one byte]");
    } else if (static_cast<uint8_t>(value[0]) == 0x04) {
      Serial.print(" [raw default; brightness meaning unknown]");
    }
    Serial.println();

#if defined(CONFIG_IDF_TARGET_ESP32S3)
    if (value.length() == 1) {
      switch (static_cast<uint8_t>(value[0])) {
        case 0x00: pendingLedBrightness.store(32); break;
        case 0x10: pendingLedBrightness.store(24); break;
        case 0x20: pendingLedBrightness.store(16); break;
        case 0x30: pendingLedBrightness.store(8); break;
        case 0x40: pendingLedBrightness.store(0); break;
        default: break;
      }
    }
#endif
  }

  void onStatus(BLECharacteristic *, Status status, uint32_t code) override {
    if (status != SUCCESS_NOTIFY) {
      logPrefix();
      Serial.printf("BLE notification error: status=%d code=%lu\n",
                    static_cast<int>(status), static_cast<unsigned long>(code));
    }
  }

#if defined(CONFIG_NIMBLE_ENABLED)
  void onSubscribe(BLECharacteristic *, ble_gap_conn_desc *, uint16_t value) override {
    const bool enabled = (value & 1) != 0;
    subscribed.store(enabled && connected.load());
    logPrefix();
    Serial.printf("Notifications %s (CCCD=0x%04X).\n",
                  enabled ? "enabled" : "disabled", value);
  }
#endif
};

#if defined(CONFIG_BLUEDROID_ENABLED)
class CccdCallbacks : public BLEDescriptorCallbacks {
  void onWrite(BLEDescriptor *descriptor) override {
    const size_t length = descriptor->getLength();
    const uint8_t *value = descriptor->getValue();
    const bool enabled = length == 2 && (value[0] & 1) != 0;
    subscribed.store(enabled && connected.load());
    logPrefix();
    if (length != 2) {
      Serial.printf("ERROR: invalid CCCD length %u; notifications disabled.\n",
                    static_cast<unsigned>(length));
    } else {
      Serial.printf("Notifications %s (CCCD=0x%02X%02X).\n",
                    enabled ? "enabled" : "disabled", value[1], value[0]);
    }
  }
};
#endif

static bool sendByte(uint8_t value) {
  if (!connected.load() || !subscribed.load()) {
    logPrefix();
    Serial.printf("ERROR: 0x%02X not sent: disconnected or not subscribed.\n", value);
    return false;
  }

  // Send the byte directly so incoming brightness writes cannot overwrite it.
#if defined(CONFIG_BLUEDROID_ENABLED)
  const int interfaceId = gattsInterface.load();
  if (interfaceId == ESP_GATT_IF_NONE) {
    logPrefix();
    Serial.println("ERROR: GATT server interface is unavailable; event not sent.");
    return false;
  }
  const int result = esp_ble_gatts_send_indicate(
      static_cast<esp_gatt_if_t>(interfaceId), server->getConnId(), characteristic->getHandle(), 1, &value, false);
#else
  os_mbuf *buffer = ble_hs_mbuf_from_flat(&value, 1);
  if (!buffer) {
    logPrefix();
    Serial.printf("ERROR: 0x%02X not sent: BLE buffer allocation failed.\n", value);
    return false;
  }
  const int result = ble_gatts_notify_custom(server->getConnId(), characteristic->getHandle(), buffer);
#endif
  logPrefix();
  if (result == 0) {
    Serial.printf("Notification submitted: 0x%02X (delivery not confirmed).\n", value);
    return true;
  }
  Serial.printf("ERROR: notification 0x%02X not submitted (BLE error=%d).\n", value, result);
  return false;
}

static bool parseHexByte(const char *text, uint8_t &result) {
  if (!text || strlen(text) != 2 || !isxdigit(static_cast<unsigned char>(text[0])) ||
      !isxdigit(static_cast<unsigned char>(text[1]))) {
    return false;
  }
  result = static_cast<uint8_t>(strtoul(text, nullptr, 16));
  return true;
}

static bool parseDecimal(const char *text, uint32_t minValue, uint32_t maxValue, uint32_t &result) {
  if (!text || !*text) return false;
  uint32_t value = 0;
  for (const char *p = text; *p; ++p) {
    if (*p < '0' || *p > '9') return false;
    const uint32_t digit = static_cast<uint32_t>(*p - '0');
    if (value > (maxValue - digit) / 10) return false;
    value = value * 10 + digit;
  }
  if (value < minValue || value > maxValue) return false;
  result = value;
  return true;
}

static void printHelp() {
  Serial.println("Commands: help | status | send XX | press XX YY MS | burst XX COUNT MS | combo | cancel | disconnect");
  Serial.println("XX/YY: exactly two hex digits; COUNT: 1..100; MS: 20..60000.");
}

static void printStatus() {
  logPrefix();
  Serial.printf("Name=%s address=%s connected=%s subscribed=%s sequence=%s\n",
                deviceName.c_str(), BLEDevice::getAddress().toString().c_str(),
                connected.load() ? "yes" : "no", subscribed.load() ? "yes" : "no",
                sequence.kind == SequenceKind::None ? "idle" : "running");
}

static void cancelSequence(const char *reason) {
  if (sequence.kind != SequenceKind::None) {
    sequence.kind = SequenceKind::None;
    logPrefix();
    Serial.printf("Sequence cancelled: %s. A pending release was not sent.\n", reason);
  }
}

static bool beginSequence(SequenceKind kind, uint8_t first, uint8_t second,
                          uint16_t count, uint32_t interval) {
  if (sequence.kind != SequenceKind::None) {
    Serial.println("ERROR: sequence already running; use cancel first.");
    return false;
  }
  const uint32_t generation = connectionGeneration.load();
  if (!sendByte(first)) return false;
  if (generation != connectionGeneration.load()) {
    Serial.println("ERROR: connection changed; remaining events not scheduled.");
    return false;
  }
  if (kind == SequenceKind::Burst && count == 1) return true;
  sequence.kind = kind;
  sequence.first = first;
  sequence.second = second;
  sequence.remaining = count - 1;
  sequence.step = 1;
  sequence.interval = interval;
  sequence.due = millis() + interval;
  sequence.generation = generation;
  return true;
}

static void runSequence() {
  if (sequence.kind == SequenceKind::None) return;
  if (sequence.generation != connectionGeneration.load() ||
      !connected.load() || !subscribed.load()) {
    cancelSequence("connection or subscription lost");
    return;
  }
  if (static_cast<int32_t>(millis() - sequence.due) < 0) return;

  uint8_t value = sequence.first;
  if (sequence.kind == SequenceKind::Press) {
    value = sequence.second;
  } else if (sequence.kind == SequenceKind::Combo) {
    const uint8_t events[] = {0x5E, 0x5A, 0x5F, 0x5B};
    value = events[sequence.step];
  }
  if (!sendByte(value)) {
    cancelSequence("notification failed");
    return;
  }
  if (sequence.kind == SequenceKind::Press) {
    sequence.kind = SequenceKind::None;
  } else if (sequence.kind == SequenceKind::Burst) {
    if (--sequence.remaining == 0) sequence.kind = SequenceKind::None;
  } else {
    if (++sequence.step == 4) sequence.kind = SequenceKind::None;
  }
  sequence.due = millis() + sequence.interval;
}

static void handleCommand(char *line) {
  char *args[6] = {};
  size_t count = 0;
  char *context = nullptr;
  for (char *token = strtok_r(line, " \t", &context); token; token = strtok_r(nullptr, " \t", &context)) {
    if (count == 6) {
      Serial.println("ERROR: too many arguments.");
      return;
    }
    args[count++] = token;
  }
  if (count == 0) return;
  for (char *p = args[0]; *p; ++p) *p = static_cast<char>(tolower(static_cast<unsigned char>(*p)));

  uint8_t first, second;
  uint32_t number, interval;
  if (!strcmp(args[0], "help") && count == 1) {
    printHelp();
  } else if (!strcmp(args[0], "status") && count == 1) {
    printStatus();
  } else if (!strcmp(args[0], "cancel") && count == 1) {
    if (sequence.kind == SequenceKind::None) Serial.println("No sequence is running.");
    else cancelSequence("user request");
  } else if (!strcmp(args[0], "disconnect") && count == 1) {
    if (!connected.load()) {
      Serial.println("ERROR: no client connected.");
    } else {
      cancelSequence("disconnect requested");
      logPrefix();
      Serial.println("Requesting disconnect.");
#if defined(CONFIG_BLUEDROID_ENABLED)
      const int interfaceId = gattsInterface.load();
      const int result = interfaceId == ESP_GATT_IF_NONE ? -1 :
          esp_ble_gatts_close(static_cast<esp_gatt_if_t>(interfaceId), server->getConnId());
#else
      const int result = server->disconnect(server->getConnId());
#endif
      if (result != 0) Serial.printf("ERROR: disconnect request failed (BLE error=%d).\n", result);
    }
  } else if (!strcmp(args[0], "send") && count == 2 && parseHexByte(args[1], first)) {
    if (sequence.kind != SequenceKind::None) Serial.println("ERROR: sequence running; cancel it first.");
    else sendByte(first);
  } else if (!strcmp(args[0], "press") && count == 4 && parseHexByte(args[1], first) &&
             parseHexByte(args[2], second) && parseDecimal(args[3], 20, 60000, interval)) {
    beginSequence(SequenceKind::Press, first, second, 2, interval);
  } else if (!strcmp(args[0], "burst") && count == 4 && parseHexByte(args[1], first) &&
             parseDecimal(args[2], 1, 100, number) && parseDecimal(args[3], 20, 60000, interval)) {
    beginSequence(SequenceKind::Burst, first, 0, static_cast<uint16_t>(number), interval);
  } else if (!strcmp(args[0], "combo") && count == 1) {
    beginSequence(SequenceKind::Combo, 0x5E, 0, 4, 70);
  } else {
    Serial.println("ERROR: unknown command or invalid arguments.");
    printHelp();
  }
}

static void readSerial() {
  static char line[128];
  static size_t length = 0;
  static bool overflow = false;
  while (Serial.available()) {
    const char c = static_cast<char>(Serial.read());
    if (c == '\r' || c == '\n') {
      if (overflow) Serial.println("ERROR: command too long.");
      else if (length) {
        line[length] = '\0';
        handleCommand(line);
      }
      length = 0;
      overflow = false;
    } else if (!overflow) {
      if (length < sizeof(line) - 1) line[length++] = c;
      else overflow = true;
    }
  }
}

void setup() {
  Serial.begin(115200);
  delay(1000);
#if defined(CONFIG_IDF_TARGET_ESP32S3)
  rgbLedWrite(RGB_LED_GPIO, 0, 0, 0);
  Serial.printf("Onboard RGB LED: GPIO%u (change RGB_LED_GPIO if necessary).\n", RGB_LED_GPIO);
#endif
  uint8_t mac[6];
  if (esp_read_mac(mac, ESP_MAC_BT) != ESP_OK) {
    Serial.println("FATAL: could not read Bluetooth MAC address.");
    return;
  }
  char name[24];
  snprintf(name, sizeof(name), "SHB1000-EMU-%02X%02X%02X%02X", mac[2], mac[3], mac[4], mac[5]);
  deviceName = name;

  if (!BLEDevice::init(deviceName)) {
    Serial.println("FATAL: BLE initialization failed.");
    return;
  }
#if defined(CONFIG_BLUEDROID_ENABLED)
  BLEDevice::setCustomGattsHandler(onGattServerEvent);
#endif
  server = BLEDevice::createServer();
  if (!server) {
    Serial.println("FATAL: could not create BLE server.");
    return;
  }
  server->setCallbacks(new ServerCallbacks());
  server->advertiseOnDisconnect(true);

  BLEService *service = server->createService(SERVICE_UUID);
  if (!service) {
    Serial.println("FATAL: could not create BLE service.");
    return;
  }
  characteristic = service->createCharacteristic(
      CHARACTERISTIC_UUID, BLECharacteristic::PROPERTY_WRITE | BLECharacteristic::PROPERTY_NOTIFY);
  if (!characteristic) {
    Serial.println("FATAL: could not create BLE characteristic.");
    return;
  }
  characteristic->setCallbacks(new CharacteristicCallbacks());
#if defined(CONFIG_BLUEDROID_ENABLED)
  cccd = new BLE2902();
  cccd->setCallbacks(new CccdCallbacks());
  characteristic->addDescriptor(cccd);
#endif
  service->start();

  advertising = BLEDevice::getAdvertising();
  if (!advertising) {
    Serial.println("FATAL: could not obtain BLE advertising object.");
    return;
  }
  // Keep the full name in the advertisement; the bridge discovers the UUID
  // after connecting, so the 128-bit service UUID need not fit in the packet.
  advertising->setScanResponse(false);
  Serial.printf("Name: %s\nBLE address: %s\nService: %s\nCharacteristic: %s\n",
                deviceName.c_str(), BLEDevice::getAddress().toString().c_str(),
                SERVICE_UUID, CHARACTERISTIC_UUID);
  if (!advertising->start()) {
    Serial.println("FATAL: could not start BLE advertising.");
    return;
  }
  logPrefix();
  Serial.println("Advertising. Use 'help' for serial commands.");
}

void loop() {
#if defined(CONFIG_IDF_TARGET_ESP32S3)
  const int brightness = pendingLedBrightness.exchange(-1);
  if (brightness >= 0) {
    rgbLedWrite(RGB_LED_GPIO, brightness, brightness, brightness);
  }
#endif
  readSerial();
  runSequence();
  delay(1);
}
