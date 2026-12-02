# Danfoss ETS 25 (z. B. 034G4221) – Motordaten

| Parameter | Wert |
|---|---|
| Motortyp | Bipolarer Permanentmagnet-Schrittmotor |
| Schrittmodus | 2-Phasen-Vollschritt |
| Phasenwiderstand | 52 Ω ±10 % (je Spule) |
| Phaseninduktivität | 85 mH |
| Phasenstrom | 100 mA RMS (141 mA Spitze) |
| Versorgung | 12 V DC |
| Schrittrate | 0–300 Vollschritte/s (Chopper-Treiber), 300 empfohlen |
| Gesamthub | 2625 Schritte (Toleranz +160 / −0) |
| Fahrzeit 0→100 % | ca. 8,8 s bei 300 Schritte/s |

Kabelfarben am Danfoss-M12-Kabel (laut ETS-C-Datenblatt, gilt nur für das Original-Danfoss-Kabel):
A1 weiß, A2 schwarz, B1 rot, B2 grün. Vor dem Anschließen mit dem Multimeter prüfen:
Spule A und Spule B müssen je ca. 52 Ω haben.

## Umsetzung in `src/main.cpp`
- Profil `ETS25`: 100 mA RMS, Haltestrom 50 %, 2625 Schritte, 300 Schritte/s
- Referenzfahrt (Schließen) mit 2625 + 160 Schritten Überfahrt, damit das Ventil
  trotz Hubtoleranz sicher ganz geschlossen ist.

Hinweis: Das ETS **25C** (Colibri) ist ein anderer Motor (10 Ω, 600 mA RMS, 600 Schritte)
und darf nicht mit diesem Profil betrieben werden.
