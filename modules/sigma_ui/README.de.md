# Pilot SigmaUI – deutsche Lokalisierung

SigmaUI stellt ein Schnellmenü für Pilot-Module, eine Vollbildansicht mit
Systemeinstellungen und SD-Kartentest sowie auf der α6700 Wiedergabewerkzeuge bereit.

## Sprache

SigmaUI übernimmt den Sprachcode des Pilot-UI-Registers. Unterstützt werden
`en`, `zh` und `de`; unbekannte oder nicht gesetzte Codes fallen auf Englisch
zurück. Ältere UI-Register ohne Sprachcode-Schnittstelle verwenden weiterhin
ihre englische bzw. chinesische Spracheinstellung.

Die deutsche Sprache setzt eine entsprechend aktuelle Menu UI voraus. Die
Einstellung erfolgt zentral in Pilot; SigmaUI hat keine eigene Sprachwahl.

## Menüs

- **SigmaUI-Modus:** Aus, Pilot-Schnellmenü oder Tastentest.
- **Aufruf:** Fn halten, MENU halten, C1 drücken, C3 halten, Fn drücken oder
  AF-ON halten. Die vorhandenen Tastenbelegungen und Zeitgrenzen sind unverändert.
- **Vorderes Rad, hinteres Rad, Steuerrad:** Navigieren, Wert ändern oder Keine.
- **Werkzeuge:** Systemeinstellungen (in der schmalen Navigation als
  „Systemeinst.“ abgekürzt) und SD-Kartentest.
- **SD-Kartentest:** Testgröße auswählen, Status, aktuelle Messwerte, Ergebnis,
  Abbruch und Fehlermeldungen. Die Testdatei wird wie im Original behandelt.
  Während des Schreibens darf die Karte nicht entnommen werden.
- **Wiedergabe:** Deutsche SigmaUI-Titel und „Erneut“-Schaltfläche.

Unabhängige Module liefern ihre eigenen Titel, Optionen, Beschreibungen,
Statusmeldungen und Wiedergabetexte. Sie können weiterhin englische oder
chinesische Texte enthalten, bis sie selbst lokalisiert sind. Die
Wiedergabe-Plug-in-Schnittstelle bleibt unverändert (Englisch/Chinesisch).
Technische Protokolle, Modulnamen und Dateinamen bleiben unverändert.

## Kompatibilität und Tests

Ausgangspunkt ist SigmaUI 0.1.0-test.7. Die Zieldefinitionen der α6700 (FW 2.00)
und α7C II (FW 2.01) bleiben unverändert. Die Wiedergabewerkzeuge sind in
diesem Quellstand für die α6700 vorgesehen.

Lokalisierungstest auf einem Linux-Host (keine Kamera notwendig):

```sh
bash modules/sigma_ui/tests/run_localization.sh
```

Der vollständige vorhandene Testlauf benötigt den AArch64-Compiler und das
passende Sysroot:

```sh
bash modules/sigma_ui/tests/test_targets.sh
```

Die Tests ersetzen keine Sicht- und Funktionsprüfung auf der Kamera. Die
Änderungen an der Schriftwahl sind für lateinische Zeichen einschließlich
deutscher Umlaute vorgesehen; die tatsächliche Glyphendarstellung mit
Sonys TextRM und die exakten Textbreiten müssen auf Hardware geprüft werden.

Siehe [Originaldokumentation](README.md) für die technischen Details.
