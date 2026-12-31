# LCD-Kalibrierung (pilot_lcdcal.so)

Experimentelles Modul für die Sony α6700 mit Firmware 2.00 und Pilot ABI 2.
Die Anpassungen betreffen ausschließlich den rückwärtigen Kameramonitor.
Fotos, Videos und Kreativstile werden nicht verändert. Die Referenzfarbkarte
dient dem visuellen Vergleich und ersetzt keine Messung mit einem Kalibriergerät.

## Bedienung

Die deutsche Oberfläche setzt eine Menu-UI-Version mit Unterstützung für den
Sprachcode `de` voraus. Ohne diese Unterstützung bleibt die englische bzw.
chinesische Oberfläche verfügbar. Die gewählte Pilot-Sprache wird beim Öffnen
des Editors übernommen; nach einem Sprachwechsel den Editor erneut öffnen.

Die nachfolgenden Hinweise beschreiben die Bedienung aus der Originaldokumentation
und sind keine Empfehlung, das experimentelle Modul auf einer produktiv
eingesetzten Kamera zu installieren.

- In einer vorhandenen, kompatiblen Pilot-Installation müssen
  `pilot_menu_ui.so` und `pilot_lcdcal.so` im Ordner `/pilot/` der Speicherkarte
  vorhanden und in dieser Reihenfolge in der bestehenden `modules.json`
  aktiviert sein. Siehe das [Ladebeispiel](modules.example.json); andere
  installierte Module bleiben erhalten.
- Unter „Einstellungen → Bedienung anpassen → Pilot → lcdcal“ zwischen
  **Live-View / Foto** und **Referenzfarbkarte** wählen.
- Für den Vergleich mit einem eigenen Foto in der Einzelbildwiedergabe das
  gewünschte Bild auswählen und C2 drücken. Nach dem Öffnen des Editors
  C2 loslassen und erneut gedrückt halten, um die ursprünglichen Farben
  vorübergehend anzuzeigen.
- Mit links/rechts den Parameter auswählen, mit oben/unten oder dem
  Einstellrad verändern. Die Löschtaste setzt alle Parameter zurück.
  MENU bricht ab, die Mitteltaste speichert. Bei einer nicht bestätigten
  Vorschau die Mitteltaste zum erneuten Versuch drücken.
- Gespeicherte Werte werden beim nächsten Öffnen des Editors geladen.
  Beim Einschalten der Kamera werden sie nicht automatisch angewendet.

| Anzeige | Parameter |
| --- | --- |
| T | Farbtemperatur |
| F | Farbtonkorrektur (Grün/Magenta) |
| S | Farbsättigung |
| K | Kontrast |
| Ga | Gamma |
| R / G / B | Rot / Grün / Blau |
| C2 Vergl. | Vergleich mit den ursprünglichen Farben |
| Unbestätigt | Vorschau nicht bestätigt |

Die untere Tastenhilfe für Zurücksetzen, Abbrechen und OK verwendet die
eingebaute Sony-Sprachressource. Protokoll- und Diagnosetexte bleiben Englisch,
damit bestehende Auswertungen und Fehlersuchen unverändert funktionieren.

## Erstellen und prüfen

Im Wurzelverzeichnis des Pilot-Repositorys wird mit
`bash modules/lcdcal/build.sh` das Modul `build/pilot_lcdcal.so` erstellt.
`PILOT_A6700_SYSROOT` muss auf das übergeordnete Verzeichnis der
Kamera-Systembibliotheken zeigen. Erforderlich sind AArch64 GCC, Thumb GCC
(oder ARM-fähiges Clang), readelf sowie Python mit pyelftools. Die Werkzeuge
können über `AARCH64_CC`, `PILOT_THUMB_PREFIX` und `PILOT_PYTHON` festgelegt
werden.

Beim Erstellen wird der CP-Cache-Synchronisationscode von video_modes
mitverwendet; video_modes muss deshalb nicht als zusätzliches Kameramodul
installiert sein.

- `bash modules/lcdcal/tests/run_localization.sh`: eigenständiger
  Sprachtest auf dem Entwicklungsrechner, ohne Kamera und Cross-Compiler.
- `bash modules/lcdcal/tests/run.sh`: vollständige Host-Testreihe,
  einschließlich Erstellung des CP-Callbacks.
- Die zusätzlichen Firmware-Wiedergabetests benötigen Unicorn, die Firmware
  und Messdaten des Displays.

Die deutsche Anzeige (insbesondere Schriftzeichen und Breiten der Texte)
muss noch mit einer kompatiblen Menu UI auf realer Hardware geprüft werden.
