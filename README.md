# Silvia-E-Firmware

Steuerung für eine Rancilio Silvia E im Vollausbau mit ESP32 auf der CleverCoffee-Platine.
Sie ist aus [CleverCoffee](https://github.com/rancilio-pid/clevercoffee) entstanden, aber neu geschrieben und nur für diese eine Maschine gedacht. Andere Maschinen und Platinen werden nicht unterstützt.

## Für genau diesen Aufbau

Die Firmware ist auf ein bestimmtes Setup zugeschnitten, umgebaut nach der Anleitung [Rancilio Silvia E, Vollausbau](https://clevercoffee.de/rancilio-silvia-e-konstantin/):

| Teil | Ausführung |
|---|---|
| Maschine | Rancilio Silvia E |
| Steuerung | ESP32 auf der CleverCoffee-Platine |
| Display | OLED mit SH1106 oder SSD1306 über I²C (SDA 21, SCL 22) |
| Waage | Bookoo über Bluetooth |
| Temperatursensor | TSIC 306, oben am Boiler (ein DS18B20 geht auch, muss aber unter *Einstellungen → Hardware* gewählt sein) |
| Brühschalter | an der Platine, Pumpe und Magnetventil über Relais |
| Dampfschalter | an der Platine |
| Heißwasserschalter | original verdrahtet, für die Firmware nicht sichtbar |
| Lampen | original, die Heizlampe liegt parallel zur Heizung |

Fehlt das Display oder die Waage oder ist etwas davon defekt, läuft die Maschine trotzdem. Die Bedienung geht dann über Schalter, Heizlampe und Webinterface.
Wer einen anderen Aufbau hat, sollte diese Firmware nicht aufspielen: Eine abweichende Verdrahtung kann dazu führen, dass die Heizung dauerhaft läuft.

## Funktionen

- Temperaturregelung mit vorausschauendem Aufheizen, Ausgleich beim Bezug und Autotune
- Bohnen mit Röstgrad im Webinterface wählen, die Temperatur stellt sich danach ein
- Bezug nach Zeit oder Gewicht mit einer Bluetooth-Waage (Bookoo, auch Acaia, Decent, WeighMyBru und Felicita)
- Mahlgrad je Bohne: Nach jedem Bezug mit Waage steht da, ob er passt oder wie weit die Mühle zu verstellen ist
- Die originale Heizlampe blinkt, wenn die Maschine bereit ist
- Rückspülprogramm, Dampf, automatisches Ausschalten, Bezugsliste
- Update über WLAN, Sicherung der Einstellungen

> **Stand:** Gebaut und am PC getestet, aber noch nicht an einer echten Maschine erprobt.
> Beim ersten Start deshalb dabeibleiben und den Netzstecker in Reichweite haben.

## Erste Installation

Die erste Installation läuft über USB. **Vorher den Netzstecker der Maschine ziehen**, der ESP32 bekommt seinen Strom dann aus dem USB-Kabel.

Alle Befehle in PowerShell im Ordner dieses Projekts ausführen.

### 1. Alte Firmware sichern

`COM3` durch den eigenen Anschluss ersetzen. Er steht im Geräte-Manager unter „Anschlüsse (COM & LPT)“.

```powershell
& "$HOME\.platformio\penv\Scripts\python.exe" "$HOME\.platformio\packages\tool-esptoolpy\esptool.py" --port COM3 read_flash 0 0x400000 "$HOME\silvia-alt.bin"
```

Die Datei enthält die alte Firmware mit allen Einstellungen und dem WLAN-Passwort. Nicht weitergeben.

### 2. Neue Firmware aufspielen

```powershell
& "$HOME\.platformio\penv\Scripts\pio.exe" run -t upload
```

### 3. Prüfen

1. USB-Kabel abziehen, Netzstecker einstecken, Maschine einschalten.
2. **Im Standby muss die Heizlampe dunkel sein.** Leuchtet sie, sofort den Netzstecker ziehen: Dann ist die Relais-Polarität falsch.
3. Im Browser `http://silvia.local` öffnen (oder den bisherigen Namen der Maschine). Klappt das nicht, siehe [WLAN](#wlan).
4. Unter *Einstellungen → System* steht, was aus der alten Firmware übernommen wurde.
5. Prüfen, ob die angezeigte Temperatur bei kalter Maschine etwa der Raumtemperatur entspricht.
6. Einschalten und beobachten: Die Lampe geht an, die Temperatur steigt innerhalb von etwa einer Minute.
7. Kurz Wasser beziehen: Der Brühschalter startet und stoppt die Pumpe.
8. Waage einschalten. Sie wird gesucht, sobald die Maschine an ist, und danach gemerkt.
9. Fertig: Die Reglerwerte sind an dieser Maschine gemessen und schon eingestellt. Autotune ist nur nach einem Umbau nötig, etwa bei einem anderen Sensor.

**Autotune:** Die Silvia E schaltet sich nach 30 Minuten selbst ab, deshalb in dieser Reihenfolge:

1. Aufheizen, bis „Bereit“ angezeigt wird, nach einem Kaltstart rund 21 Minuten. Nicht länger als 5 Minuten weiter warten, sonst schaltet die Maschine sich vorher ab.
2. Am Schalter aus- und nach 10 Sekunden wieder einschalten.
3. Im Webinterface das Heizen einschalten und unter *Einstellungen → Regelung* sofort Autotune starten. Das dauert etwa 15 Minuten, solange kein Wasser beziehen.

Autotune überschreibt die gemessenen Standardwerte (Kp 6, Ti 280, Td 20). An derselben Maschine sollte es ähnliche Werte finden.

Hat die Firmware keine vollständige alte Konfiguration gefunden, steht die Maschine auf „nicht bestätigt“ und schaltet nichts. Dann unter *Einstellungen → Hardware* die Angaben eintragen und bestätigen.

### Zurück zur alten Firmware

Netzstecker ziehen, USB anschließen und die Sicherung zurückspielen:

```powershell
& "$HOME\.platformio\penv\Scripts\python.exe" "$HOME\.platformio\packages\tool-esptoolpy\esptool.py" --port COM3 write_flash 0 "$HOME\silvia-alt.bin"
```

## Benutzung

### Lampe

| Heizlampe | Bedeutung |
|---|---|
| lange an | heizt |
| fünfmal kurz hintereinander | gerade bereit geworden |
| etwa alle 4 s zweimal kurz | bereit |
| aus | Standby, Fehler oder gerade kein Heizbedarf |

Die Lampe hängt fest an der Heizung. Das Blinken nutzt deshalb nur die Leistung, die zum Warmhalten ohnehin nötig ist.

„Bereit“ heißt: Boiler **und** Brühgruppe sind warm. Der Boiler braucht nur wenige Minuten, die schwere Gruppe deutlich länger. Sie hat keinen Sensor, ihre Temperatur ist berechnet. Die Toleranz des Boilers für „Bereit“ steht unter *Einstellungen → Aufheizen* (Standard ±0,5 °C).

Damit die Gruppe so schnell wie möglich warm wird, heizt die Maschine den Boiler vorübergehend bis 115 °C und schaltet dann rechtzeitig ab, sodass Boiler und Gruppe gleichzeitig fertig sind. Kalt dauert das nach der Simulation etwa 21 Minuten, bei gleichbleibender Brühtemperatur wären es über 35. War die Maschine noch warm, heizt sie entsprechend kürzer oder gar nicht darüber. Unter *Einstellungen → Aufheizen* lässt sich „Schnell aufheizen“ abschalten, dann geht der Boiler direkt auf Brühtemperatur. „Bereit“ kommt dann nach einem Kaltstart nicht mehr vor der Abschaltung der Silvia E nach 30 Minuten.

**Solange der Boiler zu heiß ist, startet der Brühschalter nur ein Spülen und keinen Bezug.** Auch aus dem Heißwasserhahn kommt dann Dampf, wie nach dem Schäumen.

Boiler- und Gruppentemperatur werden im Betrieb höchstens einmal pro Minute gespeichert. Nach dem Einschalten rechnet die Maschine aus der Abkühlung des Boilers zurück, wie warm die Gruppe noch ist. Nach einer kurzen Pause ist sie deshalb viel schneller „Bereit“.

### Temperatur nach Bohne

| | hell | mittel | dunkel |
|---|---|---|---|
| Arabica | 95 °C | 93 °C | 90 °C |
| Mischung | 94 °C | 92 °C | 89 °C |
| Robusta | 92 °C | 90 °C | 87 °C |

Das sind Startwerte. Für jede Bohne kann stattdessen eine eigene Temperatur gesetzt werden.

### Zielzeit und Mahlgrad

Jede Bohne hat eine Zielzeit. Ohne eigene Angabe wird sie berechnet: 30 s (hell), 28 s (mittel) oder 26 s (dunkel) bei doppelt so viel Kaffee wie Pulver, zum Beispiel 36 g aus 18 g. Soll mehr oder weniger in die Tasse, ändert sich die Zeit im gleichen Verhältnis, begrenzt auf 20 bis 40 s. Die Zielzeit stoppt den Bezug nicht, das macht weiter das Gewicht.

1. Unter *Einstellungen → Mühle* den kleinsten Schritt der Skala eintragen und ob eine kleinere Zahl feiner mahlt.
2. Bei der Bohne den Mahlgrad eintragen, auf dem die Mühle steht.
3. Mit Waage beziehen. Auf der Startseite steht danach, ob der Mahlgrad passt oder welche Einstellung besser wäre.
4. Mühle verstellen und den Vorschlag mit einem Klick übernehmen.

Mahlgrad vergessen? Unter *Bezüge* lässt er sich bei jedem Bezug nachtragen oder ändern, die Empfehlung wird dann neu berechnet. Steht die Bohne noch auf demselben falschen Wert, wird sie mit berichtigt.

Am Anfang rechnet die Maschine mit 6 % mehr Zeit je Schritt feiner. Aus Bezügen derselben Bohne mit verschiedenen Mahlgraden lernt sie, wie stark die eigene Mühle wirkt. Gleiche Pulvermenge und gleiches Andrücken sind dafür wichtig. Nach dem Verstellen erst etwa 3 g durchmahlen und wegwerfen, sonst steckt noch altes Mahlgut in der Mühle.

Bewertet wird nur, wie schnell der Kaffee läuft. Wie viel tatsächlich aus dem Pulver gelöst wurde, lässt sich damit nicht messen, dafür bräuchte es ein Refraktometer. Am Ende entscheidet der Geschmack: Ist der Kaffee bitter, die Zielzeit verkürzen, ist er sauer, verlängern.

### Nachtropfzeit

Nach dem Abschalten der Pumpe läuft noch etwas nach, und die Waage meldet das Gewicht leicht verspätet. Die Maschine stoppt deshalb um die Nachtropfzeit früher (Standard 1,2 s). Sie lernt den Wert nach jedem Bezug selbst nach. Unter *Einstellungen → Waage* lässt er sich ändern oder das Lernen abschalten.

### WLAN

Die Zugangsdaten der alten Firmware sollten weiter gelten. Findet die Maschine ihr WLAN nicht, öffnet sie das Netz `Silvia-Setup` (Passwort `CleverCoffee`). Verbinden und `http://192.168.4.1` öffnen.

Dieses Netz erscheint auch, wenn das eigene WLAN länger als 3 Minuten ausfällt. Sein Passwort ist öffentlich bekannt. Wer das nicht möchte, setzt unter *Einstellungen → Passwortschutz* ein eigenes Passwort für das Webinterface.

### Updates

Über *Einstellungen → Firmware-Update* die Datei `.pio\build\silvia\firmware.bin` hochladen. Das geht nur im Standby.

## Sicherheit

- Das Sicherheitsthermostat und das Dampfthermostat müssen in Reihe zur Heizung bleiben. Schließt das SSR dauerhaft durch, kann die Firmware das nur melden, nicht abschalten. Bei „Sofort den Netzstecker ziehen“ genau das tun.
- Bei ungültigem Sensorwert, Übertemperatur, fehlendem Temperaturanstieg oder zu langem Heizen schaltet die Heizung ab, bis der Fehler quittiert ist.
- Wer etwa 3 Minuten ohne Pause Heißwasser zapft, kann die Meldung „Die Heizung wirkt nicht“ auslösen, obwohl nichts defekt ist. Quittieren und wieder einschalten.
- Nach einem Absturz oder Neustart bleibt die Maschine im Standby.
- Das Webinterface ist nur für das eigene WLAN gedacht. Die Verbindung ist unverschlüsselt. Ein Passwort lässt sich in den Einstellungen setzen.

## Entwicklung

Aufbau, Verdrahtung und HTTP-API stehen in [docs/ARCHITEKTUR.md](docs/ARCHITEKTUR.md).

| Ordner | Inhalt |
|---|---|
| `components/core` | Regelung und Ablauf, läuft auch auf dem PC |
| `components/scale` | Bluetooth-Waage |
| `src` | ESP32: Ausgänge, Sensor, Speicher, WLAN, Webserver |
| `web` | Webinterface, wird in die Firmware eingebettet |
| `test` | Tests für den PC mit simulierter Maschine |

Firmware bauen:

```powershell
& "$HOME\.platformio\penv\Scripts\pio.exe" run
```

Webinterface ohne Maschine ausprobieren, danach `http://localhost:8080` öffnen:

```powershell
node tools/mock-server.mjs
```

Tests (brauchen CMake, Ninja und einen C++20-Compiler):

```powershell
cmake -S test/host -B build/host -G Ninja; cmake --build build/host; ctest --test-dir build/host --output-on-failure
```

```powershell
python test/platform/run.py
```

Der Test der Waage steht in [components/scale/README.md](components/scale/README.md).

## Lizenz

Siehe [LICENSE](LICENSE). Die Waagenprotokolle stammen zum Teil aus AcaiaArduinoBLE (MIT) von Tate Mazer und Pio Baettig.
