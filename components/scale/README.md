# Bluetooth-Waage

NimBLE-Central für Waagen von Acaia (alt, neu, Pyxis), Bookoo, Decent (auch Half Decent und EspressiScale), WeighMyBru und Felicita.

- `src/protocol.*`: Namen, UUIDs, Befehle, Dekoder. Ohne ESP-IDF.
- `src/session.*`: Ablauf, Zeitgrenzen, Wiederanlauf. Ohne ESP-IDF.
- `src/scale.cpp`: NimBLE-Anbindung. Läuft in der NimBLE-Host-Task auf Core 0, Takt 50 ms.

Protokolle portiert aus AcaiaArduinoBLE von Tate Mazer und Pio Baettig (MIT, Lizenztext in `src/protocol.cpp`).

## Benutzung

`begin()` einmal nach `nvs_flash_init()` aufrufen. Es startet den Bluetooth-Controller und dauert dabei kurz; alle anderen Aufrufe kehren sofort zurück.
`setPreferred("")` nach einer gemerkten Adresse trennt die Verbindung und übergeht diese Waage 30 s lang, damit eine neue gefunden werden kann.
Befehle ohne bestehende Verbindung werden verworfen, nicht nachgeholt.
`setActive(false)` trennt sofort. Nur ein wartender Timerstopp geht vorher noch hinaus, höchstens 500 ms lang.

## Nötige sdkconfig-Einträge

```
CONFIG_BT_ENABLED=y
CONFIG_BT_NIMBLE_ENABLED=y
CONFIG_BTDM_CTRL_MODE_BLE_ONLY=y
CONFIG_BTDM_CTRL_BLE_MAX_CONN=1
CONFIG_BTDM_CTRL_PINNED_TO_CORE_0=y
CONFIG_BT_NIMBLE_PINNED_TO_CORE_0=y
CONFIG_BT_NIMBLE_ROLE_CENTRAL=y
CONFIG_BT_NIMBLE_ROLE_OBSERVER=y
CONFIG_BT_NIMBLE_ROLE_PERIPHERAL=y   # GATT-Server: beantwortet Anfragen der Waage
CONFIG_BT_NIMBLE_ROLE_BROADCASTER=n
CONFIG_BT_NIMBLE_SECURITY_ENABLE=n
CONFIG_BT_NIMBLE_HS_PVCY=n
CONFIG_BT_NIMBLE_MAX_CONNECTIONS=1
CONFIG_BT_NIMBLE_MAX_CCCDS=1
CONFIG_BT_NIMBLE_50_FEATURE_SUPPORT=n
CONFIG_BT_NIMBLE_LOG_LEVEL_WARNING=y
CONFIG_BT_NIMBLE_MSYS_1_BLOCK_COUNT=8
CONFIG_BT_NIMBLE_MSYS_2_BLOCK_COUNT=8
CONFIG_BT_NIMBLE_TRANSPORT_ACL_FROM_LL_COUNT=10
CONFIG_BT_NIMBLE_TRANSPORT_EVT_COUNT=16
CONFIG_ESP_COEX_SW_COEXIST_ENABLE=y
```

WLAN muss mit `WIFI_PS_MIN_MODEM` (Standard) laufen. `WIFI_PS_NONE` ist zusammen mit Bluetooth nicht zulässig.

## Tests

```
g++ -std=c++20 -Wall -Wextra -Icomponents/scale/src test/scale/test_scale.cpp components/scale/src/protocol.cpp components/scale/src/session.cpp -static -o scale_test && ./scale_test
```
