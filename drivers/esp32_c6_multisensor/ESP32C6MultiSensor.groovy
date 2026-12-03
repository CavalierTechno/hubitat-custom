/*
 * XIAO ESP32-C6 Multi-Capteur Zigbee (LD2410 + SHT31 + BH1750) — pilote Hubitat
 * Fonctionne aussi avec la variante LD2410 seul (modele XIAO-ESP32C6-LD2410).
 *
 * Endpoints : 0x01 Occupancy (0x0406) | 0x02 Temperature (0x0402) + Humidite (0x0405) | 0x03 Luminosite (0x0400)
 */

import groovy.transform.Field

@Field static final Integer EP_OCC = 0x01
@Field static final Integer EP_TH = 0x02
@Field static final Integer EP_LUX = 0x03

metadata {
    definition(name: "XIAO ESP32-C6 Multi-Capteur Zigbee (LD2410 + SHT31 + BH1750)", namespace: "custom", author: "Benoit Tremblay") {
        capability "PresenceSensor"
        capability "IlluminanceMeasurement"
        capability "TemperatureMeasurement"
        capability "RelativeHumidityMeasurement"
        capability "Configuration"
        capability "Refresh"
        capability "Sensor"

        // presence, illuminance, temperature et humidity sont deja declares par les capabilities
        attribute "presenceDelayed", "enum", ["present", "not present"]

        command "forcePresent"
        command "forceNotPresent"
        command "resetPresenceDelayed"

        fingerprint profileId: "0104", endpointId: "01", inClusters: "0000,0003,0406", outClusters: "",
                    manufacturer: "SeeedStudio", model: "XIAO-ESP32C6-MultiSensor", deviceJoinName: "ESP32-C6 Multi-Sensor"
        fingerprint profileId: "0104", endpointId: "01", inClusters: "0000,0003,0406", outClusters: "",
                    manufacturer: "SeeedStudio", model: "XIAO-ESP32C6-LD2410", deviceJoinName: "ESP32-C6 LD2410"
    }

    preferences {
        input name: "presenceInactivityDelay", type: "number", title: "Délai d'inactivité presenceDelayed (minutes)",
              description: "Durée d'attente avant de passer presenceDelayed à 'not present' (1 à 60 min, défaut : 10)",
              range: "1..60", defaultValue: 10, required: true
        input name: "tempOffset", type: "decimal", title: "Correction de température", description: "Ajoutée à la lecture (dans l'unité du hub)", defaultValue: 0
        input name: "humOffset", type: "decimal", title: "Correction d'humidité (%)", defaultValue: 0
        input name: "logEnable", type: "bool", title: "Activer les logs de débogage (30 min)", defaultValue: true
        input name: "txtEnable", type: "bool", title: "Activer les logs descriptifs", defaultValue: true
    }
}

// ============================================================
// Cycle de vie
// ============================================================

void installed() {
    logDebug("installed()")
    initialize()
}

void updated() {
    logDebug("updated() — presenceInactivityDelay=${presenceInactivityDelay}")
    unschedule("logsOff")
    if (logEnable) {
        runIn(1800, "logsOff")
    }
    resyncPresenceDelayed(true)
}

void initialize() {
    if (device.currentValue("presence") == null) {
        sendEvent(name: "presence", value: "not present")
    }
    resyncPresenceDelayed(false)
    if (logEnable) {
        runIn(1800, "logsOff")
    }
}

List<String> configure() {
    logInfo("configure() : bind + configuration des rapports")
    List<String> cmds = []
    // Occupation : rapport immédiat à chaque changement, au moins toutes les 10 min
    cmds += zigbee.configureReporting(0x0406, 0x0000, DataType.BITMAP8, 0, 600, null, [destEndpoint: EP_OCC])

    if (hasEnvironmentalSensors()) {
        // Température : 30 s mini, 10 min maxi, delta 0,2 °C (unités 0,01 °C)
        cmds += zigbee.configureReporting(0x0402, 0x0000, DataType.INT16, 30, 600, 20, [destEndpoint: EP_TH])
        // Humidité : 30 s mini, 10 min maxi, delta 1 % (unités 0,01 %)
        cmds += zigbee.configureReporting(0x0405, 0x0000, DataType.UINT16, 30, 600, 100, [destEndpoint: EP_TH])
        // Luminosité : 10 s mini, 10 min maxi, delta 500 en échelle log (~12 %)
        cmds += zigbee.configureReporting(0x0400, 0x0000, DataType.UINT16, 10, 600, 500, [destEndpoint: EP_LUX])
    }
    cmds += refresh()
    return cmds
}

List<String> refresh() {
    logDebug("refresh()")
    List<String> cmds = []
    cmds += zigbee.readAttribute(0x0406, 0x0000, [destEndpoint: EP_OCC])
    if (hasEnvironmentalSensors()) {
        cmds += zigbee.readAttribute(0x0402, 0x0000, [destEndpoint: EP_TH])
        cmds += zigbee.readAttribute(0x0405, 0x0000, [destEndpoint: EP_TH])
        cmds += zigbee.readAttribute(0x0400, 0x0000, [destEndpoint: EP_LUX])
    }
    return cmds
}

private boolean hasEnvironmentalSensors() {
    String model = device.getDataValue("model")
    return model == null || !model.endsWith("LD2410")
}

// ============================================================
// Commandes
// ============================================================

void forcePresent() {
    handleRawPresenceChange(true)
}

void forceNotPresent() {
    handleRawPresenceChange(false)
}

void resetPresenceDelayed() {
    unschedule("expirePresenceDelayed")
    setPresenceDelayedState(device.currentValue("presence") == "present" ? "present" : "not present")
}

// ============================================================
// Parse
// ============================================================

void parse(String description) {
    if (!description) {
        return
    }
    if (!(description.startsWith("read attr -") || description.startsWith("catchall:"))) {
        logDebug("parse() ignoré : ${description}")
        return
    }

    Map descMap = zigbee.parseDescriptionAsMap(description)
    logDebug("parse() descMap=${descMap}")
    if (!descMap) {
        return
    }

    // Attribut principal
    processAttribute(descMap.cluster, descMap.attrId, descMap.value)
    // Attributs supplémentaires dans le même rapport
    descMap.additionalAttrs?.each { Map a ->
        processAttribute(descMap.cluster, a.attrId, a.value)
    }
}

private void processAttribute(String cluster, String attrId, String valueHex) {
    if (cluster == null || attrId == null || valueHex == null) {
        return
    }
    cluster = cluster.toUpperCase()
    attrId = attrId.toUpperCase()
    if (attrId != "0000") {
        return
    }

    switch (cluster) {
        case "0406": // Occupancy Sensing (LD2410)
            Integer occ = zigbee.convertHexToInt(valueHex)
            handleRawPresenceChange((occ & 0x01) != 0)
            break

        case "0402": // Temperature Measurement (SHT31), int16 en 0,01 °C
            Integer rawTemp = zigbee.convertHexToInt(valueHex)
            if (rawTemp == 0x8000) return            // valeur invalide ZCL
            if (rawTemp > 32767) rawTemp -= 65536
            BigDecimal tempC = rawTemp / 100.0
            String unit = location.temperatureScale ?: "C"
            BigDecimal temp = (unit == "F") ? (tempC * 9 / 5 + 32) : tempC
            temp = (temp + ((tempOffset ?: 0) as BigDecimal)).setScale(1, BigDecimal.ROUND_HALF_UP)
            sendEvent(name: "temperature", value: temp, unit: "°${unit}", descriptionText: "${device.displayName} température : ${temp} °${unit}")
            logInfo("Température : ${temp} °${unit}")
            break

        case "0405": // Relative Humidity (SHT31), uint16 en 0,01 %
            Integer rawHum = zigbee.convertHexToInt(valueHex)
            if (rawHum == 0xFFFF) return
            BigDecimal hum = rawHum / 100.0 + ((humOffset ?: 0) as BigDecimal)
            hum = [[hum, 0.0].max(), 100.0].min().setScale(1, BigDecimal.ROUND_HALF_UP)
            sendEvent(name: "humidity", value: hum, unit: "%", descriptionText: "${device.displayName} humidité : ${hum} %")
            logInfo("Humidité : ${hum} %")
            break

        case "0400": // Illuminance Measurement (BH1750), échelle log
            Integer rawLux = zigbee.convertHexToInt(valueHex)
            if (rawLux == 0xFFFF) return
            Integer lux = rawLux > 0 ? Math.round(Math.pow(10, (rawLux - 1) / 10000.0)) as Integer : 0
            sendEvent(name: "illuminance", value: lux, unit: "lx", descriptionText: "${device.displayName} luminosité : ${lux} lx")
            logInfo("Luminosité : ${lux} lx")
            break

        default:
            logDebug("Cluster non géré : ${cluster}, attr : ${attrId}, val : ${valueHex}")
            break
    }
}

// ============================================================
// Présence brute et retardée
// ============================================================

private void handleRawPresenceChange(boolean isDetected) {
    String newRaw = isDetected ? "present" : "not present"
    String previousRaw = device.currentValue("presence")

    if (previousRaw != newRaw) {
        sendEvent(name: "presence", value: newRaw, descriptionText: "${device.displayName} présence brute : ${newRaw}")
        logInfo("Présence brute : ${newRaw}")
    }

    if (isDetected) {
        unschedule("expirePresenceDelayed")
        setPresenceDelayedState("present")
    } else if (previousRaw != "not present") {
        // On ne lance le minuteur QUE sur la transition present -> not present.
        // Sinon, chaque rapport périodique "not present" relancerait le délai et
        // presenceDelayed ne passerait jamais à "not present".
        scheduleExpiry()
    }
}

private void scheduleExpiry() {
    Integer delayMinutes = getValidatedDelayMinutes()
    logDebug("Absence détectée : presenceDelayed expirera dans ${delayMinutes} minute(s)")
    runIn(delayMinutes * 60, "expirePresenceDelayed", [overwrite: true])
}

// Recale presenceDelayed sur l'état brut ; si absent mais encore "present" retardé, relance le délai
private void resyncPresenceDelayed(boolean restartTimer) {
    String raw = device.currentValue("presence")
    String delayed = device.currentValue("presenceDelayed")

    if (raw == "present") {
        unschedule("expirePresenceDelayed")
        setPresenceDelayedState("present")
    } else if (delayed == "present") {
        if (restartTimer) {
            scheduleExpiry()
        }
    } else {
        unschedule("expirePresenceDelayed")
        setPresenceDelayedState("not present")
    }
}

void expirePresenceDelayed() {
    boolean stillPresent = (device.currentValue("presence") == "present")
    logDebug("expirePresenceDelayed() — présence brute : ${stillPresent ? 'present' : 'not present'}")
    setPresenceDelayedState(stillPresent ? "present" : "not present")
}

private void setPresenceDelayedState(String targetState) {
    if (device.currentValue("presenceDelayed") != targetState) {
        sendEvent(name: "presenceDelayed", value: targetState, descriptionText: "${device.displayName} présence retardée : ${targetState}")
        logInfo("Présence retardée (presenceDelayed) : ${targetState}")
    }
}

private Integer getValidatedDelayMinutes() {
    Integer d = (presenceInactivityDelay != null) ? (presenceInactivityDelay as Integer) : 10
    return Math.min(60, Math.max(1, d))
}

// ============================================================
// Logs
// ============================================================

void logsOff() {
    log.warn "Désactivation automatique des logs de débogage pour ${device.displayName}"
    device.updateSetting("logEnable", [value: "false", type: "bool"])
}

private void logDebug(String msg) {
    if (logEnable) {
        log.debug "${device.displayName}: ${msg}"
    }
}

private void logInfo(String msg) {
    if (txtEnable) {
        log.info "${device.displayName}: ${msg}"
    }
}
