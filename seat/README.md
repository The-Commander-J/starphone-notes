# StarPhone Seat (Test-Build)

Blickhöhe und Armhaltung für [StarPhone Pro Max](https://www.nexusmods.com/starfield/mods/18959) im Sitzen. Eigenständiges SFSE-Plugin; die Dateien des StarPhone bleiben unverändert.

Lizenz: GPL-3.0. Das Verfahren für die Armknochen stammt aus `tuner.cpp` von
[StarPhone Pro Max](https://github.com/Stevenzsc/starfield-phone) (Stevenzsc, GPL-3.0).

## Was es tut

- **Blick:** Mit dem StarPhone in der Hand hebt sich der Blick im Sitzen auf Stehhöhe. Das Plugin merkt sich die Blickhöhe im Sitz
  und hält sie, solange das StarPhone draußen ist.
- **Arm:** Höhe, Seite, Abstand und Winkel des Arms lassen sich zusätzlich einstellen.

## Einstellen

Hinsetzen, StarPhone öffnen, App „Sitzhaltung“. Hoch / runter wählt eine Zeile, links / rechts ändert sie sofort: Blickhöhe
(ganze Zentimeter), Höhe, Seite, Abstand (halbe Zentimeter), Neigung, Drehung, Kippen (je 2 Grad). Gespeichert wird von selbst,
für jeden Charakter getrennt. „Automatisch“ wirkt nur im Sitzen.

Protokoll: `Documents\My Games\Starfield\SFSE\Logs\StarPhoneSeat.log`.

## Grenzen

- Die Kamera-App hat ihre eigene Haltung; die Sitzhaltung kommt dort noch dazu.
- Eine Haltung für alle Sitze.
- Der Pilotensitz kommt später.
