# config/

Hier liegt die Beschreibung des Spiels für den Recompiler: Funktionsgrenzen, ARM/Thumb-Modus, Relokationen
und Symbolnamen im Format von [dsd](https://github.com/AetiasHax/ds-decomp). Sie enthält keinen Spielcode,
wird aber aus dem ROM bzw. für genau eine ROM-Version erzeugt und bleibt deshalb lokal (`config/arm9/` ist in
`.gitignore` eingetragen).

Zwei Wege, je nachdem, ob die Konfiguration des
[sm64ds-decomp](https://github.com/tangOS-decomps/sm64ds-decomp)-Projekts zur EU-Version passt:

1. **Passt** (die Prüfsummen in `config.yaml` stimmen mit dem entpackten EU-ROM überein): die Konfiguration
   des Decomp-Projekts übernehmen. Sie enthält rund 11.350 Funktionen, davon rund 4.650 mit Namen.
2. **Passt nicht**: mit `dsd init` eine eigene Konfiguration für die EU-Version erzeugen und die Namen aus der
   Decomp-Konfiguration anhand gleicher Funktions-Bytes übertragen.
