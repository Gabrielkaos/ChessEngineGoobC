# GOOB 4 Development Plan

Follows **GOOB 3** (`tag: 3.0`, release commit `a6c9dca` / verification `15e1eff`), [`NNUE_IMPROVEMENT_PLAN_ROUND2.md`](NNUE_IMPROVEMENT_PLAN_ROUND2.md), [`nnue_results_log.md`](nnue_results_log.md), and [`search_pr_evaluations_oct2026.md`](search_pr_evaluations_oct2026.md).

GOOB 3 gained **+504.3 ± 48.5 Elo** over GOOB 2.1 (`451W–3L–46D`, 500 games at `6+0.06`), backed by 54 search evaluation rounds and a custom-trained `(768x4 -> 1024)x2 -> 1x8` SCReLU NNUE. Progress stalled near the end of the cycle because individual search tweaks dropped to +1–5 Elo while the NNUE training pipeline hit a warm-start and architecture ceiling. This plan targets the specific bottlenecks holding GOOB 3 back to break through the plateau for **GOOB 4**.

---

> **Status (update as phases complete):**
> - **Phase 0 (Baseline freeze & hardware check):** Partially done — `tools/sprt/bin/GOOB-3-base` frozen (`bench.py 12` = `680,105` nodes), `GOOB 4-BETA` initialized (`d7207a7`), and macOS/`fastchess` SPSA support added in `tools/spsa/spsa.py`; pending: `memtest86+` on Linux training PC and verifying `tools/book_test.epd` for NNUE tests
> - **Phase 1 (Quick wins in search, LMR, Time Management, and SPSA `full3`):**
>   - **Merged:** Round 58 (`tm/pr1-correctness-overhead`, `a17c5a0`, `+29.36 ± 10.27` Elo `6+0.06` H1; `+1.92 ± 4.34` Elo `30+0.3` `LLR +2.37` at 5,438g; `0` vs `8` timeouts in `3+0`; `+8.34 ± 16.22` Elo in `40/10`)
>   - **Rejected / Reverted:** Round 56 (`search/material-eval-scaling`, stopped at 11,842g, `+2.76 ± 3.34` Elo, `LLR +1.30`), Round 57 (`search/major-corr-hist`, stopped at 10,838g, `+1.31 ± 3.63` Elo, `LLR -1.72`), Round 59 (`tm/pr2-continuous-node-effort`, H0 accepted in 7,134g, `-2.73 ± 4.06` Elo, `LLR -2.95`), `tm/pr3a-smooth-time-reduction` (stopped early at 4,478g, `-3.10 ± 5.35` Elo, `LLR -1.85`, discarded), Round 60 (`tm/pr3b-intra-smp-bestmove-changes`, stopped at 5,276g, `+0.13 ± 4.65` Elo, `LLR -0.73`, reverted), Round 61 (`tm/pr4-increase-depth`, stopped at 13,438g, `-0.18 ± 3.08` Elo, `LLR -2.04`, reverted), Round 62 (`tm/pr5-spsa-tune`, `tm_spsa1` 2,500 iters / 10k games, validation stopped at 2,924g, `-2.97 ± 6.23` Elo, `LLR -1.33`, reverted), Round 63 (`search/fractional-lmr`, `lmr_frac1` 4k iters / 16k games, `-1.88 ± 5.03` Elo at 5,000g cap, `LLR -1.54`, reverted), and Round 64 (`spsa/full4`, 92 params, `full4` 10k iters / 40k games, stopped at 9,000g, `+0.69 ± 3.82` Elo, `LLR -0.64`, reverted)
>   - **Remaining pending:** Search tuning plateaued (`full2` +0.61, `full4` +0.69); depth-scaled quiet-history pruning / Round 43–44 candidates optional after NNUE Phase 4B
> - **Phase 2 (Multi-thread Lazy SMP overhaul — selective per-thread tables & diversification):** Full per-thread `S_SHARED_TABLES` (Round 55, `4T`, `-16.81 ± 14.23` Elo at 600g, `LLR -1.04`), selective per-thread hot tables (`smp/selective-hot-tables`, Round 65, `4T` `10+0.1`, `+6.10%` 4T NPS, `-2.59 ± 4.38` Elo at `6,040`g, `LLR -2.45`), and aggressive depth-skip diversification + `voteDepth`-weighted voting (`smp/worker-diversification`, Round 67, `4T` `10+0.1`, `+1.17` plies but **`-12.62 ± 9.81` Elo** H0 accepted at `1,102`g, `LLR -2.96`) were all rejected & reverted. Only gentle/isolated diversification (e.g. `voteDepth` voting alone, or Stockfish-style `startDepth` / half-thread skip without `* voteDepth`) remains worth revisiting.
> - **Phase 3 (From-scratch NNUE pipeline, calibration, CUDA/Metal trainer, Lichess taper, Datagen v3):**
>   - **Phase 3.1–3.3 Done:** Apple M5 Metal trainer (`tools/nnue_project/metal_trainer/`) unlocked from-scratch `(768x4 -> 1024)x2 -> 1x8` SCReLU training (`goob4_p3_full381m_reg_8B`, `8B` samples on `381.3M` Lichess+SP positions, `ft_lr_scale=0.5`, `wd=0.005`, `bd=0.015`, `cp_scale=400`, `wdl_lambda=0.85`): **`GOOB-4-p3-reg`** beat `GOOB-4-phase3-base` (`+17.20 ± 9.64` Elo, `1,536` games, `460W-384L-692D`, `LLR +2.98`, LOS `99.98%` at `5+0.05`); **promoted to `src/weights/quantised.bin` on 2026-12-21** (previous GOOB 3 Gen-3 net preserved as `src/weights/quantised_goob3_gen3_old.bin`; `bench.py 12` = `671,259` nodes, built-in `bench 12` = `1,403,557` nodes). `Run A` (`goob4_p3_mix80_5B`, `−31.27 ± 13.40` Elo) and `Run C` (`goob4_p3_full381m_8B`, `−14.25 ± 11.29` Elo) failed and were stopped early.
>   - **Phase 3.4 (Datagen v3):** `data_gen6/` completed (`50,076,563` balanced records, `28.32% W / 44.09% D / 27.59% B`, `mean=+4.44 cp`). Run E (`goob4_p3_g6_k4_8B`, `K=4` on `431.2M` Li+SP mix) stopped inconclusive at `19,680` games (`+2.12 ± 2.66` Elo, `LLR +1.00`, rejected).
>   - **Phase 3.5 (`data_gen7`, 167.0M balanced SP — H1 Accepted & Promoted):** Generated `167,048,939` balanced v3 records (`10.58 GiB`) across Mac (`gen7a_w` `1.95M` + `gen7b_w` `126.00M`, `28.33% W / 44.04% D / 27.63% B`, `1,065.1 pos/s`) and Linux (`gen7_lin_w` `39.10M`), bringing balanced GOOB-4 SP (`gen6+gen7`) to `217.13M` (`4.34x`). **Option 1** (`goob4_p3_g7_clean_k4_10B`, `448.2M` clean mix dropping `gen1..5`, `10B` samples) hit the 10k-game cap (`-0.90 ± 3.69` Elo, `LLR -2.03`, `LOS 31.56%`, rejected). **Option 2** (`goob4_p3_g7_full598m_k4_12B`, `597.7M` superset `Li + gen1..5 + gen6 + gen7`, `12B` samples) passed H1 vs `GOOB-4-p5p1-base` (`+9.57 ± 5.60` Elo, `4,176`g, `1,075W-960L-2,141D`, `51.38%`, `LLR +2.95`, `LOS 99.96%` at `5+0.05`, zero NPS loss); **promoted to `src/weights/quantised.bin` on 2026-12-29** (`GOOB-4-p3-reg` preserved read-only as `src/weights/quantised_goob4_p3_reg_old.bin`; `bench.py 12 = 822,090`, built-in `bench 12 = 1,801,425`; frozen `tools/sprt/bin/GOOB-4-g7-k4-base`).
> - **Phase 4 (NNUE architecture upgrade — Pairwise / L2-L3 head / 8–16 king buckets / Dual-net):**
>   - **Step 4A Tested & Rejected:** `goob4_p4a_pw1536_8B` (`PairwiseCReLU L1=1536, K=4`, `8B` samples) hit H0 vs `GOOB-4-p3-reg` in `1,836` games (`429W-531L-876D`, `-19.32 ± 8.97` Elo, `LLR -2.96` at `5+0.05`; `-12.4%` median NPS, `-0.39` plies depth).
>   - **Step 4B Tested & Rejected (on time):** `goob4_p4b_deep_8B` (SCReLU Deep `(768x4 -> 1024)x2 -> 2048 -> 16 -> 32 -> 1 x 8 + L2[15]` skip, `8B` samples) reached best `val.bin` MSE (`0.003300`, `-13.0%`) and **`+22.03 ± 30.36` Elo at fixed `10k` nodes** (`300g`, NOT accepted on nodes alone), but hit H0 at `5+0.05` in `2,764` games (`641W-737L-1,386D`, **`-12.07 ± 7.27` Elo**, `LLR -2.96`; `-31.00%` NPS, `-0.529` plies). Reverted from `main` (archived locally on `nnue/phase4b-deep-head`).
>   - **Step 4B-v2 Tested & Rejected:** `goob4_p4b_pwdeep_8B_r2` (Pairwise Deep `(768x4 -> 1024)x2 -> 1024 -> 16 -> 32 -> 1 x 8 + L2[15]` skip, `8B` samples) recovered NPS (`-19.50%`, `-0.179` plies) and hit `val.bin=0.003380` (`-10.8%`), but was even per node (`+1.16 ± 28.50` Elo, `300g` `10k` nodes) and hit H0 at `5+0.05` in `3,604` games (`894W-990L-1,720D`, **`-9.26 ± 6.52` Elo**, `LLR -2.96`). Reverted from `main` (archived locally on `nnue/phase4b-deep-head`).
>   - **Step 4C Tested & Rejected:** `goob4_p4c_g6_k8_8B` (`K=8` SCReLU `L1=1024`, `8B` samples on `full_li231m_sp200m_g6.bin`) finished the `5,000`-game cap vs `GOOB-4-p3-reg` at `1,251W-1,303L-2,446D` (`49.48%`, `-3.61 ± 5.24` Elo, `LLR -2.15`, `LOS 8.83%` at `5+0.05`; `-1.3%` mean NPS).
>   - **Step 4D Tested & Rejected (diagnostic):** `L1=128` small net (`4B`, `-192.40` Elo standalone) + `p4b-deep` static dual-net gating (`DualThreshold=150..250`) regressed to `-44.25 .. -19.71` Elo at `10k` nodes while keeping `-8.2% .. -16.2%` NPS; STC skipped. Reverted from `main` (archived locally on `nnue/phase4b-deep-head`).
>   - **Step 4D-v2 Tested & Rejected:** Search-window dual-net gating in `src/search.c` (`DualMode=0/1/2`, TT/corrhist protected) preserved per-node strength (`+25.52 ± 27.90` at `m2/t200`, `+44.25 ± 29.47` at `m1/t250`) and cut depth loss to `-0.162` plies, but `m2/t200` (`-24.18%` NPS) hit H0 at `5+0.05` in `3,444` games (`840W-935L-1,669D`, **`-9.59 ± 6.60` Elo**, `LLR -2.97`). Archived locally on `nnue/phase4d-window-dual`.
>   - **Step 4E Tested & Rejected:** `goob4_p4_g7_screlu1536_k4_12B` (plain SCReLU `(768x4 -> 1536)x2 -> 1x8`, `12B` samples on `597.7M` superset) beat `L1=1024` on all 6 val sets (`val.bin=0.003910`, `val_gen6=0.004042`, `val_gen7=0.004106`) and `+12.75 ± 27.73` Elo at `10k` nodes (`300g`), but lost **`-17.89%` NPS** (`-0.483` plies) and hit H0 at `5+0.05` in `3,120` games (`752W-831L-1,537D`, **`-8.80 ± 6.32` Elo**, `LLR -2.95`, `LOS 0.32%`).
>   - **Step 4C-v2 Tested & Rejected:** `goob4_p4c_g7_k8_12B` (`K=8`, `L1=1024` SCReLU, `12B` samples on `597.7M` superset, `-1.17%` NPS) beat `K=4` on all 6 val sets and `+13.90 ± 28.19` Elo at `10k` nodes (`300g`), peaked at `+2.85 ± 3.65` Elo (`LLR +1.17`, `LOS 93.71%`) at `10,000`g (`5+0.05`), then slid during the extension to **`+1.68 ± 3.26` Elo** (`3,166W-3,106L-6,170D`, **`LLR +0.19`**, `LOS 84.31%`) at `12,442`g; stopped & rejected.
>   - **Step 4B-v3 Tested, not accepted:** the `goob4_p4b_deep_8B` net on current code (branch `nnue/deep-head-v2`, `NNUE_DEEP=1`) with reordered neurons (`+6.1%` NPS, still `-29.6%` vs the plain head) scored **`-5.91 ± 7.89` Elo** vs the `p3-reg` net at `30+0.3` (`2,000g`, `500W-534L-966D`, `LLR -1.38`, game cap).
>   - **Phase 3.6 H1 Accepted & Promoted (2026-12-31):** `goob4_p3_g7_full598m_k4_bcp320_12B` (production recipe with `--base-cp-scale 320`, which rescales only the Lichess labels) scored **`+17.68 ± 7.82` Elo** vs `GOOB-4-g7-k4-base` at `5+0.05` (`2,006`g, `546W-444L-1,016D`, `LLR +2.99`, `LOS 100.00%`) at equal speed.
>   - **Phase 3.7 Label scale measured; scale-260 match paused (2026-12-31):** win rates from 30,000 fast games put the best Lichess `--base-cp-scale` at **`316 ± 9`**, which supports the promoted `320`. `goob4_p3_g7_full598m_k4_bcp260_12B` (scale `260`) was trained but not matched, so its strength is unknown. One label scale per self-play generation was also measured: with the positions controlled, it would remove only about 10% of the mismatch that Phase 3.6 removed, so it is not worth a training run. Details in `nnue_results_log.md`.
>   - **Step 4F Accepted on the M5, reverted for x86 (2027-01-01):** `goob4_thr7_w512_warm_8B` (threat inputs) scored **`+13.71 ± 6.86` Elo** at `5+0.05` (`2,586`g, `LLR +2.97`) and **`+11.87 ± 6.35`** at `30+0.3` (`2,900`g, `LLR +2.95`) vs `GOOB-4-g7-k4-bcp320` on an Apple M5, but **`-6.56 ± 5.58`** at `6+0.1` (`4,397`g, `LLR -2.99`, H0) on an AVX2 laptop, where it costs `29%` NPS instead of `20%`. One net is used on every platform, so the Phase 3.6 net is production again and `NNUE_THREATS` defaults to `0`.
>   - **Accepted baseline:** `goob4_p3_g7_full598m_k4_bcp320_12B` (Phase 3.6) is the production net (`src/weights/quantised.bin`).
>   - **Rule since 2027-01-01:** changes that cost speed must pass on both the Mac and an x86 machine before they go to `main`.
> - **Phase 5 (Post-net SPSA `full4`, NPS profiling, cross-platform GOOB 4 verification):**
>   - **Hot-Path NPS Profiling & Micro-Optimizations — H1 Accepted & Merged (`opt/phase5-hotpath-nps`, Round 66, `1fc4e0b`):** 100% node-identical speedups (`rootNode`-first `UciCurrMoveTime`, `NOINLINE nnue_eval_fresh`, NEON accumulator/Finny + 16/32-wide unrolled forward/fused kernels, `mp_getBestIndex` register hoist + quiet-scoring cleanup, packed `S_MAGIC`, SEE `bb & -bb` / `SEEPieceValues[pt]`): **`+19.91% ± 3.89%` (`bench 12`) / `+19.64% ± 2.74%` (`bench.py 12`) paired NPS** vs `GOOB-4-smp-base`, **`+25.86 ± 12.15` Elo** (`794`g, `219W-160L-415D`, `53.72%`, `LOS 100.00%`, `LLR +2.96` H1 accepted at `5+0.05`, `1T`, `Hash=64MB`, `book.epd`). Merged on `main`.
>   - **Remaining:** Cross-platform GOOB 4 release builds & verification matches (`GOOB 4 vs GOOB 3` STC/LTC/4T).

---

## Baseline Snapshot (GOOB 3)

| Item | GOOB 3 Value | Source |
| :--- | :--- | :--- |
| **Release Tag / Commit** | `3.0` (`a6c9dca`, verification `15e1eff`) | [`GOOB_3_RELEASE_VERIFICATION.md`](GOOB_3_RELEASE_VERIFICATION.md) |
| **Production NNUE** | Gen-3 (`exp_r2_gen3/A`), `6,326,336` bytes, SHA-256 `7f18a0fb...` | [`GOOB_3_RELEASE_VERIFICATION.md`](GOOB_3_RELEASE_VERIFICATION.md) |
| **NNUE Topology** | `(768x4 -> 1024)x2 -> 1x8` SCReLU, `NNUE_MIRROR=1`, `NNUE_KING_BUCKETS=4`, Finny cache | [`src/nnue_loader.h`](../src/nnue_loader.h) |
| **Built-in `bench 12` (30 pos)** | `1,515,605` nodes (`2,626,698` nps on Apple Silicon `arm64` universal) | [`GOOB_3_RELEASE_VERIFICATION.md`](GOOB_3_RELEASE_VERIFICATION.md) |
| **`tools/sprt/bench.py` (16 pos, d12)** | `680,105` nodes (`2,720,420` nps on Apple Silicon `arm64` universal) | [`GOOB_3_RELEASE_VERIFICATION.md`](GOOB_3_RELEASE_VERIFICATION.md) |
| **Release Strength Match** | `+504.32 ± 48.49 Elo` vs GOOB 2.1 (`451W - 3L - 46D`, 500 games, `6+0.06`, 1T, 32 MB) | [`GOOB_3_RELEASE_VERIFICATION.md`](GOOB_3_RELEASE_VERIFICATION.md) |
| **Current `main` (`GOOB 4-BETA`)** | `goob4_p3_g7_full598m_k4_bcp320_12B` is `src/weights/quantised.bin` (2026-12-31, restored 2027-01-01; sha256 `5637fb02…`; the threat net preserved as `src/weights/quantised_goob4_thr7_w512_8B.bin`, the Phase 3.5 net as `src/weights/quantised_goob4_g7_k4_old.bin`, `GOOB-4-p3-reg` as `src/weights/quantised_goob4_p3_reg_old.bin`, Gen-3 as `src/weights/quantised_goob3_gen3_old.bin`; `bench.py 12 = 621,595` nodes, built-in `bench 12 = 1,371,629` nodes; `tools/sprt/bin/GOOB-4-thr7w512-8B`, `GOOB-4-g7-k4-bcp320`, `GOOB-4-g7-k4-base`, `GOOB-4-p5p1-base`, `GOOB-4-p3-reg`, `GOOB-3-base` frozen) | [`nnue_results_log.md`](nnue_results_log.md) |

---

## 1. Plateau Diagnosis (Grounded in GOOB 3 Logs & Code)

Inspecting the Round 2 NNUE logs, search PR evaluations, and `src/` reveals **why** progress slowed down and where the largest unclaimed Elo remains:

### 1.1 Search Maturity
* After **54 PR evaluation rounds** ([`search_pr_evaluations_oct2026.md`](search_pr_evaluations_oct2026.md)), the major +10–30 Elo search fundamentals (PVS, aspiration windows, `excludedMove` singular + double/triple extensions, ProbCut with QSearch pre-filter, NMP verification with `cutNode` alternation, Cuckoo upcoming repetition, 4-table correction history, from-to butterfly + continuation + pawn history, check-evasion move picker) are already implemented and verified.
* Individual search ideas naturally yield **+1–5 Elo** at this stage, so trying to push another +50 Elo purely from ad-hoc search heuristics will feel like a plateau.

### 1.2 NNUE Training Loop & Architecture Ceiling
In [`nnue_results_log.md`](nnue_results_log.md), every late Round 2 NNUE experiment stalled under the same training setup:
* **Gen-4** (`+0.1 ± 2.9` Elo, stopped at 17,526 games), **Gen-5 at 10k nodes** (`-2.16 ± 3.77` Elo, H0 rejected), and **8 king buckets (`K8`)** (`-6.75 ± 5.66` Elo, H0 rejected) all failed despite lower validation MSE.
* **Warm-start trap:** The from-scratch budget check (`3B samples` on the Gen-3 mix, `lr 1e-3 -> 1e-6`) lost **`-44.45 ± 12.76` Elo** against the Gen-3 net. Because GOOB 3's net depends on its long warm-start chain, any architecture change trained from scratch in PyTorch at that budget starts ~44 Elo behind.
* **Root causes in the data & trainer ([`nnue_dataset.py`](../tools/nnue_project/scripts/nnue_dataset.py), [`train.py`](../tools/nnue_project/scripts/train.py), [`nnue_results_log.md`](nnue_results_log.md)):**
  1. **Severe WDL scale mismatch:** Phase 1 and Phase 6 audits measured GOOB's actual cp-to-outcome scale at **`K = 141–164`** (`K = 152.5` on Gen-3, `K = 164.2` on Gen-4), yet [`nnue_dataset.py`](../tools/nnue_project/scripts/nnue_dataset.py#L171) still maps evals using `CP_SCALE = 400.0` (`sigmoid(cp_stm / 400)`) and blends with `0 / 0.5 / 1` WDL outcomes (`wdl_lambda = 0.75`). At +300 cp, GOOB wins ~87–90% of games, while `sigmoid(300 / 400) = 0.68`.
  2. **Plain MSE (`p = 2.0`) loss:** [`train.py`](../tools/nnue_project/scripts/train.py#L463) uses standard `nn.MSELoss()`, whereas modern NNUE trainers typically use power-law loss (`|pred - y|^2.5` or `2.6`) to focus capacity on decisive/close errors.
  3. **75% static Lichess anchor:** Despite generating ~200M self-play positions across `Gen-2..5` (~50M per generation), every training mix kept **75% Lichess** (`data/train.bin`: Stockfish-labeled, no WDL results, only `1.7%` bucket-0 endgames vs `5.9%` in self-play).
  4. **Unbalanced datagen book:** `tools/book.epd` (and the training-machine split `book_datagen.epd` logged in Round 2) is UHO-skewed with a **+97 cp mean White advantage**, giving Gen-3 (`50.8%` White wins vs `20.9%` Black wins) and Gen-4 (`49.7%` vs `20.9%`) heavily lopsided game outcomes.
  5. **Training throughput bottleneck:** PyTorch in `train.py` runs at **~270k–285k samples/s** on the GTX 1660 SUPER. A specialized CUDA sparse-NNUE trainer (such as `bullet` or custom CUDA kernels) achieves **2M–5M+ pos/s** on the same class of GPU, making multi-billion-sample from-scratch runs practical.
  6. **No cross-perspective nonlinearity:** `(768x4 -> 1024)x2 -> 1x8` concatenates `[us_act | them_act]` into a single linear dot product per material bucket. White's and Black's accumulators never interact nonlinearly before the output.
  7. **Hardware note:** During the Round 2 from-scratch run, a non-ECC RAM page-cache bit-flip corrupted record `13,170,027` in RAM (`0x00 -> 0x80` on square f8). Memory stability must be verified before long GOOB 4 training runs.

### 1.3 Unexploited Search, Tuning, and SMP Gaps in `src/`
* **Coarse LMR adjustments:** Round 29 converted `LMRTable` to `1024`-scaled fixed-point (`1024 = 1 ply`), yet [`src/search.c`](../src/search.c#L815-L832) still uses rigid `±1024` integer steps for `!improving`, `!pvNode`, `inCheck`, `isSpecial`, `cutNode`, and `ttCapture`.
* **Stale SPSA & hardcoded heuristics:** The last merged full SPSA was `full1` (Round 24; `full2` in Round 28 was stopped at +0.61 ± 2.48 Elo before Rounds 29–54 rewrote ProbCut, fixed-point LMR, check evasions, from-to history, TT fail-low preservation, NMP `cutNode`, and capture-history SEE). Moreover, several high-impact constants are **not** in [`src/tune.h`](../src/tune.h):
  * Time management formulas: Round 58 (`tm/pr1-correctness-overhead`) fixed 64-bit TM arithmetic, the sub-second cyclic guard, default `Move Overhead = 10` ms, sudden-death `minOpt` removal, and main-thread 512-node `checkUp()`, while the Stockfish-derived scaling constants in [`src/uci.c`](../src/uci.c#L487-L543) and [`src/search.c`](../src/search.c#L1462-L1494) remain hardcoded and untuned.
  * `LateMovePruningCounts[2][9]` in [`src/search.h`](../src/search.h#L20-L23).
  * `CORR_UP_PAWN_W`, `CORR_UP_MINOR_W`, `CORR_UP_NONPAWN_W` in [`src/correction.c`](../src/correction.c#L27-L29).
  * Move-ordering constants (`MVVAugment` in [`src/movepicker.c`](../src/movepicker.c#L11), `SEEPieceValues`, and per-slot continuation history weights).
* **No drawish-endgame eval scaling:** GOOB only deflates eval on the 50-move clock (`adjustEvalOnFmr` in [`src/search.c`](../src/search.c#L131-L134)). Generic `(210 + material) / 256` phase scaling was tested in Round 56 and reverted (small/slow gain given 8 NNUE output buckets); only drawish-endgame-specific scaling remains a candidate.
* **Multi-thread Lazy SMP bottleneck:** In [`src/board.h`](../src/board.h#L98-L108), `S_SHARED_TABLES` shares **all** history and correction tables (`continuation`, `chist`, `histtable`, `cmtable`, `pawnCorrHist`, `nonPawnCorrHist`, `minorCorrHist`, `pawnHist`, `contCorrHist`) globally across all worker threads:
  * Every beta cutoff and correction update causes cross-core cache-line invalidations and non-atomic `int16_t` data races.
  * Privatizing all of `S_SHARED_TABLES` regressed in Round 55 (`4T`, `-16.81 ± 14.23` Elo due to a 4x working set and slower warmup on the 6 MB `pawnHist` + correction tables), so future SMP work should isolate only the small hot tables (`histtable`, `chist`, `cmtable`) while adding worker diversification beyond `ScoreWindow + (threadNum % 8)` ([`src/search.c`](../src/search.c#L1283)).

---

## 2. Hard Rules & Previously Rejected Ideas

### 2.1 Development Constraints (from `AGENTS.md`)
1. **NNUE Protection:** Never overwrite, delete, modify, or replace existing datasets, weights, checkpoints, or generated artifacts (`data/`, `data_gen*/`, `checkpoints/`, `src/weights/quantised*.bin`). Always write new runs to new directories (e.g., `data_gen6/`, `checkpoints/goob4_*/`).
2. **Reference Sources:** Use only the local reference engines (`Stockfish-sf_19`, `berserk-14`, `Ethereal-14.00`, `Ethereal-12.75`, `Schoenemann-0.5.0`, `c4ke-main`) — do not search the web for chess-engine implementations.
3. **One Logical Change per PR/SPRT:** Never bundle unrelated search or NNUE changes into one test.
4. **Correctness Before Elo:** Every `src/` change must pass:
   * `perft` / `perfttest`
   * Built-in `test` (7 TT unit tests)
   * `eval` symmetry checks (`Eval` == `Eval Mirrored` == `Eval H-Mirrored` on symmetric/startpos)
   * `tools/test_incremental` (if NNUE or `makemove.c` changed)
   * `python3 tools/sprt/bench.py <binary> 12`
5. **Testing Gates (`tools/sprt/run_sprt.sh`):**
   * Standard SPRT or >= 500-game match against the exact pre-change baseline (`Hash`, `Threads`, `TC`, `Book` identical).
   * Confirm major search/NNUE changes at **LTC** (`30+0.3` or `60+0.6`), not just bullet STC (`5+0.05`).
   * Test SMP changes at **`Threads=4` or `8`** in addition to 1-thread non-regression.
6. **Documentation Sync:** Keep `src/README.md` and `tools/README.md` (and `tools/nnue_project/README.md`) synchronized whenever `src/` or `tools/` changes.

### 2.2 Previously Rejected Ideas (Do Not Re-Test Unchanged)
| Experiment | Round / Log | Outcome | Only Revisit If... |
| :--- | :--- | :--- | :--- |
| `search/tt-value-as-eval` | Search PR 1 | `-25.9 ± 16.4` Elo | Never replace static eval inputs (`improving`, hindsight) with bounded TT scores |
| `search/history-updates` (capture-cutoff quiet malus) | Search PR 2 | `-17.4 ± 25.5` Elo | N/A |
| `search/qs-checks` | Search Round 3 | `-4.3 ± 9.6` Elo | Only with strict check-evasion pruning / selective checks |
| `search/qsearch-tt-store` | Search PR 3 | Slight negative | N/A |
| `search/ttPv` flag in LMR | Search Round 19 | Rejected | After SPSA / fractional LMR overhaul |
| `search/cutoff-count` LMR | Search Round 20 | Rejected | N/A |
| `search/opponent-worsening-rfp` | Search Round 23 | Rejected | N/A |
| `Razoring` / `Surprise-SRD` / `STAGE_FOLLOWUP_MOVE` | Search Rounds 17, 24, 42 | Removed via ablation/SPRT | Do not re-add |
| `fix/history-color-aliasing` (all tables doubled) | Search Round 35 | `+0.43 ± 2.03` (H0) | Only test separating `chist`/`continuation` without bloating `pawnHist` > 6 MB |
| `search/pv-alpha-raise-reduce` | Search Round 50 | Rejected | N/A |
| `search/noisy-lmr-cutnode` | Search Round 52 | Rejected | N/A |
| `smp/per-thread-tables` (full `S_SHARED_TABLES` per worker) | Search Round 55 | `-16.81 ± 14.23` Elo (`4T`, `LLR -1.04`, stopped at 600g — no verdict, rejected for now) | Only test isolating small hot tables (`histtable`/`chist`/`cmtable`) while keeping `pawnHist`/correction tables shared |
| `smp/selective-hot-tables` (`histtable`/`chist`/`cmtable` per worker, `82 KB`) | Search Round 65 | `-2.59 ± 4.38` Elo (`4T`, `10+0.1`, `LLR -2.45`, stopped at 6,040g — rejected & reverted; `+6.10%` 4T NPS) | Cross-thread sharing of main/capture/CM history beats `+6.1%` NPS on M5 unified memory; only revisit on multi-socket/NUMA or with atomic/striped updates |
| `smp/worker-diversification` (depth-skip + `voteDepth`-weighted voting) | Search Round 67 | `-12.62 ± 9.81` Elo (`4T`, `10+0.1`, `LLR -2.96` H0 accepted in `1,102`g — rejected & reverted; `+1.17` plies, `-1.26%` 4T NPS) | Aggressive depth-skipping + `* voteDepth` hurt `4T` tactical quality despite deeper nominal depth; only revisit milder single-factor changes (e.g. `completed >= activeThreads / 2` alone without `skipSize`/`* voteDepth`) |
| `search/material-eval-scaling` (`(210 + material) / 256`) | Search Round 56 | `+2.76 ± 3.34` Elo (`1T`, `LLR +1.30`, stopped at 11,842g — no verdict, not accepted) | NNUE already has 8 material buckets + Stockfish-labeled training data; only revisit with drawish endgame-specific scaling (e.g. OCB) if needed |
| `search/major-corr-hist` (`majorHash` / `majorCorrHist`) | Search Round 57 | `+1.31 ± 3.63` Elo (`1T`, `3+0.03`, `LLR -1.72` on `[0, 5]`, stopped at 10,838g — not accepted & reverted) | Already partially covered by `nonPawnCorrHist[WHITE/BLACK]` + `pkHash`; only revisit with unified tuning if SPSA warrants it |
| `tm/pr2-continuous-node-effort` (`nodeFactor = 2.0 - 1.5 * bestPct`) | Search Round 59 | `-2.73 ± 4.06` Elo (`1T`, `6+0.06`, `LLR -2.95` H0 accepted in 7,134g — rejected & reverted) | Already extends volatile positions via `fallingEval * reduction * bestMoveInstability`; only revisit as a high-effort-only reduction taper (Stockfish 19 `highBestMoveEffort`) or jointly tuned via SPSA in `tune.h` |
| `tm/pr3a-smooth-time-reduction` | `tools/sprt/logs/tm3a-stc.log` (Dec 14, 2026) | `-3.10 ± 5.35` Elo (`1T`, `6+0.06`, `1034W - 1074L - 2370D`, `LLR -1.85` at 4,478g — stopped early & discarded, not merged) | Only revisit if jointly tuned with the other TM scaling constants via SPSA in `src/tune.h` |
| `tm/pr3b-intra-smp-bestmove-changes` | Search Round 60 | `+0.13 ± 4.65` Elo (`1T`, `6+0.06`, `1255W - 1253L - 2768D`, `LLR -0.73` stopped at 5,276g — not accepted & reverted) | Only revisit alongside `Threads >= 4` testing or unified TM SPSA tuning in `src/tune.h` |
| `tm/pr4-increase-depth` (`elapsed <= 0.50 * totalTime`) | Search Round 61 | `-0.18 ± 3.08` Elo (`1T`, `6+0.06`, `3103W - 3110L - 7225D`, `LLR -2.04` stopped at 13,438g — not accepted & reverted) | Throttling `baseDepth` at `0.50 * totalTime` re-searches completed depths in bullet without gain |
| `tm/pr5-spsa-tune` (`tm_spsa1`, 19 `TM...` params) | Search Round 62 | `-2.97 ± 6.23` Elo (`1T`, `6+0.06`, `LLR -1.33` stopped at 2,924g — not accepted & reverted) | 10k SPSA games barely moved TM constants (~1–3% noise); needs 50k+ games or joint tuning only if TM architecture changes |
| `search/fractional-lmr` (`lmr_frac1`, 16 LMR params) | Search Round 63 | `-1.88 ± 5.03` Elo (`1T`, `5+0.05`, `LLR -1.54`, 5,000g cap — rejected & reverted) | `r_end=0.002` at 4k iters starved `1024`-scale params (`rms_walk=19.6`); tested jointly in Round 64 (`full4`) |
| `spsa/full4` (`full4`, 92 params incl. fractional LMR, quadratic LMP, MVV/ContHist/CorrUp) | Search Round 64 | `+0.69 ± 3.82` Elo (`1T`, `5+0.05`, `LLR -0.64`, stopped at 9,000g — reverted) | Mirrors Round 28 (`full2`, `+0.61 ± 2.48`); only revisit after a major NNUE architecture change (e.g. Phase 4B deep head) |
| `search/evaldiff-history` (`s1-evaldiff`) | Search Round 68 | `-3.50 ± 6.41` Elo (`1T`, `5+0.05`, `684W - 713L - 1483D`, `LLR -1.40`, stopped at 2,880g, no SPRT verdict; rejected, never merged) | Only with different scaling (e.g. offset/multiplier tuned by SPSA) or with Stockfish's pawn-history half added |
| `search/soft-fail-high` (`s1-softbeta`) | Search Round 69 | `+2.19 ± 5.56` Elo (`1T`, `5+0.05`, `1011W - 985L - 2128D`, `LLR +0.26`, stopped at 4,124g, no SPRT verdict; not merged) | Inconclusive, not disproved: may be resumed to a verdict unchanged |
| `wdl_lambda = 1.0` / `0.5` at `CP_SCALE=400` | NNUE Round 2 Phase 4 | `0.0` / `-21.0` Elo | Re-test `λ` only **after** fixing `CP_SCALE` to ~155 |
| `K8` warm-start on 400M / 75% Lichess | NNUE Round 2 Phase 7 | `-6.75 ± 5.66` Elo | Re-test only from scratch on 300M+ pure/balanced self-play |
| `Gen-4` / `Gen-5` 400M warm-start on 75% Lichess | NNUE Round 2 Phases 8–9 | `+0.1` / `-2.2` Elo | Superseded by Phase 3 pipeline overhaul |
| `goob4_p3_mix80_5B` (Phase 3.3 Run A: `cp_scale=155`, 80% SP) | `tools/sprt/logs/goob4-p3-mix80-stc.log` | `-31.27 ± 13.40` Elo (`1T`, `5+0.05`, `LLR -2.39`, stopped at 880g) | Eval scale compression; keep `cp_scale=400` and full-dataset calibration |
| `goob4_p3_full381m_8B` (Phase 3.3 Run C: `p=2.6`, unscaled FT LR, `bd=1e-4`) | `tools/sprt/logs/goob4-p3-full381m-stc.log` | `-14.25 ± 11.29` Elo (`1T`, `5+0.05`, `LLR -1.60`, stopped at 1,000g) | Replaced by regularized `Run D` (`ft_lr_scale=0.5`, `wd=0.005`, `bd=0.015`, `p=2.0`) |
| `goob4_p4a_pw1536_8B` (Phase 4A: `PairwiseCReLU L1=1536, K=4`) | `tools/sprt/logs/goob4-p4a-vs-p3reg-stc.log` | `-19.32 ± 8.97` Elo vs `GOOB-4-p3-reg` (`1T`, `5+0.05`, `LLR -2.96` H0 in 1,836g) | Only revisit on a much larger balanced self-play pool or with faster/deeper arch |
| `goob4_p4b_deep_8B` (Phase 4B: SCReLU Deep `2048->16->32->1x8 + skip`) | `tools/sprt/logs/goob4-p4b-deep-vs-p3reg-stc.log` | `-12.07 ± 7.27` Elo vs `GOOB-4-p3-reg` (`1T`, `5+0.05`, `LLR -2.96` H0 in 2,764g; `-31.0%` NPS, `-0.529` plies); `+22.03 ± 30.36` at `10k` nodes (`300g`, not accepted on nodes alone) | Only revisit with LTC testing, sparsity regularization (`nnz4 < 25%`), or search-window dual gating |
| `goob4_p4b_pwdeep_8B_r2` (Phase 4B-v2: Pairwise Deep `1024->16->32->1x8 + skip`) | `tools/sprt/logs/goob4-p4b-pwdeep-vs-p3reg-stc.log` | `-9.26 ± 6.52` Elo vs `GOOB-4-p3-reg` (`1T`, `5+0.05`, `LLR -2.96` H0 in 3,604g; `-19.5%` NPS, `-0.179` plies); `+1.16 ± 28.50` at `10k` nodes (`300g`) | Only revisit at wider L1 (`1536+`) with higher sparsity / faster inference |
| `goob4_p4d_small128_4B` + `p4b-deep` (Phase 4D: Static Dual-Net `|smallEval| >= th`) | `tools/sprt/logs/goob4-p4d-th*-10kn.log` | `-19.71 .. -44.25` Elo at `10k` nodes (`th=250..150`, `300g`; `small128` alone `-192.40`); `-8.2% .. -16.2%` NPS; STC skipped | Only revisit with a stronger small net or search-window (`|eval - beta|`) gating |
| `goob4_p4d_wdual` (Phase 4D-v2: Search-Window Dual-Net `m2, th=200`) | `tools/sprt/logs/goob4-p4d-wdual-m2-th200-stc.log` | `-9.59 ± 6.60` Elo vs `GOOB-4-p3-reg` (`1T`, `5+0.05`, `LLR -2.97` H0 in 3,444g; `-24.2%` NPS, `-0.162` plies); `+25.52 ± 27.90` at `10k` nodes (`300g`) | Only revisit with a stronger/faster small net (e.g. PSQT-only / `p90 < 100 cp`) or sparse big net |
| `goob4_p3_g6_k4_8B` (Phase 3.4 Run E: `50M` `data_gen6` in `431M` mix) | `tools/sprt/logs/goob4-g6-k4-vs-p3reg-stc.log` | `+2.12 ± 2.66` Elo vs `GOOB-4-p3-reg` (`1T`, `5+0.05`, `LLR +1.00`, stopped at 19,680g) | `50M` `data_gen6` was only `11.6%` of the `431M` pool; need larger balanced SP share |
| `goob4_p4c_g6_k8_8B` (Phase 4C Run F: `K=8` SCReLU `L1=1024` in `431M` mix) | `tools/sprt/logs/goob4-g6-k8-vs-p3reg-stc.log` | `-3.61 ± 5.24` Elo vs `GOOB-4-p3-reg` (`1T`, `5+0.05`, `LLR -2.15`, `LOS 8.83%`, 5,000g cap) | Lower val MSE didn't convert to Elo on the mostly-Lichess/v2 `431M` pool; only revisit on a much larger balanced SP pool |
| `goob4_p3_g7_clean_k4_10B` (Phase 3.5 Option 1: `448.2M` clean mix dropping `gen1..5`) | `tools/sprt/logs/goob4-g7-clean-k4-stc.log` | `-0.90 ± 3.69` Elo vs `GOOB-4-p5p1-base` (`1T`, `5+0.05`, `LLR -2.03`, `LOS 31.56%`, 10,000g cap) | Dropping sharp UHO `gen1..5` hurt `val_gen3..5` MAE by `+13..23 cp`; keeping them in the `597.7M` superset (`Option 2`) won `+9.57` Elo H1 |
| `goob4_p4_g7_screlu1536_k4_12B` (Phase 4E: plain SCReLU `L1=1536, K=4` on `597.7M` superset) | `tools/sprt/logs/goob4-g7-l1536-k4-stc.log` | `-8.80 ± 6.32` Elo vs `GOOB-4-g7-k4-base` (`1T`, `5+0.05`, `LLR -2.95` H0 in 3,120g; `-17.89%` NPS, `-0.483` plies); `+12.75 ± 27.73` at `10k` nodes (`300g`) | Only revisit at LTC or with sparse/faster inference; STC favors near-zero-NPS upgrades (`K=8/12/16` + PSQT at `L1=1024`) |

---

## 3. Phased GOOB 4 Roadmap

### Phase 0: Baseline Freeze & Pre-Flight Checks
1. **Baseline & Tooling:**
   * **[Done]** Frozen `tools/sprt/bin/GOOB-3-base` (`bench.py 12 = 680,105` nodes), bumped to `GOOB 4-BETA`, and added macOS/`fastchess` SPSA tooling (`d7207a7`).
   * **[Pending]** Verify `tools/sprt/run_sprt.sh` uses `tools/book_test.epd` (or non-datagen openings) for NNUE tests.
2. **[Pending]** Run a memory test (`memtest86+` or equivalent) on the Linux training PC to rule out further RAM bit-flips before running multi-hour GPU training or SPRTs.

---

### Phase 1: Quick Wins in Search, Tuning & Time Management
*Goal: Claim immediate +15 to +35 Elo on top of GOOB 3's mature search before touching NNUE.*

1. **[Tested & Reverted — Rounds 63–64] Fractional Fixed-Point LMR (`src/search.c`, `src/tune.h`):**
   * Tested via `lmr_frac1` (Round 63: `-1.88 ± 5.03` Elo, 5,000g cap) and jointly in `full4` (Round 64: `+0.69 ± 3.82` Elo, stopped at 9,000g); both reverted.
2. **[Tested & Reverted — Round 64] Expose Hardcoded Search Tables in `src/tune.h`:**
   * Quadratic LMP, correction-history update weights, and move-ordering weights tested jointly in `full4` (92 params, `+0.69 ± 3.82` Elo, stopped at 9,000g) and reverted.
3. **Time Management Overhaul & Tuning (`src/uci.c`, `src/search.c`, `src/tune.h`):**
   * **[Done]** PR 1 (`tm/pr1-correctness-overhead`, Round 58, `a17c5a0`): 64-bit TM arithmetic, `movestogo == 0` sub-second cyclic guard, default `Move Overhead = 10` ms, removal of sudden-death `minOpt` floor, main-thread 512-node `checkUp()` (`+29.36 ± 10.27` Elo `6+0.06` H1; `+1.92 ± 4.34` Elo `30+0.3` `LLR +2.37`; `0` vs `8` timeouts in `3+0`; `+8.34 ± 16.22` Elo in `40/10`).
   * **[Rejected / Reverted]** PR 2 (`tm/pr2-continuous-node-effort`, Round 59, H0 `-2.73 ± 4.06` Elo in 7,134g), PR 3a (`tm/pr3a-smooth-time-reduction`, stopped at 4,478g, `-3.10 ± 5.35` Elo, `LLR -1.85`), PR 3b (`tm/pr3b-intra-smp-bestmove-changes`, Round 60, stopped at 5,276g, `+0.13 ± 4.65` Elo, `LLR -0.73`), PR 4 (`tm/pr4-increase-depth`, Round 61, stopped at 13,438g, `-0.18 ± 3.08` Elo, `LLR -2.04`), and PR 5 (`tm/pr5-spsa-tune`, Round 62, `tm_spsa1` 10k games, validation stopped at 2,924g, `-2.97 ± 6.23` Elo, `LLR -1.33`).
4. **Targeted New Search Features (One PR Each):**
   * **[Tested & Reverted — Round 56]** Generic material/phase eval scaling (`(210 + material) / 256`); only revisit drawish-endgame-specific scaling (e.g. OCB) if needed.
   * **[Tested & Reverted — Round 57]** Major-piece correction history (`majorCorrHist`).
   * **[Pending]** Depth-scaled combined quiet-history pruning: test replacing/augmenting fixed `CounterMovePruningDepth` / `FollowUpMovePruningDepth` with `hist < -margin * depth` (or `lmrDepth`).
   * **[Pending]** Revisit remaining inconclusive candidates after `full3` retuning (`opt/partial-sort-quiets` Round 43, `search/discovered-checks-ordering` Round 44) — noting Round 37 (`search/good-noisy-hist-see`) was already superseded and merged by Round 53 (`search/good-noisy-chist-see`, `25cd6cd`), and Round 46 (`search/tm-continuous-effort`) was superseded & rejected by Round 59.
5. **[Tested & Reverted — Round 64] Full Post-Round-54 SPSA Retune (`full4`):**
   * Tested 92 params (10k iters / 40k games); validation stopped at 9,000g (`+0.69 ± 3.82` Elo, `LLR -0.64`) and reverted. Only revisit after a major accepted NNUE upgrade.

---

### Phase 2: Multi-Thread (Lazy SMP) Overhaul
*Goal: Unlock +20 to +40+ Elo multi-core scaling (`Threads=4..16`) for CCRL/real-world play.*

1. **Make Hot History Tables Thread-Local (`src/board.h`, `src/search.c`):**
   * **[Tested & Reverted — Rounds 55, 65]** Full `S_SHARED_TABLES` privatization (Round 55: `-16.81 ± 14.23` Elo at `4T`, 600g) and selective `chist`/`histtable`/`cmtable` privatization (`82 KB`/thread, Round 65: `+6.10%` 4T NPS but `-2.59 ± 4.38` Elo at `4T` `10+0.1`, `6,040`g, `LLR -2.45`). Keep all tables shared on M5 unified memory.
2. **[Pending] Thread Diversification in `IterativeDeepening()` (`src/search.c`):**
   * Currently workers only differ by `delta = ScoreWindow + (threadNum % 8)`.
   * Study `Stockfish-sf_19` and `berserk-14` worker diversification (e.g., odd/even thread depth skips when multiple threads are already on the same depth, or slight per-thread aspiration/LMR offset).
3. **[Pending] Multi-Thread Verification:**
   * Measure `1T / 2T / 4T / 8T` NPS scaling before and after.
   * Run a dedicated **multi-thread SPRT (`Threads=4`, `10+0.1` or `15+0.15`, `Hash=64`)** vs baseline, plus a `1T` non-regression check.

---

### Phase 3: Unlocking From-Scratch NNUE Training & Data Pipeline Overhaul
*Goal: Break the -44.5 Elo from-scratch deficit and surpass GOOB 3's Gen-3 net cleanly from zero, removing the warm-start dependency.*

1. **Fix Target Calibration & Loss Function:**
   * **WDL Scale (`CP_SCALE`):** Audit and align the training sigmoid scale with GOOB's actual game outcomes (`K ≈ 155` instead of `400.0` in [`nnue_dataset.py`](../tools/nnue_project/scripts/nnue_dataset.py#L171)), while keeping engine `NNUE_SCALE` decoupled or rescaled cleanly at export so search pruning margins stay calibrated (verify via `eval` and `SPSA`).
   * **Power-Law Loss:** Replace `nn.MSELoss()` (`p = 2.0`) with power-law loss (`|pred - target|^2.5` or `2.6`).
   * **LR Schedule:** Use warmup + multi-billion-sample superbatch cosine schedule instead of 400M-sample low-LR fine-tuning.
2. **Upgrade Training Backend to High-Throughput CUDA:**
   * Replace or supplement [`train.py`](../tools/nnue_project/scripts/train.py) (~270k pos/s on GTX 1660 SUPER) with a specialized CUDA sparse-NNUE trainer (such as **`bullet`**, whose `1.98` clipping and SCReLU quantization conventions GOOB already matches, or a custom CUDA kernel).
   * Target **2M–5M+ pos/s**, cutting a 5B–10B-sample from-scratch run from ~10 hours to **~20–45 minutes**.
3. **Taper Off Lichess Using Existing 200M Self-Play Pool:**
   * Using the existing read-only `Gen-2..5` datasets (~200M self-play positions) mixed into a **new** directory (never modifying existing files), run controlled from-scratch comparisons at **50% -> 75% -> 100% self-play** vs GOOB 3's Gen-3 net.
   * Re-test `--wdl-lambda` (`0.5 / 0.75 / 1.0`) once `CP_SCALE` is calibrated to ~155.
   * **Exit Gate for Phase 3.3:** A from-scratch `(768x4 -> 1024)x2 -> 1x8` net that **equals or beats GOOB 3's Gen-3 net** in STC and LTC SPRT.
4. **Datagen v3 (Balanced, Decorrelated Self-Play Pool):**
   * Once Phase 3.3 proves from-scratch training works, upgrade [`tools/datagen.c`](../tools/datagen.c) to generate a new 300M–600M+ self-play pool (`data_gen6+/`):
     * **Balanced openings:** Replace the +97 cp White-biased UHO book for datagen with balanced openings (e.g. `startpos` + 8–9 random legal plies, a balanced opening suite, or DFRC) + tighter `--max-open-eval 250–300`.
     * **Soft-node limit:** Stop only at iteration boundaries (or soft/hard node pair) to avoid wasting nodes on aborted iterations.
     * **Decorrelation / subsampling:** Randomly skip a fraction of quiet plies (or filter extreme eval-jump positions) so adjacent positions from the same game are less correlated.

---

### Phase 4: NNUE Architecture Upgrade for GOOB 4
*Goal: +40 to +120+ Elo from stronger evaluation representation, trained from scratch using the Phase 3 pipeline.*

Every candidate below must pass:
* Export + [`check_net.py`](../tools/nnue_project/scripts/check_net.py) bit-exact float-vs-quantized validation
* `test_incremental` across all piece/king-bucket boundaries
* Paired 1-thread NPS measurement vs GOOB 3
* **Both STC (`5+0.05`) and LTC (`30+0.3`) SPRT** (architecture changes often cost 5–15% NPS at STC while gaining heavily at LTC)

1. **Step 4A — Pairwise Multiplication + Wider L1 (`1024 -> 1536`):**
   * Lowest-risk architectural jump in [`src/nnue_loader.h`](../src/nnue_loader.h): split accumulator into pairs and multiply (`Pairwise SCReLU` or `Pairwise CReLU`), giving quadratic cross-feature interactions with minimal inference latency overhead.
   * Bump `GOOBNNUE` architecture trailer to **v3** (recording activation type / hidden layers) and implement AVX-512, AVX2, ARM64 NEON, and scalar kernels.
2. **Step 4B — Deep Hidden Layers (`(768xK -> 1024/1536)x2 -> 16 -> 32 -> 1` x 8 Buckets + PSQT):**
   * Reference [`berserk-14/src/nn/evaluate.c`](../berserk-14/src/nn/evaluate.c) (`SPARSE_CHUNK_SIZE = 4` sparse int8 L1→L2 matmul) and [`Stockfish-sf_19/src/nnue/`](../Stockfish-sf_19/src/nnue/).
   * Adds true nonlinear cross-perspective reasoning (king safety vs attackers, passed pawn races, opposite-colored bishop fortresses) plus a fast PSQT linear bypass.
3. **Step 4C — Revisit 8–16 Factorized King Buckets:**
   * Re-test 8 or 16 king buckets **from scratch** on the 300M–600M+ balanced self-play pool (fixing the 400M / 75% Lichess failure from Round 2 Phase 7).
4. **Step 4D (Optional Stretch) — Dual-Net (Small + Big NNUE):**
   * If a deeper/wider big net cuts NPS by >15%, pair it with a tiny fast net (e.g. `L1 = 128` or `256`) used when `|staticEval - beta|` / `|staticEval - alpha|` exceeds a lazy-eval threshold, running the big net only near the search window (reference `Stockfish-sf_19`).
5. **[Done — accepted on the M5, rejected on x86, switched off 2027-01-01] Step 4F — Threat Inputs:**
   * `goob4_thr7_w512_warm_8B`: attacked-by-type and pawn-defended features (5,376) feeding the first 512 neurons. **`+13.71 ± 6.86`** Elo at `5+0.05` (H1, 2,586 games) and `+40.02 ± 9.46` at 10,000 nodes, with 20% lower NPS. At `30+0.3` on the M5: **`+11.87 ± 6.35`** (H1, 2,900 games; stopped at 1,042 games and later resumed).
   * AVX2/AVX-512 threat kernels added on 2027-01-01: identical nodes, `+21%` to `+84%` speed over the plain loops on an i5-1135G7 (GCC 13.3). The threat net still costs `25%` (AVX-512) to `29%` (AVX2) NPS there, against `20%` on the M5. An AVX2 match there at `5+0.05` stood at `-5.31 ± 7.97` Elo after 2,226 games (`LLR -1.24`, stopped without a verdict), and at `6+0.1` the threat net was **rejected** there: `-6.56 ± 5.58` after 4,397 games (`LLR -2.99`). Tuning on that laptop gained only 2% (large pages). The Phase 3.6 net is therefore production again on every platform; the threat code stays, switched off. Details: [`nnue_results_log.md`](nnue_results_log.md), Phase 4F.

---

### Phase 5: Post-Net Integration, Profiling & GOOB 4 Release
1. **Full SPSA Retune (`full4`):** Re-tune all `src/tune.h` parameters (pruning, LMR, history, correction weights, TM) on the final GOOB 4 NNUE, then verify via STC and LTC SPRT.
2. **[Done — H1 Accepted (`opt/phase5-hotpath-nps`, Round 66)] NPS Profiling & Micro-Optimizations:**
   * Profiled `bench 16` on Apple M5; implemented 100% node-identical optimizations in `src/search.c`, `src/nnue_loader.h`, `src/movepicker.c`, `src/attacks.h`, and `src/attacks.c`.
   * Result: **`+19.91%` / `+19.64%` paired NPS**, **`+25.86 ± 12.15` Elo** (`794`g, `LLR +2.96`, `LOS 100.00%`, `5+0.05` `1T` `Hash=64MB`).
3. **Cross-Platform Release Verification (matching [`GOOB_3_RELEASE_VERIFICATION.md`](GOOB_3_RELEASE_VERIFICATION.md)):**
   * Build and verify Linux x86-64 static universal, Windows x86-64 static universal, and macOS universal (`arm64` + `x86_64`).
   * Verify `test` (TT unit tests), `perft 4`, `eval` symmetry, `test_incremental`, `bench 12` cross-OS bit-identical determinism, and `qemu-x86_64` CPUID tiers.
   * Run final strength matches: **GOOB 4 vs GOOB 3** (`>= 500` games at STC `6+0.06`, `>= 500` games at LTC `30+0.3`, and `Threads=4` match).
   * Update `README.md`, `src/README.md`, `tools/README.md`, `tools/nnue_project/README.md`, and create `documentations/GOOB_4_RELEASE_VERIFICATION.md`.

---

## 4. Recommended Execution Order & Expected Impact

| Phase | Focus Area | Relative Effort | Expected Elo Gain | Primary Verification Gate |
| :--- | :--- | :--- | :--- | :--- |
| **Phase 1** | `tm/pr1` merged (`+29.4` STC); remaining: TM tuning, fractional LMR, hardcoded tables -> `tune.h`, `full3` SPSA | Low–Medium | **+15 to +35 Elo** | STC (`5+0.05`) + LTC (`30+0.3`) SPRT |
| **Phase 2** | Selective thread-local hot tables (`histtable`/`chist`/`cmtable`) + Lazy SMP diversification (revised after Round 55) | Low–Medium | **+20 to +40+ Elo** *(4T–16T)* | `Threads=4` SPRT + `1T` non-reg + NPS scaling |
| **Phase 3** | `CP_SCALE ≈ 155`, power-2.6 loss, CUDA trainer (`bullet`), Lichess taper, Datagen v3 | Medium–High | **Unlocks from-scratch** (`+45` over R2 scratch) | From-scratch net `>=` Gen-3 at STC + LTC |
| **Phase 4** | Pairwise SCReLU / L2-L3 head (`->16->32->1`) / 8–16 king buckets / Dual-net | High | **+40 to +120+ Elo** | `check_net.py`, `test_incremental`, paired NPS, STC + LTC SPRT |
| **Phase 5** | Post-net SPSA (`full4`), PGO/hot-path profiling, cross-platform release | Medium | **+10 to +25 Elo** | Cross-OS determinism + `GOOB 4 vs GOOB 3` (>= 500g STC/LTC/4T) |

---

## 5. Release & Experiment Checklist

- [ ] **NNUE Protection:** No existing files in `data/`, `data_gen*/`, `checkpoints/`, or `src/weights/quantised*.bin` modified or deleted.
- [ ] **Correctness:** `perfttest`, `test` (TT), `eval` symmetry, `test_incremental`, and `tools/sprt/bench.py <bin> 12` pass after every code/net change.
- [ ] **SPRT Discipline:** Every merged `src/` or `quantised.bin` change has a completed `tools/sprt/run_sprt.sh` log recording Games, W/L/D, Score, Elo ± error, LLR, TC, Threads, and Hash.
- [ ] **README Sync:** `src/README.md`, `tools/README.md`, and `tools/nnue_project/README.md` accurately match the final GOOB 4 implementation.
- [ ] **Release Verification:** `documentations/GOOB_4_RELEASE_VERIFICATION.md` records checksums, cross-platform `bench 12` determinism, and `GOOB 4 vs GOOB 3` match results.
