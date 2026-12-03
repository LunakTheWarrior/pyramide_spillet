# Pyramid vektbot

Ein C++23-bot for vektminispellet i *How They Built the Pyramids*. Programmet les nåla og treffsona frå minnet til `Pyramid.exe`, og klikkar når nåla kjem inn i den gule sona.

## Krav

- Fedora eller ein annan Linux-distribusjon
- Spelet installert og køyrande via Steam/Proton
- Bazelisk, GCC, X11/XWayland med XTEST-støtte

## Bygg

Køyr frå prosjektmappa:

```sh
bazelisk build //:pyramid_bot
```

Bazel lagar programmet her:

```text
bazel-bin/pyramid_bot
```

## Køyr

1. Start *How They Built the Pyramids* frå Steam.
2. Opne vektminispellet og vent til nåla rører på seg.
3. Køyr boten frå eit terminalvindauge. Om automatisk prosessdeteksjon ikkje finn spelet, bruk PID-argumentet under:

```sh
./bazel-bin/pyramid_bot
```

Boten finn `Pyramid.exe` automatisk. Han skriv status i terminalen når han finn spelet og minigamen, og når han klikkar. Ha spelvindauget aktivt og musepeikaren over spelvindauget medan boten køyrer.

Stopp boten med `Ctrl+C`.

## Tørrkøyring

For å sjå når boten ville ha klikka utan at han sender museklikk:

```sh
./bazel-bin/pyramid_bot --dry-run
```

## Vel prosess manuelt

Du kan hoppe over automatisk prosessdeteksjon og peike direkte på spelet ved å finne PID-en til `Pyramid.exe` og starte boten slik:

```sh
./bazel-bin/pyramid_bot --pid 12345
```

Hjelpeteksten viser argumenta:

```sh
./bazel-bin/pyramid_bot --help
```

## Eigne XP for perfekte treff

Du kan be klienten sende ein annan grunnverdi for `xpPerfect` med `--perfect-xp`:

```sh
./bazel-bin/pyramid_bot --perfect-xp 500
```

Verdien blir endra i klientminnet før spelet reknar ut XP-beløpet for eit perfekt treff. Serveren har eit XP-budsjett og kan avgrense kor mykje som faktisk blir godkjent. Dette endrar berre grunnverdien for perfekte vektløft.

## Endre brick-kapasitet

Du kan setje klienten sin grunnkapasitet for brick-stakken, til dømes 500:

```sh
./bazel-bin/pyramid_bot --carry-capacity 500
```

Kapasiteten blir rekna ut frå `stackBase`, styrkenivå og spelebonusar. Serveren kan framleis handheve sin eigen kapasitet, så dette påverkar berre autoritativ kapasitet dersom spelet køyrer som vert på same prosess.

Du kan også setje klienten sin styrkegrad, opp til spelet sitt nivåtak:

```sh
./bazel-bin/pyramid_bot --strength-level 9999 --carry-capacity 500
```

På ein ekstern server må den same verdien endrast på serverprosessen for at serveren skal godta den større kapasiteten.

## Feilsøking

- **`Fann ikkje Pyramid.exe`**: Start spelet før du startar boten.
- **`Ventar på vektminigame-objekt`**: Opne vektminispellet og vent til det er aktivt.
- **Treffsona blir nådd, men boten klikkar ikkje**: Gjer spelvindauget aktivt og flytt musepeikaren inn i det.
- **Problem med X11/XWayland eller XTEST**: Køyr frå same grafiske innlogging som Steam og kontroller at XWayland/XTEST er tilgjengeleg.

