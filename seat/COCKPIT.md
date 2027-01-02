# Cockpit: Regeln (abgesprochen am 30.12.2026)

1. **Öffnen:** Schiff steht (gelandet, angedockt), freier Flug, Reiseflug und Kampf.
2. **Gesperrt:** Start, Landung, Andocken, Gravsprung.
3. **Kein automatisches Wegstecken.** Nur der Spieler steckt das StarPhone weg, auch bei Angriff.
4. **Steuerung:** Steuerkreuz, A und B bedienen nur das StarPhone, die Sticks bleiben beim Schiff, Kurs und Tempo werden gehalten.
   Waffen, Schub und Energieverteilung sind aus, solange es draußen ist, auch im Kampf.
5. **Ansicht:** nur Cockpitansicht; aus der Außenansicht erst ins Cockpit und danach zurück.
6. **Nur der Pilotensitz.** Andere Sitze laufen über die Sitzhaltung.
7. **Eigene Haltungswerte** fürs Cockpit, getrennt von denen im Sitz.
8. **Im Kampf nur die Taktikkarte von FleetLink:** Das StarPhone öffnet direkt dort, die anderen Bereiche sind gesperrt; wer die
   Karte verlässt, steckt es weg. War es beim Beginn des Kampfs schon draußen, bleibt es, wie es ist.

## Stand 0.6.25

Im Pilotensitz lehnt Starfield `ActionDataSlateOpen` ab (Protokoll zu 0.5.5), und auch der Animationsgraph nimmt das Ereignis dort
nicht an (Protokoll zu 0.6.0). Seit 0.6.1 meldet das Mod dem StarPhone deshalb selbst, dass es draußen ist, und hängt dessen Modell ohne Arm vor
die Augen: an die Figur selbst (daneben schwimmt es beim Drehen des Schiffs weg, Messflug 0.6.11), gerade und mittig vor
den Blick in Ruhestellung. Der freie Blick wird herausgerechnet, man kann also am StarPhone vorbeisehen. Mit der mittleren Maustaste
(die Maus gehört wieder dem StarPhone) oder beim Loslassen des rechten Sticks geht der Blick von selbst zurück. Lage und Winkel stellt man in der App
„Sitzhaltung“ ein, solange es im Pilotensitz draußen ist (Regel 7). Bei Start, Landung, Andocken und Gravsprung (2) lässt es sich nicht herausholen; das
meldet Starfield selbst (`Spaceship::TakeOffEvent` und Verwandte). Es fehlt noch der Kampf (8).

Das StarPhone wird nach dem Kamerazug desselben Bildes gesetzt, sonst schwimmt es beim Wenden. Solange es draußen ist, schaltet das Mod Starfields eigenen freien
Blick direkt in der Ich-Ansicht ein (unabhängig von der Tastenbelegung), Maus und rechter Stick drehen damit den Blick statt des Schiffs (Wunsch vom 30.12.2026, ersetzt für den rechten Stick Regel 4). Alle Knöpfe am Controller außer
Start, die Maustasten und alle Tasten außer W A S D, Esc und F1 bis F12 erreichen das Schiff dann nicht.

Im Pilotensitz dreht sich der Kameraknoten mit dem Steuerknüppel, die Kamera darunter dreht zurück. Maßgeblich für das Bild ist deshalb
die Kamera selbst (Knoten mal eigene Lage), nicht der Knoten.

Linker Arm (ab 0.6.15): Die Figur sitzt auch im Cockpit vollständig da, die Hände an der Steuerung unterhalb des Bildes (Protokoll zu 0.6.14). Ihr linker
Arm wird zum StarPhone geführt: die Hand so, wie die eigene es im Stehen hält (Griff und Finger werden dort nach zwei Sekunden abgenommen und
behalten), der Ellbogen nach unten außen. Ohne abgenommenen Griff bleibt es beim StarPhone ohne Arm. Gezeichnet wird in der
Ich-Ansicht aber nicht diese Figur, sondern das Ich-Modell, und das schaltet Starfield im Cockpit ab. Ab 0.6.17 wird es für die Dauer eingeschaltet und
Knochen für Knochen auf die Figur gelegt. Abstand, Seite und Höhe der Hand am StarPhone und der Ellbogen sind in der
App „Sitzhaltung“ einstellbar (nur im Pilotensitz). Das Ich-Modell zeichnet Starfield in einer eigenen Ebene vor allem
anderen, gleich wie weit es weg ist (gefunden vom Commander, 0.6.18). Das StarPhone hängt deshalb ab 0.6.19 am Ich-Modell, sobald es eingeschaltet ist. Das allein
reichte nicht: die Ebene steht an jedem Zeichenteil selbst. Ab 0.6.20 bekommt das StarPhone dieselbe Kennzeichnung (0x0008 und 0x1000, gefunden in
OSF Animation von ozooma10, GPL-3.0).

Mit dieser Kennzeichnung liegt das Ich-Modell aber auch über Torso, Schläuchen und Steuerknüppel der Figur (gefunden vom Commander, 0.6.20). 0.6.21 nahm sie
am Ich-Modell weg, das führte beim Zeichnen zum Absturz (Absturzbericht vom 02.01.2027). Das zweite Skelett
an der Figur ist leer und führte zu nichts (Protokoll zu 0.6.22). Den Körper sieht man im Cockpit auch ohne Körper-Mod (Commander, 02.01.2027). Seit 0.6.23 hält deshalb
dessen eigener linker Arm das StarPhone, das Ich-Modell bleibt aus (bestätigt vom Commander). Der Arm wird nach dem Kamerazug noch einmal gesetzt.

Ellbogen: Hand und Knochenlängen stehen fest, der Ellbogen kann also nur um die Linie Schulter-Hand kreisen („Seite“). Vor und zurück („Tiefe“, ab 0.6.24)
geht er, indem die Schulter mitgeht. Cockpit-Anzeigen (`SpaceshipHudMenu`) sind ab 0.6.24 ausgeblendet, solange das StarPhone draußen ist, abschaltbar.
Die Standardwerte
sind seit 0.6.25 die des Commanders.

Tiefenunschärfe: `fFirstPersonDOFStrength`, `bDepthOfFieldEnable:Display`, die Image Spaces des Data Handlers (leer) und die des Himmels (`TES::sky`, Stärke dort 0)
sind es alle nicht. Seit 0.6.25 wieder ausgebaut. Offen: ob Starfields eigener Schalter dafür das StarPhone scharf macht.

Außenansicht (5): Ab 0.6.25 wechselt das Herausholen von dort ins Cockpit und das Wegstecken wieder zurück. Noch nicht geprüft.

Keine Abhängigkeit (Vorgabe des Commanders, 02.01.2027): Das Mod muss ohne Körper-Mod genauso funktionieren. Vor einer Veröffentlichung mit und ohne zu testen.
