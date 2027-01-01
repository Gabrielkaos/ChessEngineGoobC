# GOOB Chess Engine — Official Repo

UCI-compliant chess engine written in C by Gabriel Montes.

![](https://github.com/Gabrielkaos/ChessEngineGoobC/blob/main/logo/GOOBLOGO2.bmp)

## Overview (GOOB 3)

GOOB 3 is a major release featuring a custom-trained NNUE evaluation, modern alpha-beta search, Lazy SMP multithreading, Syzygy endgame tablebase support, and portable multi-ISA builds for Windows, Linux, and macOS.

### Highlights
* **NNUE Evaluation:** `(768x4 -> 1024)x2 -> 1x8` SCReLU network with horizontal king mirroring, 4 factorized perspective king buckets, threat inputs (which enemy piece types attack each piece, and pawn defenders), per-thread Finny table accumulator cache, and SIMD-accelerated inference (AVX-512, AVX2, ARM64 NEON, and scalar fallback).
* **Self-Contained Binaries:** Release binaries embed `quantised.bin` directly—no external network file is required to run.
* **Search:** PVS, iterative deepening, aspiration windows, singular extensions (including double/triple extensions and multicut), ProbCut, null-move pruning with verification, reverse futility pruning, IIR, LMR, LMP, futility/SEE pruning, multi-table correction history, and SPSA-tuned search parameters.
* **Endgame & SMP:** Lockless 64-byte bucket transposition table, Lazy SMP (`Threads`), and 3–7 men Syzygy tablebase probing (`SyzygyPath`).
* **Play & Analysis Options:** `Hash`, `Threads`, `MultiPV`, `Move Overhead`, `Ponder`, `UCI_AnalyseMode`, `UCI_ShowWDL`, `Skill Level`, `UCI_LimitStrength` / `UCI_Elo`, `EvalFile`, `SyzygyPath`, and play-style controls (`Personality`, `Contempt`, `Aggressiveness`, `TradeAversion`).

## Prebuilt Releases

Download the prebuilt archive for your platform from the [GitHub Releases](https://github.com/Gabrielkaos/ChessEngineGoobC/releases) page:
* **Windows (x86-64):** `GOOB-3-win64-universal.zip` (static binary; autodetects AVX-512 / AVX2 / BMI2 / SSE4.2 / SSE2 at runtime).
* **Linux (x86-64):** `GOOB-3-linux-x86-64-universal.tar.gz` (statically linked binary; autodetects CPU ISA at runtime).
* **macOS:** Apple Silicon / Universal build (if macOS Gatekeeper blocks an unsigned binary, run `xattr -dr com.apple.quarantine <binary>` and `chmod +x <binary>`).

## Building from Source

The NNUE weights file (`src/weights/quantised.bin`) is not tracked in git history. Before compiling from a git clone or GitHub source archive:

1. Download `quantised.bin` from the corresponding [GitHub Release](https://github.com/Gabrielkaos/ChessEngineGoobC/releases).
2. Place it at `src/weights/quantised.bin` (or override the path via `EVALFILE=/path/to/quantised.bin`).
3. Compile from the repository root (or inside `src/`):

```bash
# Default target (universal x86-64 on Linux/Windows, apple-silicon on Apple Silicon macOS)
make

# Host-tuned local build
make native

# Profile-Guided Optimization (native)
make pgo

# Explicit ISA tiers on x86-64
make universal     # Runtime CPUID dispatch (SSE2 / SSE4.2 / AVX2 / BMI2 / AVX-512)
make x86-64-v3     # AVX2 + BMI2/PEXT
make x86-64-v4     # AVX-512

# Static Linux binary
make -C src TARGET=linux STATIC=1 universal
```

For cross-building and testing macOS, Linux, and Windows binaries via Docker, see [tools/cross/README.md](tools/cross/README.md).

### Goob Research Laboratory
Launch the interactive research, analysis, and tournament dashboard:
```bash
python3 run_lab.py
```
See [research_lab/README.md](research_lab/README.md) for full documentation.

## Documentation
* Engine architecture & implementation details: [src/README.md](src/README.md)
* Utilities, SPRT, SPSA, cross-build, and NNUE tooling: [tools/README.md](tools/README.md)
* Historical pre-git notes: `src/others/goob_commits.txt` (outdated; kept for history)

## NNUE Evaluation
GOOB uses a modern NNUE (Efficiently Updatable Neural Network) evaluation function based on the **Schoenemann-0.5.0** architecture with **perspective horizontal king mirroring**, **4 factorized king buckets**, and a **Finny table accumulator cache**:
* **Architecture:** Perspective-aware dual-accumulator topology `(768x4 -> 1024)x2 -> 1x8` with Squared Clipped ReLU (SCReLU) activation and 8 material buckets.
* **Threat Inputs:** 5,376 extra features per side for attacked and pawn-defended pieces, stored as `int8` rows feeding the first 512 neurons.
* **Horizontal King Mirroring & 4 King Buckets:** When a perspective's own king stands on files `e..h`, all piece squares for that perspective are horizontally mirrored (`sq ^= 7`), folding king files into `a..d`. Each perspective also selects one of 4 king buckets based on its king's relative square (`0`=castled corner `a1,b1,g1,h1`; `1`=back-rank center `c1..f1`; `2`=2nd rank `a2..h2`; `3`=ranks `3..8`), trained with factorized virtual features (`ft_shared + ft_buckets`) that fold into a flat `3072 x 1024` table at export time.
* **Finny Table Accumulator Cache:** King moves within the same `(flip, bucket)` pair remain O(1) incremental updates; crossing a mirror or bucket boundary triggers a single-perspective differential refresh against the per-thread Finny cache (`pos->search->nnue_cache[color][flip][bucket]`).
* **Inference Code:** SIMD-accelerated inference (AVX-512, AVX2, NEON, scalar) adapted from [Schoenemann](https://github.com/Jochengehtab/Schoenemann) by Jochen Gehtab (licensed under GNU AGPL-3.0), extended with threat inputs and `GOOBNNUE` architecture trailer verification.
* **Data & Training:** Network weights (`quantised.bin`) and datasets were independently produced and trained by Gabriel Montes using custom data and training pipelines (`tools/nnue_project/`).

## License
* GOOB's original source code is licensed under the **GNU General Public License v3.0 or later** — see [LICENSE](LICENSE).
* The NNUE inference implementation (`src/nnue_loader.h`, `src/nnue_loader.c`) is adapted from [Schoenemann](https://github.com/Jochengehtab/Schoenemann) under the **GNU Affero General Public License v3.0 or later** — see [LICENSE-AGPL-3.0](LICENSE-AGPL-3.0).
* Pursuant to Section 13 of GNU GPL v3, combined builds and distributed binaries incorporating the NNUE inference code are governed by **GNU AGPL-3.0-or-later**.
* The distributed NNUE network weights (`quantised.bin`) and training datasets were independently produced and trained by Gabriel Montes.

## Humble Beginnings
After watching Bluefever's tutorial on how to make a chess engine in C, I got curious about how other engines manage to get very strong and fast. I asked on Reddit and Stack Overflow about how to implement things that can make a chess engine fast. I got interested in the idea of bitboards—representing 64 squares using a 64-bit unsigned integer—and that's when I discovered BBC, a chess engine that uses this board representation.

I watched CodeMonkeyKing's tutorial on BBC, and after implementing bitboards I studied techniques on the Chess Programming Wiki. After two months of tinkering, I was finally satisfied with the first version. Since then I've kept seeing how far I can push GOOB by reading, testing, and learning from open-source chess engines.

## Credits
##### Credits to everyone who inspired and helped me

###### Helpful resources & tutorials
* [Chessprogramming - maker of BBC](https://www.youtube.com/@chessprogramming591)
* [Bluefever Software's channel - maker of Vice](https://www.youtube.com/user/BlueFeverSoft)
* [Chess Programming's channel](https://www.youtube.com/channel/UCB9-prLkPwgvlKKqDgXhsMQ)
* [Chessprogrammingwiki](https://www.chessprogramming.org/Main_Page)
* [Chess Coding Adventure](https://youtu.be/U4ogK0MIzqk)

###### Inspiring open-source engines used for reference
* [Schoenemann](https://github.com/Jochengehtab/Schoenemann) by Jochen Gehtab – NNUE network architecture and SIMD inference reference (AGPL-3.0)
* [Ethereal Chess Engine by Andrew Grant](https://github.com/AndyGrant/Ethereal)
* Vice
* [BBC](https://github.com/maksimKorzh/bbc)
* Engine made by Sebastian Lague
* [Stockfish](https://github.com/official-stockfish/stockfish)
* [Berserk](https://github.com/jhonnold/berserk)
