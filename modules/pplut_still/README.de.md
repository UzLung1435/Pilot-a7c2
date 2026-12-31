# PP LUT Still – deutsche Dokumentation

[Originaldokumentation (Chinesisch)](README.md)

PP LUT Still schaltet die Bildprofile `PPLUT1`–`PPLUT4` im Fotomodus
der Sony α6700 (ILCE-6700, Firmware 2.00) frei. Nach dem Import und
der Zuweisung einer `.cube`-LUT im originalen Sony-Menü können
Aufnahme und Live View separat gesteuert werden.

## Voraussetzungen

- Sony ILCE-6700 mit Firmware 2.00.
- Pilot mit CP-Speicherschnittstelle (Modul-ABI 2).
- MenuUI (`pilot_menu_ui.so`) muss vor PP LUT Still geladen sein.
- Testversion: Beim Umschalten können für einige Bilder
  Störungen im Live View auftreten.

Die Übersetzung ist kein Nachweis zusätzlicher RAW-Unterstützung
oder neuer Kamerakompatibilität. Die LUT für die fertige Aufnahme
betrifft die kamerainterne Bildverarbeitung (insbesondere JPEG).
Eine Änderung der RAW-Sensordaten wird nicht zugesichert.

## Bedienung

1. Im originalen Sony-Menü eine `.cube`-LUT importieren und einem
   der Plätze `PPLUT1` bis `PPLUT4` zuweisen.
2. Im Fotomodus im Menü **Bildprofil (Picture Profile)** den
   gewünschten PPLUT-Platz wählen.
3. Im Pilot-Menü des Moduls die LUT für Foto und Live View getrennt
   einstellen. Wenn nur das verarbeitete Foto die LUT erhalten soll,
   **Foto-3D-LUT** aktiviert lassen und **Live View 3D-LUT**
   auf `0:Aus (direkt)` stellen.

| Menüpunkt | Funktion |
| --- | --- |
| Foto-PPLUT1-4 | Hauptschalter; standardmäßig an. |
| CP S-Log3 | Technische Debug-Option; Standardwert beibehalten. |
| Foto-3D-LUT | LUT für die kamerainterne Fotoverarbeitung; standardmäßig an. |
| LUT-Debugmodus | Technische Auswahl der Verarbeitungsvarianten; Standardwert 0 belassen. |
| Live View 3D-LUT | 0: Aus (direkt), 1: An (Einzelbild, Standard), 2: An (Stream). |
| Diagnose-Snapshot | Aktion „Protokoll“ für technische Diagnosewerte. |

Die sechs Werte des Debugmodus behalten ihre ursprüngliche Reihenfolge
und Bedeutung. Die technischen Begriffe Crop, P0/P1 und Bypass werden
bewusst nicht umbenannt.

## Sprache

Die Modultexte, Auswahlmöglichkeiten und vier Status-/Modusmeldungen
sind in Englisch (`en`), Chinesisch (`zh`) und Deutsch (`de`)
registriert. Technische Diagnosefelder, Log-Schlüssel und Moduldateiname
bleiben unverändert. Ohne passende Übersetzung wird Englisch verwendet.
Auf älteren MenuUI-Versionen ohne dynamische Registrierungsfunktion
greift der bestehende Registry-Fallback zur Registrierung der Optionen.

Die zentrale MenuUI-/Registry-Version des ursprünglichen Basisstands
bietet nur Englisch und Chinesisch an. Deutsch kann deshalb erst mit
einer zentralen Registry mit `de`-Unterstützung ausgewählt werden.

## Offline-Tests

Vom Repository-Stammverzeichnis aus:

```sh
bash modules/pplut_still/tests/run_localization.sh
bash modules/pplut_still/tests/run_cp_image.sh
```

Der erste Test prüft die tatsächliche Modultabelle und die
Menü-Registry, ohne die Modulinitialisierung oder Hardware-Callbacks
aufzurufen. Der zweite Test führt den vorhandenen CP-Image-Test mit
simuliertem Speicher aus. Beide Tests verwenden nur den PC.

## Build und Verwendung

Für einen AArch64-Build sind der entsprechende Cross-Compiler und
ein kompatibler Sysroot erforderlich:

```sh
PILOT_A6700_SYSROOT=/path/to/a6700-sysroot bash modules/pplut_still/build.sh
```

Installation und Entfernung sind in der
[Originaldokumentation](README.md) und der
[Pilot-Anleitung](../../docs/USAGE.md) beschrieben.
Die Lokalisierung ist kein Grund für einen Firmware-Eingriff.
Vor Verwendung an einer Kamera sind Hardwaretests erforderlich.
