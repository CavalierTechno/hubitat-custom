// XIAO ESP32-C6 — HLK-LD2410 + SHT31 + BH1750 -> Zigbee (routeur) -> Hubitat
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
#include <Wire.h>
#include <math.h>
#include "Zigbee.h"

// ---------- Broches (XIAO ESP32-C6) ----------
#define RADAR_RX_PIN D7        // <- TX du LD2410 (GPIO17)
#define RADAR_TX_PIN D6        // -> RX du LD2410 (GPIO16)
#define I2C_SDA_PIN D4         // GPIO22
#define I2C_SCL_PIN D5         // GPIO23
#define BOOT_BTN_PIN BOOT_PIN  // GPIO9

// ---------- I2C ----------
#define SHT31_ADDR 0x44
#define BH1750_ADDR 0x23

// ---------- Endpoints Zigbee ----------
#define EP_OCCUPANCY 1
#define EP_TEMP_HUM 2
#define EP_ILLUMINANCE 3

// ---------- Temporisations ----------
static const unsigned long ENV_READ_INTERVAL_MS = 30000;        // lecture capteurs + mise a jour des attributs
static const unsigned long HEARTBEAT_INTERVAL_MS = 300000;      // rapport force (5 min) meme sans changement
static const unsigned long FACTORY_RESET_HOLD_MS = 3000;        // appui long BOOT
static const unsigned long RADAR_SILENCE_WARN_MS = 15000;

HardwareSerial RadarSerial(1);
ZigbeeOccupancySensor zbOccupancy = ZigbeeOccupancySensor(EP_OCCUPANCY);
ZigbeeTempSensor zbTempSensor = ZigbeeTempSensor(EP_TEMP_HUM);
ZigbeeIlluminanceSensor zbLuxSensor = ZigbeeIlluminanceSensor(EP_ILLUMINANCE);

static const uint8_t LD2410_HEADER[4] = {0xF4, 0xF3, 0xF2, 0xF1};
static const uint8_t LD2410_FOOTER[4] = {0xF8, 0xF7, 0xF6, 0xF5};

uint8_t radarBuf[64];
size_t radarIdx = 0;

bool presenceState = false;
bool hasInitialPresence = false;
bool sht31Ready = false;
bool bh1750Ready = false;
bool zigbeeWasConnected = false;
bool envHasValues = false;

unsigned long lastEnvReadMs = 0;
unsigned long lastHeartbeatMs = 0;
unsigned long lastRadarFrameMs = 0;
unsigned long lastRadarWarnMs = 0;
unsigned long buttonDownSinceMs = 0;

// ============================================================
// Zigbee
// ============================================================

void reportPresence() {
  if (!Zigbee.connected()) {
    return;  // sera renvoye a la connexion
  }
  zbOccupancy.setOccupancy(presenceState);
  zbOccupancy.report();
  Serial.printf("[ZIGBEE] Presence -> %s\n", presenceState ? "present" : "not present");
}

void reportEnvironment() {
  if (!Zigbee.connected() || !envHasValues) {
    return;
  }
  if (sht31Ready) {
    zbTempSensor.report();  // temperature + humidite
  }
  if (bh1750Ready) {
    zbLuxSensor.report();
  }
}

// ============================================================
// LD2410
// ============================================================

void parseLd2410Frame(const uint8_t *frame, size_t len) {
  // F4F3F2F1 | len(2, LE) | type | 0xAA | etat cible | ... | 0x55 | 0x00 | F8F7F6F5
  if (len < 11) {
    return;
  }
  uint16_t payloadLen = (uint16_t)frame[4] | ((uint16_t)frame[5] << 8);
  if (payloadLen < 3 || (size_t)(payloadLen + 10) != len) {
    return;
  }
  // 0x01 = mode ingenierie, 0x02 = mode basique ; l'etat cible est au meme offset dans les deux
  if ((frame[6] != 0x01 && frame[6] != 0x02) || frame[7] != 0xAA) {
    return;
  }

  lastRadarFrameMs = millis();
  uint8_t targetState = frame[8];  // 0 aucune, 1 mouvement, 2 stationnaire, 3 les deux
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

    // Synchronisation sur l'en-tete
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
        radarIdx = 0;  // longueur incoherente : on resynchronise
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

// ============================================================
// SHT31
// ============================================================

static uint8_t sht31Crc(const uint8_t *data, size_t len) {
  uint8_t crc = 0xFF;
  for (size_t i = 0; i < len; i++) {
    crc ^= data[i];
    for (uint8_t bit = 0; bit < 8; bit++) {
      crc = (crc & 0x80) ? (uint8_t)((crc << 1) ^ 0x31) : (uint8_t)(crc << 1);
    }
  }
  return crc;
}

bool initSht31() {
  Wire.beginTransmission(SHT31_ADDR);
  Wire.write(0x30);  // Soft reset
  Wire.write(0xA2);
  bool ok = (Wire.endTransmission() == 0);
  delay(2);
  return ok;
}

bool readSht31(float &tempC, float &humPct) {
  Wire.beginTransmission(SHT31_ADDR);
  Wire.write(0x24);  // Mesure unique, haute repetabilite, sans clock stretching
  Wire.write(0x00);
  if (Wire.endTransmission() != 0) {
    return false;
  }

  delay(20);  // conversion ~15 ms max

  if (Wire.requestFrom((uint8_t)SHT31_ADDR, (uint8_t)6) != 6) {
    return false;
  }
  uint8_t data[6];
  for (int i = 0; i < 6; i++) {
    data[i] = (uint8_t)Wire.read();
  }
  if (sht31Crc(&data[0], 2) != data[2] || sht31Crc(&data[3], 2) != data[5]) {
    Serial.println("[SHT31] CRC invalide");
    return false;
  }

  uint16_t rawTemp = ((uint16_t)data[0] << 8) | data[1];
  uint16_t rawHum = ((uint16_t)data[3] << 8) | data[4];

  tempC = -45.0f + 175.0f * ((float)rawTemp / 65535.0f);
  humPct = constrain(100.0f * ((float)rawHum / 65535.0f), 0.0f, 100.0f);
  return true;
}

// ============================================================
// BH1750
// ============================================================

bool initBh1750() {
  Wire.beginTransmission(BH1750_ADDR);
  Wire.write(0x01);  // Power On
  if (Wire.endTransmission() != 0) {
    return false;
  }
  Wire.beginTransmission(BH1750_ADDR);
  Wire.write(0x10);  // Continu haute resolution (1 lx, ~120 ms)
  return (Wire.endTransmission() == 0);
}

bool readBh1750(float &lux) {
  if (Wire.requestFrom((uint8_t)BH1750_ADDR, (uint8_t)2) != 2) {
    return false;
  }
  // Deux lectures separees : l'ordre d'evaluation de "read() << 8 | read()" n'est pas garanti en C++
  uint8_t hi = (uint8_t)Wire.read();
  uint8_t lo = (uint8_t)Wire.read();
  lux = (float)(((uint16_t)hi << 8) | lo) / 1.2f;
  return true;
}

// ZCL 0x0400 : MeasuredValue = 10000 * log10(lux) + 1 (0 = trop faible pour mesurer)
uint16_t luxToZcl(float lux) {
  if (lux < 1.0f) {
    return 0;
  }
  double v = 10000.0 * log10((double)lux) + 1.0;
  if (v > 65534.0) v = 65534.0;
  return (uint16_t)lround(v);
}

// ============================================================
// Lecture periodique
// ============================================================

void pollEnvironmentalSensors() {
  // Nouvelle tentative si un capteur etait absent au demarrage (cable mal branche, etc.)
  if (!sht31Ready) sht31Ready = initSht31();
  if (!bh1750Ready) bh1750Ready = initBh1750();

  if (sht31Ready) {
    float tempC = 0.0f, humPct = 0.0f;
    if (readSht31(tempC, humPct)) {
      zbTempSensor.setTemperature(tempC);
      zbTempSensor.setHumidity(humPct);
      envHasValues = true;
      Serial.printf("[SHT31] Temp=%.2f C | Hum=%.1f %%\n", tempC, humPct);
    } else {
      Serial.println("[SHT31] Erreur de lecture I2C");
      sht31Ready = false;
    }
  }

  if (bh1750Ready) {
    float lux = 0.0f;
    if (readBh1750(lux)) {
      uint16_t zbLux = luxToZcl(lux);
      zbLuxSensor.setIlluminance(zbLux);
      envHasValues = true;
      Serial.printf("[BH1750] Lux=%.0f lx (ZCL=%u)\n", lux, zbLux);
    } else {
      Serial.println("[BH1750] Erreur de lecture I2C");
      bh1750Ready = false;
    }
  }
}

// ============================================================
// Bouton BOOT : appui long = reset usine Zigbee
// ============================================================

void handleFactoryResetButton() {
  if (digitalRead(BOOT_BTN_PIN) == LOW) {
    if (buttonDownSinceMs == 0) {
      buttonDownSinceMs = millis();
    } else if (millis() - buttonDownSinceMs >= FACTORY_RESET_HOLD_MS) {
      Serial.println("[ZIGBEE] Reset usine (appui long BOOT)...");
      delay(200);
      Zigbee.factoryReset();  // redemarre
    }
  } else {
    buttonDownSinceMs = 0;
  }
}

// ============================================================

void setup() {
  Serial.begin(115200);
  delay(200);

  pinMode(BOOT_BTN_PIN, INPUT_PULLUP);

  // 256000 bauds = ~25 octets/ms : le tampon par defaut (256) deborde pendant une lecture I2C
  RadarSerial.setRxBufferSize(1024);
  RadarSerial.begin(256000, SERIAL_8N1, RADAR_RX_PIN, RADAR_TX_PIN);

  Wire.begin(I2C_SDA_PIN, I2C_SCL_PIN, 100000);
  sht31Ready = initSht31();
  bh1750Ready = initBh1750();
  Serial.printf("[CAPTEURS] SHT31=%s | BH1750=%s\n", sht31Ready ? "OK" : "ABSENT/ERR", bh1750Ready ? "OK" : "ABSENT/ERR");

  // --- Endpoint 1 : occupation ---
  zbOccupancy.setManufacturerAndModel("SeeedStudio", "XIAO-ESP32C6-MultiSensor");
  zbOccupancy.setPowerSource(ZB_POWER_SOURCE_MAINS);

  // --- Endpoint 2 : temperature + humidite ---
  zbTempSensor.setManufacturerAndModel("SeeedStudio", "XIAO-ESP32C6-MultiSensor");
  zbTempSensor.setMinMaxValue(-40.0f, 125.0f);
  zbTempSensor.setTolerance(0.3f);
  zbTempSensor.addHumiditySensor(0.0f, 100.0f, 2.0f);  // ajoute le cluster 0x0405 sur l'endpoint 2

  // --- Endpoint 3 : luminosite ---
  zbLuxSensor.setManufacturerAndModel("SeeedStudio", "XIAO-ESP32C6-MultiSensor");
  zbLuxSensor.setMinMaxValue(0, 50000);  // 0 a ~100 000 lx
  zbLuxSensor.setTolerance(1);

  Zigbee.addEndpoint(&zbOccupancy);
  Zigbee.addEndpoint(&zbTempSensor);
  Zigbee.addEndpoint(&zbLuxSensor);

  Serial.println("[ZIGBEE] Demarrage en mode routeur...");
  if (!Zigbee.begin(ZIGBEE_ROUTER)) {
    Serial.println("[ZIGBEE] ERREUR : demarrage impossible, redemarrage...");
    delay(1000);
    ESP.restart();
  }

  pollEnvironmentalSensors();
  lastEnvReadMs = millis();
}

void loop() {
  readRadarStream();
  handleFactoryResetButton();

  unsigned long now = millis();

  // Connexion (ou reconnexion) au reseau : on pousse l'etat courant
  bool connected = Zigbee.connected();
  if (connected && !zigbeeWasConnected) {
    Serial.println("[ZIGBEE] Connecte au reseau");
    if (hasInitialPresence) reportPresence();
    reportEnvironment();
    lastHeartbeatMs = now;
  } else if (!connected && zigbeeWasConnected) {
    Serial.println("[ZIGBEE] Deconnecte, en attente de reconnexion...");
  }
  zigbeeWasConnected = connected;

  if (now - lastEnvReadMs >= ENV_READ_INTERVAL_MS) {
    lastEnvReadMs = now;
    pollEnvironmentalSensors();  // met a jour les attributs ; la pile envoie les rapports configures par Hubitat
  }

  if (connected && now - lastHeartbeatMs >= HEARTBEAT_INTERVAL_MS) {
    lastHeartbeatMs = now;
    if (hasInitialPresence) reportPresence();
    reportEnvironment();
  }

  if (now - lastRadarFrameMs > RADAR_SILENCE_WARN_MS && now - lastRadarWarnMs > RADAR_SILENCE_WARN_MS) {
    lastRadarWarnMs = now;
    Serial.println("[LD2410] Aucune trame radar depuis 15 s (verifier 5V, RX/TX, 256000 bauds)");
  }

  delay(2);
}
