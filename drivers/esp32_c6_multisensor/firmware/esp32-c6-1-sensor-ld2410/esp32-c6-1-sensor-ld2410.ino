// XIAO ESP32-C6 — HLK-LD2410 seul -> Zigbee (routeur) -> Hubitat
// Teste contre l'API Zigbee d'arduino-esp32 3.3.x.
//
// Arduino IDE :
//   Carte              : XIAO_ESP32C6
//   Zigbee Mode        : Zigbee ZCZR (coordinator/router)
//   Partition Scheme   : Zigbee ZCZR 4MB with spiffs
//   USB CDC On Boot    : Enabled  (sinon Serial = UART0 sur GPIO16/17, en conflit avec le radar)

#ifndef ZIGBEE_MODE_ZCZR
#error "Selectionne 'Zigbee ZCZR (coordinator/router)' dans Outils -> Zigbee Mode"
#endif

#include <Arduino.h>
#include <HardwareSerial.h>
#include "Zigbee.h"

#define RADAR_RX_PIN D7        // <- TX du LD2410 (GPIO17)
#define RADAR_TX_PIN D6        // -> RX du LD2410 (GPIO16)
#define BOOT_BTN_PIN BOOT_PIN  // GPIO9

#define EP_OCCUPANCY 1

static const unsigned long HEARTBEAT_INTERVAL_MS = 300000;
static const unsigned long FACTORY_RESET_HOLD_MS = 3000;
static const unsigned long RADAR_SILENCE_WARN_MS = 15000;

HardwareSerial RadarSerial(1);
ZigbeeOccupancySensor zbOccupancy = ZigbeeOccupancySensor(EP_OCCUPANCY);

static const uint8_t LD2410_HEADER[4] = {0xF4, 0xF3, 0xF2, 0xF1};
static const uint8_t LD2410_FOOTER[4] = {0xF8, 0xF7, 0xF6, 0xF5};

uint8_t radarBuf[64];
size_t radarIdx = 0;

bool presenceState = false;
bool hasInitialPresence = false;
bool zigbeeWasConnected = false;

unsigned long lastHeartbeatMs = 0;
unsigned long lastRadarFrameMs = 0;
unsigned long lastRadarWarnMs = 0;
unsigned long buttonDownSinceMs = 0;

void reportPresence() {
  if (!Zigbee.connected()) {
    return;
  }
  zbOccupancy.setOccupancy(presenceState);
  zbOccupancy.report();
  Serial.printf("[ZIGBEE] Presence -> %s\n", presenceState ? "present" : "not present");
}

void parseLd2410Frame(const uint8_t *frame, size_t len) {
  if (len < 11) {
    return;
  }
  uint16_t payloadLen = (uint16_t)frame[4] | ((uint16_t)frame[5] << 8);
  if (payloadLen < 3 || (size_t)(payloadLen + 10) != len) {
    return;
  }
  if ((frame[6] != 0x01 && frame[6] != 0x02) || frame[7] != 0xAA) {
    return;
  }

  lastRadarFrameMs = millis();
  uint8_t targetState = frame[8];
  bool detected = (targetState != 0);

  if (!hasInitialPresence || detected != presenceState) {
    hasInitialPresence = true;
    presenceState = detected;
    Serial.printf("[LD2410] Cible=%u -> %s\n", targetState, detected ? "Presence detectee" : "Zone libre");
    reportPresence();
  }
}

void readRadarStream() {
  while (RadarSerial.available() > 0) {
    uint8_t b = (uint8_t)RadarSerial.read();

    if (radarIdx < 4) {
      if (b == LD2410_HEADER[radarIdx]) {
        radarBuf[radarIdx++] = b;
      } else if (b == LD2410_HEADER[0]) {
        radarBuf[0] = b;
        radarIdx = 1;
      } else {
        radarIdx = 0;
      }
      continue;
    }

    if (radarIdx >= sizeof(radarBuf)) {
      radarIdx = 0;
      continue;
    }
    radarBuf[radarIdx++] = b;

    if (radarIdx >= 6) {
      uint16_t payloadLen = (uint16_t)radarBuf[4] | ((uint16_t)radarBuf[5] << 8);
      size_t expectedTotalLen = (size_t)payloadLen + 10;
      if (expectedTotalLen > sizeof(radarBuf)) {
        radarIdx = 0;
        continue;
      }
      if (radarIdx == expectedTotalLen) {
        if (memcmp(&radarBuf[expectedTotalLen - 4], LD2410_FOOTER, 4) == 0) {
          parseLd2410Frame(radarBuf, expectedTotalLen);
        }
        radarIdx = 0;
      }
    }
  }
}

void handleFactoryResetButton() {
  if (digitalRead(BOOT_BTN_PIN) == LOW) {
    if (buttonDownSinceMs == 0) {
      buttonDownSinceMs = millis();
    } else if (millis() - buttonDownSinceMs >= FACTORY_RESET_HOLD_MS) {
      Serial.println("[ZIGBEE] Reset usine (appui long BOOT)...");
      delay(200);
      Zigbee.factoryReset();
    }
  } else {
    buttonDownSinceMs = 0;
  }
}

void setup() {
  Serial.begin(115200);
  delay(200);

  pinMode(BOOT_BTN_PIN, INPUT_PULLUP);

  RadarSerial.setRxBufferSize(1024);
  RadarSerial.begin(256000, SERIAL_8N1, RADAR_RX_PIN, RADAR_TX_PIN);
  Serial.println("[INIT] UART1 LD2410 a 256000 bauds (RX=D7, TX=D6)");

  zbOccupancy.setManufacturerAndModel("SeeedStudio", "XIAO-ESP32C6-LD2410");
  zbOccupancy.setPowerSource(ZB_POWER_SOURCE_MAINS);
  Zigbee.addEndpoint(&zbOccupancy);

  Serial.println("[ZIGBEE] Demarrage en mode routeur...");
  if (!Zigbee.begin(ZIGBEE_ROUTER)) {
    Serial.println("[ZIGBEE] ERREUR : demarrage impossible, redemarrage...");
    delay(1000);
    ESP.restart();
  }
}

void loop() {
  readRadarStream();
  handleFactoryResetButton();

  unsigned long now = millis();

  bool connected = Zigbee.connected();
  if (connected && !zigbeeWasConnected) {
    Serial.println("[ZIGBEE] Connecte au reseau");
    if (hasInitialPresence) reportPresence();
    lastHeartbeatMs = now;
  } else if (!connected && zigbeeWasConnected) {
    Serial.println("[ZIGBEE] Deconnecte, en attente de reconnexion...");
  }
  zigbeeWasConnected = connected;

  if (connected && hasInitialPresence && now - lastHeartbeatMs >= HEARTBEAT_INTERVAL_MS) {
    lastHeartbeatMs = now;
    reportPresence();
  }

  if (now - lastRadarFrameMs > RADAR_SILENCE_WARN_MS && now - lastRadarWarnMs > RADAR_SILENCE_WARN_MS) {
    lastRadarWarnMs = now;
    Serial.println("[LD2410] Aucune trame radar depuis 15 s (verifier 5V, RX/TX, 256000 bauds)");
  }

  delay(2);
}
