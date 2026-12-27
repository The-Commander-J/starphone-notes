# StarPhone Seat (Test-Build)

Blickhöhe und Armhaltung für [StarPhone Pro Max](https://www.nexusmods.com/starfield/mods/18959) im Sitzen. Eigenständiges SFSE-Plugin; die Dateien des StarPhone bleiben unverändert.

Lizenz: GPL-3.0. Das Verfahren für die Armknochen stammt aus `tuner.cpp` von
[StarPhone Pro Max](https://github.com/Stevenzsc/starfield-phone) (Stevenzsc, GPL-3.0). Wo die Kamera des Bildes sitzt, hat
[starfield-headtracking](https://github.com/itsloopyo/starfield-headtracking) (itsloopyo, MIT) herausgefunden.

## Was es tut

- **Blick:** Mit dem StarPhone in der Hand hebt sich der Blick im Sitzen auf Stehhöhe. Das Plugin merkt sich die Blickhöhe im Sitz
  und hält sie, solange das StarPhone draußen ist.
- **Arm:** Wird das StarPhone im Stehen herausgeholt, merkt sich das Plugin die Armhaltung und übernimmt sie im Sitzen. Höhe, Seite,
  Abstand und Winkel lassen sich zusätzlich einstellen. Die Haltung geht an jedes Skelett der Figur, an dem das StarPhone hängt.

## Einstellen

Hinsetzen, StarPhone öffnen, App „Sitzhaltung“. Hoch / runter wählt eine Zeile, links / rechts ändert sie sofort: Blickhöhe
(je 2 cm), Höhe, Seite, Abstand (je 1 cm), Neigung, Drehung, Kippen (je 2 Grad). Gespeichert wird von selbst,
für jeden Charakter getrennt. „Automatisch“ wirkt nur im Sitzen.

Protokoll: `Documents\My Games\Starfield\SFSE\Logs\StarPhoneSeat.log`.

## Grenzen

- Die Kamera-App hat ihre eigene Haltung; die Sitzhaltung kommt dort noch dazu.
- Eine Haltung für alle Sitze.
- Der Pilotensitz kommt später.
