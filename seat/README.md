# StarPhone Seat (Test-Build)

Eigene Armhaltung für [StarPhone Pro Max](https://www.nexusmods.com/starfield/mods/18959) im Sitzen, dazu ein Protokoll, was
im Pilotensitz möglich ist. Eigenständiges SFSE-Plugin; die Dateien des StarPhone bleiben unverändert.

Lizenz: GPL-3.0. Das Verfahren für die Armknochen stammt aus `tuner.cpp` von
[StarPhone Pro Max](https://github.com/Stevenzsc/starfield-phone) (Stevenzsc, GPL-3.0).

## Haltung einstellen

Hinsetzen, StarPhone öffnen, Num-Lock an.

| Taste (Ziffernblock) | Wirkung |
|---|---|
| `,` | nächster Teil: ganzer Arm, Oberarm, Unterarm, Handgelenk |
| `8` `2` / `4` `6` / `7` `9` | ganzer Arm: hoch, runter / links, rechts / näher, weiter weg; sonst Drehung des Teils |
| `1` `3` / `÷` `×` / `-` `+` | Drehung (beim ganzen Arm an der Schulter) |
| `Strg` dazu | grobe Schritte |
| `0` | Teil zurücksetzen |
| `5` | speichern (`StarPhoneSeat_pose.txt`) |

`F10` wechselt zwischen automatisch, immer und aus.

## Pilotensitz prüfen

Im Pilotensitz zuerst das StarPhone wie gewohnt öffnen, dann bei weggestecktem StarPhone `Einfg` drücken, etwa drei Sekunden
warten und noch einmal `Einfg`. Ergebnis: `Documents\My Games\Starfield\SFSE\Logs\StarPhoneSeat.log`, dazu `PhoneTest.log`.

## Grenzen

- Die Kamera-App hat ihre eigene Haltung; die Sitzhaltung kommt dort noch dazu.
- Eine Haltung für alle Sitze.
