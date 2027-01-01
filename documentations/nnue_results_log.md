# NNUE Results Log (Round 2)

Results for [`NNUE_IMPROVEMENT_PLAN_ROUND2.md`](NNUE_IMPROVEMENT_PLAN_ROUND2.md).
Every block lists what was trained, on what, and how it was tested. Elo
claims come only from completed SPRTs (`tools/sprt/run_sprt.sh`).

---

## Phase 0: State, freeze, book split (2026-11-06)

### Real starting state (differs from the plan's assumptions)

| Plan assumption | Actual state on the training machine |
| :--- | :--- |
| A1: production net is D1 | Production `src/weights/quantised.bin` (sha256 `657ae4c5…`) is **`exp_datagen_d1_50m`**: D1's recipe (warm start from D1, 25% self-play, λ 0.75, AdamW, lr 1e-4, 8 epochs, seed 42, best-by-Lichess-val = epoch 7) on `data_mixed/train_d1_50m.bin` (199.8M records = all 50M Gen-2 records + 150M Lichess). Its STC test vs the previous engine (`nnue-d1-stc.log`) ended around +10 ± 19 Elo, inconclusive, and the net was promoted anyway. |
| Phase 3 trains on Gen-2 for the first time | The production net already trained on all of Gen-2 at a 25% share. An earlier Round 2 attempt (run A: 50% Gen-2, warm start from `d1_50m`, 320M samples) **lost** its SPRT (user report; its files were deleted). Phase 3 on Gen-2 is therefore not repeated. |
| A2/A5: Gen-1 (10M) still exists | The 10M Gen-1 set is gone. The generated pool is Gen-2 only (`data_gen/`, 12 workers, 50,000,404 records, 5000 nodes/move, `tools/book.epd` + 4 random plies). |
| Training runs take 15–20 h on the CPU | Training runs on the GPU (GTX 1660 SUPER, 6 GB) at about **270k samples/s**: 400M samples take about 25 minutes. CPU work (SPRTs, datagen) sets the pace. |
| A6: SPSA after a net change | Done on the production net: the full 66-parameter SPSA retune (search Round 24, +13.4 Elo) ran with `d1_50m` embedded. |

### Freeze

* SHA-256 manifest of every file in `data/`, `data_gen/`, `data_mixed/`, `checkpoints/`, `data_selfplay/` and `src/weights/` (74 files): `tools/nnue_project/r2/phase0_manifest.sha256`. Checked with `sha256sum -c --quiet` after every phase.
* Baseline engine: `tools/sprt/bin/GOOB-main-norazor` (main `7315a36`, production net, `bench.py 12` 1,083,787).

### Book split (F6)

`tools/book_test.epd` (every 10th line, 24,167 openings) for SPRTs of new nets,
`tools/book_datagen.epd` (the other 217,503) for datagen from Gen-3 on.

**`tools/book.epd` is an unbalanced (UHO-style) book.** A 20k-node search of 150
random openings gives White a mean of +97 cp (median +97.5); 68 are above +100
and none below −100. This explains Gen-2's game results (below).

---

## Phase 1: Data audit (2026-11-06)

Tool: `tools/nnue_project/scripts/data_stats.py` (read-only). Full reports in
`tools/nnue_project/r2/audit_{gen2,lichess,d1_50m_mix}.txt`.

| Statistic | Gen-2 (50.0M) | Lichess sample (5M of 231.7M) |
| :--- | :--- | :--- |
| Mate-flagged | 0.47% | 0% |
| W / D / B per record | 55.6% / 24.9% / 19.5% | no results |
| \|eval\| ≥ 500 / 1500 / 3000 | 37.9% / 3.3% / 0.5% | 9.8% / 0.2% / 0.0% |
| Output buckets 0–7 | 5.9 15.6 15.0 14.4 14.4 15.4 14.4 4.9 | 1.7 5.5 8.7 11.4 14.7 19.7 22.5 15.9 |
| 8-bucket king layout (13.3), smallest bucket | 3.8% (bucket 7) | 1.4% (bucket 7) |
| Duplicates (5M random sample) | 0.67% | 0.00% |
| **Fitted scale K** (overall) | **141** (per bucket 133–155) | n/a |
| Sign disagreement (\|eval\| > 300, lost by the favoured side) | 0.42% | n/a |

Datagen logs (769,644 games): 1-0 62.7%, 0-1 17.4%, draws 19.9%; resignation
79.3%, eval draw 14.3%, repetition 4.2%, mate 0.9%; records per game mean 64.9;
resigned with ≤ 20 records 4.5%; 1031 positions/s on 12 workers.

**Decisions (plan 7.3):**

* **K = 141 is far from 400.** At +300 cp the side to move scores 0.90, while `sigmoid(300 / 400)` = 0.68: GOOB's search scores are much more decisive than the eval target's scale assumes (the 1500 cp resignation rule adds to this). Phase 4 (λ) moves up, and both λ 1.0 and 0.5 are trained. `NNUE_SCALE` is not changed.
* Early resignations (≤ 4.5%) are under the 10% threshold, so F2 is not urgent; `--max-open-eval` is still used for Gen-3.
* The per-game draw rate (19.9%) is far below the SPRT draw rate (about 48%): the unbalanced book and the 1500 cp resignation rule both push games to decisive results.
* Duplicates are below a few percent: no dedupe.
* No 8-bucket king bucket is under 1%: the Phase 7 layout needs no merge.

---

## Phase 2: Trainer, mixer and datagen v2 (2026-11-06)

Branch `nnue/r2-tools`. Every new flag defaults to the old behaviour.

* `train.py`: `--total-samples`, `--lr-schedule step-cosine`, `--lr-min`, `--select-by {val,last}`, `--val-extra` (blended and pure-eval MSE), `--val-every` learning-curve CSV, `global_step` in checkpoints.
* `mix_data.py`: repeatable `--gen-data PATH[:cap]`, `--exclude <hold-out file>`, `--gen-share 0`.
* `datagen.c`: `--max-fifty`, `--max-open-eval`, `--draw-abs`, `--index` (F1, F2, F3, F5). F4 needed no flag: `resetContinuationTable()` already clears every history table before each game. `datagen.c` also no longer compiled (the engine had dropped `EloNodelimit`); fixed. `run_datagen.py` passes the new flags through.
* Tests: `test_r2_tools.py` 12/12 (default flags reproduce the old trainer bit for bit; `--total-samples` stops at the right step; an interrupted run resumes to the same weights; mixer base-only/exclude/caps), `test_datagen_v2.py` 9/9 (flags off byte-identical to v1), `test_datagen.py` passes.
* Finding: `train.py` never seeds the model's random initialisation, so two from-scratch runs differ. Every Round 2 run warm-starts with `--init`, which is bit-exact on the CPU.

**Best vs last check (8.2): skipped.** The production net is epoch 7 of 8
(best Lichess val); last is epoch 8, the final low-LR epoch. The two differ too
little for an SPRT to resolve within the 20k-game cap, so data experiments use
`--select-by last` as the plan's default.

---

## Phase 4: WDL lambda (2026-11-06/07)

Both runs warm-start from the production net `exp_datagen_d1_50m/nnue.pt` on its
own training set `data_mixed/train_d1_50m.bin`, so λ is the only change:
400M samples, `--lr-schedule step-cosine` 1e-4 → 1e-5, AdamW (weight decay 0,
bucket decay 1e-4), batch 8192, `--select-by last`, seed 0, extra validation set
`data_mixed/val_gen_50m.bin`. About 25 minutes each on the GPU. Output:
`checkpoints/exp_r2_lambda/{L10,L05}/`. Engines are built with
`EVALFILE=<quantised.bin>` after `make -C src clean`.

| Run | λ | Lichess val | Gen-2 val | `bench.py 12` | Games | Record (W - L - D) | Elo | LLR | Verdict |
| :--- | :---: | :---: | :---: | :---: | :---: | :---: | :---: | :---: | :--- |
| L10 | 1.0 (pure eval) | 0.004522 | 0.002157 | 1,081,236 | 20000 (cap) | 4913 - 4916 - 10171 | -0.05 ± 2.70 | -2.45 | No verdict at the cap: **no gain, rejected** |
| L05 | 0.5 | 0.004934 | 0.003514 (eval MSE) | 1,064,435 | 1688 | 361 - 463 - 864 | **-21.02 ± 9.34** | -2.94 | **Rejected (H0 accepted)** |

SPRT conditions: gainer `[0, 3]` vs `GOOB-main-norazor`, fastchess
pentanomial, 5+0.05, 1 thread, 32 MB hash, 10 concurrent games,
`tools/book_test.epd`. Pentanomial (0-2): L10 `[157, 2488, 4747, 2417, 191]`, L05 `[23, 246, 393, 174, 8]`.

* **λ 1.0 changes nothing measurable.** Despite K = 141 (Phase 1), training on search scores alone is worth 0.0 ± 2.7 Elo, so the WDL share at 0.75 is not costing strength.
* **λ 0.5 is clearly worse** (-21 Elo). More weight on game results hurts: Gen-2's results are skewed by the unbalanced book (62.7% White wins) and the 1500 cp resignation rule, and Lichess records have no result at all, so a larger WDL share mostly adds label noise.
* **Decision:** keep λ 0.75. `NNUE_SCALE` stays 400. The production net generates Gen-3.
* The L05 SPRT was paused at 766 games on 2026-11-07 for a power brownout (the machine then rebooted) and resumed from fastchess's autosave. The Phase 0 manifest and both engines' benches were checked unchanged after the reboot.

---

## Phase 6: Gen-3 datagen (2026-11-07/08)

Generated from the production net (verified embedded in a clean `make -C src datagen` build, frozen as
`r2/datagen_gen3`) with the v2 flags: `run_datagen.py --workers 12 --positions 50000000 --nodes 5000
--seed 20261107 --book tools/book_datagen.epd --max-fifty 30 --max-open-eval 500 --draw-abs --index`,
into `data_gen3/`. 50,000,542 records in 15.1 h (921 positions/s). Files made read-only and hashed
(`r2/gen3_manifest.sha256`). v2 is judged as part of the Gen-3 net's SPRT; the separate 10M v1-vs-v2
measurement (plan 12.4) was not done.

| Statistic | Gen-3 | Gen-2 |
| :--- | :--- | :--- |
| Games: 1-0 / 0-1 / draw | 50.8% / 20.9% / 28.3% | 62.7% / 17.4% / 19.9% |
| W / D / B per record | 48.8% / 29.6% / 21.7% | 55.6% / 24.9% / 19.5% |
| \|eval\| >= 500 / 1500 | 29.8% / 2.7% | 37.9% / 3.3% |
| Resigned with <= 20 records | 0.7% | 4.5% |
| Records per game (mean) | 69.9 | 64.9 |
| Fitted scale K | 152.5 (per bucket 145-163) | 141 |
| Duplicates (5M sample) | 0.54% | 0.67% |
| Smallest 8-bucket king bucket | 3.3% | 3.8% |
| Openings rejected (`--max-open-eval 500`) | 295,759 (29% of attempts) | n/a |
| Quiet positions dropped (`--max-fifty 30`) | 2,581,319 | n/a |

Full report: `r2/audit_gen3.txt`. Hold-out: `r2/val_gen3.bin` (50,000 random Gen-3 records, seed 20261108).
### Gen-3 net (`checkpoints/exp_r2_gen3/A`)

**Training file** `r2/train_gen3.bin`, 239,789,892 records, built with `mix_data.py --gen-data ../data_gen3
--gen-data ../data_gen:10000000 --exclude ../r2/val_gen3.bin --exclude ../data_mixed/val_gen_50m.bin
--base-data ../data/train.bin --gen-share 0.25 --seed 3`:

| Source | Records | Share |
| :--- | ---: | ---: |
| Gen-3 (minus the hold-out and its 3,069 duplicates) | 49,947,473 | 20.8% |
| Gen-2 (random 10M, minus `val_gen_50m.bin`) | 10,000,000 | 4.2% |
| Lichess (`data/train.bin`) | 179,842,419 | 75.0% |

The first build stalled (random-order reads of `data/train.bin` with too little free page cache: 970 GB
read for about 1 GB written in 38 minutes). `mix_data.py` now reads the sampled base records in file order
(commit `8c969d1`; same records for the same seed, only the output order differs); the rebuild took 20 minutes.

**Training:** warm start from the production net, the Phase 4 recipe with λ 0.75: `--total-samples 400000000`
(1.67 epochs), AdamW (weight decay 0, bucket decay 1e-4), batch 8192, step-cosine 1e-4 → 1e-5, `--select-by last`,
seed 0, 25 minutes on the GPU.

| Validation MSE | after 16M samples | final |
| :--- | ---: | ---: |
| Lichess `data/val.bin` (curve subset) | 0.003892 | 0.003817 |
| `r2/val_gen3.bin` blended / pure eval | 0.007782 / 0.002839 | 0.007308 / 0.002685 |
| `data_mixed/val_gen_50m.bin` (Gen-2) blended / pure eval | 0.005571 / 0.002825 | 0.005698 / 0.002898 |

Full-set Lichess val MSE at the end: 0.004681. Export and `check_net.py --pipeline` clean (no clip or
overflow warnings). Engine `GOOB-r2-gen3-A` (clean build with `EVALFILE`), `bench.py 12` 887,490; mates,
TT tests and UCI normal.

| Run | Games | Record (W - L - D) | Score | Elo | LLR | Verdict |
| :--- | ---: | :---: | ---: | :---: | :---: | :--- |
| **Gen-3 net vs production (STC)** | 7012 | 1789 - 1650 - 3573 | 50.99% | **+6.89 ± 4.58** | +2.95 | **Accepted (H1)** |

Gainer SPRT `[0, 3]` vs `GOOB-main-norazor`, fastchess pentanomial, 5+0.05, 1 thread, 32 MB hash,
10 concurrent games, `tools/book_test.epd`, 2 h 22 min. Pentanomial (0-2) `[59, 801, 1655, 924, 67]`,
nElo +12.23 ± 8.13, LOS 99.84%. Log: `tools/sprt/logs/r2-gen3-A.log`.

* **First Elo gain of Round 2.** Fresh labels from the stronger production net, balanced openings and the
  v2 filters gain about +7 Elo at the same recipe and step count that gave nothing for λ changes.
* **LTC confirmation cancelled by the user** after 744 games (`MODE=nonreg` `[-3, 1]`, 30+0.3, same conditions
  otherwise): 193 - 184 - 367 (50.6%), last report +4.83 ± 13.57 Elo, LLR +0.49 at 720 games, no verdict.
  The user accepted the net on its STC result. Log: `tools/sprt/logs/r2-gen3-A-ltc.log`.
* **Accepted net of Round 2 so far.** `src/weights/quantised.bin` is unchanged; the Gen-3 net is used through
  `EVALFILE=` (plan Phase 8 rule 1). It generates Gen-4.

## Phase 8: Generation loop, Gen-4 (2026-11-09/10)

**Gen-4 data**, generated from the accepted Gen-3 net (verified embedded in a clean `make -C src datagen
EVALFILE=…` build, frozen as `r2/datagen_gen4`). Same v2 flags as Gen-3 with `--seed 20261109`, into `data_gen4/`.
It took 14.6 h for 50,000,415 records (958 positions/s). The files are read-only and hashed in `r2/gen4_manifest.sha256`.

| Statistic | Gen-4 | Gen-3 |
| :--- | :--- | :--- |
| Games: 1-0 / 0-1 / draw | 49.7% / 20.9% / 29.4% | 50.8% / 20.9% / 28.3% |
| W / D / B per record | 47.4% / 31.1% / 21.5% | 48.8% / 29.6% / 21.7% |
| \|eval\| >= 500 / 1500 | 29.9% / 2.7% | 29.8% / 2.7% |
| Resigned with <= 20 records | 0.7% | 0.7% |
| Records per game (mean) | 69.2 | 69.9 |
| Fitted scale K | 164.2 | 152.5 |
| Duplicates (5M sample) | 0.51% | 0.54% |
| Openings rejected / quiet positions dropped | 318,335 / 2,755,540 | 295,759 / 2,581,319 |

Full report: `r2/audit_gen4.txt`. Hold-out: `r2/val_gen4.bin` (50,000 random Gen-4 records, seed 20261110).

### Gen-4 net (`checkpoints/exp_r2_gen4/A`)

**Training file** `r2/train_gen4.bin`, 259,795,112 records (`mix_data.py --gen-data ../data_gen4
--gen-data ../data_gen3:10000000 --gen-data ../data_gen:5000000`, excluding all three hold-outs,
`--gen-share 0.25 --seed 4`):

| Source | Records | Share |
| :--- | ---: | ---: |
| Gen-4 (minus the hold-out and its duplicates) | 49,948,778 | 19.2% |
| Gen-3 (random 10M) | 10,000,000 | 3.8% |
| Gen-2 (random 5M) | 5,000,000 | 1.9% |
| Lichess (`data/train.bin`) | 194,846,334 | 75.0% |

**Training:** warm start from the accepted Gen-3 net with the same recipe as Gen-3 (400M samples, 1.54 epochs).

| Validation MSE | after 16M samples | final |
| :--- | ---: | ---: |
| Lichess `data/val.bin` (curve subset) | 0.003870 | 0.003815 |
| `r2/val_gen4.bin` pure eval | 0.002979 | 0.002848 |
| `r2/val_gen3.bin` pure eval | 0.002790 | 0.002791 |

Full-set Lichess val MSE at the end was 0.004711. Export and `check_net.py --pipeline` are clean.
Engine `GOOB-r2-gen4-A`: `bench.py 12` 1,020,799; mates, TT tests and UCI are normal.

| Run | Games | Record (W - L - D) | Score | Elo | LLR | Verdict |
| :--- | ---: | :---: | ---: | :---: | :---: | :--- |
| **Gen-4 net vs Gen-3 net (STC)** | 17526 | 4149 - 4142 - 9235 | 50.02% | **+0.14 ± 2.89** | −1.88 | **Rejected (stopped, no verdict)** |

Gainer SPRT `[0, 3]` vs `GOOB-r2-gen3-A`: fastchess pentanomial, 5+0.05, 1 thread, 32 MB hash, 10 concurrent
games, `tools/book_test.epd`. It ran 6 h 0 min. Pentanomial (0-2) `[149, 2152, 4167, 2133, 162]`, nElo +0.25 ± 5.14,
LOS 53.75%. Log: `tools/sprt/logs/r2-gen4-A.log`.

* **No gain.** The match was stopped by the user at 17,526 games, short of the 20k cap. The LLR had drifted toward H0
  (lowest −2.20) and the Elo sat at 0.0 ± 2.9. At this point a +3 Elo net is very unlikely. **Not accepted.**
* The second generation from the same recipe gave nothing, after Gen-3 gave +6.9. The likely reason is that one
  more round of 50M self-play positions at 25% share and 5,000 nodes no longer adds information the Gen-3 net
  lacks. The net fits Gen-4 (hold-out eval MSE 0.00298 → 0.00285) without playing better.
* **Decision (user):** do not accept Gen-4, and move to Phase 7 (8 king buckets) on top of the Gen-3 net.
  The planned cheap Gen-4 training variants and Gen-5 are not run. The Gen-3 net stays the accepted net.

## Phase 7: 8 king buckets (2026-11-10)

Code on branch `nnue/r2-kb8` (commit `54e7edd`, not merged): `KING_BUCKET_8` table (plan 13.3, no merge
needed: smallest bucket 3.3% of Gen-3 records), `train.py --king-buckets 8 --init-rebucket
--bucket-parent 0,1,1,2,2,3,3,3`, `NNUE_KING_BUCKETS=8` in the engine, `scripts/test_kb8.py`, and an
8-bucket king walk in `tools/test_incremental.c`.

**Exact warm start (13.4), verified before any training step:** the Gen-3 net mapped onto 8 buckets
gives bit-identical float outputs on 20,000 Gen-4 records. Every quantised 8-bucket block equals its
parent block. `check_net.py` and the engine give identical evals on 30 positions with kings in every
bucket, and `bench.py 12` gives exactly the Gen-3 node count (887,490). The bucket tables in `model.py`,
`check_net.py`, `data_stats.py` and `src/nnue_loader.h` agree. `test_incremental` passes 16/16 for both
`NNUE_KING_BUCKETS=8` and `=4`.

**Cost:** paired NPS (15 alternating `bench.py 12` pairs, 1 thread) 8-bucket / 4-bucket = 0.990 ± 0.011.
The training step costs about 1.1x, and the net file is 12,617,792 bytes.

**Run K8** (`checkpoints/exp_r2_kb8/A`): `r2/train_gen4.bin`, `--init-rebucket` from the Gen-3 net, and
otherwise exactly the Gen-4 recipe (400M samples, seed 0). The Gen-4 net is therefore the same-recipe
K4 control; it scored +0.1 ± 2.9 against Gen-3.

| Validation MSE, final | K8 | K4 (Gen-4 net) |
| :--- | ---: | ---: |
| Lichess `data/val.bin` (curve subset / full) | 0.003765 / 0.004664 | 0.003815 / 0.004711 |
| `r2/val_gen4.bin` pure eval | 0.002805 | 0.002848 |
| `r2/val_gen3.bin` pure eval | 0.002779 | 0.002790 |

Export and `check_net.py --pipeline` are clean (max output weight 127). Engine `GOOB-r2-kb8-A`:
- evals equal `check_net.py` on the 30 bucket positions, with sibling buckets now different (about 0.6M of
  0.79M weights differ per pair);
- `test_incremental` 16/16 with the trained net;
- bench 867,768; mates, TT tests and UCI are normal.

| Run | Games | Record (W - L - D) | Score | Elo | LLR | Verdict |
| :--- | ---: | :---: | ---: | :---: | :---: | :--- |
| **K8 vs Gen-3 net (STC)** | 4270 | 976 - 1059 - 2235 | 49.03% | **−6.75 ± 5.66** | −2.96 | **Rejected (H0)** |

Gainer SPRT `[0, 3]` vs `GOOB-r2-gen3-A`: fastchess pentanomial, 5+0.05, 1 thread, 32 MB hash, 10 concurrent
games, `tools/book_test.epd`. It ran 1 h 28 min. Pentanomial (0-2) `[31, 553, 1045, 480, 26]`, nElo −12.44 ± 10.42,
LOS 0.96%. Log: `tools/sprt/logs/r2-kb8-A.log`.

* **8 buckets lose.** Per plan 13.6 the engine keeps 4 buckets, and the K8-vs-K4 and LTC runs are not needed.
  The SPRT was against the accepted Gen-3 engine. The K4 control (the Gen-4 net) is level with Gen-3, so K8
  is also behind K4.
* The 1% NPS cost explains about 1 Elo at most. The rest is the net itself: it has **lower** error on all
  three validation sets and still plays worse. This is the clearest case so far in Round 2 that validation MSE
  on these sets does not predict playing strength. The extra bucket corrections fit the training distribution,
  but the corrections they learned make search decisions worse.
* The plan's one allowed retry needs the learning curves to show that the run was limited by steps. They flatten
  together with the step-cosine LR, as the K4 curves do, so they do not show this. No retry.

## Round 2 close (2026-11-10)

The user closed Round 2 after Phase 7 and asked to promote the Gen-3 net.

* **Promoted:** `src/weights/quantised.bin` is now the Gen-3 net (`checkpoints/exp_r2_gen3/A/quantised.bin`,
  sha256 `7f18a0fb…`). The previous production net (`exp_datagen_d1_50m`, sha256 `657ae4c5…`) is kept as
  `src/weights/quantised_d1_50m_old.bin` (read-only). `src/weights/` is not tracked by git, so that file is the only copy
  besides its checkpoint.
* **Checks:** the default build (`make -C src native`) is byte-identical to `tools/sprt/bin/GOOB-r2-gen3-A`, the engine
  that passed the SPRT. Its `bench.py 12` gives 887,490 nodes (the previous net gave 1,083,787); mates, TT tests, UCI and
  `test_incremental` (15/15) pass. `tools/datagen` is rebuilt with the new net. New NNUE and search SPRTs should use the
  new default build as their baseline; `GOOB-main-norazor` is the previous net.
* `r2/phase0_manifest.sha256` still lists the old `src/weights/quantised.bin` hash. That line now fails by design; the
  old file is unchanged under its new name.

| Phase | Outcome |
| :--- | :--- |
| 0–2 | State frozen, data audited (K = 141), trainer, mixer and datagen v2 support |
| 3 | Dropped (already covered by the production net) |
| 4 | λ 1.0 no gain, λ 0.5 −21 Elo; λ stays 0.75 |
| 5 | SPSA retune done (search Round 24); no-eval-in-check rejected |
| 6 | **Gen-3 net +6.9 ± 4.6 Elo (H1, STC), promoted** |
| 7 | 8 king buckets −6.8 ± 5.7 (H0), rejected |
| 8 | Gen-4 net +0.1 ± 2.9 at 17.5k games, rejected |
| 9 | Gen-5 net (10k nodes) −2.2 ± 3.8 (H0), rejected |

Not run: SPSA after a second accepted net, the Lichess taper test and the
from-scratch budget check (plan section 14).

---

## Phase 9: Gen-5 net evaluation (10k-node datagen)

* **Data:** 50,000,483 records generated at 10,000 nodes/move using accepted Gen-3 net into `data_gen5/` (601 pos/s).
* **Train mix:** `r2/train_gen5.bin`, 259,795,484 records (25% self-play: 49.95M Gen-5 + 10M Gen-4 + 5M Gen-3; 75% Lichess).
* **Training:** 400M samples (1.54 epochs) on GTX 1660 SUPER. Final val MSE: Lichess 0.004738, Gen-5 eval 0.002944.
* **SPRT Match:** `GOOB-r2-gen5-A` vs `GOOB-r2-gen3-A` (STC 5+0.05s, `book_test.epd`, 10 concurrency).

| Games | Record (W - L - D) | Score | Elo | LLR | Verdict |
| :---: | :---: | :---: | :---: | :---: | :--- |
| 10132 | 2408 - 2471 - 5253 | 5034.5 / 10132 | **-2.16 +/- 3.77, nElo: -3.87 +/- 6.77** | -2.96 (-100.4%) (-2.94, 2.94) [0.00, 3.00] | **Rejected (H0 passed)** |

**Decision:** REJECTED. Gen-3 net remains the accepted production net.

---

## Budget check: from-scratch net on the Gen-3 mix (2026-11-16)

Plan section 14 "Budget check", run after Round 2 closed. Question: is the accepted net's strength
reproducible from zero, or does it depend on the chain of warm starts (and were Gen-4/Gen-5 flat because
a low-LR fine-tune barely moves the net)?

**Training** (`checkpoints/exp_r3_scratch/A`, scripts `train_A.sh` / `train_A_resume.sh` beside it):
`r2/train_gen3.bin` (the Gen-3 net's own mix) with the Gen-3 recipe except for three changes: **no `--init`**
(random init), **lr 1e-3 → 1e-6** step-cosine, **3B samples** (366,210 steps, 12.5 epochs). Mirror, 4 king
buckets, AdamW (wd 0, bucket decay 1e-4), batch 8192, λ 0.75, `--select-by last`, seed 0, clip 1.98.
About 3 h on the GTX 1660 SUPER (~285k samples/s).

* **Crash and resume.** Epoch 3 crashed at batch ~28,600: record 13,170,027 had square f8 = 128 (one flipped
  bit, `0x00 → 0x80`). The file's size and mtime were unchanged, the same record read with `O_DIRECT` was
  correct on disk, and every record had been read without error by earlier runs. The flip was in the page
  cache (RAM). After `posix_fadvise(DONTNEED)` a full scan of the training and validation files was clean,
  and the run resumed exactly from its batch-28,000 checkpoint. No kernel MCE/EDAC/NVMe errors were logged.
  **The machine has non-ECC RAM that flipped a bit; a memtest is advisable.**

| Validation MSE, final | Scratch | Gen-3 net |
| :--- | ---: | ---: |
| Lichess `data/val.bin` (full) | 0.004918 | 0.004681 |
| `r2/val_gen3.bin` blended / pure eval | 0.007044 / 0.002940 | 0.007308 / 0.002685 |
| `data_mixed/val_gen_50m.bin` blended / pure eval | 0.006302 / 0.003363 | 0.005698 / 0.002898 |

The learning curve was flat over the last two epochs. Export and `check_net.py --pipeline` are clean (max output
weight 127, accumulator [-16,172, 9,780]), net sha256 `cf09adfc…`. Engine `GOOB-r3-scratch-A` (clean build with
`EVALFILE`): `test_incremental` 14/14, `bench.py 12` 920,249, mate-in-1 for both colours found.

| Run | Games | Record (W - L - D) | Score | Elo | LLR | Verdict |
| :--- | ---: | :---: | ---: | :---: | :---: | :--- |
| **Scratch net vs Gen-3 net (STC)** | 1006 | 198 - 326 - 482 | 43.64% | **−44.45 ± 12.76** | −2.95 | **Rejected (H0)** |

Gainer SPRT `[0, 3]` vs `GOOB-r3-base-804e53e` (main `804e53e` with the production Gen-3 net, bench 726,116):
fastchess pentanomial, 5+0.05, 1 thread, 32 MB hash, 10 concurrent games, `tools/book_test.epd`, 20 min.
Pentanomial (0-2) `[25, 170, 223, 78, 7]`, nElo −75.66 ± 21.47, LOS 0.00%. Log: `tools/sprt/logs/r3-scratch-A.log`.

* **The accepted net cannot be reproduced from zero inside this budget.** 3B samples on 240M positions
  reach a higher error on every validation set and play about 44 Elo weaker. Per section 14 this is the
  "clearly worse" outcome: the strength depends on the warm-start history (the chain has seen far more
  samples than any single run).
* **Consequence for the next round:** do not build new nets from scratch at this budget, and do not test
  architecture changes (wider L1, hidden layers) as from-scratch runs: they would start about 44 Elo behind.
  Architecture changes need an exact warm start from the accepted net, or a much larger from-scratch budget
  tested first on the current architecture.
* **Not accepted.** The Gen-3 net stays the production net.

---

## GOOB 4 Phase 3.3: From-Scratch NNUE Training (Apple M5 Metal GPU) (2026-12-16 to 2026-12-17)

Unlocked from-scratch training on Apple M5 Metal GPU (`tools/nnue_project/metal_trainer/`) using the identical `(768x4 -> 1024)x2 -> 1x8` SCReLU topology (`mirror=1, king_buckets=4, batch_size=16384, warmup_frac=0.01, clip=1.98, seed=42`). Tested via `fastchess` pentanomial SPRT (`5+0.05`, `1T`, `32 MB`, `tools/book_test.epd`, bounds `[-3.00, 1.00]`) against `GOOB-4-phase3-base` (GOOB 3 Gen-3 net, `bench.py 12 = 680,105` nodes).

| Run | Dataset & Recipe | Final Val MSE (`val.bin` / `val_gen3` / `val_gen3 eval`) | Games | W - L - D | Score | Elo | LLR | Verdict |
| :--- | :--- | :---: | ---: | :---: | ---: | :---: | :---: | :--- |
| **Run A** (`goob4_p3_mix80_5B`) | `mix80sp_20li.bin` (80% SP / 20% Li), `5B` (`305,175` steps), `lr=1e-3 -> 1e-5`, `wd=0.0`, `bd=1e-4`, `cp_scale=155`, `base_cp_scale=177`, `engine_scale=400`, `λ=0.75`, `p=2.6` | `0.011523` / `0.009780` / `0.007070` | 880 | 188 - 267 - 425 | 45.51% | **−31.27 ± 13.40** | −2.39 | **Failed** (stopped early) |
| **Run C** (`goob4_p3_full381m_8B`) | `full_li231m_sp150m.bin` (`381,285,131` recs), `8B` (`488,281` steps), `lr=1.5e-3 -> 1e-5`, `wd=0.0`, `bd=1e-4`, `cp_scale=400`, `λ=0.85`, `p=2.6` | `0.004003` / `0.004535` / `0.002923` | 1,000 | 240 - 281 - 479 | 47.95% | **−14.25 ± 11.29** | −1.60 | **Failed** (stopped early) |
| **Run D** (`goob4_p3_full381m_reg_8B` / `GOOB-4-p3-reg`) | `full_li231m_sp150m.bin`, `8B` (`488,281` steps), `lr=1e-3 -> 1e-5`, `ft_lr_scale=0.5`, `wd=0.005`, `bd=0.015`, `cp_scale=400`, `λ=0.85`, `p=2.0` | `0.003791` / `0.004009` / `0.002583` | 1,536 | 460 - 384 - 692 | 52.47% | **+17.20 ± 9.64** | **+2.98** | **Accepted (H1)** |

* **Run A (`goob4-p3-mix80-stc.log`):** Ptnml `[15, 138, 209, 67, 11]`, `nElo −53.89 ± 22.96`, `LOS 0.00%`; `train_loss=0.003584`, `val_gen4=0.010285 (eval 0.007687)`, `val_gen5=0.010098 (eval 0.007727)`. Setting `cp_scale=155` with 80% self-play compressed output eval magnitude well below Gen-3.
* **Run C (`goob4-p3-full381m-stc.log`):** Ptnml `[10, 125, 265, 96, 4]`, `nElo −27.23 ± 21.53`, `LOS 0.66%`; `train_loss=0.001360`, `val_gen4=0.004935 (eval 0.003000)`, `val_gen5=0.005017 (eval 0.003129)`. Unscaled FT learning rate and minimal decay under `p=2.6` caused `ft_b_mean` to drift to `−1.411`, cutting active hidden neurons to `7.0%` (vs Gen-3's `14.6%`).
* **Run D (`goob4-p3-reg-stc.log`):** Ptnml `[10, 150, 383, 204, 21]`, `nElo +31.06 ± 17.38`, `LOS 99.98%`; `train_loss=0.004270`, `val_gen4=0.004343 (eval 0.002597)`, `val_gen5=0.004403 (eval 0.002685)`. Adding `ft_lr_scale=0.5`, `wd=0.005`, `bd=0.015`, and `p=2.0` kept weights healthy (`19.0%` active, `1` dead). `eval_audit` on `val_gen3.bin`: `ols_slope=1.0038`, `corr=0.9686`. LTC confirmation (`goob4-p3-reg-ltc.log`) was skipped after `5+0.05` passed per user instruction. `GOOB-4-p3-reg` is stored at `tools/nnue_project/checkpoints/goob4_p3_full381m_reg_8B/quantised.bin` and `tools/sprt/bin/GOOB-4-p3-reg`, and was promoted to `src/weights/quantised.bin` on 2026-12-21 (see promotion section below).

---

## GOOB 4 Phase 4A: Pairwise CReLU + Wider L1 (`1024 -> 1536`, `K = 4`) (2026-12-17)

Evaluated `PairwiseCReLU` (`L1 = 1536`, `K = 4`, `mirror = 1`, `GOOBNNUE` v3) trained from scratch on the Apple M5 Metal GPU (`tools/nnue_project/metal_trainer/`) against the accepted Phase 3.3 from-scratch baseline **`GOOB-4-p3-reg`** (`(768x4 -> 1024)x2 -> 1x8` SCReLU, `+17.20 ± 9.64` Elo over GOOB 3 Gen-3 in `goob4-p3-reg-stc`).

* **Run:** `tools/nnue_project/checkpoints/goob4_p4a_pw1536_8B`
* **Dataset:** `tools/nnue_project/data_goob4/full_li231m_sp150m.bin` (`381,285,131` records: ~231.7M Lichess + 150M v2 self-play)
* **Recipe:** `batch_size=16384`, `total_samples=8,000,000,000` (`488,281` steps), `lr=1e-3 -> 1e-5` (1% warmup + cosine), `ft_lr_scale=0.5`, `weight_decay=0.005`, `bucket_decay=0.015`, `clip=1.98`, `cp_scale=base_cp_scale=engine_scale=400.0`, `wdl_lambda=0.85`, `loss_power=2.0`, `seed=42` (`529,401 pos/s` avg on `400,000 -> 488,281` resume).
* **Final Validation MSE (`step 488,281`):** `train_loss=0.004054`, `val.bin=0.003685`, `val_gen3=0.003934 (eval 0.002608)`, `val_gen4=0.004231 (eval 0.002583)`, `val_gen5=0.004246 (eval 0.002638)`.
* **Weights & Export:** `ft_rms=0.2007`, `ft_b_mean=-0.0885`, `ft_b_rms=0.3014`, `ow_rms=0.3521`, `max|ow|=1.9800`; `quantised.bin` `clamped=0`, `max|q_out_w|=127` (`<= 128`), `acc_bound=[-10283, 13148]`.
* **`eval_audit` (`--max 200000`):**
  * `data/val.bin` (`n=199,566`): `mean|rec|=131.62`, `mean|nnue|=129.70`, `ratio=0.9854`, `ols_slope=0.8202`, `corr=0.8658`, `mae=67.77`
  * `r2/val_gen3.bin` (`n=48,648`): `mean|rec|=369.59`, `mean|nnue|=385.16`, `ratio=1.0421`, `ols_slope=1.0087`, `corr=0.9690`, `mae=90.55`
  * `r2/val_gen4.bin` (`n=48,605`): `mean|rec|=371.99`, `mean|nnue|=360.90`, `ratio=0.9702`, `ols_slope=0.9326`, `corr=0.9717`, `mae=84.78`
  * `r2/val_gen5.bin` (`n=48,656`): `mean|rec|=368.75`, `mean|nnue|=353.36`, `ratio=0.9583`, `ols_slope=0.9144`, `corr=0.9711`, `mae=84.94`
* **Correctness & NPS:** `test` (`7/7`), `perft 4` (`197,281`), `eval` symmetry, `test_incremental` (`14/14`, 2,991 random plies), and pure-Python quantized forward check (`4/4` exact) all passed. Paired `bench.py 12` (5 alternating pairs): `GOOB-4-p4a-pw1536` mean `2,371,115` nps / median `2,362,256` nps (`784,269` nodes) vs `GOOB-4-p3-reg` mean `2,725,381` nps / median `2,695,819` nps (`671,259` nodes); ratio mean `0.8700` (`-13.0%`), median `0.8763` (`-12.4%`). Built-in 30-pos `bench 12`: `1,238,263` nodes (`2,409,071` nps) vs `GOOB-4-p3-reg` `1,403,557` nodes (`2,725,353` nps).

| Run | TC / Nodes | Games | Record (W - L - D) | Score | Elo | LLR / LOS | Verdict |
| :--- | :---: | ---: | :---: | ---: | :---: | :---: | :--- |
| `GOOB-4-p4a-pw1536` vs `GOOB-4-p3-reg` (diag) | `10,000` nodes | 300 | 102 - 105 - 93 | 49.50% | **−3.47 ± 31.78** | LOS 41.49% | Equal per node |
| `goob4-p4a-vs-p3reg-stc` (`[0, 3]`, `book_test.epd`) | `5+0.05`, 1T, 32 MB | 1,836 | 429 - 531 - 876 | 47.22% | **−19.32 ± 8.97** | LLR −2.96, LOS 0.00% | **Rejected (H0)** |

`goob4-p4a-vs-p3reg-stc` Ptnml(0-2): `[27, 256, 437, 188, 10]`, nElo `−34.32 ± 15.89`. Across the PGN (`101,603` vs `101,654` moves), `NEW` averaged `15.906` plies vs `BASE` `16.299` plies (`−0.393` plies at equal `127.60ms` vs `126.27ms` move time). With `768` output products per side vs `1024` SCReLU units/side on the `381M` dataset (`val_gen3_eval` `0.002608` vs `0.002583`), the `-12.4%` NPS cost outweighed any representation gain.

**Decision:** REJECTED. **`GOOB-4-p3-reg`** remains the accepted baseline net while proceeding to Datagen v3 (`data_gen6/`) and Phase 4C (`K=8`).

---

## GOOB 4 Phase 3.4: Datagen v3 (`data_gen6`, 50M) & Run E (`goob4_p3_g6_k4_8B`) (2026-12-19 to 2026-12-20)

Generated `50,076,563` balanced self-play records (`568,834` games, `3.171 GiB`, `bad_align=0`, `bad_rec=0`) into `tools/nnue_project/data_gen6/` using Datagen v3 (`--soft-nodes 5000 --book "" --random-plies 8 --random-plies-max 9 --max-open-eval 250 --max-fifty 80 --draw-abs`, `GOOB-4-p3-reg`), achieving **`28.32% W / 44.09% D / 27.59% B`** (`mean=+4.44 cp` on a `499,998`-record sample, `mean|eval|=288.20 cp`, `mate_frac=0.064%`).

* **Holdout & Mix:** `tools/nnue_project/data_goob4/val_gen6.bin` (`49,720` records) and `tools/nnue_project/data_goob4/full_li231m_sp200m_g6.bin` (`431,245,421` records: `231.7M` Lichess + `149.6M` v2 SP + `50.0M` balanced v3 SP; `excluded=298,027`, `mate_skipped=229,312`, `invalid=0`).
* **Run E (`goob4_p3_g6_k4_8B`):** Identical `(768x4 -> 1024)x2 -> 1x8` SCReLU architecture and Run D recipe (`8,000.00M` samples, `488,281` steps, `2h 37m 15s`, avg `847,904 pos/s`).
* **Final Validation MSE (`step 488,281`):** `train_loss=0.004327`, `val.bin=0.003852`, `val_gen3=0.003975 (eval 0.002649)`, `val_gen4=0.004267 (eval 0.002591)`, `val_gen5=0.004259 (eval 0.002644)`, `val_gen6=0.004479 (eval 0.002738)`.
* **Weights & Export:** `ft_rms=0.2063`, `ft_b_mean=-0.2923`, `ft_b_rms=0.3836`, `ow_rms=0.3444`, `max|ow|=1.9800`; `clamped=0`, `max|q_out_w|=127` (`<= 128`), `acc_bound=[-15541, 8213]`.
* **`eval_audit` (`--max 200000`):** `val.bin` `ols_slope=0.8285` (`corr=0.8594`), `val_gen3` `1.0336` (`0.9671`), `val_gen4` `0.9525` (`0.9710`), `val_gen5` `0.9329` (`0.9705`), `val_gen6` `0.8442` (`0.9568`, `mae=79.77` vs `p3-reg`'s `0.8056`, `0.9540`, `84.70`).
* **Correctness:** `test` (`7/7`), `perft 4` (`197,281`), `eval` symmetry (`23 == 23 == 23`), `test_incremental` (`14/14`, 2,991 plies), `bench.py 12 = 763,048` nodes (`2,705,843` nps).

| Run | TC | Games | Record (W - L - D) | Score | Elo | LLR / LOS | Verdict |
| :--- | :---: | ---: | :---: | ---: | :---: | :---: | :--- |
| `goob4-g6-k4-vs-p3reg-stc` (`[0, 3]`, `book_test.epd`) | `5+0.05`, 1T, 32 MB | 19,680 | 5,030 - 4,910 - 9,740 | 50.30% | **+2.12 ± 2.66** | LLR +1.00, LOS 94.05% | **Rejected** (stopped inconclusive) |

`goob4-g6-k4-vs-p3reg-stc` Ptnml(0-2): `[149, 2312, 4792, 2444, 143]`, `nElo +3.86 ± 4.85`. Adding `50M` balanced v3 data (`11.6%` of the `431M` pool) produced a small, inconclusive gain (`+2.12 ± 2.66` Elo at `19,680` games) and was stopped/rejected per user instruction. **`GOOB-4-p3-reg`** remains the accepted baseline net.

---

## GOOB 4 Phase 4C: 8 Factorized King Buckets (`goob4_p4c_g6_k8_8B`, `K = 8`, `L1 = 1024`) (2026-12-20)

Evaluated `(768x8 -> 1024)x2 -> 1x8` SCReLU (`K = 8`, `mirror = 1`) trained from scratch on the Apple M5 Metal GPU (`tools/nnue_project/metal_trainer/`) using the `431.2M` dataset mix and exact Run D recipe, tested against the accepted **`GOOB-4-p3-reg`** (`K = 4` SCReLU) baseline.

* **Run:** `tools/nnue_project/checkpoints/goob4_p4c_g6_k8_8B`
* **Dataset:** `tools/nnue_project/data_goob4/full_li231m_sp200m_g6.bin` (`431,245,421` records: `231.7M` Lichess + `149.6M` v2 SP + `50.0M` balanced v3 SP)
* **Recipe:** `king_buckets=8`, `batch_size=16384`, `total_samples=8,000,000,000` (`488,281` steps, `2h 39m 40s`, avg `835,076 pos/s`), `lr=1e-3 -> 1e-5` (1% warmup + cosine), `ft_lr_scale=0.5`, `weight_decay=0.005`, `bucket_decay=0.015`, `clip=1.98`, `cp_scale=base_cp_scale=engine_scale=400.0`, `wdl_lambda=0.85`, `loss_power=2.0`, `seed=42`.
* **Final Validation MSE (`step 488,281`):** `train_loss=0.004138`, `val.bin=0.003795`, `val_gen3=0.003916 (eval 0.002657)`, `val_gen4=0.004177 (eval 0.002593)`, `val_gen5=0.004191 (eval 0.002657)`, `val_gen6=0.004374 (eval 0.002702)`.
* **Weights & Export:** `ft_rms=0.2027`, `ft_b_mean=-0.3048`, `ft_b_rms=0.3848`, `ow_rms=0.3400`, `max|ow|=1.9800`; `quantised.bin` (`12,617,792` bytes) `clamped=0`, `max|q_out_w|=127` (`<= 128`), `acc_bound=[-15568, 8835]`.
* **`eval_audit` (`--max 200000`):**
  * `data/val.bin`: `mean|rec|=131.62`, `mean|nnue|=131.24`, `ratio=0.9971`, `ols_slope=0.8304`, `corr=0.8609`, `mae=69.36`
  * `r2/val_gen3.bin`: `mean|rec|=369.59`, `mean|nnue|=393.68`, `ratio=1.0652`, `ols_slope=1.0364`, `corr=0.9674`, `mae=93.85`
  * `r2/val_gen4.bin`: `mean|rec|=371.99`, `mean|nnue|=368.33`, `ratio=0.9902`, `ols_slope=0.9554`, `corr=0.9712`, `mae=85.16`
  * `r2/val_gen5.bin`: `mean|rec|=368.75`, `mean|nnue|=360.41`, `ratio=0.9774`, `ols_slope=0.9357`, `corr=0.9706`, `mae=85.24`
  * `data_goob4/val_gen6.bin`: `mean|rec|=260.98`, `mean|nnue|=244.54`, `ratio=0.9370`, `ols_slope=0.8482`, `corr=0.9573`, `mae=79.10`
* **Correctness & NPS:** `test` (`7/7`), `perft 4` (`197,281`), `eval` symmetry (`15==15==15`, `403==403==403`), `test_incremental` (`K=8`, `14/14`, 2,991 random plies), and pure-Python `K=8` quantized forward check (`4/4` exact: `15`, `-225`, `1048`, `2` covering buckets `0,1,2,5,7`) all passed. Paired `bench.py 12` (5 alternating pairs): `GOOB-4-g6-k8` mean `2,768,633` / median `2,753,266` nps (`600,212` nodes) vs `GOOB-4-p3-reg` mean `2,803,973` / median `2,808,615` nps (`671,259` nodes); ratio mean `0.9874` (`-1.26%`), median `0.9803` (`-1.97%`).

| Run | TC | Games | Record (W - L - D) | Score | Elo | LLR / LOS | Verdict |
| :--- | :---: | ---: | :---: | ---: | :---: | :---: | :--- |
| `goob4-g6-k8-vs-p3reg-stc` (`[0, 3]`, `book_test.epd`, `ROUNDS=2500`) | `5+0.05`, 1T, 32 MB | 5,000 | 1,251 - 1,303 - 2,446 | 49.48% | **−3.61 ± 5.24** | LLR −2.15, LOS 8.83% | **Rejected** (5,000g cap) |

`goob4-g6-k8-vs-p3reg-stc` Ptnml(0-2): `[49, 590, 1255, 576, 30]`, `nElo −6.64 ± 9.63`, `DrawRatio 50.20%`, `PairsRatio 0.95`, `WL/DD Ratio 0.96`, `LLR -2.15 (-73.0%)`, elapsed `02:00:49` (resumed once from game `958`). Despite lower validation MSE across every holdout (`val_gen6=0.004374` vs Run E's `0.004479`) and only `-1.3%` mean NPS cost, `K=8` failed to beat `K=4` on the `431M` mostly-Lichess/v2 pool (consistent with Round 2 Phase 7 `K=8`, `−6.75 ± 5.66` Elo).

**Decision:** REJECTED. **`GOOB-4-p3-reg`** remains the accepted baseline net.

---

## GOOB 4 Phase 3.3 Net Promotion (2026-12-21)

Promoted **`GOOB-4-p3-reg`** (`+17.20 ± 9.64` Elo over GOOB 3 Gen-3 at `5+0.05`, `1,536` games, `LLR +2.98`, `LOS 99.98%`) into production after Phases 3.4 (Run E), 4A, and 4C all failed to surpass it:

* **Promoted:** `src/weights/quantised.bin` is now `tools/nnue_project/checkpoints/goob4_p3_full381m_reg_8B/quantised.bin` (`6,326,336` bytes, sha256 `ea94179289f76eb83973bdaee8f6b1b81675ac71ba0695c5515cc19da99842f4`). The checkpoint copy remains untouched.
* **Backup:** Previous GOOB 3 Gen-3 production net (`exp_r2_gen3/A`, `6,326,336` bytes, sha256 `7f18a0fbfca4b50108a190fc0c40c86c78df513ceffb378c122a2ef4781a5526`) is preserved read-only as `src/weights/quantised_goob3_gen3_old.bin`.
* **Verification:** Rebuilt clean defaults (`make -C src clean && make -C src native -j8 && make -C src datagen -j8`) and `tools/test_incremental`. Passed:
  * `tools/sprt/bench.py src/bin/mac/GOOB-4-BETA-native 12`: `671,259` nodes (exact match to `tools/sprt/bin/GOOB-4-p3-reg`).
  * Built-in `bench 12` (30 positions): `1,403,557` nodes (exact match to `tools/sprt/bin/GOOB-4-p3-reg`).
  * `test`: `7/7` TT bucket replacement tests passed.
  * `perft 4`: `197,281` nodes.
  * `eval` symmetry: `Eval:23`, `Eval Mirrored:23`, `Eval H-Mirrored:23`.
  * `tools/test_incremental`: `14/14` tests passed (`50` random games, `2,991` plies, `0` mismatches).
  * `tools/datagen --help`: verified Datagen v2/v3 CLI flags present.

---

## GOOB 4 Phase 4B: Deep Hidden-Layer Head (SCReLU Deep, `goob4_p4b_deep_8B`) (2026-12-23)

Evaluated `(768x4 -> 1024)x2 -> 2048 -> 16 -> 32 -> 1 x 8 + L2[15]` linear skip (`GOOBNNUE` v4, `NNUE_DEEP=1 NNUE_PAIRWISE=0`, `6,565,968` bytes) trained from scratch on the Apple M5 Metal GPU against **`GOOB-4-p3-reg`**.

* **Run:** `tools/nnue_project/checkpoints/goob4_p4b_deep_8B`
* **Dataset & Recipe:** `tools/nnue_project/data_goob4/full_li231m_sp150m.bin` (`381,285,131` records), exact Run D recipe (`8,000.00M` samples, `488,281` steps, `12,903.79s` / `3h 35m 04s`, avg `619,973 pos/s`, `lr=1e-3 -> 1e-5`, `warmup_frac=0.01`, `ft_lr_scale=0.5`, `wd=0.005`, `bd=0.015`, `clip=1.98`, `cp_scale=base_cp_scale=engine_scale=400`, `wdl_lambda=0.85`, `loss_power=2.0`, `pos_per_tg=4`, `seed=42`).
* **Final Validation MSE (`step 488,281`):** `train_loss=0.003792`, `val.bin=0.003300` (**`-13.0%`** vs `p3-reg`'s `0.003791`), `val_gen3=0.003828 (eval 0.002580)`, `val_gen4=0.004099 (eval 0.002524)`, `val_gen5=0.004115 (eval 0.002585)`.
* **Weights, Export & Quantization:** `ft_rms=0.1730`, `ft_b_mean=-0.3495` (`6.2% > 0`), `ft_b_rms=0.4129`, `l1w=0.2251(0.992)`, `l2w=0.7320(7.963)`, `l3w=0.3900(1.519)`. Exported `quantised.bin` (`6,565,968` bytes, rounded `x1=(c*c+256)>>9`, `QL1W_DEEP=128`): `clamped=0 l1w_clamped=0`, `max|q_l1w|=127` (sat `1,161/262,144 = 0.443%`), `max|q_l2w|=510`, `max|q_l3w|=97`, `acc_bound=[-13782, 7991]`.
* **Float-vs-Quant, Sparsity & Calibration (`n=1,000`):**
  * Float-vs-quant (`r2/val_gen3.bin`): `bias=-3.065 cp | MAE=6.856 cp | RMSE=8.847 cp | max|err|=29.508 cp` (beats `p3-reg` MAE `7.249 cp`).
  * Sparsity (`r2/val_gen3.bin`): `act=15.05%`, `nnz4=47.83%` (`244.9/512` active chunk-4 groups).
  * Calibration: `val_gen3` `ratio=1.0004 slope=0.9190 corr=0.9604`; `val.bin` `ratio=0.8789 slope=0.6891 corr=0.8491`; `val_gen4` `ratio=0.9461 corr=0.9682`; `val_gen5` `ratio=0.9229 corr=0.9675`.
* **Correctness & NPS:** NEON (`vdotq_s32`, fused 1-ply updates) vs scalar exact (`5/5` FENs + Mirrored/H-Mirrored, `bench 10 = 451,830` nodes, `4.16x` speedup), `test` (`7/7`), `perft 4` (`197,281`), `test_incremental` (`14/14`, `2,991` plies, `0` mismatches). Paired `bench.py 12` (5 alternating pairs vs `GOOB-4-p3-reg`): mean `1,933,218` vs `2,801,710` (**`ratio=0.6900`, `-31.00%`**; median `1,940,713` vs `2,808,615`, `-30.90%`; `793,752` vs `671,259` nodes). Built-in `bench 12`: `1,468,015` nodes (`1,908,992` nps) vs `1,403,557` nodes (`2,678,543` nps, `-28.73%`).

| Run | TC / Nodes | Games | Record (W - L - D) | Score | Elo | LLR / LOS | Verdict |
| :--- | :---: | ---: | :---: | ---: | :---: | :---: | :--- |
| `goob4-p4b-deep-vs-p3reg-10kn` (diag) | `10,000` nodes, 1T, 32 MB | 300 | 118 - 99 - 83 | 53.17% | **+22.03 ± 30.36** | LOS 92.36% | Stronger per node *(not accepted on nodes alone)* |
| `goob4-p4b-deep-vs-p3reg-stc` (`[0, 3]`, `book_test.epd`) | `5+0.05`, 1T, 32 MB, conc 8 | 2,764 | 641 - 737 - 1,386 | 48.26% | **−12.07 ± 7.27** | LLR −2.96, LOS 0.06% | **Rejected (H0)** |

`goob4-p4b-deep-vs-p3reg-10kn` Ptnml(0-2): `[12, 26, 61, 33, 18]`, `nElo +28.68 ± 39.32`, `DrawRatio 40.67%`, `WL/DD 4.08`, elapsed `00:00:34`.
`goob4-p4b-deep-vs-p3reg-stc` Ptnml(0-2): `[33, 373, 647, 315, 14]`, `nElo −21.52 ± 12.95`, `DrawRatio 46.82%`, `PairsRatio 0.81`, `WL/DD 0.85`, `LLR -2.96 (-100.5%)`, elapsed `01:22:17`. Across the PGN (`155,266` vs `155,287` moves), `NEW` averaged `16.074` plies vs `BASE` `16.603` (`-0.529` plies at `127.06ms` vs `125.15ms` move time).

**Decision:** **REJECTED on time (H0 at STC); NOT accepted.** Although SCReLU Deep achieved the best validation MSE in GOOB history (`-13.0%` `val.bin`) and `+22.03 ± 30.36` Elo at fixed `10k` nodes, the `-31.0%` NPS hit (`-0.529` plies at `5+0.05`) outweighed its eval gain. Code reverted from `main` (archived locally on unmerged branch `nnue/phase4b-deep-head`).

---

## GOOB 4 Phase 4D: Dual-Net (`L1 = 128` Small Net + `p4b-deep` Big Net) (2026-12-23)

Tested pairing a fast single-layer small net (`(768x4 -> 128)x2 -> 1x8` SCReLU, `NNUE_DUAL=1` with lazy Big-Net gating on `|smallEval| < DualThreshold`) with `goob4_p4b_deep_8B` to try to recover the `-31.0%` NPS penalty.

* **Small net (`tools/nnue_project/checkpoints/goob4_p4d_small128_4B`):** `4B` samples (`244,140` steps, `762.46s` / `12m 43s`, avg `5,246,163 pos/s`), `790,848` bytes, `clamped=0`, `max|q_out_w|=127`, `acc_bound=[-14384, 8958]`, `val.bin=0.004978`, `val_gen3=0.005252 (eval 0.003389)`, `val_gen4=0.005802`, `val_gen5=0.005851`, calib `val_gen3 ratio=0.9581 slope=0.8841 corr=0.9530`.
* **Verification:** NEON vs scalar exact on `5/5` FENs & `bench 10` at `DualThreshold=0, 250, 4000`; `4000` matched standalone `p4b-deep` (`451,830` / `793,752`); dual-aware incremental test `14/14` (`2,991` plies, `0` mismatches) at `250` and `4000`.
* **Threshold sweep (`bench.py 12` vs `p3-reg` `2,808,615` nps & `300g` `10k`-node diagnostics, `1T`, `32 MB`, `book_test.epd`):**

| `DualThreshold` | NPS vs `p3-reg` | `10k`-Node Games | W - L - D | Score | Elo | LOS | Log |
| ---: | :---: | ---: | :---: | ---: | :---: | ---: | :--- |
| `0` *(small128 alone)* | `4,584,783` (`+63.24%`) | 300 | 37 - 188 - 75 | 24.83% | **−192.40 ± 36.33** | 0.00% | `goob4-p4d-th0-10kn.log` |
| `100` | *(contended)* | 300 | 74 - 144 - 82 | 38.33% | **−82.59 ± 31.71** | 0.00% | `goob4-p4d-th100-10kn.log` |
| `150` | `2,577,226` (`−8.24%`) | 300 | 80 - 118 - 102 | 43.67% | **−44.25 ± 30.90** | 0.22% | `goob4-p4d-th150-10kn.log` |
| `200` | `2,316,007` (`−17.54%`) | 300 | 80 - 99 - 121 | 46.83% | **−22.03 ± 28.21** | 6.20% | `goob4-p4d-th200-10kn.log` |
| `250` | `2,354,541` (`−16.17%`) | 300 | 98 - 115 - 87 | 47.17% | **−19.71 ± 30.21** | 9.94% | `goob4-p4d-th250-10kn.log` |
| `300` / `400` / `600` / `4000` | `−21.69%` / `−24.81%` / `−31.63%` / `−30.73%` | — | — | — | — | — | *(NPS only)* |

**Decision:** **REJECTED / CLOSED (diagnostic).** STC SPRT was skipped because static `|smallEval| >= 150..250` gating with the `−192` Elo `L1=128` net forfeited ~`42` Elo/node (`+22.03 -> −19.71`) while still running the Big Net on most middlegame nodes (`−16.17%` NPS). Code reverted from `main` (archived locally on unmerged branch `nnue/phase4b-deep-head`).

---

## GOOB 4 Phase 4B-v2: Pairwise Deep Head (`goob4_p4b_pwdeep_8B_r2`) (2026-12-23 to 2026-12-24)

Evaluated Stockfish-19-style `(768x4 -> 1024)x2 -> 1024 -> 16 -> 32 -> 1 x 8 + L2[15]` linear skip (`--arch deep-pairwise`, `NNUE_DEEP=1 NNUE_PAIRWISE=1 NNUE_DUAL=0`, `GOOBNNUE` v4 `flags=7`, `6,434,896` bytes) to halve the `L1 -> L2` matmul size (`256` chunk-4 groups instead of `512`).

* **Run:** `tools/nnue_project/checkpoints/goob4_p4b_pwdeep_8B_r2` *(earlier `goob4_p4b_pwdeep_8B` was interrupted at ~20k steps before first save by a server restart and left untouched)*
* **Dataset & Recipe:** `tools/nnue_project/data_goob4/full_li231m_sp150m.bin` (`381,285,131` records), exact Run D recipe (`8,000.00M` samples, `488,281` steps, `11,624.94s` / `3h 13m 45s`, avg `688,175 pos/s`, `save_every=15000`, `seed=42`).
* **Final Validation MSE (`step 488,281`):** `train_loss=0.003857`, `val.bin=0.003380` (**`-10.8%`** vs `p3-reg`'s `0.003791`), `val_gen3=0.003882 (eval 0.002617)`, `val_gen4=0.004147 (eval 0.002537)`, `val_gen5=0.004148 (eval 0.002614)`.
* **Weights, Export & Quantization:** `ft_rms=0.1783`, `ft_b_mean=-0.0917`, `ft_b_rms=0.2594`, `l1w=0.1980(0.992)`, `l2w=0.6866(7.283)`, `l3w=0.4695(2.346)`. Exported `quantised.bin` (`6,434,896` bytes, trailer `v=4 flags=7 K=4 L1=1024 OB=8 L2=16 L3=32`): `clamped=0 l1w_clamped=0`, `max|q_l1w|=127` (sat `445/131,072 = 0.340%`), `max|q_l2w|=466`, `max|q_l3w|=150`, `acc_bound=[-12369, 15413]`.
* **Float-vs-Quant, Sparsity & Calibration (`n=1,000`):**
  * Float-vs-quant (`r2/val_gen3.bin`): `bias=-2.715 cp | MAE=8.904 cp | RMSE=12.205 cp | max|err|=70.567 cp`.
  * Sparsity (`r2/val_gen3.bin`): `act=21.74% (222.6/1024)`, `nnz4=61.53% (157.5/256)` (`35.7%` fewer active chunk-4 groups than `p4b-deep`'s `244.9`).
  * Calibration: `val_gen3` `ratio=0.9486 slope=0.9098 corr=0.9591`; `val.bin` `ratio=0.8018 slope=0.6788 corr=0.8466`; `val_gen4` `ratio=0.9028 slope=0.8746 corr=0.9689`; `val_gen5` `ratio=0.9000 slope=0.8699 corr=0.9665`.
* **Correctness & NPS:** NEON vs scalar exact (`5/5` FENs + Mirrored/H-Mirrored: `24, 41, 50, 2, -270`; `bench 10 = 456,102` nodes), `test_incremental` (`14/14`, `2,991` plies, `0` mismatches), `perft 4` (`197,281`), mate-in-1 (`d1d8`, `126` nodes), deterministic `ucinewgame` search. Paired `bench.py 12` (5 alternating pairs vs `GOOB-4-p3-reg`; note host had background load affecting absolute NPS proportionally): mean `571,522` vs `709,993` (**`ratio=0.8050`, `-19.50%`**; median `583,990` vs `715,627`, `-18.39%`; `685,021` vs `671,259` nodes). Built-in `bench 12`: `1,624,767` nodes (`532,187` nps) vs `1,403,557` nodes (`690,387` nps, `ratio=0.7708`, `-22.92%`).

| Run | TC / Nodes | Games | Record (W - L - D) | Score | Elo | LLR / LOS | Verdict |
| :--- | :---: | ---: | :---: | ---: | :---: | :---: | :--- |
| `goob4-p4b-pwdeep-vs-p3reg-10kn` (diag) | `10,000` nodes, 1T, 32 MB | 300 | 104 - 103 - 93 | 50.17% | **+1.16 ± 28.50** | LOS 53.18% | Even per node |
| `goob4-p4b-pwdeep-vs-p3reg-stc` (`[0, 3]`, `book_test.epd`) | `5+0.05`, 1T, 32 MB, conc 8 | 3,604 | 894 - 990 - 1,720 | 48.67% | **−9.26 ± 6.52** | LLR −2.96, LOS 0.27% | **Rejected (H0)** |

`goob4-p4b-pwdeep-vs-p3reg-10kn` Ptnml(0-2): `[12, 32, 59, 37, 10]`, `nElo +1.60 ± 39.32`, `DrawRatio 39.33%`, `WL/DD 3.92`, elapsed `00:01:54`.
`goob4-p4b-pwdeep-vs-p3reg-stc` Ptnml(0-2): `[68, 423, 866, 427, 18]`, `nElo −16.11 ± 11.34`, `DrawRatio 48.06%`, `PairsRatio 0.91`, `WL/DD 0.99`, `LLR -2.96 (-100.4%)`, elapsed `01:47:29`, `NEW` had `2` timeouts and `0` crashes. Across the PGN (`202,180` vs `202,186` moves), `NEW` averaged `16.115` plies vs `BASE` `16.294` (`-0.179` plies at `126.62ms` vs `125.76ms` move time).

**Decision:** **REJECTED (H0 at STC).** Pairwise Deep recovered `11.5` pp of NPS (`-31.0% -> -19.5%`) and cut depth loss by two-thirds (`-0.529 -> -0.179` plies), beating `p4b-deep` by `+2.8` Elo at STC, but compressing `2048 -> 1024` inputs via pairwise at `L1=1024` lost most of `p4b-deep`'s per-node gain (`+22.03 -> +1.16` Elo at `10k` nodes). Code reverted from `main` (archived locally on unmerged branch `nnue/phase4b-deep-head`); **`GOOB-4-p3-reg`** remains the accepted production net.

---

## GOOB 4 Phase 4D-v2: Search-Window Dual-Net Gating (`goob4_p4d_wdual`) (2026-12-24)

Tested search-window gating in `src/search.c` using the existing `goob4_p4d_small128_4B` (`L1=128`) + `goob4_p4b_deep_8B` (`SCReLU Deep`) networks so the Big Net runs whenever the adjusted small-net eval falls inside `[alpha - DualThreshold, beta + DualThreshold]` (and on PV nodes), while keeping TT eval (`VALUE_NONE` when small used) and `updateCorrectionHistory()` (`usedBigEval`) free of small-net contamination.

* **Modes (`DualMode` UCI option):** `0` = QS-only gating; `1` = QS + padded non-PV AB (RFP/Futility margins added); `2` = QS + simple non-PV AB (also uses small net when `inCheck`).
* **Small-vs-big error (`n=1,000`, `r2/val_gen3.bin`):** `|small128 - p4b-deep|` `mean=80.1 cp`, `p50=55`, `p75=102`, `p90=177`, `p95=235`, `p98=322`, `p99=431`, `max=904`.
* **Correctness:** Built `tools/sprt/bin/GOOB-4-p4d-wdual` with zero warnings. NEON vs scalar bit-exact `bench 10` on `(mode=0, th=250) = 449,301`, `(1, 250) = 513,660`, `(2, 250) = 419,452`, and `(1, 4000) = 451,830` (exact match to standalone `GOOB-4-p4b-deep`); `eval` symmetry `22 == 22 == 22`, `perft 4 = 197,281`, mate-in-1 `d1d8`.
* **Paired NPS (`bench.py 12` FENs vs `p3-reg` avg `2,900,270` nps) & `300g` `10k`-node sweep (`1T`, `32 MB`, `book_test.epd`):**

| Config (`DualMode`, `DualThreshold`) | Paired NPS vs `p3-reg` | `10k`-Node Elo (`300g`) | Record (`W-L-D`, LOS) | Log |
| :--- | :---: | :---: | :---: | :--- |
| `mode=1, th=4000` *(big only)* | `1,994,351` (`-31.24%`) | `+22.03 ± 30.36` | `118-99-83` (`92.36%`) | `goob4-p4b-deep-vs-p3reg-10kn.log` |
| `mode=0, th=150 / 250 / 300` | `-28.86% / -30.58% / -31.08%` | — | — | *(NPS only)* |
| `mode=0, th=200` *(QS-only)* | `2,037,472` (`-29.75%`) | **`+32.52 ± 27.99`** | `109-81-110` (`98.92%`) | `goob4-p4d-wdual-m0-th200-10kn.log` |
| `mode=1, th=150 / 300` | `-24.39% / -30.43%` | — | — | *(NPS only)* |
| `mode=1, th=200` *(QS + cons AB)* | `2,119,757` (`-26.91%`) | `+5.79 ± 28.86` | `104-99-97` (`65.33%`) | `goob4-p4d-wdual-m1-th200-10kn.log` |
| `mode=1, th=250` *(QS + cons AB)* | `2,053,640` (`-29.19%`) | **`+44.25 ± 29.47`** | `123-85-92` (`99.86%`) | `goob4-p4d-wdual-m1-th250-10kn.log` |
| `mode=2, th=150` *(QS + simple AB)* | `2,306,912` (`-20.46%`) | `-18.55 ± 30.13` | `96-112-92` (`11.28%`) | `goob4-p4d-wdual-m2-th150-10kn.log` |
| **`mode=2, th=200`** *(QS + simple AB)* | **`2,199,067` (`-24.18%`)** | **`+25.52 ± 27.90`** | **`106-84-110` (`96.44%`)** | `goob4-p4d-wdual-m2-th200-10kn.log` |
| `mode=2, th=250` *(QS + simple AB)* | `2,086,875` (`-28.05%`) | **`+37.20 ± 31.67`** | `114-82-104` (`99.00%`) | `goob4-p4d-wdual-m2-th250-10kn.log` |
| `mode=2, th=300` *(QS + simple AB)* | `2,076,257` (`-28.41%`) | `-2.32 ± 32.67` | `101-103-96` (`44.46%`) | `goob4-p4d-wdual-m2-th300-10kn.log` |
| `mode=2, th=350` | `-30.12%` | — | — | *(NPS only)* |
| `mode=2, th=0` *(`small128` alone)* | `4,884,676` (`+68.42%`) | `-192.40 ± 36.33` | `37-188-75` (`0.00%`) | `goob4-p4d-th0-10kn.log` |

| Run | TC | Games | Record (W - L - D) | Score | Elo | LLR / LOS | Verdict |
| :--- | :---: | ---: | :---: | ---: | :---: | :---: | :--- |
| `goob4-p4d-wdual-m2-th200-stc` (`[0, 3]`, `book_test.epd`) | `5+0.05`, 1T, 32 MB, conc 8 | 3,444 | 840 - 935 - 1,669 | 48.62% | **−9.59 ± 6.60** | LLR −2.97, LOS 0.22% | **Rejected (H0)** |

`goob4-p4d-wdual-m2-th200-stc` Ptnml(0-2): `[57, 422, 815, 415, 13]`, `nElo −16.87 ± 11.60`, `DrawRatio 47.33%`, `PairsRatio 0.89`, `WL/DD 0.96`, `LLR -2.97 (-101.0%)`, elapsed `01:43:29`; `NEW` had `1` timeout / `0` crashes, `BASE` `2` timeouts / `0` crashes. Across the PGN (`197,145` vs `197,127` moves), `NEW` averaged `16.368` plies vs `BASE` `16.530` (`-0.162` plies at `125.08ms` vs `124.39ms` move time).

**Decision:** **REJECTED (H0 at STC).** Search-window gating + protecting TT/corrhist completely solved the per-node accuracy loss of static gating (`-19.71 -> +25.52..+44.25` Elo at `10k` nodes) and cut depth loss from `-0.529` to `-0.162` plies. However, because `small128` has `p90=177 cp` error vs `p4b-deep`, `th < 200` loses accuracy while `th=200` still invokes both nets on most near-window AB nodes (`-24.18%` NPS). Code archived locally on unmerged branch `nnue/phase4d-window-dual`; **`GOOB-4-p3-reg`** remained the accepted production net until Phase 3.5 below.

---

## GOOB 4 Phase 3.5: Balanced Datagen v3 Scaling (`data_gen7`, 167M) & Clean vs Superset Mixes (2026-12-26 to 2026-12-29)

Scaled Datagen v3 self-play using the rebuilt Phase 5 Pass 1 `tools/datagen` (`+20%` NPS) and embedded **`GOOB-4-p3-reg`** (`--soft-nodes 5000 --book "" --random-plies 8 --random-plies-max 9 --max-open-eval 250 --max-fifty 80 --draw-abs --index`) across two machines with disjoint prefixes and seeds:

* **Mac (`gen7a_w` + `gen7b_w`, 9 workers, seeds `710001..790057` / `810001..890057`):** `gen7a_w` saved `1,948,554` records (`0.12 GiB`); `gen7b_w` completed `126,000,372` records (`7.98 GiB`, `1,431,149` games, **`28.33% W / 44.04% D / 27.63% B`**, `1,414,990` fifty-move skipped, `434,635` openings rejected, `118,304.07s` / `32h 51m 44s`, avg `1,065.1 pos/s`).
* **Linux (`gen7_lin_w`, 6 workers on 8-thread CPU, seeds `910001..960035`):** `39,100,013` records (`2.48 GiB`, `~55 pos/s`/worker).
* **Combined `tools/nnue_project/data_gen7/`:** **`167,048,939` records** (`10.58 GiB`, `24` `.bin` files, `0` mod-68 errors). Combined balanced GOOB-4 self-play (`data_gen6` + `data_gen7`) = **`217,125,502` records** (`13.75 GiB`, **4.34x** larger than `data_gen6` alone).
* **Holdout split:** `tools/nnue_project/data_goob4/val_gen7.bin` (`49,674` records, `3,377,832` bytes, `excluded=47`, `mate_skipped=33`, `invalid=0`).

Tested two `K=4, L1=1024` SCReLU mixes on the Apple M5 Metal GPU with the exact Run D recipe (`mirror=1, batch_size=16384, lr=1e-3 -> 1e-5, warmup_frac=0.01, ft_lr_scale=0.5, wd=0.005, bd=0.015, clip=1.98, cp_scale=base_cp_scale=engine_scale=400, wdl_lambda=0.85, loss_power=2.0, seed=42`) against **`GOOB-4-p5p1-base`** (`b4ea323`, Phase 5 Pass 1 + `GOOB-4-p3-reg`, `bench.py 12 = 671,259` nodes):

| Run | Mix & Training Budget | Export (`clamped` / `max\|q_out_w\|` / `acc_bound`) | Final Val MSE (`val.bin` / `val_gen3` / `val_gen4` / `val_gen5` / `val_gen6` / `val_gen7`) | Games | W - L - D | Score | Elo | LLR / LOS | Verdict |
| :--- | :--- | :---: | :---: | ---: | :---: | ---: | :---: | :---: | :--- |
| **Option 1** (`goob4_p3_g7_clean_k4_10B`) | `clean_li231m_bal217m_g7.bin` (`448,192,860` recs, `28.38 GiB`: `51.66%` Li + `48.34%` `gen6+gen7`, dropped `gen1..5`), `10B` (`610,351` steps, `22.31` ep, `3h 18m 18s`, `840,488 pos/s`) | `0` / `127` / `[-14628, 9208]` | `0.003850` / `0.004827` / `0.005091` / `0.005077` / `0.004318` / `0.004380` | 10,000 | 2,546 - 2,572 - 4,882 | 49.87% | **−0.90 ± 3.69** | LLR −2.03, LOS 31.56% | **Rejected** (10k cap) |
| **Option 2** (`goob4_p3_g7_full598m_k4_12B`) | `full_li231m_sp367m_g7.bin` (`597,683,685` recs, `37.85 GiB`: `231.7M` Li + `149.6M` `gen1..5` + `50.0M` `gen6` + `166.7M` `gen7`), `12B` (`732,421` steps, `20.08` ep, `3h 57m 44s`, `841,276 pos/s`) | `0` / `127` / `[-13449, 9159]` | `0.004054` / **`0.003946`** / **`0.004133`** / **`0.004091`** / **`0.004209`** / **`0.004307`** | 4,176 | 1,075 - 960 - 2,141 | 51.38% | **+9.57 ± 5.60** | **LLR +2.95, LOS 99.96%** | **Accepted (H1)** |

* **Mix build details (`mix_records`, `--skip-mate --buckets 256`, excluding all 6 val sets):**
  * `clean_li231m_bal217m_g7.bin`: `231,554,753` Lichess + `49,935,724` `gen6` + `166,702,383` `gen7` = `448,192,860` (`excluded=492,369`, `mate_skipped=135,030`, `invalid=0`).
  * `full_li231m_sp367m_g7.bin`: `430,981,302` `full_li231m_sp200m_g6.bin` + `166,702,383` `gen7` = `597,683,685` (`excluded=506,967`, `mate_skipped=103,708`, `invalid=0`).
* **Weights & `eval_audit` (`--max 200000`):**
  * **Option 1** (`train_loss=0.004368`, `ft_rms=0.2071`, `ft_b_mean=-0.3188`, `ft_b_rms=0.4142`, `ow_rms=0.3631`, `max|ow|=1.9800`): `val.bin` `ratio=0.9890 slope=0.8238 corr=0.8541 mae=70.00`; `val_gen3` `1.0747/1.0640/0.9474/113.05`; `val_gen4` `0.9928/0.9752/0.9584/100.35`; `val_gen5` `0.9769/0.9533/0.9588/99.04`; `val_gen6` `0.9757/0.9016/0.9561/78.31`; `val_gen7` `0.9730/0.8988/0.9560/78.54`. Dropping sharp UHO `gen1..5` improved balanced `val_gen6..7` (`MAE −6.4 cp` vs `p3-reg`) but degraded `val_gen3..5` (`MAE +13..23 cp`, `corr −0.012..−0.021`).
  * **Option 2** (`train_loss=0.004332`, `ft_rms=0.2047`, `ft_b_mean=-0.3407`, `ft_b_rms=0.4399`, `ow_rms=0.3782`, `max|ow|=1.9800`): `val.bin` `ratio=1.0343 slope=0.8561 corr=0.8520 mae=72.40`; `val_gen3` `1.1137/1.0911/0.9651/101.95`; `val_gen4` `1.0320/1.0028/0.9701/88.14`; `val_gen5` `1.0162/0.9805/0.9700/86.67`; `val_gen6` `0.9783/0.8921/0.9595/75.87`; `val_gen7` `0.9752/0.8899/0.9588/76.47`. Superset kept sharp `gen1..5` accuracy while achieving the best balanced `val_gen6..7` MSE/MAE/corr.
* **STC SPRT logs (`5+0.05`, `1T`, `Hash=32MB`, `conc=6`, `book_test.epd`, `[0, 3]` logistic, cap `ROUNDS=5000`):**
  * `goob4-g7-clean-k4-stc`: `Ptnml(0-2) [44, 1272, 2426, 1182, 76]`, `nElo −1.67 ± 6.81`, `DrawRatio 48.52%`, `PairsRatio 0.96`, `WL/DD 1.00`, `LLR -2.03 (-69.0%)`, elapsed `06:35:04`, `0` timeouts/crashes/illegals. Candidate `bench.py 12 = 767,092` (`3,223,075` nps).
  * `goob4-g7-full598m-k4-stc`: `Ptnml(0-2) [22, 440, 1056, 541, 29]`, `nElo +18.01 ± 10.54`, `DrawRatio 50.57%`, `PairsRatio 1.23`, `WL/DD 0.82`, `LLR +2.95 (100.2%)`, elapsed `02:45:36`, `0` timeouts/crashes/illegals. Candidate `bench.py 12 = 822,090` (`3,275,258` nps).

---

## GOOB 4 Phase 3.5 Net Promotion (2026-12-29)

Promoted **`goob4_p3_g7_full598m_k4_12B`** (`+9.57 ± 5.60` Elo over `GOOB-4-p5p1-base` at `5+0.05`, `4,176` games, `LLR +2.95`, `LOS 99.96%`, zero NPS cost) into production:

* **Promoted:** `src/weights/quantised.bin` is now `tools/nnue_project/checkpoints/goob4_p3_g7_full598m_k4_12B/quantised.bin` (`6,326,336` bytes, sha256 `26773fef74903b15b8f968732921a9b2c28e7fea7eed5abb7b980f8366aa7247`). The checkpoint copy remains untouched.
* **Backups:** Previous `GOOB-4-p3-reg` production net (`2026-12-21`–`2026-12-29`, sha256 `ea94179289f76eb83973bdaee8f6b1b81675ac71ba0695c5515cc19da99842f4`) is preserved read-only as `src/weights/quantised_goob4_p3_reg_old.bin`. GOOB 3 Gen-3 (`7f18a0fb…`) remains read-only as `src/weights/quantised_goob3_gen3_old.bin`.
* **Frozen baseline:** `tools/sprt/bin/GOOB-4-g7-k4-base` (Phase 5 Pass 1 + `goob4_p3_g7_full598m_k4_12B`).
* **Verification:** Rebuilt clean defaults (`make -C src clean && make -C src native -j8 && make -C src apple-silicon -j8 && make -C src datagen -j8`). Passed:
  * `tools/sprt/bench.py` d12: `native` `822,090` nodes (`3,113,977` nps) == `apple-silicon` `822,090` nodes (`3,137,748` nps).
  * Built-in `bench 12` (30 positions): `native` `1,801,425` nodes (`3,127,473` nps) == `apple-silicon` `1,801,425` nodes (`3,127,473` nps).
  * `perft 4`: `197,281` nodes; `test`: `7/7` TT tests passed; `eval` symmetry: `Eval:38 == Eval Mirrored:38 == Eval H-Mirrored:38`.
  * `tools/test_incremental.c` (compiled to temp `/tmp/test_incremental_mac` to keep tracked `tools/test_incremental` untouched): **`15/15` tests passed** (`50` random games, `2,991` plies, `0` mismatches, plus Finny cache invalidation reload against `quantised_goob4_p3_reg_old.bin`).
  * `tools/datagen --help`: verified Datagen v2/v3 CLI flags present.

---

## GOOB 4 Phase 4E: Wider Plain SCReLU (`L1 = 1536`, `K = 4`, `goob4_p4_g7_screlu1536_k4_12B`) (2026-12-29)

Evaluated widening the plain SCReLU accumulator `(768x4 -> 1536)x2 -> 1x8` (`NNUE_HIDDEN_SIZE=1536 NNUE_KING_BUCKETS=4 NNUE_PAIRWISE=0`, `9,489,472` bytes) on the winning `597.7M` superset pool against **`GOOB-4-g7-k4-base`** (`goob4_p3_g7_full598m_k4_12B`, `L1=1024, K=4`).

* **Run:** `tools/nnue_project/checkpoints/goob4_p4_g7_screlu1536_k4_12B`
* **Dataset & Recipe:** `tools/nnue_project/data_goob4/full_li231m_sp367m_g7.bin` (`597,683,685` records), exact Run D / Option 2 recipe (`12,000.00M` samples, `732,421` steps, `20.08` epochs, `25,833.13s` / `7h 10m 34s`, avg `464,519 pos/s`, `pos_per_tg=1`, `lr=1e-3 -> 1e-5`, `warmup_frac=0.01`, `ft_lr_scale=0.5`, `wd=0.005`, `bd=0.015`, `clip=1.98`, `cp_scale=base_cp_scale=engine_scale=400`, `wdl_lambda=0.85`, `loss_power=2.0`, `seed=42`).
* **Final Validation MSE (`step 732,421`, improved on all 6 sets vs `L1=1024`):** `train_loss=0.004120`, `val.bin=0.003910` (`-3.6%`), `val_gen3=0.003804 (eval 0.002731)`, `val_gen4=0.003994 (eval 0.002558)`, `val_gen5=0.003941 (eval 0.002569)`, `val_gen6=0.004042 (eval 0.002521)`, `val_gen7=0.004106 (eval 0.002544)`.
* **Weights & Export:** `ft_rms=0.2038`, `ft_b_mean=-0.4125`, `ft_b_rms=0.4919`, `ow_rms=0.3351`, `max|ow|=1.9800`. Exported `quantised.bin` (`9,489,472` bytes): `clamped=0`, `max|q_out_w|=127` (limit `128`), `acc_bound=[-15468, 8909]`.
* **`eval_audit` (`--max 200000`, beat `L1=1024` on all 6 sets):** `val.bin` `ratio=1.0394 slope=0.8656 corr=0.8560 mae=71.66`; `val_gen3` `1.1173/1.0942/0.9669/101.07`; `val_gen4` `1.0377/1.0072/0.9713/87.10`; `val_gen5` `1.0214/0.9850/0.9711/85.71`; `val_gen6` `0.9851/0.9000/0.9606/75.19`; `val_gen7` `0.9822/0.8970/0.9603/75.53`.
* **Correctness & Paired Idle NPS:** NEON vs scalar (`-DNNUE_NO_SIMD`) bit-exact `bench 10 = 566,870` nodes and `eval 33 == 33 == 33`; `perft 4 = 197,281`; TT `7/7 PASS`; temp `test_incremental` `14/14 PASS` (`50` random games, `2,991` plies, `0` mismatches). Paired `bench.py 12` (1 warmup + 5 alternating pairs, idle vs `GOOB-4-g7-k4-base`): `NEW` mean `2,746,238` nps (`719,481` nodes) vs `BASE` mean `3,344,846` nps (`822,090` nodes) -> **`ratio 0.8211`, `-17.89%` mean / `-17.77%` median**. Built-in `bench 12`: `1,661,210` nodes (`637ms`, `2,607,864` nps) vs `BASE` `1,801,425` nodes (`576ms`, `3,127,473` nps).

| Run | TC / Nodes | Games | Record (W - L - D) | Score | Elo | LLR / LOS | Verdict |
| :--- | :---: | ---: | :---: | ---: | :---: | :---: | :--- |
| `goob4-g7-l1536-k4-10kn` (diag) | `10,000` nodes, 1T, 32 MB | 300 | 102 - 91 - 107 | 51.83% | **+12.75 ± 27.73** | LOS 81.69% | Slightly stronger per node |
| `goob4-g7-l1536-k4-stc` (`[0, 3]`, `book_test.epd`) | `5+0.05`, 1T, 32 MB, conc 6 | 3,120 | 752 - 831 - 1,537 | 48.73% | **−8.80 ± 6.32** | **LLR −2.95**, LOS 0.32% | **Rejected (H0)** |

`goob4-g7-l1536-k4-10kn` Ptnml(0-2): `[11, 25, 67, 36, 11]`, `nElo +18.13 ± 39.32`, `DrawRatio 44.67%`, `PairsRatio 1.31`, `WL/DD 1.91`, elapsed `00:01:35`.
`goob4-g7-l1536-k4-stc` Ptnml(0-2): `[15, 402, 803, 327, 13]`, `nElo −16.98 ± 12.19`, `DrawRatio 51.47%`, `PairsRatio 0.82`, `WL/DD 0.99`, `LLR -2.95 (-100.2%)`, elapsed `02:02:39`, `0` timeouts/illegals/crashes/forfeits. Across the PGN (`176,432` vs `176,374` moves), `NEW` averaged `16.941` plies vs `BASE` `17.424` (**`-0.483` plies** at `124.86ms` vs `123.55ms` move time).

**Decision:** **REJECTED (H0 at STC).** Confirms the same NPS-vs-eval law seen across Phases 4A/4B/4B-v2/4D-v2: every `-12%` to `-31%` NPS architecture change loses `-9` to `-19` Elo at STC despite lower validation MSE and positive `10k`-node Elo. **`goob4_p3_g7_full598m_k4_12B`** (`L1=1024, K=4`) remains the promoted production net.

---

## GOOB 4 Phase 4C-v2: 8 King Buckets on 598M Superset (`K = 8`, `L1 = 1024`, `goob4_p4c_g7_k8_12B`) (2026-12-30)

Evaluated doubling the king buckets on plain SCReLU `(768x8 -> 1024)x2 -> 1x8` (`NNUE_KING_BUCKETS=8 NNUE_HIDDEN_SIZE=1024 NNUE_PAIRWISE=0`, `12,617,792` bytes, `2x` weight footprint vs `K=4`) on the winning `597.7M` superset pool against **`GOOB-4-g7-k4-base`** (`goob4_p3_g7_full598m_k4_12B`, `K=4, L1=1024`).

* **Run:** `tools/nnue_project/checkpoints/goob4_p4c_g7_k8_12B`
* **Dataset & Recipe:** `tools/nnue_project/data_goob4/full_li231m_sp367m_g7.bin` (`597,683,685` records), exact Run D / Option 2 recipe (`12,000.00M` samples, `732,421` steps, `20.08` epochs, `14,819.51s` / `4h 06m 59s`, avg `809,742 pos/s`, `pos_per_tg=1`, `lr=1e-3 -> 1e-5`, `warmup_frac=0.01`, `ft_lr_scale=0.5`, `wd=0.005`, `bd=0.015`, `clip=1.98`, `cp_scale=base_cp_scale=engine_scale=400`, `wdl_lambda=0.85`, `loss_power=2.0`, `seed=42`).
* **Final Validation MSE (`step 732,421`, improved on all 6 sets vs `K=4`):** `train_loss=0.004161`, `val.bin=0.004014`, `val_gen3=0.003868 (eval 0.002770)`, `val_gen4=0.004037 (eval 0.002592)`, `val_gen5=0.003997 (eval 0.002597)`, `val_gen6=0.004106 (eval 0.002560)`, `val_gen7=0.004192 (eval 0.002605)`.
* **Weights & Export:** `ft_rms=0.2023`, `ft_b_mean=-0.3439`, `ft_b_rms=0.4326`, `ow_rms=0.3726`, `max|ow|=1.9800`. Exported `quantised.bin` (`12,617,792` bytes): `clamped=0`, `max|q_out_w|=127` (limit `128`), `acc_bound=[-13480, 9173]`.
* **Correctness & Paired Idle NPS:** NEON vs scalar (`-DNNUE_NO_SIMD`) bit-exact `bench 10 = 469,556` nodes and `eval 29 == 29 == 29`; `perft 4 = 197,281`; TT `7/7 PASS`; temp `test_incremental` (`K=8`) `14/14 PASS`. Paired idle `bench.py 12` vs `GOOB-4-g7-k4-base`: `3,300,234` vs `3,339,278` nps (**`-1.17%` mean / `-1.50%` median**; `786,756` vs `822,090` nodes); built-in `bench 12` `1,405,171` nodes (`439ms`).

| Run | TC / Nodes | Games | Record (W - L - D) | Score | Elo | LLR / LOS | Verdict |
| :--- | :---: | ---: | :---: | ---: | :---: | :---: | :--- |
| `goob4-g7-k8-10kn` (diag) | `10,000` nodes, 1T, 32 MB | 300 | 110 - 98 - 92 | 52.00% | **+13.90 ± 28.19** | LOS 83.40% | Slightly stronger per node |
| `goob4-g7-k8-stc` (initial 10k cap, `[0, 3]`, `book_test.epd`) | `5+0.05`, 1T, 32 MB, conc 6 | 10,000 | 2,566 - 2,484 - 4,950 | 50.41% | +2.85 ± 3.65 | LLR +1.17 (39.7%), LOS 93.71% | Inconclusive (extended) |
| `goob4-g7-k8-stc-ext` (continued, stopped by user) | `5+0.05`, 1T, 32 MB, conc 6 | 12,442 | 3,166 - 3,106 - 6,170 | 50.24% | **+1.68 ± 3.26** | **LLR +0.19 (6.5%)**, LOS 84.31% | **Rejected (stopped)** |

`goob4-g7-k8-10kn` Ptnml(0-2): `[9, 29, 68, 29, 15]`, `nElo +19.46 ± 39.32`, `DrawRatio 45.33%`, `PairsRatio 1.16`, `WL/DD 3.00`, elapsed `00:00:21`.
`goob4-g7-k8-stc` (games `1–10,000`) Ptnml(0-2): `[50, 1194, 2430, 1276, 50]`, `nElo +5.32 ± 6.81`, `DrawRatio 48.60%`, `PairsRatio 1.07`, `WL/DD 0.96`, `−0.089` plies, elapsed `06:35:36`, `0` timeouts/crashes/illegals.
`goob4-g7-k8-stc-ext` (cumulative `1–12,442`, `Points 6,251.0`) Ptnml(0-2): `[60, 1500, 3045, 1552, 64]`, `nElo +3.14 ± 6.10`, `DrawRatio 48.95%`, `PairsRatio 1.04`, `WL/DD 0.95`, `0` timeouts/crashes/illegals. The extension slice (`10,001–12,442`) scored `600W–622L–1,220D` (`49.55%`), dropping `LLR` from `+1.17` to `+0.19` (final autosaved state at `12,458`g was `3,170W–3,111L–6,177D`).

**Decision:** **REJECTED (stopped by user at 12,442g, LLR +0.19).** Doubling king buckets `K=4 -> K=8` (and binary weight size `6.33 MB -> 12.62 MB`) yielded a mild validation MSE / `10k`-node edge with only `-1.17%` NPS cost, but could not separate from `K=4` at STC after `12,442` games (`+1.68 ± 3.26` Elo, sliding from `+1.17` to `+0.19` LLR during the extension). **`goob4_p3_g7_full598m_k4_12B`** (`L1=1024, K=4`) remains the promoted production net.

---

## GOOB 4 Phase 4B-v3: Deep Head Ported to Current `main` with Reordered Neurons (2026-12-30)

Re-test of the rejected `goob4_p4b_deep_8B` net (Phase 4B) at a longer time control. The inference code was ported from `nnue/phase4b-deep-head` to branch `nnue/deep-head-v2` behind `NNUE_DEEP` (default `0`), without the rejected dual-net code and without the trainer changes. The net was not retrained.

* **Fixed-node re-test (old binaries, `10,000` nodes, 1T):** `GOOB-4-p4b-deep` vs `GOOB-4-p3-reg`, 2,500 games, 938 - 738 - 824, **+27.85 ± 10.30** Elo (Phase 4B had `+22.03 ± 30.36` from 300 games).
* **Neuron reordering:** `reorder_neurons` with `data/val.bin` + `data_goob4/val_gen7.bin` (12,000 positions, seed 1) cut active chunk-4 groups on held-out positions from `47.83%` to `35.85%` (`-25.1%`). Output: `tools/nnue_project/checkpoints/goob4_p4b_deep_8B_reordered/quantised.bin`.
* **Speed (`bench 14`, median of 6 interleaved runs, idle M5):** `p3-reg` net `3,230,106`, deep original order `2,143,386`, deep reordered `2,273,686` NPS. Reordering gains `+6.1%`; the deep net is still `-29.6%` against the plain head on the same code (Phase 4B: `-31.0%`), because the Phase 5 speedups help the plain head too.
* **Correctness:** `bench 13 = 2,403,241` nodes for original order, reordered and `-DNNUE_NO_SIMD` builds; `bench 10 = 451,830` on NEON and x86-64 (Rosetta, universal build); `test_incremental` `15/15` for default, deep and deep scalar; `perft 5` startpos `4,865,609`, kiwipete `perft 4` `4,085,603`. The default build keeps `main`'s node count (`bench 13 = 2,231,693`) and speed.

**Match:** `goob4-deep-v2-ltc`, `GOOB-4-deep-v2` (reordered deep net) vs `GOOB-4-main-p3-reg` (plain head, `p3-reg` net), both built from this branch, `30+0.3`, 1T, 32 MB, conc 6, `book_test.epd`, at most 2,000 games. Both nets come from the same 381M-record data and 8B-sample recipe, so the match compares the heads. It does not compare against the production net, which had more data and training.

| Run | TC / Nodes | Games | Record (W - L - D) | Score | Elo | LLR / LOS | Verdict |
| :--- | :---: | ---: | :---: | ---: | :---: | :---: | :--- |
| `goob4-deep-v2-ltc` (`[0, 3]`, `book_test.epd`) | `30+0.3`, 1T, 32 MB, conc 6 | 2,000 | 500 - 534 - 966 | 49.15% | **−5.91 ± 7.89** | LLR −1.38, LOS 7.11% | **No gain shown (game cap, no SPRT verdict)** |

Ptnml(0-2): `[13, 244, 510, 230, 3]`, `nElo −11.40 ± 15.23`, `DrawRatio 51.00%`, `PairsRatio 0.91`, `WL/DD 1.07`, elapsed `08:23:26`, `0` timeouts/illegals/crashes. Across the PGN (`117,962` vs `117,980` moves), `NEW` averaged `22.183` plies vs `BASE` `22.975` (`-0.792` plies at `769ms` vs `764ms` move time).

**Decision:** **NOT accepted.** The deep head stays behind the plain head on the clock at 6x the STC time (`−5.91 ± 7.89` against `−12.07 ± 7.27` at `5+0.05`; the two results overlap, so this does not show that it scales with time). The SPRT was inconclusive, but the most the interval allows is about `+2` Elo, which does not justify retraining this head on the 598M data. It would need a much smaller NPS cost first.

---

## GOOB 4 Phase 3.6: Rescaled Lichess Labels (`--base-cp-scale 320`, `goob4_p3_g7_full598m_k4_bcp320_12B`) (2026-12-31)

Retrains the production architecture (`(768x4 -> 1024)x2 -> 1x8` SCReLU) with one change: `--base-cp-scale 320` instead of `400`. The option applies only to records without a game result, which are the Lichess positions; self-play records keep `cp_scale=400`.

* **Reason:** the scale `k` at which `sigmoid(label / k)` best matches `sigmoid(search / 400)` was fitted against GOOB 100k-node searches, about 1,490 positions per set. With GOOB 4 as the reference: Lichess `300`, gen4 `330`, gen6 `360`, gen7 `360`. With GOOB 3: Lichess `330`, gen4 `370`, gen6 `420`, gen7 `430`. Lichess labels are therefore about 17-23% smaller than gen7 self-play labels for the same position, and `320` is `400` reduced by 20%.
* **Recipe:** as `goob4_p3_g7_full598m_k4_12B` (Phase 3.5 Option 2), same data, `12B` samples and `seed=42`. The launch command was checked with `--base-cp-scale 400`: its loss at steps 500, 1,000 and 1,500 equals the production `train.log` (`0.038961`, `0.021965`, `0.011082`).
* **Reading the curves:** `val.bin` and `train_loss` use rescaled Lichess targets here and cannot be compared with the production run. `val_gen3` to `val_gen7` can.

* **Training (2026-12-31):** `732,421` steps, `12B` samples in `13,186s` (`910k` pos/s). `clamped=0`, `max|q_out_w|=127`, `acc_bound=[-15038, 8985]`. `quantised.bin` sha256 `5637fb02…cc15`.
* **Validation (final step):** the blended loss (`wdl_lambda=0.85`) is lower on every self-play set, the eval-only loss is higher on every one. Mixed, so it does not predict the match.

| Set | Blended, production | Blended, `320` | Change | Eval-only, production | Eval-only, `320` | Change |
| --- | --- | --- | --- | --- | --- | --- |
| `val_gen3` | `0.003946` | `0.003855` | `-2.3%` | `0.002804` | `0.002944` | `+5.0%` |
| `val_gen4` | `0.004133` | `0.003969` | `-4.0%` | `0.002619` | `0.002675` | `+2.1%` |
| `val_gen5` | `0.004091` | `0.003918` | `-4.2%` | `0.002637` | `0.002695` | `+2.2%` |
| `val_gen6` | `0.004209` | `0.004156` | `-1.3%` | `0.002609` | `0.002659` | `+1.9%` |
| `val_gen7` | `0.004307` | `0.004231` | `-1.8%` | `0.002662` | `0.002691` | `+1.1%` |

* **Eval scale vs production** (mean `|eval|`, about 20,000 positions per set): Lichess `val.bin` `1.129x`, `val_gen5` `1.038x`, `val_gen7` `1.029x`. Search margins were not retuned.
* **Checks:** built from `main` source; the same build with the production net is byte-identical to `GOOB-4-g7-k4-base`. NEON and `-DNNUE_NO_SIMD` both give `bench 10 = 438,471`; `perft 5 = 4,865,609`; `bench.py 12 = 621,595` nodes (production `822,090`); `bench 13` speed `3.36M` vs `3.38M` nps (median of 5). Test binary: `tools/sprt/bin/GOOB-4-g7-k4-bcp320`.

**Match:** `goob4-g7-k4-bcp320-stc`, `GOOB-4-g7-k4-bcp320` vs `GOOB-4-g7-k4-base`, `5+0.05`, 1T, 32 MB, conc 6, `book_test.epd`, SPRT `[0, 3]` logistic, at most 10,000 games. Same engine code, only the net differs.

| Games | W-L-D | Score | Elo | LOS | LLR | Verdict |
| --- | --- | --- | --- | --- | --- | --- |
| 2,006 | 546-444-1,016 | 52.54% | **`+17.68 ± 7.82`** | 100.00% | `+2.99` | **H1 accepted** |

Ptnml(0-2): `[7, 188, 513, 286, 9]`, `nElo +34.45 ± 15.20`, `DrawRatio 51.15%`, `PairsRatio 1.51`, `WL/DD 0.89`, elapsed `01:19:19`, `0` timeouts/illegals/crashes. Average depth `17.573` (NEW) vs `17.585` (BASE) plies at `121.5ms` vs `122.9ms` per move, so the gain comes from the evaluation, not speed.

**Decision:** **H1 ACCEPTED at STC; promoted on 2026-12-31** (next section). Caveats: a match that stops early on a win tends to overstate the size of the gain; this is one training run with one seed; not tested at a longer time control. The blended validation loss pointed the right way here and the eval-only loss did not.

---

## GOOB 4 Phase 3.6 Net Promotion (2026-12-31)

Promoted **`goob4_p3_g7_full598m_k4_bcp320_12B`** (`+17.68 ± 7.82` Elo over `GOOB-4-g7-k4-base` at `5+0.05`, `2,006` games, `LLR +2.99`, same speed):

* **Promoted:** `src/weights/quantised.bin` is now a copy of `tools/nnue_project/checkpoints/goob4_p3_g7_full598m_k4_bcp320_12B/quantised.bin` (`6,326,336` bytes, sha256 `5637fb0267ae8c13b346d07dbe000c814f47baf09388a3b09393724714b1cc15`).
* **Backup:** the previous production net (sha256 `26773fef…a7247`) is preserved read-only as `src/weights/quantised_goob4_g7_k4_old.bin`; its checkpoint copy is untouched.
* **New baseline for matches:** `tools/sprt/bin/GOOB-4-g7-k4-bcp320` (`main` code + this net).
* **Verification:** rebuilt `native`, `apple-silicon` and `datagen` with the new net embedded. `bench.py 12` = `621,595` and built-in `bench 12` = `1,371,629` nodes on both engines, equal to the match binary. `perft 5` = `4,865,609`, TT `7/7`, `test_incremental` `15/15`.
* **Not tested:** longer time controls, and search margins against the slightly larger eval scale.

---

## GOOB 4 Phase 3.7: Lichess Label Scale Measured from Game Results (2026-12-31)

Estimates `--base-cp-scale` from win rates instead of from GOOB's own evals, which the Lichess labels had already influenced.

* **Method:** 7,500 positions with `|label| < 1200` from each of `data/val.bin`, `val_gen3`, `val_gen5` and `val_gen7`, one self-play game per position (`GOOB-4-g7-k4-bcp320` on both sides, 3,000 nodes per move, 30,000 games). For each source, `K` is the maximum-likelihood fit of `result = sigmoid(label / K)`. Labels with the same win rate should get the same training target, so the Lichess scale is the `k` whose `sigmoid(label / k)` best matches the self-play target `0.85 * sigmoid(eval / 400) + 0.15 * result` at equal win rate.
* **Fitted `K`:** Lichess `191`, gen3 `186`, gen5 `198`, gen7 `224`.

| Matched against | Evals only (`400 * K_li / K_sp`) | With the 15% game result |
| --- | --- | --- |
| gen3 | `410 ± 18` | `354 ± 15` |
| gen5 | `385 ± 16` | `333 ± 13` |
| gen7 | `340 ± 15` | `299 ± 13` |
| **Training mix** (weights 20/20/60) | - | **`316 ± 9`** |

* **Target mismatch (MSE) at each scale:** 260 `0.000457`, 280 `0.000184`, 300 `0.000046`, 320 `0.000017`, 340 `0.000075`, 400 `0.000604`.
* **Limits:** the errors are one standard deviation (bootstrap) and cover sampling only. gen3 and gen5 stand in for gen3-5, gen7 for gen6-7. Sampled positions have no castling rights. Matching targets is not the same as maximizing Elo, so matches still decide.
* **Also seen:** against gen7 the best value depends on the phase (`242 ± 20` with 25-32 pieces, `305 ± 16` with 13-24, `331 ± 29` with 12 or fewer), and the raw `K` differs between self-play sets (186 to 224), mostly because of their positions (last section of this phase).
* **Conclusion:** `316 ± 9` supports the `320` already in production. No further Lichess-scale training is planned from this measurement.

### Scale 260 net (`goob4_p3_g7_full598m_k4_bcp260_12B`): match paused on 2026-12-31

Started before the measurement above, to test the other side of `320`. Same recipe, data, samples and seed as the production net, with `--base-cp-scale 260`.

* **Training:** `732,421` steps, `12B` samples in `13,261s` (`905k` pos/s). `clamped=0`, `max|q_out_w|=127`, `acc_bound=[-14352, 8815]`. `quantised.bin` sha256 `d8fd32c9…30f8`.
* **Final validation** (blended loss, then eval-only loss):

| Set | Blended 400 | Blended 320 | Blended 260 | Eval-only 400 | Eval-only 320 | Eval-only 260 |
| --- | --- | --- | --- | --- | --- | --- |
| `val_gen3` | `0.003946` | **`0.003855`** | `0.003926` | **`0.002804`** | `0.002944` | `0.003267` |
| `val_gen4` | `0.004133` | **`0.003969`** | `0.004017` | **`0.002619`** | `0.002675` | `0.002930` |
| `val_gen5` | `0.004091` | `0.003918` | **`0.003881`** | **`0.002637`** | `0.002695` | `0.002881` |
| `val_gen6` | `0.004209` | `0.004156` | **`0.004144`** | **`0.002609`** | `0.002659` | `0.002762` |
| `val_gen7` | `0.004307` | `0.004231` | **`0.004220`** | **`0.002662`** | `0.002691` | `0.002783` |

* **Status:** training finished; **no match has been played, so its strength is unknown.** It is not rejected. The match was paused because the measurement puts 260 well below the best value, so it is not expected to beat 320.
* **To resume:** play it against `GOOB-4-g7-k4-bcp320` with the Phase 3.6 settings (`5+0.05`, 1T, 32 MB, conc 6, `book_test.epd`, SPRT `[0, 3]`, `ROUNDS=5000`).

### One scale per self-play generation: measured, not worth training (2026-12-31)

The raw fit above suggested that the self-play sets need different scales. Measuring the remaining sets and adding a control for the positions shows that most of that difference comes from the openings, not the labels.

* **What the training file contains:** matching sampled records of `full_li231m_sp367m_g7.bin` against each data folder found gen3, gen4, gen5, gen6 and gen7 at the rate expected for full inclusion, and gen2 at almost none (`14` matches against about `4,016` expected). The "gen1..5" part of the mix (`149.6M`) in this log and the plan is therefore gen3, gen4 and gen5. Gen-1 was already deleted before Round 2.
* **Method:** as above, 7,500 games per set, now for gen3 to gen7 (15,000 new games for gen4 and gen6). Control: the same positions were also searched at 5,000 nodes by one engine, and `K` was fitted to its scores and the same game results. `K_label / K_search` removes the effect of the positions. Repeated with `GOOB-3-base` as the control engine. Positions with a label or search score of 1,200 or more are left out.

| Set | Share of mix | `K` of labels | Raw scale (gen7 = 400) | Controlled, `GOOB-4-g7-k4-bcp320` | Controlled, `GOOB-3-base` | Mismatch left, relative to the Phase 3.6 fix |
| --- | --- | --- | --- | --- | --- | --- |
| gen3 | 8.3% | `187 ± 4` | `332 ± 10` | `360 ± 5` | `356 ± 4` | 7.3% |
| gen4 | 8.3% | `189 ± 3` | `337 ± 10` | `381 ± 4` | `376 ± 4` | 1.9% |
| gen5 | 8.3% | `198 ± 4` | `352 ± 10` | `386 ± 4` | `385 ± 5` | 0.7% |
| gen6 | 8.4% | `219 ± 6` | `389 ± 13` | `395 ± 5` | `397 ± 5` | 0.0% |
| gen7 | 27.9% | `225 ± 5` | `400` | `400` | `400` | - |
| Lichess | 38.7% | `193 ± 5` | `343 ± 12` | `371 ± 7` | `360 ± 7` | (fixed in Phase 3.6) |

* **Size:** the last column is the share-weighted target MSE that a per-generation scale would remove, divided by what `400 -> 320` removed for Lichess. All generations together come to **10%** of that fix. If Elo followed it in proportion, that would be about 1 to 2 Elo, less than a normal SPRT here can resolve.
* **Recheck of 320:** with the position control, the Lichess eval scale is `360` to `371`, and adding the 15% game-result part of the self-play target gives a best `--base-cp-scale` of `311` to `325`. This agrees with `316 ± 9`.
* **Decision:** do not train per-generation scales. Label scaling is finished unless new data uses a different labeling setup.

---

## GOOB 4 Phase 4F: Threat Inputs (`goob4_thr7_w512_warm_8B`) (2027-01-01)

Added input features that say which pieces are attacked or defended, on top of the current `(768x4 -> 1024)x2 -> 1x8` SCReLU net. Baseline for every match: `GOOB-4-g7-k4-bcp320` (`goob4_p3_g7_full598m_k4_bcp320_12B`, `5637fb02…`).

* **Input:** one feature per (relation code, piece colour, piece type, square), seen from each side and mirrored with that side's king like the piece inputs, without king buckets. Kings are never the attacked or defended piece. Index = `code * 768 + colour * 384 + type * 64 + square`.
* **Set 7 (the one trained long):** code 0 to 5 = attacked by an enemy P, N, B, R, Q, K; code 6 = defended by an own pawn. `7 x 768 = 5,376` features. Set 3 has all 12 codes (every attacker and defender type, `9,216` features).
* **Weights:** `int8` at `QA = 255`, feeding only the first `W` accumulator neurons. Net file version 5: threat rows after `ft_b`; trailer flag bit 3, byte 28 = set, byte 29 = `W / 64`.
* **Training:** warm start from `goob4_p3_g7_full598m_k4_bcp320_12B/last.ckpt` with threat rows at zero and a fresh optimizer; same `597.7M` file and Phase 3.6 loss settings.

### Choosing the set (300M samples each, 10,000 nodes per move)

| Net | Threat inputs | `val.bin` | Games | W - L - D | Elo, equal nodes |
| :--- | :--- | ---: | ---: | :---: | ---: |
| production | none | `0.005114` | - | - | - |
| `w0` | none (control) | `0.005125` | 200 | 67 - 60 - 73 | `+12 ± 34` |
| `w6` | weakest attacker x defended, no pawn victims, `W=1024` | `0.004963` | 2,000 | 712 - 645 - 643 | `+11.64 ± 11.41` |
| `w1` | weakest attacker x defended, `W=1024` | `0.004871` | 2,000 | 786 - 612 - 602 | `+30.30 ± 11.06` |
| `w7h` | set 7, `W=512` | `0.004933` | 3,000 | 1,145 - 885 - 970 | `+30.19 ± 9.41` |
| `w7` | set 7, `W=1024` | `0.004857` | 3,000 | 1,160 - 869 - 971 | `+33.81 ± 9.15` |
| `w3h` | set 3, `W=512` | `0.004848` | 3,000 | 1,175 - 841 - 984 | `+38.84 ± 9.30` |
| `w3` | set 3, `W=1024` | `0.004746` | 2,000 | 848 - 521 - 631 | `+57.32 ± 11.45` |

### What the slowdown costs (300M nets, `5+0.05`, fixed 1,800 games)

| Net | NPS alone / six at once | W - L - D | Elo, equal nodes | Elo, timed |
| :--- | :---: | :---: | ---: | ---: |
| set 7, `W=512` | `-23%` / `-26%` | 400 - 494 - 906 | `+30` | **`-18.16 ± 8.79`** |
| set 3, `W=1024` | `-44%` / `-48%` | 350 - 560 - 890 | `+57` | **`-40.72 ± 8.92`** |

Ptnml(0-2): `[9, 284, 408, 190, 9]` and `[28, 309, 415, 141, 7]`. The timed games ran beside GPU training. From equal nodes to timed play the nets lost about 48 and 98 Elo.

### Long run: `goob4_thr7_w512_warm_8B` (set 7, `W=512`)

* `8,000M` samples, `488,281` steps, peak `lr=1e-3`, `11,370s` (3h 10m). `val.bin=0.004765` (production `0.005114`), `val_gen3=0.003686`, `val_gen4=0.003818`, `val_gen5=0.003697`, `val_gen6=0.003930`, `val_gen7=0.003980`.
* Export: `9,078,848` bytes, `clamped=0`, `max|q_out_w|=127`, `acc_bound=[-15278, 9912]`, largest threat weight `127`, sha256 `9e348d17…`.
* **Inference:** each side starts from its nearest computed ancestor with the same mirror and bucket, else from the Finny cache. Changes come from XOR of attack bitboards (NEON fills for both sides at once). Per evaluation and side: about `4.9` threat rows and `2.8` piece rows.
* **Speed:** `bench 13`, idle: `2,597,679` vs `3,268,570` nps (**`-20.5%`**). Measured with the 300M net, working out the changes costs about `33 ns` per node and adding the rows about `48 ns`, on top of `328 ns` for production. Fetching row addresses four at a time saved about 3%; a byte dot product for the output, one pass for both sides and prefetching gave no clear gain.
* **Correctness:** NEON, scalar and a separate reference engine that rebuilds the inputs from scratch all search `1,318,891` nodes at `bench 12`. Attack maps match the table lookups. Mate, stalemate, 4-thread and clock checks pass. With threats switched off the code still gives production's `1,371,629`.

| Run | TC / Nodes | Games | W - L - D | Elo | Result |
| :--- | :---: | ---: | :---: | ---: | :--- |
| `L8` | `10,000` nodes, 1T, 32 MB, conc 6 | 3,000 | 1,197 - 853 - 950 | **`+40.02 ± 9.46`** | Stronger per node |
| `goob4-thr7w512-8B-stc` (SPRT `[0, 3]`, `book_test.epd`, 10,000-game cap) | `5+0.05`, 1T, 32 MB, conc 6 | 2,586 | 702 - 600 - 1,284 | **`+13.71 ± 6.86`** | **Accepted (H1, LLR +2.97)** |
| `goob4-thr7w512-8B-ltc` (SPRT `[0, 3]`, `book_test.epd`, 1,300-game cap) | `30+0.3`, 1T, 32 MB, conc 6 | 1,042 | 304 - 271 - 467 | `+11.01 ± 10.53` | No verdict (LLR +0.99), stopped early |

`goob4-thr7w512-8B-stc`: score 51.97%, Ptnml(0-2) `[5, 267, 651, 361, 9]`, nElo `+26.80 ± 13.39`, `1h 42m`, no illegal moves, disconnects, stalls or time losses. The threat net searched `17.362` plies per move against `17.667` (`-0.305`) at the same move time (`122.1` vs `123.0 ms`). A test that stops early tends to overstate the gain a little.

`goob4-thr7w512-8B-ltc`: score 51.58%, Ptnml(0-2) `[1, 108, 272, 137, 3]`, nElo `+22.07 ± 21.10`, `4h 21m`, no illegal moves, disconnects, stalls or time losses; `22.309` plies per move against `22.667` (`-0.358`). The user stopped it at 1,042 of 1,300 games and accepted the net. The SPRT reached neither bound, so this match does not prove a gain at `30+0.3`; it shows no sign that the STC gain disappears with more time.

**Resumed to a verdict (2027-01-01):** `goob4-thr7w512-8B-ltc-resumed` continued the same match from game 1,038 on the Mac (M5, conc 8, cap 10,000). Final total, first part included: **2,900 games, 831 - 732 - 1,337, 51.71%, `+11.87 ± 6.35` Elo, LLR `+2.95`, H1 accepted.** Ptnml(0-2) `[2, 304, 746, 389, 9]`, nElo `+23.64 ± 12.65`, no illegal moves, disconnects, stalls or time losses. The gain at `30+0.3` is therefore proven on the M5 only; the same net was rejected on an x86 laptop (see below).

The swing from the 300M net's `-18` to `+14` is larger than the `+10` at equal nodes suggests. The engine is also about 3.6% faster, and the 300M games shared the machine with GPU training, which may have slowed the threat net more. That was not tested.

### Promotion (2027-01-01)

Promoted **`goob4_thr7_w512_warm_8B`** on the STC result (`+13.71 ± 6.86` Elo over `GOOB-4-g7-k4-bcp320`, `2,586` games, `LLR +2.97`):

* **Promoted:** `src/weights/quantised.bin` is now a copy of `tools/nnue_project/checkpoints/goob4_thr7_w512_warm_8B/quantised.bin` (`9,078,848` bytes, sha256 `9e348d17…`).
* **Previous net:** kept read-only as `src/weights/quantised_goob4_g7_k4_bcp320_old.bin` (sha256 `5637fb02…`). It needs a build with `NNUE_THREATS=0 EVALFILE=weights/quantised_goob4_g7_k4_bcp320_old.bin`; a threat build refuses it with a message and keeps its built-in net.
* **Code:** engine and trainer support merged into `main`; `NNUE_THREATS=7` and `NNUE_THR_WIDTH=512` are the makefile defaults.
* **New baseline for matches:** `tools/sprt/bin/GOOB-4-thr7w512-8B`.
* **Verification:** rebuilt `native`, `apple-silicon` and `datagen` with the new net embedded. `bench.py 12` = `746,543` and built-in `bench 12` = `1,318,891` nodes on both builds. TT tests 7/7, `test_incremental` 15/15, `perft 4` = `197,281`, and the mate, stalemate, 4-thread and clock checks pass.
* **Reverted the same day:** the gain did not carry over to x86, see "Back to the Phase 3.6 net" below. The Elo results above hold for the Apple M5 only.

### AVX2 and AVX-512 threat kernels (2027-01-01)

The promoted code had fast threat updates for ARM NEON only; x86 builds used plain loops. This adds AVX2 and AVX-512 versions of the attack maps, the row addresses, the accumulator update and the fused update + forward pass. It is a speed change only: every build searches the same nodes, and the ARM machine code is unchanged.

| Build | How it was run | Nodes | Expected |
| :--- | :--- | ---: | ---: |
| `x86-64-v3` | Rosetta | `473,027` (`bench 10`) | `473,027` |
| `universal`, AVX2 tier | Rosetta | `473,027` (`bench 10`) | `473,027` |
| `x86-64-v2`, AVX2 found at run time | Rosetta | `473,027` (`bench 10`) | `473,027` |
| `universal` and `x86-64-v2` without AVX2 | Rosetta | `118,204` (`bench 8`) | `118,204` |
| `x86-64-v4` kernels | lowered to AVX2, Rosetta | `473,027` (`bench 10`) | `473,027` |
| `universal`, AVX-512 tier | lowered to AVX2, Rosetta | `473,027` (`bench 10`) | `473,027` |
| threat set 3, `W=1024`, v3 and v4 | as above | `487,420` (`bench 10`) | `487,420` (ARM) |
| `NNUE_THREATS=0`, previous net, v3 | Rosetta | `851,145` (`bench 11`) | `851,145` (ARM) |

* **AVX-512 on the Mac:** the compiler's intermediate code was retargeted to AVX2, with its two AVX-512-only operations replaced by equivalents. The laptop below then ran the real AVX-512 code.
* **Other checks on the Mac:** `test_incremental` 15/15 for AVX2 and lowered AVX-512. With `-DPROBE_CHECK` every attack map in a `bench 10` matches the table lookups for both. Mate, stalemate, 4-thread and clock checks pass. Pairwise builds compile only (no such net with threats exists).

**On a real x86 CPU:** Intel i5-1135G7 laptop (AVX2, AVX-512), Linux Mint 22.3, GCC 13.3, mains power, `bench 12`, 10 alternating pairs per build. Every build searches `1,318,891` nodes.

| Build | Plain loops (knps) | New kernels (knps) | Speed-up (median of pairs) |
| :--- | ---: | ---: | ---: |
| `native` (AVX-512) | 1,042 | 1,483 | **`+42%`** |
| `universal` (picks AVX-512) | 801 | 1,489 | **`+84%`** |
| `x86-64-v4` | 1,234 | 1,489 | **`+21%`** |
| `x86-64-v3` (AVX2) | 1,071 | 1,375 | **`+29%`** |
| `x86-64-v2` (AVX2 found at run time) | 814 | 1,349 | **`+65%`** |

With real AVX-512, `test_incremental` passes 15/15, a `-DPROBE_CHECK` `bench 11` finds no attack-map mismatch, and the mate, stalemate, 4-thread and clock checks pass. No match was played: the change gives identical nodes and leaves the ARM machine code unchanged.

**Cost of the threat net on that CPU** (`bench 13`, 8 pairs, against the Phase 3.6 net built with `NNUE_THREATS=0`):

| Build | Previous net (knps) | Threat net (knps) | Change |
| :--- | ---: | ---: | ---: |
| AVX-512 (`native`) | 1,963 | 1,493 | `-25.3%` |
| AVX2 (`x86-64-v3`) | 1,908 | 1,364 | `-28.5%` |
| Apple M5, for comparison | 3,269 | 2,598 | `-20.5%` |

* **Extra time per node:** about `+79 ns` on the M5 (306 to 385), `+160 ns` with AVX-512 (509 to 670) and `+209 ns` with AVX2 (524 to 733).

**Match on that laptop (AVX2):** `goob4-thr7w512-8B-x86v3-stc`, threat net (`main` `da79462`) against the Phase 3.6 net with its own code (`b44f36a`), both `x86-64-v3`, `5+0.05`, 1T, 32 MB, conc 4, `book_test.epd`, cutechess-cli 1.5.1 with a pentanomial SPRT `[0, 3]`:

| Games | W - L - D | Elo | LLR | Result |
| ---: | :---: | ---: | ---: | :--- |
| 2,226 | 555 - 591 - 1,080 | `-5.31 ± 7.97` | `-1.24` | No verdict, stopped by the user |

Score 49.19%, Ptnml(0-2) `[18, 289, 527, 265, 13]`, no time losses or illegal moves. The result is below the M5's `+13.71 ± 6.86`. Both machines search the same nodes, so the difference comes from speed.

**Second match there, `6+0.1`:** `goob4-thr7w512-8B-x86v3-6s`, same two engines, book and options, conc 6 (`nproc - 2`), run to a verdict on 2027-01-01:

| Games | W - L - D | Elo | LLR | Result |
| ---: | :---: | ---: | ---: | :--- |
| 4,397 | 1,130 - 1,212 - 2,055 | **`-6.56 ± 5.58`** | `-2.99` | **H0 accepted (rejected)** |

Score 49.07%, Ptnml(0-2) `[41, 540, 1106, 483, 28]`, no time losses or illegal moves. Combined with the `5+0.05` match (inverse-variance weights): about `-6.1 ± 4.6` over 6,623 games. This is one CPU; other x86 machines are untested.

### Tuning the threat code for x86 (2027-01-01, branch `nnue/x86-threat-tuning`)

Profiled and tuned on the same laptop (AVX2 build, pinned to one core, `bench 11` or `12`, 9 to 15 interleaved runs, repeatable to about 0.5%). Goal: bring the threat net's cost from `29%` NPS near the M5's `20%`. **Not reached; one change kept.**

| Change | Threat net | Previous net | Decision |
| :--- | ---: | ---: | :--- |
| Large (2 MB) pages for the weights, Linux only | **`+2.0%`** | `+0.8%` | **Kept** |
| Avoiding loads of just-written words in the attack maps | `-0.3%` | - | Dropped |
| One loop over all changed masks, both sides' addresses at once | `-1.7%` | - | Dropped |
| Threat rows applied in pairs (`maddubs`) with the old change list | `-3%` | - | Dropped |
| Prefetching threat rows | `-0.8%` to `-1.5%` | - | Dropped |
| One side at a time instead of both | `-2.1%` | - | Dropped |
| GCC profile-guided build, on top of large pages | `-1%` | `+2.5%` | Dropped |

* **After the change:** `1,381` against `1,948` knps (`bench 12`, both with large pages): `-29.1%`, from `-30.1%`.
* **Where the time goes:** the kernel needs about 700 cycles when all its data is in the L1 cache, and about 1,300 in the engine. Most of the rest is listing the changed rows. Reusing the attack maps in move ordering would save at most `0.5%`.
* **Narrower threat rows:** a net cut down to `W=256` (speed test only, its play is meaningless) runs `+6%` faster on AVX2, AVX-512 and the M5. That alone would not close the gap either, and it needs a new training run.

### Back to the Phase 3.6 net (2027-01-01)

| Machine | `5+0.05` | Slower match |
| :--- | :---: | :---: |
| Apple M5 (threat net costs `20%` NPS) | `+13.71 ± 6.86` (H1) | `30+0.3`: `+11.87 ± 6.35` (H1) |
| i5-1135G7, AVX2 (costs `29%` NPS) | `-5.31 ± 7.97` (no verdict) | `6+0.1`: `-6.56 ± 5.58` (H0) |

The user wants the same net on every platform, and rating lists test on x86. Production is therefore `goob4_p3_g7_full598m_k4_bcp320_12B` again, everywhere.

* **Weights:** `src/weights/quantised.bin` is the Phase 3.6 net (`6,326,336` bytes, sha256 `5637fb02…`). The threat net is kept read-only as `src/weights/quantised_goob4_thr7_w512_8B.bin` (sha256 `9e348d17…`).
* **Code:** `NNUE_THREATS` defaults to `0`. The threat code stays; build it with `NNUE_THREATS=7 EVALFILE=weights/quantised_goob4_thr7_w512_8B.bin`. Default builds refuse the threat net and keep their built-in one.
* **Baseline for matches:** `tools/sprt/bin/GOOB-4-g7-k4-bcp320`.
* **Verification:** Mac `native` and `apple-silicon`, and `native`, `universal`, `v4`, `v3` and `v2` on the laptop all search `1,371,629` nodes at `bench 12`; `bench.py 12` = `621,595`. `test_incremental` 15/15 on both machines and with the threat build, TT tests 7/7, `perft 4` = `197,281`; mate, stalemate, 4-thread and clock checks pass. The threat build still searches `1,318,891` nodes.
* **Speed against the frozen Phase 3.6 engine** (`bench 12`, 15 interleaved rounds): `1.000` on the M5, `1.001` on the laptop (AVX2). The large pages therefore gain little with this net (`+0.1%` here, `+0.8%` in the tuning runs).
* **Rule from now on:** a net or search change that costs speed must pass its match on both the Mac and an x86 machine before it goes to `main`.
