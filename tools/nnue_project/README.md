# NNUE training pipeline for GOOB

PyTorch pipeline that trains the network GOOB evaluates with, from Lichess
position evaluations or GOOB self-play, and exports it in the engine's
quantized `quantised.bin` format. The engine side is `src/nnue_loader.h`;
`tools/README.md` has the end-to-end workflows.

## Network

Schoenemann-0.5.0 / bullet style, `(768xK -> 1024)x2 -> 1x8` (`K = 4` factorized king buckets in production, or `1`):

- 768 base inputs per perspective: `colour * 384 + piece_type * 64 + (square ^ flip)`,
  with colours swapped and squares flipped vertically (`sq ^ 56`) for Black's
  perspective. When trained with `--mirror`, `flip = 7` if that perspective's
  own king is on files `e..h` (`0` on `a..d`), folding king files into `a..d`.
- When trained with `--king-buckets 4`, each perspective's feature index adds
  `bkt * 768` where `bkt = KING_BUCKET[rel_ksq]` (`0`=castled corner `a1,b1,g1,h1`;
  `1`=back-rank center `c1..f1`; `2`=2nd rank `a2..h2`; `3`=ranks `3..8`).
  Training uses factorized weights (`ft_shared[768, 1024] + ft_buckets[4, 768, 1024]`)
  that fold into `(4 * 768, 1024)` at export time.
- Feature transformer shared by both perspectives, SCReLU activation (`clamp(x, 0, 1)^2`).
- The two activations, side to move first, feed one of 8 output buckets
  chosen by piece count: `clamp((pieces - 2) / 4, 0, 7)`.
- Training target: `sigmoid(cp_stm / 400)`, optionally blended with the game
  result (`--wdl-lambda`). The engine multiplies the output by 400.
- Exported `quantised.bin` files end with a 48-byte `GOOBNNUE` v2 architecture
  trailer (`<8sIIIII20s`: magic `"GOOBNNUE"`, version `2`, flags `bit 0 = mirror`,
  `king_buckets`, `hidden_size`, `output_buckets`, 20 zero bytes) verified by
  `src/nnue_loader.h` and `check_net.py`. Nets with threat inputs (Metal trainer
  only) are version `5`: flag `bit 3`, then the threat set and the width / 64 in the
  first two of the 20 bytes, and an `int8` block of threat rows between the feature
  biases and the output weights. `check_net.py` does not read them.

## Layout

```
scripts/
  model.py              the network above + KING_BUCKET + factorized king buckets
  fen_utils.py          FEN <-> 68-byte record (shared by data prep and loading)
  nnue_dataset.py       memmapped records -> feature indices, buckets, targets (supports --mirror / --king-buckets / --flip-augment)
  prepare_data.py       Hugging Face Lichess/chess-position-evaluations -> data/train1.bin, val1.bin
  prepare_data_jsonl.py local lichess_db_eval.jsonl(.zst) -> data/train.bin, val.bin (quiet positions only)
  append_data.py        appends new, de-duplicated Hugging Face positions to an existing set
  clear_cache.py        repairs caches written by the original prepare_data.py (see its docstring)
  train.py              training loop (Adam/AdamW, cosine LR, weight clipping, --mirror, --king-buckets, --init-from-unbucketed, exact mid-epoch resume)
  export_weights.py     checkpoint -> quantised.bin (folds ft_shared + ft_buckets and writes GOOBNNUE v2 trailer)
  check_net.py          checks an exported net and prints bit-exact reference & mirror evals
  test_net.py           evaluates FENs with a saved checkpoint
  scale_test.py         quantization headroom of a checkpoint
  mix_data.py           mixes native self-play generated data with base Lichess data
                        (several --gen-data PATH[:cap] sources, --exclude hold-out sets, --gen-share 0 base-only files)
  data_stats.py         read-only audit of record files: eval / bucket / king-bucket histograms, duplicates,
                        WDL calibration (fitted scale K vs 400) and datagen log statistics
  test_r2_tools.py      tests for the Round 2 trainer and mixer flags
metal_trainer/          Apple Silicon Metal GPU trainer, mixer, and eval auditor
  Makefile              builds metal_trainer and mix_records
  metal_trainer.mm      Objective-C++ driver (SCReLU & PairwiseCReLU, K=1/4/8, GOOBNNUE v2/v3/v5 export)
  threats.h             threat input features (sets 1..7), shared by training and validation
  nnue_metal.metal      Metal compute shaders for sparse FT + forward/backward + AdamW
  mix_records.cpp       fast C++ out-of-core dataset mixer and bucket shuffler
  eval_audit.c          engine-vs-record evaluation audit tool
data_selfplay/          self-play records from tools/selfplay_nnue.py (tracked)
data_gen/               self-play records from tools/datagen.c / run_datagen.py
data_goob4/             working GOOB 4 training mixes and validation splits (not tracked)
data/, data_json/, checkpoints/   created by the scripts (not tracked)
```

## Record format

68 bytes per position (`fen_utils.RECORD_STRUCT = "<64sBhB"`): 64 square bytes
(0 empty, 1..6 white P..K, 7..12 black p..k, a1 = 0), side to move, int16
centipawns from White's point of view (clipped to +/-3000), and a flags byte
(bit 0: mate score, bits 1-2: game result 1 = White win, 2 = draw, 3 = Black win).

## Steps

Run from `scripts/`. These commands write datasets, checkpoints and network
files: check the output paths before running them so nothing you want to
keep is overwritten.

```bash
# 1. data (either source)
python prepare_data_jsonl.py --input ../data_json/lichess_db_eval.jsonl.zst --out-dir ../data
# Or append new unique positions from an updated dump without duplicates:
python prepare_data_jsonl.py --input ../data_json/lichess_db_eval.jsonl.zst --out-dir ../data --append --dedup --n-val 0
python prepare_data.py --n-train 8000000 --n-val 50000 --out-dir ../data

# 2. train (add --init <checkpoint> to fine-tune, or --init-from-unbucketed <1bkt_ckpt> to warm-start 4 buckets)
python train.py --train ../data/train.bin --val ../data/val.bin --epochs 20 --batch-size 8192 --mirror --king-buckets 4 --optimizer adamw --bucket-decay 1e-4

# 3. export and check
python export_weights.py --checkpoint ../checkpoints/nnue.pt --out ../checkpoints/quantised.bin
python check_net.py --net ../checkpoints/quantised.bin --checkpoint ../checkpoints/nnue.pt --pipeline
```

### Round 2 flags (`NNUE_IMPROVEMENT_PLAN_ROUND2.md` Phase 2)

Every flag defaults to the old behaviour, so earlier commands reproduce their results.

| `train.py` flag | Effect |
| :--- | :--- |
| `--total-samples N` | stop after `N // batch_size` optimizer steps whatever the file size (overrides `--epochs`); runs with different files see the same number of samples |
| `--lr-schedule step-cosine`, `--lr-min` | cosine from `--lr` to `--lr-min` (default `1e-5`) over every step of the run, stepped per batch (default `epoch-cosine`: per epoch over `--epochs`) |
| `--select-by last` | `--out-best` holds the last epoch instead of the lowest `--val` MSE |
| `--val-extra FILE` | extra validation file (repeatable), logged each epoch; files with game results also log MSE against the pure-eval target, which stays comparable across `--wdl-lambda` |
| `--val-every N`, `--curve-val-max` | every `N` batches, append step, samples, LR, train loss and every validation MSE (on up to 200k records per set) to `<out-last stem>_curve.csv` |

Checkpoints now store `global_step`, so a `--total-samples` run resumes mid-epoch on the same LR curve.
`train.py` does not seed the model's random initialisation; runs that must be
comparable bit for bit warm-start with `--init`.

```bash
python3 data_stats.py --data ../data_gen --log-dir ../data_gen           # audit a generation
python3 mix_data.py --gen-data ../data_gen3 --gen-data ../data_gen:10000000 --exclude ../r2/val_gen3.bin \
    --base-data ../data/train.bin --gen-share 0.25 --out ../data_mixed/<new>.bin
```

`mix_data.py` reads the sampled base records in file order, then shuffles the output.
Random-order reads of a base file larger than the free page cache re-read a whole page
per 68-byte record: a 240M-record mix wrote under 1 GB per 30 minutes that way.

```bash
PYTHONPATH=$PWD python3 test_r2_tools.py --gen ../data_gen/<file>.bin --base ../data/train.bin \
    --old-train <train.py before Round 2> --work <new empty dir>
```

Keep `--clip 1.98` (the default): the engine's fast SCReLU kernel needs every
quantized output weight within +/-128, and the int16 accumulator must not
overflow. `export_weights.py` and `check_net.py` warn when a net exceeds
either limit; the engine then falls back to its slower exact kernel.

### Apple Silicon Metal GPU trainer (`metal_trainer/`)

For multi-billion-sample from-scratch runs on Apple Silicon GPUs (M1–M5+), `metal_trainer/` implements a standalone C++/Objective-C++ trainer using Metal compute shaders (`nnue_metal.metal`) without PyTorch or NumPy dependencies:

- **`metal_trainer.mm` + `nnue_metal.metal`:** Trains `SCReLU` (`GOOBNNUE` v2) and optional `PairwiseCReLU` (`GOOBNNUE` v3) networks with `K = 1, 4, or 8` factorized king buckets, AdamW with separate `--ft-lr-scale`, `--weight-decay`, and `--bucket-decay`, cosine LR with warmup, checkpoint/resume (`last.ckpt`), multi-holdout validation curves (`curve.csv`), and direct `quantised.bin` export.
- **Threat inputs (`threats.h`):** `--threats <set>` adds features for attacked and defended pieces, stored as extra rows after the piece rows. `--thr-width 256|512` limits them to the first neurons, `--thr-lr-scale` scales their learning rate. The engine supports sets `7` (enemy attacker types plus pawn defenders) and `3` (every attacker and defender type); the others were experiments (`documentations/nnue_results_log.md`, Phase 4F). `--init-from <last.ckpt>` warm starts from another run's weights with a fresh optimizer and schedule; missing threat rows start at zero. Best net so far: `--threats 7 --thr-width 512`; stronger on an Apple M5 but weaker on an x86 laptop, so the production net has no threat inputs.
- **`mix_records.cpp`:** Fast out-of-core C++ mixer and bucket shuffler for 68-byte record files.
- **`eval_audit.c`:** Audits a compiled engine's `nnue_eval()` predictions against recorded centipawn labels (`mean|rec|`, `mean|nnue|`, ratio, OLS slope, correlation, MAE).
- Build with `make -C tools/nnue_project/metal_trainer` (compiled binaries and `data_goob4/` mixes are git-ignored).

To use a new net, either point the `EvalFile` UCI option at it or rebuild the
engine with it as `src/weights/quantised.bin` (embedded at build time, with
matching `NNUE_MIRROR=0/1`, `NNUE_KING_BUCKETS=1/4/8`, `NNUE_HIDDEN_SIZE`, and
`NNUE_PAIRWISE=0/1`, `NNUE_THREATS=0/3/7` and `NNUE_THR_WIDTH`).
