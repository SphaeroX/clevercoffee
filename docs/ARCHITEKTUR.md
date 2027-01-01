# Architektur der Silvia-E-Firmware

Firmware nur für eine Maschine: Rancilio Silvia E im Vollausbau, ESP32 auf der CleverCoffee-Platine.
Framework: ESP-IDF 6.1 über PlatformIO. Kein Arduino.

## Verdrahtung

| Funktion | GPIO | Hinweis |
|---|---|---|
| Heizung (SSR) | 2 | Die originale Heizlampe liegt parallel zur Heizung und leuchtet genau dann, wenn das SSR leitet. |
| Pumpe (Relais) | 27 | Die 230-V-Seite läuft zusätzlich über einen Pol des Brühschalters. |
| Magnetventil (Relais) | 17 | |
| Brühschalter | 34 | externer Pulldown |
| Dampfschalter | 35 | externer Pulldown |
| Netzschalter | 39 | nur falls in der alten Konfiguration aktiv |
| Temperatursensor | 16 | TSIC306 oder DS18B20, oben am Boiler |
| Waage | Bluetooth LE | Acaia und kompatible, siehe unten |
| Display (optional) | SDA 21, SCL 22 | wird beim Start gesucht, sonst ignoriert |

Der Heißwasserschalter ist original verdrahtet. Die Firmware sieht ihn nicht, sondern nur den Temperatureinbruch.
Sicherheitsthermostat (165 °C) und Dampfthermostat (140 °C) bleiben in Reihe zur Heizung und sind Pflicht.

## Schichten

- `components/core`: Regelung und Ablauf, reines C++20 ohne ESP-IDF, ohne Exceptions und RTTI. Läuft auch auf dem PC (`test/host`).
- `components/scale`: Bluetooth-Waage über NimBLE (nur Central-Rolle). Die Protokoll-Dekoder sind frei von ESP-IDF und auf dem PC testbar.
- `src`: Plattform (Sensor, GPIO, NVS, WLAN, Webserver, OTA, Display).
- `web`: eine HTML-Datei samt CSS und JS, gzip-komprimiert in die Firmware eingebettet. Kein Dateisystem-Upload.

## Tasks

- Ausgabe-Timer (10 ms): `Modulator::tick()` → SSR. Totmann: ohne neuen Sollwert nach 1 s aus.
- Regeltask (200 ms, hohe Priorität, Core 1, Task-Watchdog): Sensor → `Machine::step()` → Pumpe, Ventil, Modulator.
- Netzwerk (Core 0): darf die Regelung nie blockieren. Austausch über kurze Mutex-Kopien und eine Befehlsqueue.

## Regelung

1. Aufheizen: volle Leistung, bis `T + dT/dt * coastS` den Sollwert erreicht, dann Übergabe an den PID mit vorbelegter Halteleistung. `coastS` wird aus dem Überschwingen jedes Kaltstarts nachgelernt.
2. Halten: PID mit Sollwert-Gewichtung, gefilterter D-Anteil auf dem Messwert, Anti-Windup, Vorsteuerung aus dem Streckenmodell.
3. Bezug: Leistungsvorsteuerung `brewBoostPct`, I-Anteil eingefroren.
4. Durchwärmen: siehe unten. Die Brühgruppe hat keinen Sensor. `groupC` ist ein Modellwert und wird überall als Schätzung bezeichnet.
5. Autotune: drei kurze Heizimpulse, dazwischen Abkühlen. Der Abstand der Abkühlgeraden vor und nach einem Impuls ergibt die Verstärkung, ihre Steigung die Verluste, der zeitliche Schwerpunkt des Anstiegs die Verzögerung, daraus der PID in Anlehnung an SIMC (`simcGains()`: Tempo `0,65 * Verzögerung + 15 s`, `Kp = 1 / (Verstärkung * Tempo)`, `Ti = 7 * Tempo`, `Td = Verzögerung / 2`). Für diese Maschine kommen so die Standardwerte 6 / 280 / 20 heraus. Dauert etwa 10 bis 15 min.
   - Gemessen wird erst, wenn der Sensor beruhigt ist. An der echten Maschine liegt die Verzögerung bei rund 30 s.
   - Die Silvia E schaltet 30 min nach dem Einschalten ab. War der Boiler beim Einschalten schon fast auf Brühtemperatur (`Thermal::startedWarm`), startet Autotune darum sofort, ohne auf die geschätzte Gruppe zu warten.

### Durchwärmen

Ziel ist die kürzeste Zeit, nach der Boiler **und** Gruppe auf Temperatur sind (`components/core/warmup.cpp`). Die Heizung hat genug Leistung, es bremst der Wärmeübergang vom Boiler in die Gruppe. Zeitoptimal ist darum:

1. `Charge`: volle Leistung bis höchstens 115 °C (`kWarmupMaxC`), dort halten.
2. `Release`: Heizung aus. Der Boiler gibt seinen Überschuss an die Gruppe ab und kühlt dabei auf Brühtemperatur.
3. `Hold`: normale Regelung.

In jedem Schritt rechnet die Firmware voraus, wie warm die Gruppe wäre, wenn sie jetzt losließe. Sobald das reicht, lässt sie los. Ist nur wenig zu tun, passiert das schon vor dem Deckel. Höher als 115 °C bringt kaum noch etwas (in der Simulation 120 °C: eine halbe Minute).

- Die Gruppe gilt als warm, wenn ihr höchstens 2 K (`kGroupReadyK`) bis zu ihrer Ruhetemperatur fehlen. Diese liegt unter der Boilertemperatur, weil die Gruppe Wärme abstrahlt.
- Ist die Gruppentemperatur unbekannt (warmer Boiler ohne gemerkten Stand), wird nicht überheizt.
- Ist der Boiler mehr als 8 K zu heiß, startet der Brühschalter nur ein Spülen, ein Taster eines von höchstens 10 s. Rückspülen startet dann nicht und überheizt auch selbst nie.
- Wird beim Durchwärmen Wasser entnommen und reicht der Überschuss nicht mehr, wird mit voller Leistung nachgeladen. Entschieden wird das erst, wenn sich der Messwert gefangen hat (`Thermal::sensorSettled`): Direkt nach dem kalten Wasser fällt er so steil, dass die Hochrechnung viel zu tief läge.
- `overheat: false` schaltet das Überheizen ab. Der Boiler geht dann direkt auf Brühtemperatur, „Bereit“ wartet weiter auf die Gruppe (kalt gut 35 min in der Simulation).
- Im Betrieb wird erst wieder überheizt, wenn der Gruppe mehr als 6 K fehlen.

Die festen Werte in `components/core/group.cpp`:

| Wert | Größe | Herkunft |
|---|---|---|
| Zeitkonstante | 10 min | Zwei Messreihen mit Fühler an der Gruppe älterer Silvias aus Foren (coffeesnobs.com.au 25366: 74,7 °C nach 16 min, 87,5 °C nach 35 min; kaffee-netz.de 57721), nur als Suchauszug gelesen. Sie ergeben 9,5 bis 10,5 min, am fernsten Punkt 12 bis 14 min. Eine Abschätzung aus Bauteilgewichten käme nur auf etwa 5 min. |
| Abstand zum Boiler in Ruhe | 17 % von (Boiler − Raum) | dieselben Quellen, 0,11 bis 0,25 |
| Wärmekapazität gegen Boiler | 0,6 | aus dem angepassten Modell |

An der Gruppe dieser Silvia E ist noch nichts gemessen. Das Testmodell `realSilvia()` trifft das Autotune vom 23.12.2026 und mit der damaligen Regelung auch den Kaltstart vom 24.12.2026 (Spitze und Zeit). Über die Gruppe sagen beide wenig aus. Liegt ihre Wärmekapazität 20 bis 40 % niedriger oder 25 % höher, ist sie bei „Bereit“ im Test 2 bis 4 K zu warm oder 6 K zu kalt.

Nachmessen: Kaltstart mit einem Fühler an der Gruppe, Werte nach etwa 10, 20, 35 und 60 min.

## Waage

- Gesucht wird nur, wenn die Maschine an ist. Die erste gefundene Waage wird gemerkt, danach verbindet sich die Firmware nur noch mit ihr, bis sie im Webinterface vergessen wird.
- Bezugsstart: Tara (falls aktiv) und Timer. Das Shotgewicht zählt ab dem Ruhewert, auch wenn die Waage das Tara nicht ausführt.
- Stopp nach Gewicht: sobald `shotG + Fluss * lagS` das Ziel erreicht. `lagS` (Nachtropfzeit) steckt Nachtropfen und Verzögerung der Waage zusammen. Eine Zeit statt fester Gramm, weil bei schnellem Fluss mehr nachläuft. Mit `learnLag` wird sie nach jedem Bezug aus dem Endgewicht in kleinen, begrenzten Schritten nachgelernt.
- Sind Zeit- und Gewichtsziel gesetzt, gewinnt das Gewicht. Die Zeit gilt nur, wenn die Waage fehlt.
- Verbindung weg im Bezug: Zeitziel, falls gesetzt, sonst Hochrechnung mit dem letzten gemessenen Fluss. Ohne beides stoppt der Schalter oder die 120-s-Grenze.
- Vorhandenes Gerät: **Bookoo** (Mini oder Ultra, gleiches Grundprotokoll). Dieser Pfad hat Vorrang vor allen anderen Waagen.
- Bookoo laut Hersteller (github.com/BooKooCode/OpenSource): Service `0FFE`, Messwerte `FF11`, Befehle `FF12`. Name beginnt mit `BOOKOO`.
  - Prüfsumme ist das XOR aller vorherigen Bytes. Die alte Bibliothek hatte für Start, Stopp und Reset falsche Prüfsummen (`0A`, `0D`, `0C`).
  - Befehle: Tara `03 0A 01 00 00 08`, Start `03 0A 04 00 00 0D`, Stopp `03 0A 05 00 00 0C`, Reset `03 0A 06 00 00 0F`, Tara und Start zusammen `03 0A 07 00 00 0E` (vom Hersteller empfohlen, setzt den Timer selbst zurück).
  - Messwert, 20 Byte: `03 0B`, Zeit ms (3), Anzeigeeinheit (Ultra: 1 = g, 2 = oz; das Gewicht kommt trotzdem immer in Gramm), Vorzeichen (`2B`/`2D` laut alter Bibliothek), Gewicht x100 (3), Flussvorzeichen, Fluss x100 (2), Akku %, Standby (2), Summer, Glättung, Reserve, Prüfsumme. Falsche Prüfsumme: Paket verwerfen.
  - Andere Pakettypen (`0C`, `0D`, `0F`) ignorieren. Die Acaia-Befehle „Identify“ und „Notification Request“ nicht an Bookoo senden.
- Leerbezüge kommen nicht in die Bezugsliste: alles unter 5 s, mit Waage unter 20 s mit weniger als 1 g, ohne Waage unter 15 s (`kFlushMaxUnweighedS` in `components/core/machine.cpp`). Ausnahme ohne Waage: Der Bezug hat sein Zeitziel erreicht.
- Eine fehlende oder gestörte Waage darf Heizen und Brühen nie blockieren.

## Zielzeit und Mahlgrad

- `goalTime()` in `components/core/types.cpp` rechnet die Zielzeit aus Röstung, Pulvermenge und Zielgewicht. Eine eigene Zielzeit der Bohne hat Vorrang.
- `components/core/grind.cpp` rechnet die Empfehlung. Modell: Der Logarithmus der Extraktionszeit (auf das Zielgewicht umgerechnet) hängt linear vom Mahlgrad ab. Die Steigung gehört zur Mühle und wird über alle Bohnen gelernt, der Abstand gehört zur Bohne und kommt aus ihren letzten Bezügen.
- `Grinder::slope` und `trust` sind der gelernte Stand. Neue Bezüge verschieben ihn nach ihrem Gewicht, Startwert sind 6 % je Schritt. Dreht der Nutzer die Richtung der Skala um, beginnt das Lernen neu. Bei einer neuen Mühle setzt das Webinterface zusätzlich `since` auf die Nummer des letzten Bezugs, ältere zählen dann nicht mehr.
- Solange die Mühle unbekannt ist, geht ein Vorschlag höchstens drei Schritte weit.
- Es zählen nur Bezüge mit Waage, passender Menge und eingetragenem Mahlgrad. Über 4 g/s im Schnitt gilt als Spülen. Ohne Zielgewicht wird auf das Doppelte der Pulvermenge umgerechnet. Ohne Mahlgrad sagt die Empfehlung nur „feiner“ oder „gröber“.
- Das ist kein Messwert für die Extraktionsausbeute. Dafür bräuchte es ein Refraktometer.

## Sicherheit

- Unbestätigte Hardware: Ausgänge bleiben hochohmig. Eine falsche Relais-Polarität würde sonst dauerhaft heizen.
- Sensorwert ungültig: Heizung sofort aus, nach 5 s Fehler `Sensor`.
- DS18B20: Vor jeder Messung schreibt der Treiber eine Marke (`55 2A`) in die Alarmregister und verwirft jede Antwort ohne sie. Sonst gälte der Einschaltwert 85,0 °C nach einem Spannungseinbruch als Messwert.
- Über 145 °C Rohwert: Fehler `OverTemp`. Nur dafür.
- Boiler wird wärmer, obwohl die Heizung aus sein soll: Fehler `HeaterStuck` (Relais klebt). Die Firmware kann dann nicht abschalten, der Netzstecker muss raus.
- `OverTemp` und `HeaterStuck` lassen sich erst unter 130 °C quittieren, `HeaterStuck` außerdem erst, wenn die Temperatur nicht mehr steigt.
- Volle Leistung ohne Temperaturanstieg: Fehler `NoHeat`.
- Volle Leistung länger als 15 min: Fehler `HeatTimeout`.
- Fehler bleiben gespeichert, bis sie quittiert werden. Pumpe pro Bezug höchstens 120 s.
- Nach Absturz oder Watchdog-Reset startet die Maschine im Standby.
- Eine geänderte Verdrahtung wird in einem Schritt geprüft, gespeichert und mit einem Neustart wirksam (siehe `POST /api/settings`). Eine neue Polarität kann so nie unbemerkt gespeichert liegen bleiben.

## Netzwerk

- Ohne Zugangsdaten oder nach drei Minuten ohne WLAN öffnet die Maschine das Netz „Silvia-Setup“. Es schließt, sobald das WLAN wieder steht.
- **Das Passwort dieses Netzes ist öffentlich** (`CleverCoffee`, steht in der README). Ohne Web-Passwort hat dort jeder in Funkreichweite volle Kontrolle, auch über Heizung, Verdrahtung und Firmware. Das ist Absicht, sonst käme man nach einem Routerwechsel nicht mehr an die Maschine. Schutz bietet nur das Web-Passwort (`/api/auth`).
- Der `Host`-Header muss eine IP-Adresse oder der eigene Name sein, allein oder mit `.local`, `.fritz.box`, `.lan`, `.home`, `.home.arpa`, `.internal` oder `.localdomain` (Schutz vor DNS-Rebinding). Bei anderen Router-Domains hilft die IP-Adresse.
- Jede Anfrage hat eine Zeitgrenze: 10 s für JSON, 5 min für ein Update.
- Nach einem Update bestätigt sich die neue Firmware nach 60 s selbst, bei einem gewollten Neustart (Befehl, WLAN, Verdrahtung) sofort. Stürzt sie vorher ab oder fehlt vorher der Strom, startet wieder die alte.

## HTTP-API

Antworten sind JSON. Schreibende Aufrufe brauchen den Header `X-Silvia: 1` (Schutz vor fremden Webseiten) und, falls gesetzt, HTTP Basic Auth.
Fehler: passender Statuscode und `{"error":"Text auf Deutsch"}`.

| Methode | Pfad | Zweck |
|---|---|---|
| GET | `/` | Oberfläche |
| GET | `/ws` | WebSocket, zweimal pro Sekunde das Objekt aus `/api/state` |
| GET | `/api/state` | Live-Zustand |
| GET | `/api/settings` | alle Einstellungen |
| POST | `/api/settings` | Teilobjekt; Arrays (`beans`) werden komplett ersetzt; Antwort = neuer Stand. Geänderte Verdrahtung: siehe unten |
| POST | `/api/cmd` | `{"cmd":"..."}` |
| GET | `/api/history` | `{"dt":2,"temp":[..],"set":[..],"power":[..]}`, ältester Wert zuerst, höchstens 900 |
| GET | `/api/shots` | `{"shots":[{"seq","time","seconds","extract","startC","minC","setC","grams","goal","target","dose","grind","bean"}],"advice":[{"hint","seconds","grind","shots"}]}`, Bezüge neuester zuerst, höchstens 30. `extract` ist die Zeit ohne Präinfusion und Pause, 0 heißt nicht bekannt. `advice` hat einen Eintrag je Bohne, `hint` ist `none`, `check` (seit dem letzten Bezug verstellt), `fits`, `finer` oder `coarser` |
| POST | `/api/shots` | `{"seq":12,"grind":10.5}` berichtigt den Mahlgrad eines Bezugs (0 = unbekannt), Antwort wie GET. Der neueste Bezug wird dabei neu ausgewertet, ohne doppelt zu zählen; 409, wenn es den Bezug nicht mehr gibt. `{"seq":12,"delete":true}` löscht einen Bezug; beim neuesten wird auch das daraus Gelernte zurückgenommen, außer nach einem Neustart |
| GET | `/api/info` | `{"version","idf","uptimeS","heapFree","ip","ssid","rssi","hostname","reset","ap","authEnabled","scale","importNotes":[..]}` |
| GET | `/api/wifi/scan` | `{"networks":[{"ssid","rssi","secure"}]}` |
| POST | `/api/wifi` | `{"ssid","password"}`; die Antwort kommt noch über das alte Netz, danach Neustart |
| POST | `/api/auth` | `{"enabled","username","password"}` |
| POST | `/api/ota` | Rohinhalt von `firmware.bin`; nur in `standby` oder `unconfigured`, sonst 409; danach Neustart |

Befehle: `on`, `off`, `steam_on`, `steam_off`, `backflush_start`, `backflush_stop`, `autotune_start`, `autotune_stop`, `clear_fault`, `clear_shots`, `restart`, `tare`, `scale_forget`.

`/api/state`:

```json
{"state":"ready","fault":"none","phase":"idle","temp":93.1,"raw":93.1,"set":93.0,"brewSet":93.0,
 "group":80.5,"power":8.5,"p":0.1,"i":7.9,"d":0.0,"ff":8.0,"on":true,"ready":true,"eta":-1,
 "shot":0,"scale":"connected","weight":0.0,"shotWeight":0.0,"flow":0.0,"standby":2050,"tuneCycle":0,"tuneCycles":0,"tuneError":0,"backflushCycle":0,"bean":"Meine Bohne","shotSeq":4,"rev":17,"storageOk":true}
```

`state`: `unconfigured standby heating soaking ready brewing flushing steam cooldown backflush autotune fault`.
`fault`: `none sensor overtemp noheat heattimeout heaterstuck`. `scale`: `off searching connecting connected`. `phase`: `idle preinfusion pause extraction done`.

- `temp` und `raw` sind `null`, wenn seit mehr als 5 s oder noch nie ein gültiger Messwert kam.
- `set` ist 0, solange die Maschine aus ist. `brewSet` gilt immer.
- `phase` ist nur dann `done`, wenn der Bezug von selbst geendet hat und der rastende Brühschalter noch an ist, also in `heating`, `soaking`, `ready` oder `cooldown`.
- `rev` ändert sich mit jeder Änderung der Einstellungen, egal woher (andere Seite, gelernter Wert, gemerkte Waage). Bei einem anderen Wert `/api/settings` neu laden. Nur auf Ungleichheit prüfen, der Startwert ist nach jedem Neustart zufällig.
- `storageOk` ist `false`, solange Änderungen nicht im Flash gespeichert werden konnten. Sie gehen dann beim Ausschalten verloren.

`/api/settings`:

```json
{"hw":{"confirmed":true,"sensor":0,"heaterActiveHigh":true,"pumpActiveHigh":true,"valveActiveHigh":true,
  "brew":{"enabled":true,"toggle":true,"normallyClosed":false},"steam":{},"power":{}},
 "beans":[{"name":"Meine Bohne","species":0,"roast":1,"temp":0,"effectiveTemp":93,"preinfuse":0,"pause":0,"target":0,"targetWeight":0,"dose":18,"goal":0,"effectiveGoal":28,"grind":0}],
 "activeBean":0,"pid":{"kp":6,"ti":280,"td":20},
 "plant":{"valid":true,"gain":0.00419,"delay":38.7,"loss":0.000237,"ambient":22},
 "sensorOffset":0,"steamTemp":120,"brewBoost":45,"coast":30,"overheat":true,"readyBand":0.5,
 "lamp":2,"powerOn":0,"standbyEnabled":true,"standbyMin":35,
 "scale":{"enabled":true,"autoTare":true,"timer":true,"lag":1.2,"learnLag":true,"name":"","address":""},
 "grinder":{"step":1,"finerIsLower":true,"slope":0,"trust":0,"since":0,"effect":0.06},
 "backflush":{"cycles":5,"fill":5,"flush":10},"hostname":"silvia",
 "limits":{"brewTemp":[80,105],"steamTemp":[110,135]}}
```

`effectiveTemp`, `effectiveGoal`, `grinder.effect`, `limits`, `scale.name` und `scale.address` sind nur lesbar.

`goal` 0 heißt berechnet, `grind` 0 heißt nicht eingetragen. `scale.drip`, `warmupBoost` und `groupTau` aus alten Sicherungen werden angenommen und übergangen.

Weicht `hw` im `POST` vom gespeicherten Stand ab, gehören Speichern und Neustart untrennbar zusammen:

- Läuft ein Bezug, Spülen, Rückspülen oder Autotune: 409, nichts wird gespeichert.
- Sonst schaltet die Firmware alle Ausgänge ab, schreibt die Einstellungen in den Flash, antwortet wie üblich mit zusätzlichem `"restarting":true` und startet von selbst neu. Die Seite darf danach kein `restart` senden.
- Schlägt das Schreiben fehl: 500, es gilt weiter der alte Stand, und die Maschine ist aus.
