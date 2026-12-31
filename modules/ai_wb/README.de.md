# KI-Weißabgleich (experimentell)

[English documentation](README.md)

Dieses Verzeichnis enthält die öffentliche Pilot-Integration für den
experimentellen KI-Weißabgleich. Die Adam-NPU dient der Schätzung der
Lichtquelle; das Ergebnis wird mit dem automatischen Weißabgleich (AWB)
in Echtzeit gemischt. Der eigentliche Backend-Code, die Zieladressentabellen
und Teile des Plattform-SDKs befinden sich außerhalb des Repositories.

## Menüpunkte

| Deutsch | Englisch | Auswahl |
| --- | --- | --- |
| KI-WB | AI WB | Ein/Aus (Anzeige durch den zentralen Menüanbieter) |
| Stärke | Strength | Auto, 25 %, 50 %, 75 %, 100 % |
| Max. Korrektur | Max Shift | ±10 %, ±15 %, ±25 % |
| Modus | Mode | Schnell, Ausgewogen, Mehrstufig |

Die Werte, Reihenfolgen, Standardwerte, Konfigurationsschlüssel und
Kameralogik bleiben unverändert. „Auto“ und die Prozentwerte sind bewusst
sprachübergreifend gleich. Bestehende Diagnosemeldungen bleiben zur
Fehlersuche unverändert.

## Sprachunterstützung

Das Modul registriert Englisch (`en`), vereinfachtes Chinesisch (`zh`)
und Deutsch (`de`). Titel und Beschreibung stehen auch auf Deutsch in
`config.json`. Die deutschen Optionen werden erst mit einem zentralen
Sprachanbieter sichtbar, der `de` unterstützt. Der zentrale MenuUI-Stand
der Basisrevision bietet nur Englisch und Chinesisch. Ohne einen solchen
Anbieter besteht daher noch keine vollständige deutsche Kamerabedienung.
Die Sprache des Windows Pilot Managers ist davon unabhängig.

## Offline-Test

Im Stammverzeichnis des Repositories:

```bash
bash modules/ai_wb/tests/run_localization.sh
```

Voraussetzungen sind ein C-Compiler für den eigenen Rechner (z. B. GCC)
und Python 3. Der Test benötigt weder private Dateien noch eine Kamera.
Er überprüft die Texte, Auswahlreihenfolgen, Registrierung und die
Rückfalllogik sowie die Metadaten.

## Ziel-Build und Reifegrad

Für den vollständigen Build siehe die englische Dokumentation: Es wird das
kompatible private Backend-/SDK-Paket (`AI_WB_PRIVATE_DIR`) benötigt.
Die Übersetzung ist kein eigenständiges, installierbares Modul und kein
Nachweis für Funktion, Bildqualität, RAW-Verarbeitung oder Stabilität der
Kamera. Es wurden weder Firmware-Änderungen noch Praxistests an einer
Sony Alpha 6700 durchgeführt.
