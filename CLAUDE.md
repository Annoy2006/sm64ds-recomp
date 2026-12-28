# Hinweise für Claude

## Versionsverwaltung

- Der Code liegt nur auf GitHub (`Annoy2006/sm64ds-recomp`, öffentlich) und in der Cloud-Sitzung, die
  daran arbeitet. Ein lokales Repo beim Nutzer gibt es nicht: nicht in Ordnern auf seinem PC arbeiten und
  keine zweite Kopie anlegen, die von GitHub abweicht.
- Vor der Arbeit `git fetch origin` und von `origin/main` ausgehen. Jede fertige Version wird committet und
  nach `main` gepusht. Keine Pull Requests, außer der Nutzer bittet darum.
- Zweige: `main` hat alle Funktionen, `v1` ist Version 1.0 (Stand 0.19, ohne Texturen und eigene Modelle).
- Tags und Releases legt der Nutzer selbst auf GitHub an; aus der Cloud-Sitzung lassen sich keine Tags
  pushen.
- Commit-Nachrichten auf Deutsch, bei einer neuen Version „Version 0.xx: …“. Die Versionsnummer steht in
  `tools/launcher/main.cpp` (`kVersion`) und `tools/package_kit.py` (`VERSION`).

## Nichts aus dem ROM

- Nie committen oder weitergeben: ROMs (`.nds`), Spielstände (`.sav`, `.state`), entpackte Dateien,
  erzeugten Code, exportierte Texturen und Modelle, gebaute Ersatzmodelle (`.smdl`, `.gxm`) und Modelle des
  Nutzers (`.dae`). `.gitignore` schließt die Ordner dafür aus.
- Vor jedem Push muss diese Prüfung nichts ausgeben (Exit-Code 1):

  ```bash
  git diff --cached --name-only | grep -iE '\.(nds|sav|state|dae|smdl|gxm)$|^extract/|^gen/|^config/arm9/|^build|^dist/|^rom/[^R]'
  ```

- Das Windows-Paket (`tools/package_kit.py`, nach `dist/`) darf keine ROM- oder Spielstanddateien
  enthalten.
- Keine Schlüssel, BIOS-Dateien oder fremden Dumps besorgen. Ein ARM7-BIOS kommt nur von der eigenen Konsole
  des Nutzers.

## Fremder Code

- melonDS (GPL) nur als Referenz für das Verhalten, keinen Code übernehmen.
- Das Decomp `tangosdev/sm64ds-decomp` (MIT) darf als Wissen dienen.
- Nichts aus pants64DS, ToxInput oder SM64DS-PI übernehmen.

## Mit dem Nutzer

- Antworten auf Deutsch.
- Ehrlich sagen, was nur mit Testdaten geprüft ist und was unter Windows, auf dem ROG Ally oder mit dem
  echten ROM noch nicht lief.

## Bauen und testen

Wie in der README, Abschnitt „Bauen und testen“. Vor einer neuen Version laufen alle:
- `build/runtime_tests`, dazu in einem zweiten Bau mit einem SDL3 mit OpenGL (`-DSDL3_DIR=…`) auch
  `render3d_gl_test` und in einem dritten mit `-DCMAKE_CXX_FLAGS='-fsanitize=address,undefined'`;
- `tests/difftest.py`, `tests/runtime_asm_test.py`, `tests/rom_boot_test.py`, `tests/launcher_test.py`;
- `tests/launcher_build_test.py`, mit `MINGW_CXX` und `MINGW_SDL3` auch als Windows-Programm.
