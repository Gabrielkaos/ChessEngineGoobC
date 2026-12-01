# GOOB 3 Release Verification & Strength Testing

- **Date:** 2026-12-01
- **Release Commit:** `a6c9dca` (engine code / version bump `3729006`)
- **NNUE Network:** `quantised.bin` (`6,326,336` bytes, SHA-256 `7f18a0fbfca4b50108a190fc0c40c86c78df513ceffb378c122a2ef4781a5526`)

---

## 1. Release Assets & Checksums (`GOOB-3/SHA256SUMS.txt`)

| Asset | Target / Format | SHA-256 |
|---|---|---|
| `GOOB-3-linux-x86-64-universal.tar.gz` | Linux x86-64 static ELF (`GNU/Linux 3.2.0`), runtime CPUID dispatch | `99becf47950c031785164e18a9688e68120201ef2ffa62b88ab6f390f494e9e4` |
| `GOOB-3-macos-universal.tar.gz` | macOS Universal 2 Mach-O (`arm64` NEON + `x86_64` runtime CPUID dispatch) | `e563bb3af9258857aee0658755a7e5ec1ef4eaf3656e1b6b3a1d1b081ba98c2f` |
| `GOOB-3-win64-universal.zip` | Windows x86-64 static PE32+ `.exe`, runtime CPUID dispatch | `34a183c32328380192edde53577ab95ef909e04f9abac6e813bf11749ddc8d9e` |
| `quantised.bin` | Embedded NNUE weights (provided separately for building from source) | `7f18a0fbfca4b50108a190fc0c40c86c78df513ceffb378c122a2ef4781a5526` |

All three release archives were extracted and verified SHA-256 identical against the tested binaries.

---

## 2. Cross-Platform Exact Binary Verification

Every release binary in `GOOB-3/` was tested directly (`compiler`, built-in TT unit tests `test`, `perft 4` from startpos, `eval` symmetry check, `bench 12` 30-position suite, and a 2-thread UCI smoke test `Hash=32`, `Threads=2`, `go depth 8`, `quit`):

| Target | Execution Env | Active SIMD / Sliders | TT Tests | `perft 4` | Startpos `eval` | `bench 12` (30 pos) | UCI 2T Smoke |
|---|---|---|---|---|---|---|---|
| `GOOB-3-macos-universal` (`arm64`) | Native Apple Silicon | NEON / Magic | PASS | `197281` | `22` / `22` / `22` | `1,515,605` nodes (`2,626,698` nps) | PASS |
| `GOOB-3-macos-universal` (`x86_64`) | macOS Rosetta 2 | SSE4.2 / Magic | PASS | `197281` | `22` / `22` / `22` | `1,515,605` nodes (`1,091,148` nps) | PASS |
| `GOOB-3-linux-x86-64-universal` | Docker `linux/amd64` (Rosetta 2) | SSE4.2 / Magic | PASS | `197281` | `22` / `22` / `22` | `1,515,605` nodes (`839,205` nps) | PASS |
| `GOOB-3-win64-universal.exe` | Docker `linux/amd64` (Wine 64) | SSE4.2 / Magic | PASS | `197281` | `22` / `22` / `22` | `1,515,605` nodes (`795,175` nps) | PASS |

- **Cross-OS Determinism:** Static eval (`Eval:22 | Eval Mirrored:22 | Eval H-Mirrored:22`) and fixed-depth search (`bench 12 = 1,515,605 nodes`) are **bit-for-bit identical** across all 4 targets.
- **`tools/sprt/bench.py` (16-position sanity check, depth 12):** `680,105` nodes in `250 ms` (`2,720,420` nps) on `GOOB-3-macos-universal` (`arm64`).

### Linux Universal Runtime CPUID Dispatch (`qemu-x86_64`)

| QEMU `-cpu` Model | Detected Tier | Active SIMD Kernel | Active Slider Attacks |
|---|---|---|---|
| `qemu64` | `x86-64` | Scalar / SSE2 | Magic Bitboards |
| `Nehalem` | `SSE4.2` | SSE4.2 / POPCNT | Magic Bitboards |
| `Haswell,-bmi2,-hle,-rtm` | `AVX2` | AVX2 (256-bit YMM) | Magic Bitboards |
| `Haswell,-hle,-rtm` | `AVX2-BMI2` | AVX2 (256-bit YMM) | BMI2 PEXT (Hardware) |

---

## 3. Head-to-Head Strength Match: GOOB 3 vs GOOB 2.1

### Test Conditions
- **NEW:** `GOOB 3` (`GOOB-3/GOOB-3-macos-universal`, native `arm64` slice, embedded NNUE)
- **BASE:** `GOOB 2.1` (tag `2.1`, commit `efeb18f`, compiled natively for macOS `arm64`, HCE default)
- **Runner:** `fastchess` via `tools/sprt/run_sprt.sh` (`MODE=fixed`, `ROUNDS=250`)
- **Time Control:** `6+0.06`
- **Threads:** `1` per engine (`concurrency=8` on 10-core Apple Silicon host)
- **Hash:** `32 MB` per engine
- **Opening Book:** `tools/book.epd` (random order, colors swapped each pair)
- **Adjudication:** Draw after move 40 (`movecount=8`, `score=10 cp`); resign (`movecount=3`, `score=400 cp`)
- **Log:** `tools/sprt/logs/goob3-vs-goob2.1.log`

### Results

| Metric | Value |
|---|---|
| **Games** | `500` (`250` pairs) |
| **Wins / Losses / Draws** | `451` W / `3` L / `46` D |
| **Score / Win Rate** | `474.0 / 500` (`94.80%`) |
| **Elo Difference** | **`+504.32 +/- 48.49 Elo`** |
| **Normalized Elo (nElo)** | `+1013.37 +/- 30.45` |
| **LOS** | `100.00%` |
| **Pentanomial `Ptnml(0-2)`** | `[0, 0, 3, 46, 201]` (0 lost pairs out of 250) |
| **Crashes (NEW / BASE)** | `0` / `0` |
| **Timeouts (NEW / BASE)** | `3` / `5` *(see note below)* |

> **Timeout Note:** All 8 timeouts (games 200–207: 3 on `NEW`, 5 on `BASE`) occurred simultaneously with ~45–47 s overruns due to a brief macOS host sleep pause mid-match. Excluding those 8 sleep-interrupted games, `GOOB 3` scored `446 W - 0 L - 46 D` (`95.33%`) with **0 chess losses, 0 crashes, and 0 UCI warnings** across all 500 games.
