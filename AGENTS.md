# Hinweise für KI-Agenten

Aufbau, Regelung und HTTP-API stehen in [docs/ARCHITEKTUR.md](docs/ARCHITEKTUR.md).

## Bookoo-Waage: `CONFIG_BT_NIMBLE_ROLE_PERIPHERAL=y` muss an bleiben

Die Waage fragt nach dem Verbinden nach der Paketgröße. Ohne GATT-Server antwortet NimBLE nicht, und es kommen keine Messwerte.

- **Fehlerbild:** In `/api/info` steht bei `scale` eine steigende Zahl Verbindungen, aber `Pakete 0`, Trenngrund 534. Die Oberfläche zeigt dauernd „sucht“.
- **Der Fehler war am 23.12.2026 schon behoben und kam mit einem späteren Build zurück (bemerkt am 01.01.2027).** Der Code stimmte, aber die erzeugte Datei `sdkconfig.silvia` war älter als der Fix. Sie steht nicht in Git und hat Vorrang vor `sdkconfig.defaults`.

Regeln:

- Einstellungen nur in `sdkconfig.defaults` ändern, nie in `sdkconfig.silvia`.
- `scripts/check_sdkconfig.py` erzeugt eine veraltete `sdkconfig.silvia` beim Bauen neu. `components/scale/src/scale.cpp` bricht den Build ab, wenn die Option fehlt. Beides nicht entfernen.
- Nach jedem Flashen bei eingeschalteter Maschine und Waage prüfen: In `/api/state` steht `"scale":"connected"`, in `/api/info` steigt die Zahl der Pakete.
