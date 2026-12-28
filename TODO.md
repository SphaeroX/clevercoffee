# To-do: Einrichtung der Silvia E

## Einrichtung

- [x] Alte Firmware sichern (Backup liegt außerhalb des Projekts, enthält das WLAN-Passwort)
- [x] Neue Firmware flashen, Sensor und Heizung prüfen
- [x] Neue Firmware mit schnellerem Autotune flashen und Autotune ausführen
      (23.12.2026, knapp 12 min: Kp 2,57 / Ti 372 / Td 12,9, Verzögerung 39 s; vorher Kp 5 / Ti 200 / Td 20)
- [ ] Neue Werte im Alltag prüfen: Hält die Temperatur, erholt sie sich nach einem Bezug schnell genug?
- [x] Aufheizen und Regelung optimieren: „Heizung früher abschalten“ 10 → 30 s, Kp 6 / Ti 280 / Td 20
      (aus einem Modell, das an die Messdaten vom 23.12.2026 angepasst ist; vorher Spitze 101 °C statt 93 °C)
- [x] Gemessene Werte als Standard in die Firmware übernehmen
- [x] Neue Firmware flashen: gemerkter Wärmestand, dosiertes Nachheizen, Toleranz für „Bereit“, Waage
- [x] Waage: Die Bookoo fragt nach dem Verbinden nach der Paketgröße, die Firmware antwortete nicht.
      Behoben, liefert stabil etwa 10 Messwerte pro Sekunde
- [x] Bezug mit Waage: Stopp nach Gewicht trifft (23.12.2026: 38,2 g bei Ziel 38 g in 26,8 s)
- [x] Dampf: ohne Überschwingen auf 120 °C, bereit nach gut 1,5 min
- [x] Kaltstart geprüft (24.12.2026): von 20 °C in 3:42 min im Zielbereich, Spitze 94,4 °C bei Ziel 94 °C
- [ ] Überschwingen nach Leerbezug, Bezug und noch einem Leerbezug (25.12.2026: 95,4 °C bei Ziel 94 °C): behoben,
      der Regler lernt den Kälteeinbruch nicht mehr als Dauerbedarf. Geflasht, beim nächsten Bezug prüfen
- [ ] Dampf: Beim Schäumen heizt die Firmware jetzt sofort voll nach (vorher nur etwa 10 %). Geflasht, beim
      nächsten Milchschaum prüfen

- [ ] Neues Aufheizen flashen und prüfen: Der Boiler läuft beim Kaltstart bis 115 °C, „Bereit“ nach etwa 21 min.
      Ist der erste Kaffee so gut wie der dritte? Am besten einmal die Gruppe mit einem Fühler messen
      (nach 10, 20, 35 und 60 min), die Zeitkonstante von 10 min stammt von anderen Silvias

- [ ] Nachtropfzeit (vorher 38,5 bis 38,9 g bei Ziel 38 g): Die Maschine stoppt jetzt nach Fluss statt nach festen
      Gramm. Geflasht am 25.12.2026, an den nächsten Bezügen prüfen
- [ ] Mühle eintragen (kleinster Schritt, Richtung) und bei jeder Bohne den Mahlgrad

## Wenn alles eingerichtet ist

- [ ] **Direkt aufheizen, sobald die Maschine am Schalter eingeschaltet wird**, ohne Umweg über das Webinterface.
      Die Einstellung gibt es schon: „Wenn der Strom wiederkommt“ auf „Immer heizen“.
      Nach einem Absturz bleibt die Maschine trotzdem aus.

## Später

- [x] Adaptives Aufheizen abschaltbar: *Einstellungen → Aufheizen → Schnell aufheizen* (geflasht am 28.12.2026)
- [x] Autotune rechnete für den trägen Sensor zu vorsichtig (Kp 2,57 / Ti 372). Aus denselben Messwerten kommt jetzt
      etwa Kp 6 / Ti 280 / Td 19 heraus (geflasht am 28.12.2026, an der Maschine nicht erneut ausgeführt)
- [x] Nachheizen nach dem Spülen lief nur mit 11,5 % statt voll (geflasht am 28.12.2026, an der Maschine noch nicht nachgeprüft)
- [ ] Display prüfen: Beim Start über USB wurde keines gefunden
