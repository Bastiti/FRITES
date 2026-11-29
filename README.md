# FRITES 🍟

**F**lash **R**ingtone **I**njector for **T**ETRA **E**mbedded **S**ounds — a
native C++ app (Dear ImGui + DirectX 11) that swaps ring tones on a Motorola TETRA radio and writes a flashable `ringtones.s19`.

Made in Belgium. 🇧🇪 Give it a full flash read/report (`.s19`), pick a ring tone
slot and your own audio, and it writes a new `.s19` to flash back — replacing
both the normal **and** loud (`-1`) version of that ring tone.

## Self-contained

FRITES reads and writes the radio's **S-record (`.s19`)** and **MPAR partition**
formats itself. There is **no external flash tool to install** — its `.s19`
output is byte-for-byte identical to the reference tooling, verified against it.

The only external program it uses is **ffmpeg**, for decoding your audio.

## Build

Needs the **Visual Studio 2022 Build Tools** (MSVC + the bundled CMake & Ninja)
and **git** (to fetch Dear ImGui on first build).

```
build.bat
```

Produces `build\TetraCustomizer.exe`.

## Run

```
run.bat
```

`TetraCustomizer.exe` is a **single standalone file** (the C++ runtime is linked
in, so no Visual C++ Redistributable is needed — it only uses standard Windows
DLLs). Copy it anywhere and run it.

The one thing it needs at runtime is **ffmpeg**, either on your `PATH` or as an
`ffmpeg.exe` placed next to the app. Supply your own radio flash read/report
(`.s19`) — it is not included in this repo.

## Use

1. **Full flash read / report (.s19)** — point it at a complete flash read from
   the radio (CPS/Depot) or any full `.s19` dump. It must contain all partitions.
2. **Load tones from dump** — lists every tone in the ring tone partition
   (`0x06000000`) and the system tone partition (`0x05000000`: PowerUp, call-out
   alerts, DTMF, beeps …), about 65 on recent radios, on tabbed pages. Each tone
   has **Play** buttons for version A (`Name.wav`) and version B (`Name-1.wav`)
   and a filter box to find it by name.
3. **Replace…** on a tone — pick any audio file (mp3/wav/ogg/…). It is converted
   to the radio's 8 kHz / mono / 16-bit PCM WAV with the correct chunk layout
   (`data` immediately after `fmt `, which the radio requires).
4. **Replace both version A and B (-1)** (on by default) — `-1` is an alternate
   version (not a louder one) that the radio may play, so both get your audio.
5. **Font** tab (radios with a TrueType UI font, e.g. MXP600) — shows the
   stock font with a live preview, lets you **Export .ttf…** it, and
   **Choose .ttf…** to replace it. Only TrueType (`glyf` outlines) is accepted,
   up to 4 MB. FRITES rewrites the font pack at `0x2B000000` and its
   checksum. Older radios such as the MTP3550 store bitmap fonts in a
   different format and have no Font tab.
6. **Build .s19** — writes every changed partition into one `.s19` at the
   **Output .s19** path (default: the app's `output\` folder; **Save as…** to
   put it anywhere).
7. Flash it. System tones are short in stock form; long replacements and
   custom fonts are untested on a radio.

## How it works

The `.s19` is a set of flash partitions. FRITES finds the ring tone partition
(`0x06000000`, MPAR magic `0CF63290`) — a GNU tar archive of WAV files —
replaces the chosen members, rebuilds a well-formed, padded archive, and writes
a new single-partition `.s19` at that address.

That partition is **unsigned**, so this is safe and does not brick the radio.
(The wallpaper partition is RSA-signed and is deliberately out of scope — a
modified wallpaper will not boot.)

## Layout

```
src/main.cpp      Dear ImGui + DX11 UI
src/backend.cpp   engine: S-record + MPAR + tar handling, WAV conversion
src/backend.hpp
CMakeLists.txt    build definition
build.bat         fetch ImGui + configure + build (VS2022 Build Tools)
run.bat           launch the built exe
```

## License

MIT. Dear ImGui (fetched at build time) is MIT, © Omar Cornut.

Not affiliated with or endorsed by Motorola Solutions. For use on radios you
own and are licensed to program. Flashing firmware is at your own risk — keep a
known-good backup and a recovery path.
