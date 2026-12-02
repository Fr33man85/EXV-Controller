# Lokale Steuerung per Webseite

Der ESP32 stellt ein eigenes, passwortgeschütztes WLAN bereit. Eine App-Installation und eine Internetverbindung sind nicht erforderlich.

## Verbindung

1. ESP32 einschalten. Zuerst zeigt das OLED die Hotspotdaten; diese können am Encoder oder im Web quittiert werden.
2. Danach erscheint der Sicherheitshinweis. Auch diesen kann man am Encoder oder im Web bestätigen.
3. Im WLAN-Menü des Smartphones mit `EXV-Control` verbinden. Das feste Passwort lautet `EXV-Control` und wird auf dem OLED sowie auf der Webseite angezeigt.
4. Falls das Smartphone meldet, dass das WLAN kein Internet hat, die Verbindung trotzdem beibehalten. Das Gerät sollte die Anmeldeseite automatisch anbieten.
5. Falls nicht, im Browser `http://exv-control.iat/` öffnen. Die lokale DNS-Antwort führt zu diesem ESP32; `http://192.168.4.1` funktioniert ebenfalls, hat aber einen eigenen Browser-Speicher.
6. Das Ventil auf der Webseite auswählen. Dadurch startet die Referenzfahrt.

Das WLAN-Passwort und die lokale Adresse bleiben über Neustarts hinweg gleich. `exv-control.iat` ist keine reservierte Test-Endung; sie wird hier nur durch den DNS-Server des Hotspots lokal zum ESP32 aufgelöst. Eigene Ventilprofile werden im `localStorage` des Browsers abgelegt (nicht in Cookies) und erst beim Auswählen an den ESP32 übertragen. Browser-Speicher ist an Protokoll, Hostnamen und Port gebunden: Für denselben Profilbestand immer `http://exv-control.iat/` verwenden. Der Zugriff über die IP-Adresse hat einen getrennten Speicher. Gelöschte Browserdaten entfernen auch gespeicherte Profile.

## Eigene Ventilprofile

Ein Profil enthält:

- Phasenstrom in mA RMS
- Haltestrom als Prozent des Phasenstroms
- nutzbare Vollschritte
- Referenzschritte (der Regler fährt beim Homing zusätzlich 10 Schritte)
- Schrittrate in Vollschritten pro Sekunde

Die Firmware begrenzt diese Werte auf 10-1500 mA, 0-100 %, 1-50000 Nutzschritte, mindestens so viele Referenz- wie Nutzschritte (höchstens 55000) und 10-1000 Schritte/s.

## Bedienung und Sicherheit

Die Positionsanzeige ist eine Open-Loop-Schrittzählung und keine Messung der tatsächlichen Ventilstellung. „Fahrt abbrechen“ beendet die Bewegung am nächsten abgeschlossenen Vollschritt. Ein Homing kann nicht abgebrochen werden, damit kein falscher Nullpunkt entsteht. „Ventil neu wählen“ ist nur im Stillstand aktiv; es deaktiviert den Treiber und startet den Regler mit dem Sicherheitshinweis neu. Am Gerät bewirkt ein Doppelklick im Stillstand dasselbe.

Die lokale Webseite ist nur über das passwortgeschützte WLAN erreichbar. Der WLAN-Zugang ist nicht mit einer zusätzlichen Benutzeranmeldung geschützt. Das Smartphone kann während der Verbindung je nach Betriebssystem melden, dass kein Internet verfügbar ist. Die automatische Anmeldeseite wird von Android und iOS unterschiedlich erkannt und kann dort gegebenenfalls manuell geöffnet werden. Captive Portals können gewöhnliche HTTP-Anfragen umleiten; HTTPS-Seiten lassen sich wegen der TLS-Zertifikatsprüfung nicht transparent umleiten.
