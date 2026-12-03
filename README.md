# StarPhone Notes

Ein Logbuch / Notizbuch als App für die Starfield-Mod [StarPhone Pro Max](https://www.nexusmods.com/starfield/mods/18959).
Eigene Notizen mit voller Tastatur (Umlaute, Groß/klein, Satzzeichen), dazu ein automatisches Log aus dem Spiel:
Missionen, Orte und auf Wunsch Fotos (Stufenaufstiege zeigt das Handy selbst an). Jeder Eintrag merkt sich Datum im
Spiel, Ort, Koordinaten und Credits.

Die App ist ein eigenes SFSE-Plugin (`StarPhoneNotes.dll`) und nutzt die App-Schnittstelle des Handys
([`include/StarPhoneAPI.h`](include/StarPhoneAPI.h), aus dem [Repo der Mod](https://github.com/Stevenzsc/starfield-phone)).

## Voraussetzungen

- Starfield mit [SFSE](https://www.nexusmods.com/starfield/mods/106)
- StarPhone Pro Max (mit ihren eigenen Voraussetzungen)

## Installation

Lade unter [Releases](https://github.com/The-Commander-J/starphone-notes/releases/latest) die Datei
`StarPhoneNotes-….zip` herunter und entpacke sie in den Starfield-Ordner (dort, wo `Starfield.exe` liegt), oder
installiere die ZIP mit MO2 / Vortex als Mod. Danach liegt `Data\SFSE\Plugins\StarPhoneNotes.dll` an seinem Platz.

## Bedienung

| Ansicht | Tasten |
|---|---|
| Übersicht | Links die Einträge nach Datum, rechts die Vorschau. ←→ wechselt den Filter (Alle / Notizen / Auto-Log / ★ Angeheftet; ist das Auto-Log aus, nur Notizen / ★), ↑↓ wählt, Enter öffnet. ↑ über dem ersten Eintrag führt zu den Filter-Reitern, noch einmal ↑ zu den Knöpfen *+ Neuer Eintrag*, Suchen (Lupe) und Einstellungen (Zahnrad); ←→ wählt, ↓ geht zurück |
| Eintrag | Die Aktionen (*Bearbeiten*, *Anheften*, *Löschen*) sind sofort aktiv: ↑↓ wählt, Enter führt aus. ←→ blättert in langen Texten seitenweise, danach (und bei kurzen Texten) zum vorigen / nächsten Eintrag |
| Editor | ↑↓ wählt die Titelzeile, den Text, *Speichern*, *Verwerfen*. In der Titelzeile ändert ←→ die Kategorie daneben. Enter auf Titel oder Text startet den **Schreibmodus** |
| Schreibmodus (PC) | Tippen wie gewohnt. Enter = neuer Absatz (im Titel: weiter zum Text), Tab = Titel ↔ Text. **Im Titel wählt ←→ die Kategorie** (Strg+←→ bewegt dort den Cursor), im Text bewegen die Pfeile den Cursor wie gewohnt. Pos1 / Ende / Entf, im Text Strg+← → wortweise, Strg+Rücktaste löscht ein Wort, **Esc** beendet den Schreibmodus, **Strg+Enter** speichert |
| Schreibmodus (Controller) | Eigene Bildschirmtastatur: Steuerkreuz wählt, A tippt, X löscht, Y schaltet groß, **LB / RB** wechselt die Kategorie, B beendet. *?123* für Zeichen |

**Schreibmodus:** Solange er läuft, gehört die Tastatur der App. Die Spielsteuerung ist aus (Laufen,
Springen, Kampf, Menüs, Konsole, Scanner …); nur das Umschauen mit der Maus bleibt an. Das Handy selbst reagiert auf keine Taste, auch nicht auf eine
gehaltene Rücktaste. Dafür ersetzt die App beim ersten Schreibmodus die Tastenabfrage von `PhoneTest.dll`
(`GetAsyncKeyState`) durch eine eigene, die im Schreibmodus „nicht gedrückt“ meldet und sonst durchreicht. Klappt das
nicht (etwa nach einem Update der Mod), steht im Editor ein gelber Hinweis, und man sollte die Rücktaste nicht lange
halten.

Welche Tastatur kommt: Wer den Schreibmodus mit dem Controller (A) startet, bekommt die Bildschirmtastatur, sonst die
PC-Tastatur. In den Einstellungen lässt sich das auf *Immer* oder *Nie* stellen (z. B. für PlayStation-Controller,
die nicht über XInput laufen).

**Speicherung:** pro Charakter, im App-Speicher des Handys.
Höchstens 950 Einträge; ist das Logbuch voll, weichen die ältesten automatischen Einträge. Wird ein älterer Spielstand
geladen, erscheinen Einträge, die „später“ geschrieben wurden, grau (oder auf Wunsch gar nicht). Wird das Handy
während des Schreibens weggesteckt, bleibt der Text als Entwurf erhalten.

**Datum:** das Datum im Spiel (Kalender des Spiels), z. B. „14. Juli 2330, 21:40“.

**Einstellungen** (in der App oder unter *Einstellungen > App-Einstellungen* des Handys): Sprache (Automatisch /
Deutsch / English), Bildschirmtastatur, Auto-Log (ganz aus: keine automatischen Einträge,
vorhandene und ihre Filter werden ausgeblendet; sonst einzeln für Missionen / Orte / Fotos), Einträge mit
späterem Datum als dem aktuellen Spieldatum (grau zeigen / ausblenden), letzte Notiz auf dem Startbildschirm.

## Grenzen

- Tote Tasten (^ ´ `) tippen das Zeichen selbst, setzen es aber nicht auf den nächsten Buchstaben (kein â).
- Ob Esc, F5 und Tab im Schreibmodus wirklich nichts im Spiel auslösen, hängt davon ab, wie das Spiel die Tastatur
  liest. Die App fängt Tastendrücke im Fenster ab (Fensternachrichten und Raw Input) und sperrt die Steuerung; im
  Spiel noch nicht getestet.
- Das Handy nimmt höchstens 8 Fremd-Apps auf.

## Bauen (Windows)

Benötigt: Visual Studio 2022 (C++-Workload) und [xmake](https://xmake.io) 3.0 oder neuer.

```
git clone --recursive https://github.com/The-Commander-J/starphone-notes
cd starphone-notes
xmake config -y --mode=releasedbg --toolchain=msvc
xmake build StarPhoneNotes
```

Die DLL liegt danach unter `build\windows\x64\releasedbg\`. Mit `xmake install` (und `XSE_SF_GAME_PATH` oder
`XSE_SF_MODS_PATH`) wird sie direkt ins Spiel kopiert.

Tests (ohne Spiel; schreiben Bilder aller Ansichten in den Ordner):

```
xmake build NotesTest
xmake run NotesTest %TEMP%\notes-scratch
```

## Aufbau

```
include/StarPhoneAPI.h   Schnittstelle des Handys (Version 1)
src/plugin.cpp           SFSE-Plugin: API, App registrieren, Kalender, Sperre der Spielsteuerung, Spielstände
src/win/input.*          Schreibmodus unter Windows: Tastatur-Hook, Tastenabfrage des Handys, XInput
src/core/                ohne Spiel- und Windows-Header, daher testbar:
  entry.*                ein Eintrag, Datum im Spiel, JSON, Suche
  text.*                 Text mit Cursor bearbeiten, Zeilenumbruch
  keyboard.*             die Bildschirmtastatur
  canvas.*               Zeichnen (stb_truetype, Schriften des Handys), aus StarPhone Reader
  draw.*                 die Ansichten als Bilder (Querformat zweispaltig, hochkant einspaltig)
  app.*                  die App: Ansichten, Tasten, Speicher, Auto-Log, Einstellungen
test/notes_test.cpp      Tests mit einem simulierten Handy
```
