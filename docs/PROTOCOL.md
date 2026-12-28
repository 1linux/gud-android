# GUD-Tunnel, Version 1

Transportiert GUD-Steuerbefehle und Pixeldaten über einen Bulk-Kanal je Richtung.
Eigener Entwurf, kein bestehender Standard. Definition: `protocol/gud_tunnel.h`,
Implementierung: `protocol/tunnel.cpp`.

## Nachricht

Header (20 Byte), Nutzdaten, gegebenenfalls Padding. Alle Felder little-endian.

| Offset | Feld | Bedeutung |
|---|---|---|
| 0 | u32 magic | `0x54445547`, auf der Leitung `GUDT` |
| 4 | u8 type | siehe unten |
| 5 | u8 request | `GUD_REQ_*` bei CTRL_IN, CTRL_OUT und CTRL_RESP, sonst 0 |
| 6 | u8 status | `GUD_STATUS_*` in CTRL_RESP, sonst 0 |
| 7 | u8 reserved | 0 |
| 8 | u16 seq | eine Antwort trägt die seq der Anfrage |
| 10 | u16 value | wValue, z. B. Connector-Index |
| 12 | u32 length | Nutzdaten ohne Header und Padding |
| 16 | u32 hdr_crc | CRC-32/ISO-HDLC über die Bytes 0 bis 15 |

| Typ | Name | Richtung | length | Nutzdaten |
|---|---|---|---|---|
| 1 | HELLO | PC -> App | 8 | u16 min_version, u16 max_version, u32 nonce |
| 2 | HELLO_ACK | App -> PC | 8 | u16 version, u16 reserved, u32 nonce |
| 3 | CTRL_IN | PC -> App | 2 | u16 wLength, höchstens 4096 |
| 4 | CTRL_OUT | PC -> App | 0 bis 4096 | Daten des SET-Requests |
| 5 | CTRL_RESP | App -> PC | 0 bis 4096 | Antwortdaten bei CTRL_IN, sonst leer |
| 6 | BULK | PC -> App | 0 bis 64 MiB | Pixeldaten zum letzten SET_BUFFER |
| 7 | BYE | beide | 0 | leer |
| 8 | EVENT | App -> PC | 8 | u16 event, u16 reserved, u32 param. Event 1 = Ausrichtung geändert |

Testvektor, HELLO mit seq 1 und length 8:

    47 55 44 54 01 00 00 00 01 00 00 00 08 00 00 00 70 5e bf 81

## Regeln

1. **Padding:** Ist `20 + length` ein Vielfaches von 512, folgen 4 Nullbytes. Jede
   Nachricht endet so mit einem kurzen USB-Paket. Gilt in beide Richtungen.
2. Jede Nachricht PC -> App ist genau ein USB-Transfer. Die App liest immer mit
   16384 Byte und setzt größere Nachrichten zusammen.
3. Höchstens ein CTRL_IN oder CTRL_OUT ist offen, genau ein CTRL_RESP beantwortet
   ihn. BULK wird nicht beantwortet.
4. Reihenfolge: CTRL_OUT(SET_BUFFER), CTRL_RESP, BULK.
5. Die Länge von BULK entspricht `compressed_length` aus SET_BUFFER, wenn
   komprimiert, sonst `length`.
6. Einen Status ungleich OK bildet der PC als STALL ab. GET_STATUS liefert danach
   den gespeicherten Status.
7. Magic und CRC werden vor allen anderen Feldern geprüft.
8. Ungültige Header, unbekannte Typen und zu große Längen beenden die Verbindung.
   Danach beginnt alles neu mit HELLO, im Datenstrom wird nicht nach dem nächsten
   Header gesucht. Ausnahme: Beim Verbindungsaufbau verwirft die App alles, bis ein
   `read()` mit einem gültigen HELLO beginnt.
9. Empfangene Längen und Rechtecke werden immer geprüft. Die CRC schützt nicht vor
   absichtlich falschen Daten.
10. EVENT darf jederzeit kommen und wird nicht beantwortet, unbekannte Events werden
    ignoriert.
11. Kommt binnen 2 Sekunden kein HELLO_ACK, ist es keine GUD-App: trennen und nichts
    weiter senden.

## Weitere Festlegungen

Als Verbindungsfehler gelten auch:

- ein Typ in der falschen Richtung,
- `reserved` ungleich 0, `request` oder `status` ungleich 0, wo sie nicht vorgesehen
  sind,
- Padding, das nicht aus Nullbytes besteht,
- bei Typen mit fester Länge jede andere Länge.

EVENT 1 (Ausrichtung) hat param 0. Die neue Größe holt der PC mit den üblichen
GUD-Abfragen.

Debug-Builds der App beantworten zusätzlich CTRL_IN 0xF0 mit Prüfsumme, Größe und
Zählern des Bildspeichers. Release-Builds lehnen die Anfrage ab.

GET_CONNECTOR_EDID liefert einen EDID-Block mit Größe, Name und Seriennummer des Displays
(`edid.hpp`). Das Herstellerkürzel `GAO` ist vorläufig: frei, aber nicht registriert, die
Seriennummer eine zufällige Kennung der App. Der Modus gilt weiterhin nach
GET_CONNECTOR_MODES.

GET_CONNECTOR_STATUS meldet in den ersten 5 Sekunden nach HELLO "getrennt", danach
"verbunden" (`kConnectDelay` in `device.hpp`). GNOME listet einen Monitor nicht auf, der
schon verbunden ist, bevor es die GPU kennt (mutter#4617). Es zählt die Zeit und nicht die
Zahl der Anfragen, weil `gud` beim Start gleich mehrmals fragt. EDID und Modi werden auch
in dieser Zeit beantwortet. Die Bridge hat zusätzlich eine eigene Wartezeit.

## Aufteilung im Code

Der Parser prüft nur die einzelne Nachricht. Regeln über mehrere Nachrichten hinweg
(3 bis 6, 10 und 11) sowie die Prüfung der Rechtecke gehören in die Sitzungslogik.
Dafür kann der Empfänger eine Nachricht schon beim Header ablehnen. Nutzdaten kommen
stückweise an, es wird kein Speicher aufgrund einer empfangenen Länge belegt.
