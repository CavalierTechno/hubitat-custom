# hubitat-custom

Applications et pilotes Hubitat maison, installables avec Hubitat Package Manager (`packageManifest.json`).

### 2. Drivers
* **Virtual Text Device (`VirtualTextDevice.groovy`)** : 
  * **Rôle** : Appareil virtuel léger et indispensable servant de passerelle de texte pour recevoir des webhooks externes (provenant de caméras, sonnettes ou systèmes tiers) via **Maker API**.
  * **Fonctionnement** : Il expose un attribut texte standard et une commande `setText` permettant d'injecter dynamiquement un mot-clé (ex: `avant_personne`, `sonnette`) pour déclencher vos automatisations sans multiplier les interrupteurs virtuels.
* **ESP32-C6 Multi-Sensor (`drivers/esp32_c6_multisensor/`)** :
  * **Rôle** : Pilote Zigbee pour un capteur maison XIAO ESP32-C6 avec radar LD2410, SHT31 et BH1750. Le dossier contient aussi les deux firmwares Arduino (LD2410 seul ou 3 capteurs).
  * **Fonctionnement** : `presence` brute, `presenceDelayed` temporisée (1 à 60 min), `temperature`, `humidity` et `illuminance`. Voir le [README du pilote](drivers/esp32_c6_multisensor/README.md).
