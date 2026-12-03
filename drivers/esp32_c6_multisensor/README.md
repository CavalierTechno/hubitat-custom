# XIAO ESP32-C6 Multi-Sensor (LD2410 + SHT31 + BH1750) — Hubitat Zigbee

Capteur multi-capteurs Zigbee local basé sur un **Seeed Studio XIAO ESP32-C6**, avec :

* un radar mmWave **HLK-LD2410** (présence) ;
* un capteur de température et d'humidité **SHT31** (I2C) ;
* un capteur de luminosité **BH1750** (I2C).

Le projet contient aussi une variante **LD2410 seul** et un **pilote Hubitat** qui expose deux présences : `presence`, la présence brute, et `presenceDelayed`, une présence temporisée.

Le module est alimenté sur secteur et rejoint le réseau en **routeur Zigbee**, ce qui renforce le maillage.

## Contenu du dépôt

* `firmware/esp32-c6-1-sensor-ld2410/esp32-c6-1-sensor-ld2410.ino` — LD2410 seul (endpoint `1`, cluster `0x0406`).
* `firmware/esp32-c6-3-sensors-ld2410-sht31-bh1750/esp32-c6-3-sensors-ld2410-sht31-bh1750.ino` — 3 capteurs :

  | Endpoint | Cluster | Capteur |
  |---|---|---|
  | `1` | `0x0406` Occupancy | LD2410 |
  | `2` | `0x0402` Temperature | SHT31 |
  | `2` | `0x0405` Humidity | SHT31 |
  | `3` | `0x0400` Illuminance | BH1750 |
* `ESP32C6MultiSensor.groovy` — pilote Hubitat. Il gère `presence`, `presenceDelayed` (délai de 1 à 60 min), `temperature`, `humidity` et `illuminance`, avec `configure()` (bind et rapports) et `refresh()`.

## Câblage (XIAO ESP32-C6)

* **HLK-LD2410 (UART1, 256000 bauds)**
  * `VCC` -> `5V`. Le LD2410 doit être alimenté en 5 V : en 3,3 V, il est instable ou ne démarre pas. Ses lignes UART restent en 3,3 V.
  * `GND` -> `GND`
  * `TX` du LD2410 -> `D7` (`GPIO17`)
  * `RX` du LD2410 -> `D6` (`GPIO16`)
* **SHT31 + BH1750 (I2C)**
  * `SDA` -> `D4` (`GPIO22`), `SCL` -> `D5` (`GPIO23`)
  * `VCC` -> `3V3`, `GND` -> `GND`
  * Adresses : SHT31 `0x44` (ADDR à GND), BH1750 `0x23` (ADDR à GND)
* **Bouton BOOT (`GPIO9`)** : un **appui long de 3 s** réinitialise le Zigbee (reset usine) et relance l'appairage.

## Compilation (Arduino IDE, core esp32 3.3.x)

1. Carte : **XIAO_ESP32C6**.
2. **Tools -> Zigbee Mode** : `Zigbee ZCZR (coordinator/router)`.
3. **Tools -> Partition Scheme** : `Zigbee ZCZR 4MB with spiffs`.
4. **Tools -> USB CDC On Boot** : `Enabled`. Sinon, `Serial` passe sur l'UART0, dont les broches GPIO16/17 sont celles du radar.
5. **Erase All Flash Before Sketch Upload** : `Disabled` en usage normal. Mets-le à `Enabled` uniquement pour repartir de zéro.

> Sur la branche `master` d'arduino-esp32 (future 3.4), l'API change : on appelle `Zigbee.role(ZIGBEE_ROUTER)`, puis `Zigbee.begin()`.

## Installation dans Hubitat

Nom du pilote dans Hubitat : **XIAO ESP32-C6 Multi-Capteur Zigbee (LD2410 + SHT31 + BH1750)** (namespace `custom`).


1. Installe le pilote avec **Hubitat Package Manager** (paquet « Benoit Hubitat Custom Suite »), ou à la main : **Drivers Code -> New Driver**, colle `ESP32C6MultiSensor.groovy`, puis clique sur **Save**.
2. **Devices -> Add Device -> Zigbee**, puis alimente le module. Le fingerprint sélectionne le pilote automatiquement.
3. Si le pilote a été assigné à la main, clique sur **Configure**. C'est indispensable : sans *bind*, le module n'envoie aucun rapport à Hubitat.
4. Règle `presenceInactivityDelay` (1 à 60 min, `10` par défaut), puis clique sur **Save Preferences**.
