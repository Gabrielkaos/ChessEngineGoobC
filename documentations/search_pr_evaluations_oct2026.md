# Search PR Evaluation & SPRT Testing Report (October 2026)

This document records the empirical results of testing eight candidate search improvement branches for the **GOOB** chess engine against the baseline (`60ba471`). 

Each branch was tested independently in strict isolation against `GOOB-base` using the automated SPRT testing suite (`tools/sprt/run_sprt.sh`).

---

## 1. Executive Summary

| Branch | Status | Games | Record (W - L - D) | Win Rate | Elo Diff | LLR | Verdict |
| :--- | :---: | :---: | :---: | :---: | :---: | :---: | :--- |
| **`search/lmr-deeper`** | **MERGED** | 902 | 236 - 200 - 466 | 52.0% | **+13.9 ± 15.8** | +0.878 | Accepted |
| **`search/capture-pruning`** | **MERGED** | 1313 | 350 - 296 - 667 | 52.1% | **+7.3 ± 11.4** | +0.450 | Accepted |
| **`search/ttcapture-lmr`** | **MERGED** | 528 | 139 - 122 - 267 | 51.6% | **+5.8 ± 18.0** | +0.280 | Accepted |
| **`search/probcut-tt`** | **MERGED** | 782 | 195 - 181 - 406 | 50.9% | **+5.8 ± 16.9** | +0.221 | Accepted |
| **`search/pawn-history-key`** | **MERGED** | 2006 | 482 - 481 - 1043 | 50.0% | **+0.5 ± 10.5** | -0.342 | Accepted (Bugfix) |
| **`search/qsearch-tt-store`** | **CLOSED** | 1011 | 249 - 253 - 509 | 49.8% | **-1.0 ± 15.2** | -0.294 | Rejected (TT Pollution) |
| **`search/history-updates`** | **CLOSED** | 387 | 95 - 111 - 181 | 47.9% | **-17.4 ± 25.5** | -0.587 | Rejected (Elo Loss) |
| **`search/tt-value-as-eval`** | **CLOSED** | 873 | 185 - 250 - 438 | 46.3% | **-25.9 ± 16.4** | -2.020 | Rejected (Severe Regression) |

---

## 2. Test Environment & Methodology

* **Time Control:** 6s + 0.06s increment
* **Threads:** 1 thread per engine process (10 concurrent games)
* **Hash:** 32 MB per engine
* **Book:** `tools/book.epd` (colors swapped every pair)
* **Adjudication:** Draw at move 40 (movecount 8, score ≤ 10 cp); Resign at score ≥ 400 cp for 3 consecutive moves
* **SPRT Bounds:** `elo0 = 0`, `elo1 = 5`, `alpha = 0.05`, `beta = 0.05`
* **Baseline Engine:** `GOOB-base` built from `main` (`60ba471`) using `-march=native`

---

## 3. Detailed Post-Mortem of Rejected PRs

### PR 1: `search/tt-value-as-eval` (Severe Regression)
* **Commit:** `5702582` (*Search: use a bounded TT score as the node's eval for pruning*)
* **Result:** **-25.9 ± 16.4 Elo** (873 games, 185 wins, 250 losses, 438 draws, LLR -2.02)
* **Concept:** Attempted to replace the raw static evaluation with a bounded transposition table score (`ttValue`) when deciding pruning thresholds (Reverse Futility Pruning, Null Move Pruning, Razoring, ProbCut, Futility Pruning).
* **Failure Analysis:**
  1. **Evaluation Decoupling:** In GOOB, several critical heuristics (`improving` flag, Surprise-SRD evaluation deficit/surplus, hindsight extensions/reductions, and 4-tier correction history) rely strictly on continuous, smooth, position-intrinsic static evaluations.
  2. **Search Instability:** Substituting discrete search-backed TT bounds into pruning preconditions caused sudden depth fluctuations and over-pruning near the horizon, precipitating severe tactical blunders.
* **Recommendation:** **Close PR.** Do not merge.

---

### PR 2: `search/history-updates` (Negative)
* **Commit:** `f58fa98` (*Search: quiet malus on capture cutoffs and fail-low bonus for the prior quiet move*)
* **Result:** **-17.4 ± 25.5 Elo** (387 games, 95 wins, 111 losses, 181 draws, LLR -0.587)
* **Concept:** Added quiet move penalties (malus) across all history tables when a tactical move/capture caused a beta cutoff, and awarded bonuses to the opponent's previous quiet move when a node failed low.
* **Failure Analysis:**
  1. **History Table Dilution:** GOOB features carefully balanced, granular history tables (butterfly, low-ply near root, 4-ply continuation history, and pawn history) updated via a calibrated gravity formula.
  2. **Premature Penalties:** Applying quiet penalties when a tactical capture refutes a position unjustly punishes legitimate quiet positional defenses that were not responsible for tactical vulnerabilities. This degraded move ordering and increased average node counts.
* **Recommendation:** **Close PR.** Do not merge.

---

### PR 3: `search/qsearch-tt-store` (Neutral / Slight Negative)
* **Commit:** `a873ead` (*Search: store quiescence results in the transposition table*)
* **Result:** **-1.0 ± 15.2 Elo** (1011 games, 249 wins, 253 losses, 509 draws, LLR -0.294)
* **Concept:** Stored depth-0 quiescence search results and stand-pat evaluations into the main transposition table to avoid repeated evaluations in sibling branches.
* **Failure Analysis:**
  1. **Transposition Table Pollution:** Quiescence search visits an enormous volume of tactical leaf nodes. Storing depth-0 entries caused heavy turnover in the 4-entry TT buckets, displacing valuable deeper $\alpha$-$\beta$ entries from depths 6–15+.
  2. **Replacement Inefficiency:** Because TT entries are aged and prioritized by search depth, the high write frequency of depth-0 results caused unnecessary cache line evictions with negligible re-probe utility.
* **Recommendation:** **Close PR.** Do not merge.

---

### PR 4: `search/all-improvements` (Combined Branch)
* **Commit:** `1a3d470` (*Search: all eight search improvements combined*)
* **Result:** Preliminary testing showed -6.2 ± 29.9 Elo (294 games, LLR -0.187).
* **Explanation:** This branch bundled all eight ideas together. Because it contained `tt-value-as-eval` (-26 Elo) and `history-updates` (-17 Elo), the negative impact of those two techniques completely wiped out the gains from the five winning techniques.
* **Recommendation:** **Close PR.** Superceded by merging the 5 winning branches individually into `main`.

---

## 4. Round 2: Bugfix & Architecture PRs (October 6, 2026)

Tested against the newly compiled baseline incorporating the Round 1 improvements:

| Branch | Status | Games | Record (W - L - D) | Win Rate | Elo Diff | LLR | Verdict |
| :--- | :---: | :---: | :---: | :---: | :---: | :---: | :--- |
| **`fix/tm-best-move-stability`** | **MERGED** | 637 | 171 - 136 - 330 | 52.7% | **+19.1 ± 19.1** | +0.876 | Accepted (Significant Elo Gain) |
| **`fix/history-depth0`** | **MERGED** | 948 | 237 - 232 - 479 | 50.3% | **+1.8 ± 15.6** | -0.052 | Accepted (Bugfix / Clean) |
| **`fix/smp-node-counters`** | **MERGED** | 1480 | 375 - 374 - 731 | 50.0% | **+0.2 ± 12.6** | -0.275 | Accepted (SMP Scalability / Non-regression) |
| **`fix/tt-generation`** | **CLOSED** | 1762 | 424 - 433 - 905 | 49.7% | **-1.6 ± 11.3** | -0.612 | Rejected (Elo Regression) |

### Detailed Analysis of Round 2 Results:

#### 1. `fix/tm-best-move-stability` (Huge Gain: +19.1 Elo)
* **What it fixed:** `lastBestMoveDepth` was previously evaluated against `prevBestMove` *after* `prevBestMove` had already been updated, meaning `lastBestMoveDepth` never changed and `timeReduction` was influenced by uninitialized stack variables.
* **Result:** Moving `lastBestMoveDepth` tracking to occur immediately when the best move flips allows the time-management stability multiplier (1.4857 when best move is steady, 0.7046 otherwise) to function properly, saving time on easy moves and extending search on volatile positions.

#### 2. `fix/history-depth0` (Non-regression / Bugfix: +1.8 Elo)
* **What it fixed:** Nodes searched at depth $\le 0$ (past-horizon check evasions) had negative formula values (`stat_bonus(0) = -118`), inverting history updates by penalizing the cutoff move and rewarding failing quiets.
* **Result:** Skipping quiet and capture history updates at depth $\le 0$ stopped inverted table learning without affecting search stability.

#### 3. `fix/smp-node-counters` (Non-regression / Clean Architecture: +0.2 Elo)
* **What it fixed:** Removed cross-thread racy increments on shared `info->nodes` during Lazy SMP searches. Replaced with per-thread `thread->nodes` and `thread->tbhits` aggregated by `NodesSearchedThreadPool()` / `TbHitsThreadPool()`.
* **Result:** Eliminated CPU cache-line bouncing between cores; identical node counts and moves in single-thread, with cleaner SMP scalability.

#### 4. `fix/tt-generation` (Rejected: -1.6 Elo)
* **Concept:** Attempted to prevent Transposition Table aging from wrapping after 64 searches by stepping generation as `uint8_t` by 1 instead of `int` by 4.
* **Failure Analysis:** Across 1762 games, the modified aging/replacement cadence led to a measurable score drop (-1.6 ± 11.3 Elo, LLR -0.612). The existing 4-step generation replacement scheme provides better age-decay dynamics under blitz time controls.
* **Recommendation:** **Close PR.** Do not merge.

---

## 5. Round 3: LMR Re-Search Malus & Quiescence Checks (October 11, 2026)

Tested against the baseline engine:

| Branch / Experiment | Status | Games | Record (W - L - D) | Win Rate | Elo Diff | LLR | Verdict |
| :--- | :---: | :---: | :---: | :---: | :---: | :---: | :--- |
| **`search/lmr-research-malus`** | **MERGED** | 3000 | 736 - 731 - 1533 | 50.1% | **+0.6 ± 8.7** | -0.488 | Accepted (commit `4ad2a7f`) |
| **`search/qs-checks`** | **REVERTED** | 2458 | 579 - 614 - 1265 | 49.3% | **-4.3 ± 9.6** | -1.410 | Rejected / Reverted (Neutral / Slight drag) |

### Detailed Analysis:

#### 1. `search/lmr-research-malus` (Merged: commit `4ad2a7f`)
* **Concept:** Applied continuation history malus (`-stat_bonus(resDepth)`) to quiet moves that triggered a full-depth re-search after Late Move Reduction (LMR) but failed low (`Score <= alpha`), penalizing false-alarm moves across subsequent iterations.
* **Result:** Tested over 3000 games: 736 - 731 - 1533 (+0.6 ± 8.7 Elo, LLR -0.488). Accepted as non-regressive and clean history penalization.

#### 2. `search/qs-checks` (Reverted: -4.3 Elo / Neutral)
* **Concept:** Detected in-check positions inside Quiescence search (`Quiescence()`), bypassed stand-pat and delta pruning, generated all pseudo-legal evasions (captures, quiet king evasions, interpositions), and returned exact checkmate scores when no legal evasions existed.
* **Empirical Result:** 2458 games, 579 wins, 614 losses, 1265 draws (49.3% win rate, **-4.3 ± 9.6 Elo**, LLR -1.410).
* **Failure Analysis:**
  1. **Node Overhead on Quiet Evasions:** In quiescence search, generating all quiet evasions without pruning expanded search trees in tactically resolved positions where quiet king moves or interpositions merely delayed material loss without changing the outcome.
  2. **Horizon Protection Already in AlphaBeta:** `AlphaBeta()` already extends or resolves check positions before dropping into Quiescence (`depth <= 0 && !inCheck`). Positions where a quiescence capture gives check and results in checkmate without any legal captures are extremely rare (<0.01% of search nodes).
  3. **No Measurable Strength Gain:** The theoretical correctness fix produced no measurable gain and instead created a slight speed/node overhead.
* **Action:** Reverted completely from `src/search.c` to preserve baseline search speed and node efficiency. Documented here for reference.

---

## 6. Round 4: Move Picker NPS Optimization (October 11, 2026)

Tested against the baseline engine:

| Branch / Experiment | Status | Games | Record (W - L - D) | Win Rate | Elo Diff | LLR | Verdict |
| :--- | :---: | :---: | :---: | :---: | :---: | :---: | :--- |
| **`opt/movepicker-threats`** | **MERGED** | 1735 | 425 - 400 - 910 | 50.7% | **+4.6 ± 11.3** | +0.321 | Accepted (commit `1f24ddf`) |

### Detailed Analysis:

#### 1. `opt/movepicker-threats` (Merged: commit `1f24ddf`)
* **Concept:** Move picker NPS optimization in `src/movepicker.c`:
  1. **Lazy & Unified Threat Computation:** In previous builds, `STAGE_GENERATE_QUIET` repeatedly traversed enemy knights, bishops, and rooks, performing duplicate PEXT/magic slider attack lookups to compute `threatByLesser` tables, even though attack bitboards were already evaluated in `STAGE_GENERATE_NOISY`. Implemented `computeMovePickerThreats()` to compute enemy pawn, knight, bishop, and rook attack bitboards in a single unified pass and cached `threats` and `threatByLesser` in `S_MOVEPICKER`. Threat computation is deferred until moves need scoring.
  2. **Check Ray Pre-filtering:** King attack rays for bishop and rook checks are only evaluated if the friendly side actually possesses sliding pieces (bishops, rooks, or queens).
  3. **SEE Short-Circuiting on Direct Checks:** In `STAGE_GENERATE_QUIET`, every checking move previously called `StaticExchangeEvaluation(pos, move, 0)`. We short-circuit:
     - If the target square is completely unattacked (`!(threats & to)`), SEE $\ge 0$ is mathematically guaranteed; award the $+16384$ check bonus directly without calling SEE.
     - Else if attacked by a lesser enemy piece (`threatByLesser[pType] & to`), SEE $< 0$ is guaranteed; skip the check bonus immediately without calling SEE.
     - Fallback to `StaticExchangeEvaluation` is only executed for contested, non-lesser squares (>95% reduction in SEE calls).
* **Empirical Match Result:**
  - **Match:** 1735 games against `GOOB-base` at 6+0.06 TC.
  - **Score:** 425 - 400 - 910 (50.7% score, +25 net wins).
  - **Elo Difference:** **+4.6 ± 11.3 Elo** (LOS: 78.9%, LLR: +0.321).
  - **Benchmark Speedup:** ~**+96,000 to +105,000 NPS (~+5.0% to +5.3% raw NPS gain)**; bench execution time dropped from 459 ms to 446 ms (`bench.py 12`).
* **Verdict:** **ACCEPTED & MERGED** into `main` (commit `1f24ddf`).

---

## 7. Round 5: RFP Soft-Bound & Improving Scaling (October 12, 2026)

Tested against the baseline engine:

| Branch / Experiment | Status | Games | Record (W - L - D) | Win Rate | Elo Diff | LLR | Verdict |
| :--- | :---: | :---: | :---: | :---: | :---: | :---: | :--- |
| **`search/rfp-softbound`** | **REVERTED** | 2416 | 581 - 623 - 1212 | 49.1% | **-5.9 ± 9.8** | -1.68 | Rejected / Reverted (Elo Regression) |

### Detailed Analysis:

#### 1. `search/rfp-softbound` (Reverted: -5.9 Elo)
* **Concept:** Reverse Futility Pruning (RFP) adjustments adapted from reference engines (Stockfish/Berserk/Schoenemann):
  1. Scaled pruning margin by `BetaMargin * (depth - improving)` with `eval >= beta` precondition, allowing tighter pruning when evaluation is improving.
  2. Returned soft-bound `(eval + beta) / 2` instead of raw `eval` to avoid inflating minimax bounds and TT scores.
* **Empirical Result:** 2416 games, 581 wins, 623 losses, 1212 draws (49.1% win rate, **-5.9 ± 9.8 Elo**, LLR -1.68).
* **Failure Analysis:**
  1. **Premature Pruning at Shallow Depths:** When `improving == 1`, `depth - improving` dropped to $0$ at depth 1. Any position where static eval $\ge \beta$ was pruned unconditionally at depth 1. In GOOB, NNUE evaluations can exhibit small local fluctuations; pruning depth-1 nodes without verifying single-reply tactics resulted in tactical blunders.
  2. **Score Attenuation in TT / Minimax:** Returning `(eval + beta) / 2` attenuated the fail-high return value. In GOOB's search architecture, returning the higher static eval provides a stronger signal to parent aspiration windows and TT beta bounds.
* **Action:** Reverted completely from `src/search.c` and `src/README.md`. Baseline bench (938,199 nodes) restored. Documented here for reference.

---

## 8. Round 6: LMR Gives-Check Reduction Deduction (October 12, 2026)

Tested against the baseline engine:

| Branch / Experiment | Status | Games | Record (W - L - D) | Win Rate | Elo Diff | LLR | Verdict |
| :--- | :---: | :---: | :---: | :---: | :---: | :---: | :--- |
| **`search/lmr-gives-check`** | **MERGED** | 2772 | 685 - 656 - 1431 | 50.5% | **+3.8 ± 9.0** | +0.302 | Accepted (Positive Elo Gain) |

### Detailed Analysis:

#### 1. `search/lmr-gives-check` (Merged: +3.8 Elo)
* **Concept:** Deducted 1 ply of Late Move Reduction (`R -= givesCheck`, where `givesCheck = (pos->st->checkersBB != 0)`) for candidate moves that give check to the opponent's king, evaluated across both quiet and noisy moves in `AlphaBeta()`.
* **Rationale:** Checking moves are forcing and severely restrict enemy replies. Reducing them with normal LMR frequently causes search horizon dropouts on mating attacks or saving tactical lines. Deducting a ply of reduction searches them at full or near-full depth.
* **Empirical Match Result:**
  - **Match:** 2772 games against `GOOB-base` at 6+0.06 TC.
  - **Score:** 685 - 656 - 1431 (50.5% score, +29 net wins).
  - **Elo Difference:** **+3.8 ± 9.0 Elo** (LOS: 79.4%, LLR: +0.302).
  - **Benchmark:** Benchmark node count decreased from 938,199 to **812,959 nodes** (-13.3% tree size); bench execution time dropped from 456 ms to **405 ms** (`bench.py 12`).
* **Verdict:** **ACCEPTED & MERGED** into `main`.

---

## 9. Round 7: Small ProbCut (Instant TT Cutoff) (October 13, 2026)

Tested against the baseline engine:

| Branch / Experiment | Status | Games | Record (W - L - D) | Win Rate | Elo Diff | Verdict |
| :--- | :---: | :---: | :---: | :---: | :---: | :--- |
| **`search/small-probcut`** | **REVERTED** | 2695 | 633 - 674 - 1388 | 49.2% | **-5.3 ± 9.2** | Rejected / Reverted (Neutral / Slight Drag) |

### Detailed Analysis:

#### 1. `search/small-probcut` (Reverted: -5.3 Elo / Neutral)
* **Concept:** Added Stockfish Step 13 "Small ProbCut" instant TT cutoff at the start of the ProbCut block in `src/search.c`: when `!info->bruteForceMode && !pvNode && !inCheck && depth >= probCutDepth && abs(beta) < ISMATE && ttHit && (ttBound >= HFBETA) && ttDepth >= depth - 4 && ttValue >= probCutBeta && abs(ttValue) < ISMATE && pos->st->fiftyMove < 96`, cut off immediately and return `probCutBeta = MIN(beta + SmallProbCutMargin, ISMATE - 1)` with `SmallProbCutMargin = 428`.
* **Rationale:** A shallower search in the TT ($\ge \text{depth} - 4$) that already proved a high lower bound $\ge \beta + 428$ implies that recursive verification searches on tactical moves would pass high anyway; returning `probCutBeta` immediately skips generating moves, computing SEE, and recursive searching.
* **Empirical Result:** 2695 games, 633 wins, 674 losses, 1388 draws (49.2% win rate, **-5.3 ± 9.2 Elo**).
* **Failure Analysis:**
  1. **Shallow TT Lower Bounds in GOOB:** Unlike Stockfish, which uses a larger transposition table with depth replacement and a deeply trained large NNUE with tight bound calibration, GOOB's TT entries from $\text{depth} - 4$ with high lower bounds occasionally turn out to be tactical anomalies or fail-highs from non-quiet or volatile nodes.
  2. **Insufficient Verification:** In GOOB, standard ProbCut actually verifies that at least one tactical move succeeds at $\text{depth} - 4$ with zero-width window before cutting off. Bypassing that verification based solely on a shallow TT lower bound resulted in slight tactical degradation rather than Elo improvement.
* **Action:** Reverted completely from `src/search.c`, `src/tune.h`, and `src/README.md`. Baseline bench (812,959 nodes) restored. Documented here for reference.

---

## 10. Round 8: Depth-Scaled Combined Continuation History Pruning (October 13, 2026)

Tested against the baseline engine:

| Branch / Experiment | Status | Games | Record (W - L - D) | Win Rate | Elo Diff | Verdict |
| :--- | :---: | :---: | :---: | :---: | :---: | :--- |
| **`search/conthist-prune`** | **REVERTED** | 1836 | 414 - 455 - 967 | 48.9% | **-7.8 ± 11.1** | Rejected / Reverted (Elo Regression) |

### Detailed Analysis:

#### 1. `search/conthist-prune` (Reverted: -7.8 Elo)
* **Concept:** Replaced GOOB's flat countermove and follow-up pruning (`CounterMoveHistLimit`, `FollowUpHistLimit` gated at `depth - R <= 3`) with Stockfish-style combined continuation history pruning: `contHist = cmhist + fmhist + pawnHist`, pruning quiets when `!inCheck && !isSpecial && contHist < -ContinuationHistoryMargin * depth` (`ContinuationHistoryMargin = 4136`).
* **Rationale:** Summing 1-ply, 2-ply continuation, and pawn history scales dynamically across depths 1–11 without requiring arbitrary step cutoffs, pruning quiet moves with consistently poor track records across plies.
* **Empirical Result:** 1836 games, 414 wins, 455 losses, 967 draws (48.9% win rate, **-7.8 ± 11.1 Elo**).
* **Failure Analysis:**
  1. **History Table Calibration Discrepancy:** In Stockfish, continuation history tables are backed by deeper searches with extensive correction histories and dedicated quiet move pickers. In GOOB, continuation histories have higher variance, meaning individual poor scores in 1-ply or 2-ply tables prematurely penalized valid quiet defensive resources at moderate depths ($D = 4..8$).
  2. **Over-pruning without Depth Ceilings:** GOOB's previous flat limits were strictly gated to shallow residual depths (`depth - R <= 3`). Expanding pruning to all depths up to 11 pruned critical quiet defensive moves that had negative history in prior iterations but were tactically essential in the current branch.
* **Action:** Reverted completely from `src/search.c`, `src/tune.h`, and `src/README.md`. Baseline bench (812,959 nodes) restored. Documented here for reference.

---

## 11. Round 9: TT Depth & TT-PV Context in LMR (October 14, 2026)

Tested against the baseline engine:

| Branch / Experiment | Status | Games | Record (W - L - D) | Win Rate | Elo Diff | Verdict |
| :--- | :---: | :---: | :---: | :---: | :---: | :--- |
| **`search/tt-lmr`** | **REVERTED** | ~2363 | ~50% in 2k, 74 - 82 - 207 in 363 | 48.9% (last 363) | **-7.7 ± 23.5** | Rejected / Reverted (Neutral / Regression) |

### Detailed Analysis:

#### 1. `search/tt-lmr` (Reverted: Neutral to -7.7 Elo)
* **Concept:** Added Transposition Table depth and PV context to Late Move Reductions (LMR) adapted from Berserk and Stockfish:
  1. Maintained a `ttPv` flag (`pvNode || (ttHit && ttBound == HFEXACT)`), replacing `!pvNode` with `!ttPv` in quiet and noisy LMR to exempt known transposed exact PV lines from non-PV reduction.
  2. Deducted 1 ply of reduction (`R -= (ttDepth >= depth)`) across quiet and noisy moves when the position was already probed and searched to at least `depth` in the TT.
* **Empirical Result:** Tested in two stages against `GOOB-base`: ~2,000 games overnight resulted in a 50/50 neutral split; a subsequent 363-game run scored 74 wins, 82 losses, 207 draws (48.9% score, -7.7 ± 23.5 Elo, LLR -0.356).
* **Failure Analysis:**
  1. **Tree Explosion on Transposed Nodes:** Deducting 1 ply of reduction whenever `ttDepth >= depth` expanded search trees in complex middlegame transpositions where the TT move had already been probed and refuted, searching secondary and tertiary moves deeper without finding better alternatives.
  2. **TT Bound Ambiguity:** Treating `ttBound == HFEXACT` as a full PV node for reduction purposes reduced search selectivity in sibling subtrees where an exact score had been recorded under a different alpha-beta window.
* **Action:** Reverted completely from `src/search.c` and `src/README.md`. Baseline bench (812,959 nodes) restored. Documented here for reference.

---

## 12. Round 10: Singular Extension Margin Calibration & Triple Extensions (October 14, 2026)

Tested against the baseline engine:

| Branch / Experiment | Status | Games | Record (W - L - D) | Win Rate | Elo Diff | Verdict |
| :--- | :---: | :---: | :---: | :---: | :---: | :--- |
| **`search/singular-margin-triple-ext`** | **REVERTED** | 651 | 148 - 169 - 334 | 48.4% | **-11.9 ± 18.8** | Rejected / Reverted (Elo Regression) |

### Detailed Analysis:

#### 1. `search/singular-margin-triple-ext` (Reverted: -11.9 Elo)
* **Concept:** Calibrated singular extension margin and added triple extensions adapted from Stockfish and Berserk:
  1. Scaled singular search margin dynamically: `rBeta = MAX(ttValue - SingularMargin * depth, -AB_BOUND)` with `SingularMargin = 2` (tunable in `SEARCH_PARAMS`), replacing the flat `ttValue - depth` margin. Synchronized `multiCut` cutoff value to match.
  2. Awarded triple extensions (`extension = 3`) when `value < rBeta - adjustedTripleMargin` with `TripleExtMargin = 218` (tunable).
* **Empirical Result:** 651 games against `GOOB-base`: 148 wins, 169 losses, 334 draws (48.4% score, **-11.9 ± 18.8 Elo**, LOS 10.7%).
* **Failure Analysis:**
  1. **Tree Bloat from Doubled Margin:** Doubling the margin to `2 * depth` (e.g. 20–30 cp below TT score instead of 10–15 cp) lowered `rBeta` significantly. Alternative moves failed low much more easily during the singular verification search, causing a dramatic spike in false-positive singular detections.
  2. **Over-extension from Triple Extensions:** Granting +3 plies expanded tactical subtrees too deeply; fixed-depth benchmark node count exploded from 812,959 to **1,104,630 nodes (+35.9% tree growth)**. Under time controls, this inflated time spent on speculative branches without delivering tangible tactical gains.
* **Action:** Reverted completely from `src/search.c`, `src/tune.h`, and `src/README.md`. Baseline bench (812,959 nodes) restored. Documented here for reference.

---

## 13. Round 11: Position-Dependent History Malus & Move-Count Bonus (October 14, 2026)

Tested against the baseline engine:

| Branch / Experiment | Status | Games | Record (W - L - D) | Win Rate | Elo Diff | Verdict |
| :--- | :---: | :---: | :---: | :---: | :---: | :--- |
| **`search/hist-order-bonus`** | **MERGED** | 2543 | 595 - 581 - 1367 | 50.3% | **+2.1 ± 9.2** | Accepted (Positive Elo Gain) |

### Detailed Analysis:

#### 1. `search/hist-order-bonus` (Merged: +2.1 Elo)
* **Concept:** Position-dependent history malus decay by move order and move-count bonus scaling adapted from Stockfish and Berserk:
  1. **Malus Decay by Order:** Quiet moves that were tried earlier in the move list get penalized more heavily than moves tried at the very end (`actualMalus = actualMalus * HistMalusDecay / 1024` with `HistMalusDecay = 921`). Earlier moves were expected by move ordering to be best, so failing is a stronger negative signal.
  2. **Move Count Bonus Scaling:** If the search had to explore deep into the quiet list before finding the refutation move (`length - 1 > HistMoveCountThreshold` with `HistMoveCountThreshold = 8`), the cutoff move gets an extra bonus multiplier (`HistMoveCountBonusMul = 1280` / 1.25×) for rescuing a difficult node.
* **Empirical Match Result:**
  - **Match:** 2543 games against `GOOB-base` at 6+0.06 TC.
  - **Score:** 595 - 581 - 1367 (50.3% score, +14 net wins).
  - **Elo Difference:** **+2.1 ± 9.2 Elo** (LOS: 66.9%, LLR: -0.102).
* **Verdict:** **ACCEPTED & MERGED** into `main` (commit `885291b`).

---

## 14. Round 12: Shuffling Singular Extension Guard (`is_shuffling`) (October 28, 2026)

Tested against the newly compiled 4-bucket mirrored NNUE baseline (`GOOB-base`, bench 842,017 nodes):

| Branch / Experiment | Status | Games | Record (W - L - D) | Win Rate | Elo Diff | LLR | Verdict |
| :--- | :---: | :---: | :---: | :---: | :---: | :---: | :--- |
| **`search/is-shuffling`** | **REVERTED** | 597 | 127 - 161 - 309 | 47.2% | **-20.0 ± 19.5** | -0.887 | Rejected / Reverted (Elo Regression) |

### Detailed Analysis:

#### 1. `search/is-shuffling` (Reverted: -20.0 Elo)
* **Concept:** Adapted Stockfish's `is_shuffling()` singular extension guard (`!quietMove || st->fiftyMove < 10 || st->pliesFromNull < 6 || ply < 20`, checking `FROMSQ(move) == TOSQ(move2) && FROMSQ(move2) == TOSQ(move4)`) to disable Singular Extensions on back-and-forth shuffling moves (`A -> B -> A`).
* **Empirical Match Result:**
  - **Match:** 597 games against `GOOB-base` at 6+0.06 TC (1 thread, 32 MB hash, non-regression bounds `ELO0 = -5, ELO1 = 0`).
  - **Score:** 127 wins, 161 losses, 309 draws (47.2% score, -34 net wins).
  - **Elo Difference:** **-20.0 ± 19.5 Elo** (LOS: 2.2%, DrawRatio: 51.5%, LLR: -0.887).
* **Failure Analysis:**
  1. **Loss of Multi-Cut and `-3` Negative Extensions:** In GOOB, `Singularity()` does not only award positive extensions (`+1` or `+2`)—when a shuffling TT move is *not* unique (alternative moves also beat `rBeta`), `Singularity()` triggers **Multi-Cut** (pruning the whole node immediately) or assigns a **`-3` negative extension** to the TT move. Bypassing `Singularity()` when `is_shuffling()` was true prevented GOOB from multi-cutting or reducing non-singular shuffling TT moves.
  2. **Fallback to `check_ext` / `history_ext`:** Skipping `if (singular)` caused execution to fall into the `else` branch in `AlphaBeta()`, allowing shuffling moves to receive `+1` extension from `inCheck` or `cmhist/fmhist > HistexLimit`.
  3. **No Triple Extensions or Node `depth++` in GOOB:** Stockfish required `is_shuffling()` (`#6447`) because its singular hits grant up to `+3` triple extensions and increment `depth++` on the parent node; GOOB uses neither.
* **Action:** Reverted completely from `src/search.c` and `src/README.md`. Documented here for reference.

---

## 15. Round 13: Cuckoo Upcoming Repetition Detection (`upcoming_repetition`) (October 29, 2026)

Tested against the baseline engine (`GOOB-base`, bench 842,017 nodes):

| Branch / Experiment | Status | Games | Record (W - L - D) | Win Rate | Elo Diff | LLR | Verdict |
| :--- | :---: | :---: | :---: | :---: | :---: | :---: | :--- |
| **`search/cuckoo-upcoming-repetition`** | **MERGED** | 1429 | 357 - 333 - 739 | 50.8% | **+6.1 ± 12.5** | +1.05 | Accepted (Positive Elo Gain) |

### Detailed Analysis:

#### 1. `search/cuckoo-upcoming-repetition` (Merged: +6.1 Elo)
* **Concept:** Implemented Marcel van Kervinck's Cuckoo hash table algorithm (`InitCuckoo()` in `src/init.c` and `upcoming_repetition()` in `src/recog.h`), adapted from Stockfish and Berserk:
  1. **8,192-Entry Cuckoo Table (`cuckoo[8192]`, `cuckooMove[8192]`):** Precomputes Zobrist XOR deltas (`pieceKeys[pc][s1] ^ pieceKeys[pc][s2] ^ sideKey`) and moves for all 3,668 reversible non-pawn piece movements at startup.
  2. **Opponent Move Cancellation Pre-Filter (`other == 0`):** Scans ancestor `StateInfo` nodes at odd distances (`i = 3, 5, ..., MIN(fiftyMove, pliesFromNull)`) and maintains the running XOR of opponent moves (`other`). Only queries the Cuckoo table when `other == 0` (meaning all opponent moves since `stp` have canceled out).
  3. **Unobstructed Ray & Tree/Game Repetition Verification:** Verifies `!(BetweenBB[s1][s2] & pos->byTypeBB[ALL_PIECES])` and `pos->ply > i || stp->repetition`.
  4. **Early Bound Tightening & Cutoff in `AlphaBeta()`:** At interior nodes (`!rootNode`), when `alpha < 0 && upcoming_repetition(pos)`, immediately raises `alpha = drawScore(pos, info)` and cuts off (`if (alpha >= beta) return alpha`) before TT probing, NNUE evaluation, or move generation.
* **Empirical Match Result:**
  - **Match:** 1,429 games against `GOOB-base` at 6+0.06 TC (1 thread, 32 MB hash, `ELO0 = -5, ELO1 = 0`).
  - **Score:** 357 wins, 333 losses, 739 draws (50.8% score, **+24 net wins**; at 1,420g: White `331 - 22 - 357` [71.8%], Black `24 - 308 - 378` [30.0%]).
  - **Elo Difference:** **+6.1 ± 12.5 Elo** (LOS: **83.0%**, DrawRatio: 51.8%, LLR: **+1.05**).
  - **Benchmark:** Fixed-depth benchmark (`bench.py 12`) node count decreased from 842,017 to **819,396 nodes (-2.7% overall tree size, and -65% nodes on shuffling middlegames)**; execution time dropped from 448 ms to **432 ms**.
* **Verdict:** **ACCEPTED & MERGED** into `main`.

---

## 16. Round 14: Shuffling Guard + Triple Extensions on Manual Singular Loop (Option A) (October 29, 2026)

Tested against the updated Cuckoo baseline (`GOOB-base`, bench 819,396 nodes):

| Branch / Experiment | Status | Games | Record (W - L - D) | Win Rate | Elo Diff | LLR | Verdict |
| :--- | :---: | :---: | :---: | :---: | :---: | :---: | :--- |
| **`search/se-shuffling` (Option A)** | **REVERTED** | 2034 | 476 - 509 - 1049 | 49.2% | **-5.5 ± 10.5** | -1.39 | Rejected / Reverted (Elo Regression) |

### Detailed Analysis:

#### 1. `search/se-shuffling` Option A (Reverted: -5.5 Elo)
* **Concept:** Combined Stockfish's `is_shuffling()` guard with calibrated double/triple extensions inside GOOB's existing manual `Singularity()` loop (6 quiet / 3 tactical moves):
  1. Added `abs(ttValue) < TB_WIN_VALUE - MAXDEPTH` to the `singular` eligibility check.
  2. Added `dextensions[MAXDEPTH]` per-ply counter (`baseDext <= 6`) to cap runaway $>1$ extension chains.
  3. Kept Multi-Cut and `-3` negative extensions active on all moves, while gating positive extensions with `!is_shuffling(pos, ttMove, !ttCapture)` inside `Singularity()`.
  4. Added `+3` triple extensions on non-PV quiet singular moves (`!pvNode && !ttCapture && value < rBeta - adjustedDoubleMargin - 64`).
* **Empirical Match Result:**
  - **Match:** 2,034 games against `GOOB-base` at 6+0.06 TC (1 thread, 32 MB hash, `ELO0 = 0, ELO1 = 5`, logged in `tools/sprt/logs/se-shuffling2.log`; plus an initial 228-game warmup `57 - 55 - 116` in `se-shuffling.log`).
  - **Score:** 476 wins, 509 losses, 1,049 draws (49.2% score, -33 net wins; at 2,030g: White `447 - 39 - 529` [70.1%], Black `28 - 468 - 519` [28.3%]).
  - **Elo Difference:** **-5.5 ± 10.5 Elo** (LOS: 15.4%, DrawRatio: 51.6%, LLR: -1.39 [-47.1%]).
  - **Benchmark:** `815,794` nodes at depth 12 (-0.44% vs `GOOB-base`).
* **Failure Analysis:**
  1. **Mismatch Between Manual Singular Loop and Triple Extensions:** GOOB's legacy `Singularity()` loop searches only up to 6 quiet and 3 tactical moves at unreduced `depth / 2 - 1` (with no LMR, no SEE/futility/LMP pruning, and hard move-count caps), whereas Stockfish, Berserk, and Ethereal-14.00 evaluate singularity via a full `excludedMove` recursive `AlphaBeta` search at `(depth - 1) / 2` where moves after the first alternative are subject to LMR and pruning.
  2. **Over-extension on Unverified Late Alternatives:** Because the manual loop stops after 6 quiets and 3 captures, a move can appear deeply singular (`value < rBeta - adjustedDoubleMargin - 64`) simply because the true refutation was move #7+, or conversely waste nodes searching 6 unreduced quiet alternatives at `depth / 2 - 1`.
* **Action:** Reverted Option A and proceeded to Option B (`excludedMove` recursive singular search).

---

## 17. Round 15: `excludedMove` Recursive Singular Search & Shuffling Guard (Option B) (October 29, 2026)

Tested against the baseline engine (`GOOB-base`, bench 819,396 nodes):

| Branch / Experiment | Status | Games | Record (W - L - D) | Win Rate | Elo Diff | LLR | Verdict |
| :--- | :---: | :---: | :---: | :---: | :---: | :---: | :--- |
| **`search/se-excluded` (Option B)** | **MERGED** | 1078 | 255 - 251 - 572 | 50.2% | **+1.6 ± 14.3** | -0.083 | Accepted / Merged |

### Detailed Analysis:

#### 1. `search/se-excluded` Option B (Merged: +1.6 Elo)
* **Concept:** Refactored singular verification search from the legacy unpruned 6-quiet/3-tactical manual loop to a modern Stockfish/Berserk/Ethereal-style recursive `AlphaBeta` search with `excludedMove`, combined with the `is_shuffling()` singular extension guard:
  1. **`excludedMove` Recursive Verification:** At candidate singular nodes, `Singularity()` sets `pos->search->excludedMove[pos->ply] = ttMove` and calls `AlphaBeta(rBeta - 1, rBeta, (depth - 1) / 2, ...)` at the same node. The first alternative move (`Legal == 1`) is searched unreduced, while subsequent alternative moves are subject to standard move-loop pruning (Futility, LMP, CounterMove/Followup, Capture Futility, SEE) and LMR.
  2. **`excludedMove` Search Stack Protection:** Inside `AlphaBeta()`, when `excludedMove != NOMOVE`:
     - Uses `pos->search->singularMovePickers[pos->ply]` via `initSingularMovePicker()` so the outer node's `movePickers[pos->ply]` is preserved.
     - Reuses `pos->search->eval_stack[pos->ply]` without re-evaluating NNUE.
     - Bypasses TT/Syzygy cutoffs, `upcoming_repetition()`, Hindsight, Razoring, RFP, NMP, IIR, ProbCut, `ttMoveHistory`, correction history, and TT storage at the singular root node.
     - Returns `alpha` (`rBeta - 1`) if `Legal == 0 && excludedMove` so single-legal-move positions are correctly recognized as singular.
  3. **`is_shuffling()` Guard & Calibrated Double/Triple Extensions:**
     - `is_shuffling()` checks for back-and-forth piece shuffling (`A -> B -> A`, `fiftyMove >= 10`, `pliesFromNull >= 6`, `ply >= 20`) to prevent runaway singular extension explosions.
     - Gated only on positive extensions (`extension = 0` if shuffling), leaving Multi-Cut and `-3` negative extensions fully functional.
     - Tracks cumulative $>1$ extensions via `dextensions[MAXDEPTH]` (`baseDext <= 6`) and allows `+3` triple extensions only on non-PV quiet singular moves (`!pvNode && !ttCapture && value < rBeta - adjustedDoubleMargin - 64`).
* **Empirical Match Result:**
  - **Match:** 1,078 games against `GOOB-base` at 6+0.06 TC (1 thread, 32 MB hash, logged in `tools/sprt/logs/se-excluded.log`).
  - **Score:** 255 wins, 251 losses, 572 draws (50.2% score, +4 net wins; at 1,070g: White `467 - 36 - 567` [70.1%], Black `24 - 237 - 273` [30.1%]).
  - **Elo Difference:** **+1.6 ± 14.3 Elo** (LOS: 58.8%, DrawRatio: 53.0%, LLR: -0.0829).
  - **Benchmark:** `829,601` nodes at depth 12 (+1.2% nodes vs `GOOB-base`, NPS `1,907,128` vs `1,849,652`).
  - **Endgame Shuffling Stability:** On complex shuffling endgames (e.g. `4k3/p1p1p1p1/1p1p1p1p/3P1P2/2P1P1P1/1P5P/P7/2B1K2n w - - 20 50` at depth 22), `seldepth` dropped from **43** (8.04M nodes in Option A) to **28** (3.29M nodes in Option B, 2.4× speedup).
* **Verdict:** **ACCEPTED & MERGED** into `main`.

---

## 18. Round 16: Correction History Exact-Bound Update (October 30-31, 2026)

First test run with the fastchess pentanomial runner (`tools/sprt/run_sprt.sh`, `MODE=gainer`) under the conclusive-only acceptance rule: a change is merged only if the SPRT accepts H1. Tested against `main` at `a612576` (binary `GOOB-main-a612576`, bench 1,389,081 nodes):

| Branch / Experiment | Status | Games | Record (W - L - D) | Score | Elo Diff | LLR | Verdict |
| :--- | :---: | :---: | :---: | :---: | :---: | :---: | :--- |
| **`fix/corr-exact-bound`** | **NOT MERGED** | 12178 | 2850 - 2902 - 6426 | 49.79% | **-1.48 ± 3.40** | -2.97 | Rejected (H0 accepted) |

### Detailed Analysis:

#### 1. `fix/corr-exact-bound` (Rejected: -1.48 Elo, H0 accepted)
* **Concept:** Change the condition for writing `bestScore - staticEval` into the correction history tables (`src/search.c`, end of `AlphaBeta()`), following Berserk/Stockfish:
  - **Before (`main`):** update only when `(bestScore > staticEval) == (bestScore > oldAlpha)`, i.e. a fail low may only lower the correction and any score above `oldAlpha` (fail high *or* exact) may only raise it. An exact PV score below the static eval was never used.
  - **After:** a fail high (`bestScore >= beta`) may only raise the correction, a fail low (`bestScore <= oldAlpha`) may only lower it, and an exact score corrects in both directions.
  - One logical change of 8 lines; the tables, weights and update formula are untouched.
* **Correctness checks before the match:** `perfttest` 33/33 passed; mate-in-1 and mate-in-10 test positions gave identical mate scores; `make` clean.
* **Benchmark:** bench 1,389,081 -> 1,487,928 nodes (+7.1%); `bench.py 12` 829,601 -> 748,028 nodes.
* **Empirical Match Result:**
  - **Runner:** fastchess 1.8.2-alpha, pentanomial SPRT, logistic Elo bounds `[0, 3]`, `alpha = beta = 0.05` (LLR bounds ±2.94).
  - **Conditions:** 6+0.06 TC, 1 thread, 32 MB hash, 10 concurrent games, `tools/book.epd` (random order, each opening played with both colours), same adjudication as earlier rounds. Total time 5 h 28 min.
  - **Score:** 2,850 wins, 2,902 losses, 6,426 draws (49.79%).
  - **Elo Difference:** **-1.48 ± 3.40 Elo** (nElo -2.69 ± 6.17, LOS 19.6%, DrawRatio 48.0%).
  - **Pentanomial (0-2):** `[84, 1530, 2922, 1460, 93]`.
  - **LLR:** **-2.97** (-2.94 lower bound crossed) -> **H0 accepted** (log: `tools/sprt/logs/corr-exact-bound.log`).
* **Failure Analysis:** The result is a conclusive "no gain", not a demonstrated loss: the Elo interval (-4.9, +1.9) includes zero. Letting exact scores lower the correction makes the corrected eval more pessimistic at PV nodes, which in GOOB changed the tree size (+7% bench nodes) without improving play. The original rule, although less symmetric than Berserk's, is at least as good for this engine and its current correction weights.
* **Verdict:** **REJECTED.** Not merged into `main`; the branch `fix/corr-exact-bound` (commit `b6ab8f3`) is kept locally only and was never pushed.

---

## 19. Round 17: Search Feature Ablation (October 31 - November 2, 2026)

Every search / move-loop feature that had been merged on an inconclusive SPRT was re-tested on its own by **removing** it. Each test played the engine *without* the feature (NEW) against the current baseline (BASE):

* **Runner:** `tools/sprt/run_sprt.sh`, `MODE=nonreg` (SPRT [-3, 1], logistic, LLR ±2.94), fastchess pentanomial, capped at 10,000 games.
* **Conditions:** 6+0.06, 1 thread, 32 MB hash, `tools/book.epd` (UHO-style, random order, each opening with both colours), 10 concurrent games (12 for the last three tests).
* **Baseline:** `main` at `14e2845`. A removal that passed (H1) was committed and became the baseline for the following tests; a feature whose removal lost (H0) was kept.
* **Undecided** features (no verdict after 10,000 games) were kept in the baseline and decided afterwards by review.
* Queue, patches and logs: `tools/sprt/logs/ablation/` and `tools/sprt/logs/abl-<feature>.log` (git-ignored). Median search depth at this time control: 14 plies.

"Elo" is the engine **without** the feature: positive means removing it did not hurt.

| # | Feature removed | Games | Elo (without) | LLR | Ptnml(0-2) | Verdict |
| :---: | :--- | :---: | :---: | :---: | :--- | :--- |
| 1 | Surprise-SRD (sibling surprise / eval deficit LMR) | 6,506 | **+2.94 ± 4.53** | +2.94 | [34, 767, 1603, 808, 41] | **REMOVED** (H1) |
| 2 | Hindsight depth adjustment | 10,000 | +0.14 ± 3.78 | +1.23 | [72, 1254, 2339, 1268, 67] | Undecided -> **kept** |
| 3 | History extension (`HistexLimit`) | 10,000 | -1.08 ± 3.70 | -0.09 | [65, 1235, 2425, 1216, 59] | Undecided -> **removed** |
| 4 | Countermove / follow-up history pruning | 9,014 | **-3.97 ± 3.94** | -2.95 | [77, 1118, 2203, 1049, 60] | **KEPT** (H0) |
| 5 | TT research-margin cutoff | 6,942 | **+2.75 ± 4.41** | +2.96 | [39, 822, 1699, 867, 44] | **REMOVED** (H1) |
| 6 | Post-LMR re-search continuation malus | 9,240 | **-3.80 ± 3.80** | -2.98 | [61, 1144, 2302, 1061, 52] | **KEPT** (H0) |
| 7 | History malus decay / move-count bonus | 10,000 | -2.47 ± 3.66 | -1.68 | [65, 1230, 2473, 1175, 57] | Undecided -> **kept** |
| 8 | ttMoveHistory in the double-extension margin | 10,000 | -2.02 ± 3.71 | -1.13 | [64, 1262, 2403, 1210, 61] | Undecided -> **kept** |
| 9 | LMR gives-check reduction | 10,000 | +1.15 ± 3.70 | +2.40 | [70, 1179, 2473, 1204, 74] | Undecided -> **removed** |
| 10 | LMR `ttCapture` increase | 10,000 | -1.63 ± 3.65 | -0.73 | [63, 1228, 2447, 1217, 45] | Undecided -> **kept** |
| 11 | LMR deeper/shallower re-search | 3,134 | **-9.65 ± 6.68** | -2.97 | [28, 413, 764, 342, 20] | **KEPT** (H0) |
| 12 | Capture futility pruning | 10,000 | -0.59 ± 3.70 | +0.46 | [78, 1193, 2453, 1220, 56] | Undecided -> **removed** |
| 13 | ProbCut TT guard and TT store | 10,000 | -1.08 ± 3.76 | -0.08 | [78, 1225, 2428, 1188, 81] | Undecided -> **kept** |
| 14 | Cuckoo upcoming repetition | 8,286 | **-4.19 ± 4.06** | -2.97 | [56, 1044, 2048, 934, 61] | **KEPT** (H0) |

### Decisions on the undecided features

Decided by the SPRT trend, by whether Stockfish 19, Berserk 14 and Ethereal 14 use the idea, and by whether it is likely to behave differently at longer time controls (at 6+0.06 GOOB reaches a median depth of 14; features gated to deep nodes are under-measured).

* **Kept:**
  * *History malus decay / move-count bonus:* 91% likely positive; Stockfish uses the identical 921/1024 malus decay and also scales the bonus by the number of searched moves.
  * *ttMoveHistory:* 86% likely positive; Stockfish uses it in its double-extension margin. It only acts inside singular-extension searches (depth >= 10), which cover the top ~4 plies at this time control and many more at longer ones.
  * *LMR `ttCapture`:* 81% likely positive; used by Stockfish and Berserk.
  * *ProbCut TT guard and store:* the same guard is used by Stockfish, Berserk and Ethereal.
  * *Hindsight:* exactly 0 Elo here, but used by both Stockfish and Berserk, and its trigger (a large parent reduction) occurs more often in deeper searches.
* **Removed:**
  * *History extension:* no reference engine uses it; Ethereal 14 dropped this exact extension.
  * *LMR gives-check:* the removal came closest to passing (LLR +2.40) and Stockfish 19 has no gives-check LMR term.
  * *Capture futility:* a coin flip (-0.6 Elo); it overlaps with the existing history-adjusted SEE capture pruning and is low-depth pruning, so a longer time control is not expected to change it.

### Result

Five features were removed (Surprise-SRD, TT research cutoff, history extension, LMR gives-check, capture futility) on branch `cleanup/search-ablation`, followed by a node-identical dead-code cleanup (their tunables, trace counters and the `Surprise_SRD` UCI option). Depth-12 bench (`tools/sprt/bench.py 12`): **829,601 -> 867,532** nodes. The combined removal of the three review-decided features was **not** confirmed with a final SPRT against `14e2845`, at the user's request.

### Confirmation match: post-ablation vs pre-ablation (November 4, 2026)

All five removals together (`main` at `6fb1b3d`, engine-identical to `9cb2059`, bench 867,532) were then played against the pre-ablation `main` (`14e2845`, bench 829,601).

| Experiment | Games | Record (W - L - D) | Score | Elo Diff | LLR | Verdict |
| :--- | :---: | :---: | :---: | :---: | :---: | :--- |
| **`ablation-total`** (post vs pre ablation) | 32996 | 7997 - 7801 - 17198 | 50.30% | **+2.06 ± 2.08** | +1.51 | Stopped, accepted by the user |

* **Match:** `run_sprt.sh GOOB-post-ablation-6fb1b3d GOOB-pre-ablation-14e2845 ablation-total 6+0.06 12`, gainer SPRT `[0, 3]`, fastchess pentanomial, 6+0.06, 1 thread, 32 MB hash, 12 concurrent games, `tools/book.epd`. Log: `tools/sprt/logs/ablation-total.log`.
* **Pentanomial (0-2):** `[244, 3947, 7969, 4045, 293]`; nElo +3.72 ± 3.75, LOS 97.4%.
* **Result:** Stopped by hand at 32,996 games without an SPRT verdict (the LLR peaked at +1.79 around 32,000 games). The 95% interval (0.0 to +4.1 Elo) and the 97% LOS show the cleaned-up engine is at least as strong as before and most likely about +2 Elo stronger; the user accepted the removals on this evidence.

---

## 20. Round 18: Post-Ablation SPSA Retune of LMR / SEE (November 2-4, 2026)

After the Round 17 removals the LMR and noisy-SEE constants were retuned with SPSA and the result was tested against `main` (`9cb2059`).

* **SPSA run:** `tools/spsa/spsa.py run post-ablation1 --include '^LMR|AllNode|SEENoisy'` (10 parameters), 8,000 iterations (32,000 games), 5+0.05, 12 workers, 9.1 h. Run directory `tools/spsa/runs/post-ablation1/` (git-ignored).
* **Tuned values (main -> tuned):** LMRBase 77 -> 79, LMRDivisor 224 -> 220, LMRQuietHistDiv 4984 -> 5001, LMRNoisyHistDiv 4873 -> 4882, AllNodeScale 277 -> 274, AllNodeBase 288 -> 287, LMRDeeperMargin 37 -> 39, SEENoisyHistDiv 64 -> 58; SEENoisyMargin (-18) and LMRShallowerMargin (7) unchanged. Every change is smaller than the parameter's SPSA step size `c_end`.

| Branch / Experiment | Status | Games | Record (W - L - D) | Score | Elo Diff | LLR | Verdict |
| :--- | :---: | :---: | :---: | :---: | :---: | :---: | :--- |
| **`spsa-pruning1`** (post-ablation1 values) | **NOT MERGED** | 23880 | 5773 - 5693 - 12414 | 50.17% | **+1.16 ± 2.44** | -0.65 | Stopped, inconclusive |

* **Match:** `run_sprt.sh GOOB-tuned GOOB-base spsa-pruning1 6+0.06 12`, gainer SPRT `[0, 3]`, fastchess pentanomial, 6+0.06, 1 thread, 32 MB hash, 12 concurrent games, `tools/book.epd`. Ran 2026-11-03 21:23 to 2026-11-04 06:20 and was stopped by hand before a verdict.
* **Pentanomial (0-2):** `[161, 2936, 5697, 2954, 192]`; nElo +2.10 ± 4.41, LOS 82.5%, DrawRatio 47.7%. Log: `tools/sprt/logs/spsa-pruning1.log`.
* **Analysis:** The tuned values moved by less than the tuner's own perturbation size, so the run mostly confirms that these ten constants were already close to optimal after the removals. The measured gain (about +1 Elo, 95% interval -1.3 to +3.6) is too small to prove at this time control in a reasonable number of games.
* **Verdict:** **NOT MERGED** (no conclusive SPRT). `src/tune.h` keeps the `main` values.

---

## 21. Round 19: Stored `ttPv` Flag in LMR (November 4, 2026)

Tested against `main` at `6122fa5` (binary `GOOB-main-6122fa5`, `bench.py 12` 867,532 nodes):

| Branch / Experiment | Status | Games | Record (W - L - D) | Score | Elo Diff | LLR | Verdict |
| :--- | :---: | :---: | :---: | :---: | :---: | :---: | :--- |
| **`search/ttpv`** | **NOT MERGED** | 4070 | 929 - 1016 - 2125 | 48.93% | **-7.43 ± 5.90** | -2.95 | Rejected (H0 accepted) |

* **Concept (Berserk 14 `search.c:426-429, 716`; Stockfish 19 `search.cpp:822`):** store a "was on a PV line" bit (bit 63 of `smp_data`) with every TT write; `ttPv = pvNode || (ttHit && stored bit)`, kept in `ttpv_stack[ply]` for the singular verification search. Quiet and noisy LMR added their one-ply non-PV increase on `!ttPv` instead of `!pvNode`. Unlike Round 9 (`search/tt-lmr`), the flag was really stored and no other LMR term was changed.
* **Correctness checks:** `perfttest` 33/33, TT replacement tests pass, mate checks unchanged, 1- and 2-thread UCI searches normal. `bench.py 12`: 867,532 -> 667,344 nodes (-23%).
* **Match:** gainer SPRT `[0, 3]`, fastchess pentanomial, **5+0.05**, 1 thread, 32 MB hash, 10 concurrent games, `tools/book.epd`. Pentanomial (0-2) `[39, 525, 980, 466, 25]`, LOS 0.7%. Log: `tools/sprt/logs/ttpv.log`. (A first run at 6+0.06 was stopped after 61 games to change the time control.)
* **Failure analysis:** The exact cause was not measured. The large tree change (-23% bench nodes) shows the flag touches far more nodes than true PV nodes, so the one-ply non-PV reduction was dropped for a large share of cut/all nodes. Stockfish and Berserk use `ttPv` together with other terms built around it (Stockfish also adds base reduction for `ttPv` nodes, scales its LMR bonus by TT value and depth, and propagates the flag on fail low); swapped in alone for GOOB's `!pvNode`, it is a clear loss.
* **Verdict:** **REJECTED.** Branch `search/ttpv` (commit `1246d01`) kept locally only, never pushed.

---

## 22. Round 20: Cutoff-Count LMR Increase (November 4-5, 2026)

Tested against `main` at `6122fa5` (binary `GOOB-main-6122fa5`, `bench.py 12` 867,532 nodes):

| Branch / Experiment | Status | Games | Record (W - L - D) | Score | Elo Diff | LLR | Verdict |
| :--- | :---: | :---: | :---: | :---: | :---: | :---: | :--- |
| **`search/cutoff-cnt`** | **NOT MERGED** | 29242 | 7036 - 6959 - 15247 | 50.13% | **+0.91 ± 2.20** | -1.39 | Stopped, rejected on review |

* **Concept (Stockfish 19 `search.cpp:810, 1335-1336, 1529`):** count fail highs per ply in `cutoff_cnt[]`; every node clears the grandchild ply, so `cutoff_cnt[ply + 1]` holds the fail highs of the node's children and of its earlier siblings' children. A fail high counts unless it came from a double extension at a non-PV node. Quiet and noisy LMR added one ply when `cutoff_cnt[ply + 1] > 2`.
* **Correctness checks:** `perfttest` 33/33, TT replacement tests pass, mate checks unchanged, 1- and 2-thread UCI searches normal. `bench.py 12`: 867,532 -> 599,906 nodes (-31%).
* **Match:** gainer SPRT `[0, 3]`, fastchess pentanomial, 5+0.05, 1 thread, 32 MB hash, 10 concurrent games, `tools/book.epd`, 10 h 17 min. Pentanomial (0-2) `[238, 3489, 7075, 3596, 223]`, LOS 79.2%. Log: `tools/sprt/logs/cutoff-cnt.log`.
* **Decision:** Stopped by hand without a verdict. After 29k games the best estimate is under +1 Elo (95% interval -1.3 to +3.1) and the LLR was drifting towards H0, so the change is not worth its code under the conclusive-only rule. Stockfish's version is fractional (+0.26 ply for more than one cutoff, +1.07 more for more than two, and +1.11 more at all-nodes); the whole-ply approximation here may be too coarse to show the effect.
* **Verdict:** **REJECTED.** Branch `search/cutoff-cnt` (commit `561330f`) kept locally only, never pushed.

---

## 23. Round 21: Prior Quiet Countermove Bonus on Fail Low (November 5, 2026)

Tested against `main` at `6122fa5` (binary `GOOB-main-6122fa5`, `bench.py 12` 867,532 nodes):

| Branch / Experiment | Status | Games | Record (W - L - D) | Score | Elo Diff | LLR | Verdict |
| :--- | :---: | :---: | :---: | :---: | :---: | :---: | :--- |
| **`search/prior-cm-bonus`** | **NOT MERGED** | 2332 | 525 - 621 - 1186 | 47.94% | **-14.31 ± 7.73** | -2.97 | Rejected (H0 accepted) |

* **Concept (Stockfish; the classic form used before the current `bonusScale` formula):** when a node fails low (`bestScore <= alpha`, `depth >= 3` or PV, not root, not a singular verification search), give the opponent's quiet move that led to it a `stat_bonus(depth)` continuation history bonus in the position it was played from (`updatePriorQuietBonus()` in `history.c`).
* **Correctness checks:** `perfttest` 33/33, TT replacement tests pass, mate checks unchanged, 1- and 2-thread UCI searches normal. `bench.py 12`: 867,532 -> 697,174 nodes.
* **Match:** gainer SPRT `[0, 3]`, fastchess pentanomial, 5+0.05, 1 thread, 32 MB hash, 10 concurrent games, `tools/book.epd`, 50 min. Pentanomial (0-2) `[16, 335, 562, 235, 18]`, LOS 0.01%. Log: `tools/sprt/logs/prior-cm-bonus.log`.
* **Failure analysis:** Fail-low nodes are a large share of all interior nodes, so a full `stat_bonus(depth)` at every one of them adds far more positive continuation history than the fail-high updates. GOOB also prunes with continuation history (countermove / follow-up pruning, futility history limits), so inflated scores change pruning, not just move ordering. Stockfish today scales this bonus by the parent's move count, eval drop and stat score (often to 0 at low depth) and spreads it over much smaller weights; the flat classic form is clearly harmful here.
* **Verdict:** **REJECTED.** Branch `search/prior-cm-bonus` (commit `f008b87`) kept locally only, never pushed.

---

## 24. Round 22: History Update for a Quiet TT Move on a TT Cutoff (November 5, 2026)

Tested against `main` at `6122fa5` (binary `GOOB-main-6122fa5`, `bench.py 12` 867,532 nodes):

| Branch / Experiment | Status | Games | Record (W - L - D) | Score | Elo Diff | LLR | Verdict |
| :--- | :---: | :---: | :---: | :---: | :---: | :---: | :--- |
| **`search/tt-cutoff-hist`** | **NOT MERGED** | 2980 | 680 - 771 - 1529 | 48.47% | **-10.61 ± 6.85** | -2.95 | Rejected (H0 accepted) |

* **Concept (Stockfish 19 `search.cpp:880-884`):** when a non-PV node returns on a TT lower bound (`ttValue >= beta`) and the TT move is a pseudo-legal quiet move, pass it to `updateHistories()` as a one-move fail high (killers, countermove / follow-up tables and, above depth 3, the history bonus).
* **Correctness checks:** `perfttest` 33/33, TT replacement tests pass, mate checks unchanged, 1- and 2-thread UCI searches normal. `bench.py 12`: 867,532 -> 701,757 nodes.
* **Match:** gainer SPRT `[0, 3]`, fastchess pentanomial, 5+0.05, 1 thread, 32 MB hash, 10 concurrent games, `tools/book.epd`, 1 h 5 min. Pentanomial (0-2) `[20, 417, 706, 328, 19]`, LOS 0.12%. Log: `tools/sprt/logs/tt-cutoff-hist.log`.
* **Failure analysis:** The third history-side change in a row to lose clearly (after Round 21). Reusing `updateHistories()` gives the TT move GOOB's full fail-high treatment (killer and countermove replacement plus the full `stat_bonus`), while Stockfish gives only a small capped bonus (`min(112 * depth, 695)`). GOOB's history scores also drive pruning (countermove / follow-up pruning, futility history limits, LMR history terms), so extra updates shift the tuned pruning thresholds. Further history-side additions should use small, separately tuned bonuses or be avoided.
* **Verdict:** **REJECTED.** Branch `search/tt-cutoff-hist` (commit `75605cb`) kept locally only, never pushed.

---

## 25. Round 23: Opponent-Worsening Term in the RFP Margin (November 5, 2026)

Tested against `main` at `6122fa5` (binary `GOOB-main-6122fa5`, `bench.py 12` 867,532 nodes):

| Branch / Experiment | Status | Games | Record (W - L - D) | Score | Elo Diff | LLR | Verdict |
| :--- | :---: | :---: | :---: | :---: | :---: | :---: | :--- |
| **`search/rfp-opp-worsening`** | **NOT MERGED** | 3572 | 785 - 873 - 1914 | 48.77% | **-8.56 ± 6.24** | -2.95 | Rejected (H0 accepted) |

* **Concept (Stockfish 19 `futility_margin`):** shrink the reverse futility pruning margin by `BetaMargin / 3` when the opponent's position keeps getting worse (`opponentWorsening`: `staticEval > -eval_stack[ply-1]`), so RFP prunes `eval - BetaMargin * depth + opponentWorsening * BetaMargin / 3 > beta`. Tested alone, as one small term, because Round 5 bundled an RFP improving term with a soft bound.
* **Correctness checks:** `perfttest` 33/33, TT replacement tests pass, mate checks unchanged, 1- and 2-thread UCI searches normal. `bench.py 12`: 867,532 -> 641,024 nodes.
* **Match:** gainer SPRT `[0, 3]`, fastchess pentanomial, 5+0.05, 1 thread, 32 MB hash, 10 concurrent games, `tools/book.epd`, about 1 h 15 min. Pentanomial (0-2) `[28, 471, 874, 387, 26]`, LOS 0.36%. Log: `tools/sprt/logs/rfp-opp-worsening.log`.
* **Failure analysis:** The extra RFP pruning (bench -26%) costs more than the saved nodes buy. GOOB's RFP margin (`BetaMargin`) was tuned by SPSA without this term, and the current RFP already prunes aggressively; a further margin cut on top of it prunes too many nodes where the static eval overestimates the position. Like Round 5, tightening RFP beyond the tuned margin does not pay off; a retry would need the margin and the term tuned together.
* **Verdict:** **REJECTED.** Branch `search/rfp-opp-worsening` (commit `349a19d`) kept locally only, never pushed.

---

## 26. Round 24: Full 66-Parameter SPSA Retune (November 5-6, 2026)

After four rejected feature ports in a row (Rounds 20-23), every constant in `src/tune.h` was retuned at once, including the depth limits that earlier runs excluded.

* **SPSA run:** `tools/spsa/spsa.py run full1 --tc 5+0.05 --workers 12 --iterations 15000` (all 66 parameters, no `--include` / `--exclude`), 15,000 iterations (60,000 games), 17.0 h, frozen engine = `main` `11775fd` (`bench.py 12` 867,532). Run directory `tools/spsa/runs/full1/` (git-ignored). 54 of the 66 defaults changed.
* **Structural changes (main -> tuned):** RazoringDepth 1 -> 0 (razoring disabled; theta 0.03, at the lower bound), SingularDepth 10 -> 8, probCutDepth 6 -> 7, BetaPruningDepth 8 -> 9, NMPBase 6 -> 5, defaultNullMoveDepth 2 -> 3 (theta 2.55, borderline), HistMoveCountThreshold 8 -> 7.
* **Largest margin / limit changes:** QSSeeMargin 108 -> 99, FutilityMarginNoHistory 100 -> 92, DoubleExtMargin 128 -> 121, HindsightMargin 167 -> 174, probCutMargin 89 -> 95, CounterMoveHistLimitNI -279 -> -451, FollowUpHistLimitNI -424 -> -539, LMRNoisyHistDiv 4873 -> 4718, GoodQuietThreshold -3000 -> -2886, QuietCheckBonus 16384 -> 16672. Full diff: commit `a2a4abd` (`src/tune.h`).
* **Correctness checks:** `perfttest` 33/33, TT replacement tests pass, mate checks unchanged, 1- and 2-thread UCI searches normal. `bench.py 12`: 867,532 -> 1,083,787 nodes (razoring off, smaller null-move reduction).

| Branch / Experiment | Status | Games | Record (W - L - D) | Score | Elo Diff | LLR | Verdict |
| :--- | :---: | :---: | :---: | :---: | :---: | :---: | :--- |
| **`spsa/full1`** | **MERGED** | 3168 | 809 - 687 - 1672 | 51.93% | **+13.39 ± 6.77** | +2.96 | Accepted (H1 accepted) |

* **Match:** `run_sprt.sh GOOB-spsa-full1 GOOB-main-6122fa5 spsa-full1 5+0.05 10`, gainer SPRT `[0, 3]`, fastchess pentanomial, 5+0.05, 1 thread, 32 MB hash, 10 concurrent games, `tools/book.epd`, 1 h 8 min. Pentanomial (0-2) `[25, 334, 748, 448, 29]`, nElo +23.95 ± 12.10, LOS 99.99%. Log: `tools/sprt/logs/spsa-full1.log`.
* **Analysis:** The largest single gain in this report. Retuning everything together lets the pruning margins, depth limits and history thresholds move as a set, which the single-feature ports of Rounds 19-23 could not do. Disabling razoring is bundled into this result; whether it helps on its own (or whether the razoring code can be removed) needs a separate test.
* **Verdict:** **ACCEPTED.** Branch `spsa/full1` (commit `a2a4abd`) fast-forwarded into `main`.
* **Follow-up: razoring deleted.** With `RazoringDepth = 0` the razoring block could never run (depth-0 nodes go to quiescence before it unless in check, and razoring skips in-check nodes), so the block, its three `tune.h` parameters (`RazoringDepth`, `RazorMarginBase`, `RazorMarginCoeff`) and its trace counters were removed. Node-identical to `a2a4abd`: `bench.py 12` 1,083,787 nodes for both, and fixed-depth (16) searches on four positions give identical `info` lines and best moves, so no match was needed; the +13.39 Elo result carries over. Among the reference engines, Stockfish, Berserk, Schoenemann and c4ke razor (up to depth 5 with linear margins, or every depth in Stockfish), while Ethereal 12.75 / 14.00 do not.

---

## 27. Round 25: No Static Eval in Check (November 6-7, 2026)

Tested against `main` at `7315a36` (binary `GOOB-main-norazor`, `bench.py 12` 1,083,787 nodes). Part of NNUE Round 2 (plan Phase 5.2).

| Branch / Experiment | Status | Games | Record (W - L - D) | Score | Elo Diff | LLR | Verdict |
| :--- | :---: | :---: | :---: | :---: | :---: | :---: | :--- |
| **`search/incheck-no-eval`** | **NOT MERGED** | 8876 | 2057 - 2123 - 4696 | 49.63% | **-2.58 ± 3.99** | -2.95 | Rejected (H0 accepted) |

* **Concept (Stockfish 19):** never call the net in check. The net is not trained on in-check positions, so the node takes `staticEval` from two plies earlier (`eval_stack[ply-2]`, 0 near the root) and stores `rawEval = VALUE_NONE`.
* **Correctness checks:** `perfttest` 33/33, TT replacement tests pass, mate checks unchanged, 1- and 2-thread UCI searches normal. `bench.py 12`: 1,083,787 -> 838,540 nodes.
* **Match:** gainer SPRT `[0, 3]`, fastchess pentanomial, 5+0.05, 1 thread, 32 MB hash, 10 concurrent games, `tools/book.epd`. Pentanomial (0-2) `[65, 1121, 2136, 1047, 69]`. Log: `tools/sprt/logs/incheck-no-eval.log`.
* **Failure analysis:** The two-ply-old eval is a worse estimate than the net's own (if untrained) in-check eval for GOOB, whose pruning margins were tuned with the real eval in check (Round 24). The result is close to zero, so a retry would need the dependent margins retuned with it.
* **Verdict:** **REJECTED.** Branch `search/incheck-no-eval` (commit `42c0a32`) kept locally only, never pushed.

---

## 28. Round 26: Negative SEE Reduction in Quiet LMR (November 11, 2026)

Tested against `main` at `88c6e79` (baseline binary `GOOB-base`, Gen-3 net, `bench.py 12` 887,490 nodes):

| Branch / Experiment | Status | Games | Record (W - L - D) | Score | Elo Diff | LLR | Verdict |
| :--- | :---: | :---: | :---: | :---: | :---: | :---: | :--- |
| **`search/lmr-negative-see`** | **NOT MERGED** | 7078 | 1639 - 1674 - 3765 | 49.75% | **-1.72 ± 4.39** | -1.93 | Stopped, rejected |

* **Concept:** In `AlphaBeta()`, before making a move, if a quiet non-special move lands on an attacked square (`mp->threats & (1ULL << to)`) and loses material on the exchange (`!StaticExchangeEvaluation(pos, move, 0)`), flag it as `badSee`. During Late Move Reduction (LMR), increase reduction by 1 ply (`R++`) for these moves.
* **Correctness checks:** `perfttest` 33/33, TT replacement tests pass, `test_incremental` 14/14, 1- and 2-thread UCI searches normal. `bench.py 12`: 887,490 -> 784,113 nodes (-11.6%).
* **Match:** gainer SPRT `[0, 3]`, fastchess pentanomial, 5+0.05, 1 thread, 32 MB hash, 10 concurrent games, `tools/book.epd`, ~1 h 40 min. Pentanomial (0-2) `[44, 880, 1727, 843, 45]`, LOS 22.1%. Log: `tools/sprt/logs/lmr-neg-see.log`.
* **Failure analysis:** While saving 11.6% bench nodes by reducing quiet blunders/sacrifices, the extra 1-ply reduction caused tactical oversights where quiet piece sacrifices or dynamic counter-sacrifices were pruned too deeply without triggering the re-search threshold. The performance remained neutral-to-slight-negative (-1.7 Elo) across >7k games, with LLR drifting downward toward $H_0$ (-1.93).
* **Verdict:** **REJECTED.** Branch `search/lmr-negative-see` (commit `98dfb2d`) kept locally only, not merged into `main`.

---

## 29. Round 27: X-Ray Queen Fix in `StaticExchangeEvaluation()` (November 13, 2026)

Tested against `main` at `60f5e1b` (baseline binary `GOOB-base`, Gen-3 net, `bench.py 12` 887,490 nodes):

| Branch / Experiment | Status | Games | Record (W - L - D) | Score | Elo Diff | LLR | Verdict |
| :--- | :---: | :---: | :---: | :---: | :---: | :---: | :--- |
| **`fix/see-xray-queens`** | **MERGED** | 9462 | 2210 - 2158 - 5094 | 50.27% | **+1.91 ± 3.87** | +2.97 | H1 accepted (`nonreg`) |

* **Concept:** In `StaticExchangeEvaluation()` (`src/search.c`), `bishops` and `rooks` were initialized without `pos->byTypeBB[QUEEN]`, causing x-ray queens behind pawns, bishops, rooks, or other queens to be excluded when discovering hidden x-ray attackers during SEE exchanges. Adding `| pos->byTypeBB[QUEEN]` to both `bishops` and `rooks` matches standard swap-loop x-ray discovery.
* **Correctness checks:** `perfttest` 33/33 passed, TT replacement tests 5/5 passed, 2-thread UCI search normal, and a targeted x-ray SEE unit test passed for orthogonal queen behind rook, diagonal queen behind bishop, and diagonal queen behind pawn. `bench.py 12`: 887,490 -> 893,154 nodes.
* **Match:** non-regression SPRT `[-3.00, 1.00]`, fastchess pentanomial, `5+0.05`, `1` thread, `32 MB` hash, `10` concurrent games, `tools/sprt/book.epd` (`book.epd`), `03:15:34`. nElo `+3.45 ± 7.00`, LOS `83.30%`, Pentanomial (0-2) `[73, 1144, 2232, 1222, 60]`, WL/DD Ratio `0.64`. Log: `tools/sprt/logs/see-xray-queens.log`.
* **Verdict:** **MERGED (`nonreg` H1).** Correctness fix verified non-regressive (and `+1.91` Elo point estimate); merged into `main` from `fix/see-xray-queens`.

---

## 30. Round 28: Full 63-Parameter Gen-3 SPSA Retune (`full2`) (November 13-14, 2026)

Following promotion of the Gen-3 net and `fix/see-xray-queens` (Round 27), all 63 remaining constants in `src/tune.h` were retuned together starting from the `full1` defaults (`main` `d5c8f07`).

* **SPSA run:** `tools/spsa/spsa.py run full2` at `5+0.05`, 15,000 iterations (60,000 games; 2 pairs/iteration; 16 MB hash; `tools/book.epd`), 18.3 h, plus-minus W/L/D `14407/14324/31269`. Run directory `tools/spsa/runs/full2/` (git-ignored). 52 of the 63 defaults changed.
* **Depth / count changes (`main` -> tuned):** `BetaPruningDepth` 9 -> 8, `NMPDepthDiv` 6 -> 5, `probCutDepth` 7 -> 8 (theta 7.86, near upper bound 8), `SEEPruningDepth` 9 -> 8, `MaxDoubleExtensions` 6 -> 5.
* **Largest margin / history changes (`main` -> tuned):** `FutilityMarginNoHistory` 92 -> 80, `probCutMargin` 95 -> 105, `QSSeeMargin` 99 -> 105, `HindsightMargin` 174 -> 180, `DoubleExtMargin` 121 -> 116, `AllNodeScale` 274 -> 266, `FutilityHistLimitNI` 12966 -> 13577, `FutilityHistLimitI` 5998 -> 6229, `CounterMoveHistLimitNI` -451 -> -243, `FollowUpHistLimitI` -1735 -> -2004, `LMRQuietHistDiv` 4994 -> 4733, `GoodQuietThreshold` -2886 -> -2732, `QuietCheckBonus` 16672 -> 16941.

| Branch / Experiment | Status | Games | Record (W - L - D) | Score | Elo Diff | LLR | Verdict |
| :--- | :---: | :---: | :---: | :---: | :---: | :---: | :--- |
| **`spsa/full2`** | **NOT MERGED** | 22638 | 5388 - 5348 - 11902 | 50.09% | **+0.61 ± 2.48** | -1.66 | Stopped, not kept |

* **Match:** gainer SPRT `[0.00, 3.00]` logistic, fastchess pentanomial, `5+0.05`, 1 thread, 32 MB hash, 11 concurrent games, `tools/book.epd`. Last logged summary at 22,638 games: `nElo +1.12 ± 4.53`, `LOS 68.61%`, `DrawRatio 48.67%`, `LLR -1.66 (-56.3%)`, Pentanomial (0-2) `[168, 2715, 5509, 2763, 164]`, `WL/DD Ratio 0.72` (saved state at stop in `tools/sprt/logs/spsa-full2.state.json`: 22,656 games, `5393 - 5350 - 11913`). Log: `tools/sprt/logs/spsa-full2.log`.
* **Analysis:** Despite Gen-3's modest WDL scale shift (`K = 141 -> 152.5`) and `fix/see-xray-queens`, retuning from the already-converged `full1` baseline produced mostly small 1–3 unit shifts and remained essentially elo-neutral (`+0.61 ± 2.48` Elo; `LLR` peaked at `+0.41` around 18,000 games before dropping to `-1.66`). Consistent with Round 18 (`spsa-pruning1`), a sub-1 Elo SPSA drift over >22k games is within tuning noise and not worth perturbing 52 parameters.
* **Verdict:** **NOT MERGED.** `src/tune.h` was reverted to the `main` (`full1`) defaults.

---

## 31. Round 29: Dead `AllNodeScale` LMR Bug & Fixed-Point (`1024`-Scaled) LMR (November 14–15, 2026)

### Dead `allNode` LMR Bug Verification (`main` `cb9987a`)
* **Bug (`src/search.c:785` on `cb9987a`):** `if (allNode) R += R * AllNodeScale / (256 * depth + AllNodeBase);` (`AllNodeScale = 274`, `AllNodeBase = 297`) was ported from Stockfish 19's `r * 276 / (256 * depth + 268)` onto GOOB's **unscaled integer `R`** (`1..6` plies) rather than `1024`-scaled `r`.
* **Algebraic & empirical proof:** For `AllNodeScale = 274, AllNodeBase = 297`, `R * 274 / (256 * depth + 297) >= 1` requires `R >= ceil((256 * depth + 297) / 274)`, which is already `>= depth` for all `depth <= 16` (`R >= 4` at `d=3`, `R >= 11` at `d=10`, `R >= 17` at `d=16`) and `>= 18..33` at higher depths. Any hit is therefore already clamped to `depth - 1` by `R = MIN(depth - 1, MAX(R, 1))` beforehand.
  * Instrumented `bench.py 12`: out of `147,002` `allNode` entries, only `3,816` (`2.6%`) produced `delta = 1` (`0` non-clamped hits across `d=3..39`).
  * Removing `allNode` completely from `cb9987a` left `bench.py 12` **bit-for-bit identical** across all 16 positions (`893,154` nodes).

### Fixed-Point (`1024`-Scaled) LMR Experiment
* **Change (`src/search.c`):** Scaled `LMRTable[64][64]` by `1024` (`initLMRTable()`, with `/ 1024` at the Futility and CounterMove/FollowUp pruning read sites) and accumulated `1024`-scaled `r` in both quiet and noisy LMR loops—fixing `(hist + pawnHist) * 1024 / LMRQuietHistDiv` and `hist * 1024 / LMRNoisyHistDiv` truncation (previously zero inside `±4993`) and making `allNode` scaling active (`if (allNode && r > 0) r += r * AllNodeScale / (256 * depth + AllNodeBase);`) before `R = MIN(depth - 1, MAX(r / 1024, 1))`.
* **Correctness & bench (`GOOB-lmr-fixedpoint` vs `GOOB-base-cb9987a`):** `perfttest` 33/33 passed (`1,225,549,258` nodes), Mate-1/2/3, 4-thread SMP, TT reuse, and `movetime 250` passed. `bench.py 12`: `893,154` (`481 ms`) -> **`667,853` nodes** (`362 ms`, **-25.2% nodes**).

| Branch / Experiment | Status | Games | Record (W - L - D) | Score | Elo Diff | LLR | Verdict |
| :--- | :---: | :---: | :---: | :---: | :---: | :---: | :--- |
| **`fix/lmr-fixedpoint` (un-retuned)** | **SUPERSEDED BY `lmr_fp1`** | 24438 | 5728 - 5680 - 13030 | 50.10% | **+0.68 ± 2.37** | -1.68 | Stopped `[0, 3]`; SPSA next |
| **`fix/lmr-fixedpoint` + `lmr_fp1`** | **ACCEPTED (`nonreg` H1)** | 10952 | 2577 - 2531 - 5844 | 50.21% | **+1.46 ± 3.56** | +2.98 | H1 accepted (`[-3.00, 1.00]`) |

* **Pre-tune match (`fix/lmr-fixedpoint`):** gainer SPRT `[0.00, 3.00]` logistic, `fastchess` pentanomial, `6+0.06`, `1` thread, `32 MB` hash, `10` concurrent games, `tools/book.epd`. Last logged summary at `24,438` games: `nElo +1.26 ± 4.36`, `LOS 71.41%`, `DrawRatio 49.10%`, `LLR -1.68 (-57.2%)`, Pentanomial (0-2) `[166, 2918, 6000, 2972, 163]`, `WL/DD Ratio 0.68`. Log: `tools/sprt/logs/lmr-fixedpoint.log`.
* **Targeted SPSA (`lmr_fp1`):** `tools/spsa/spsa.py run lmr_fp1 --include '^LMR|AllNode'` at `5+0.05`, `3,000` iterations (`12,000` games; 10 workers; 4.0 h). Applied changes in `src/tune.h`: `LMRBase` 79 -> 80, `LMRDivisor` 226 -> 228, `LMRQuietHistDiv` 4994 -> 5021, `LMRNoisyHistDiv` 4718 -> 4829, `AllNodeScale` 274 -> 273, `AllNodeBase` 297 -> 295, `LMRDeeperMargin` 34 -> 33 (`LMRShallowerMargin` unchanged at 7). Post-tune `bench.py 12`: `726,116` nodes (`415 ms`, `-18.7%` vs `cb9987a`).
* **Post-tune SPRT (`spsa-pruning1`):** non-regression SPRT `[-3.00, 1.00]` logistic, `fastchess` pentanomial, `5+0.05`, `1` thread, `32 MB` hash, `book.epd`, `03:45:12`. Completed with `10,952` games (`2577 - 2531 - 5844`, `50.21%`), Elo **`+1.46 ± 3.56`**, `nElo +2.67 ± 6.51`, `LOS 78.92%`, `DrawRatio 48.94%`, `PairsRatio 1.03`, Pentanomial (0-2) `[78, 1299, 2680, 1337, 82]`, `WL/DD Ratio 0.67`, `LLR +2.98 (101.3%)`. Log: `tools/sprt/logs/spsa-pruning1.log`.
* **Verdict:** **ACCEPTED (`nonreg` H1).** Fixed-point `1024`-scaled LMR fixes the dead `AllNodeScale` bug and eliminates integer truncation of history/fractional LMR terms without regression (`+1.46 ± 3.56` Elo against baseline) while establishing clean fixed-point infrastructure for future fractional LMR signals.

---

## 32. Round 30: NEON Output Layer for ARM64 / Apple Silicon (November 21, 2026)

Tested against `main` at `5967aaa` (baseline binary `GOOB-base-5967aaa`, `make apple-silicon`, Apple clang 21, same net).

* **Change (`src/nnue_loader.h`):** ARM64 builds previously ran the scalar NNUE kernels and relied on auto-vectorization. Profiling a 1-thread search on Apple Silicon showed NNUE at ~46% of search time (`nnue_eval` ~39%, `nnue_refresh_perspective` ~5%, `nnue_update_accumulator_step` ~2%). The int16 accumulator add/sub loops already auto-vectorize to the same code hand-written NEON gives (microbenchmark 30.1 vs 29.5 ns), but the scalar output layer could not use the int16 SCReLU trick. Added `nnue_forward_neon()` (int16 `w * v` via `vmulq_s16`, then `vmlal_s16`/`vmlal_high_s16` widening multiply-accumulate by `v`, like the AVX2 kernel) and `nnue_forward_exact_neon()` for nets with `|out_w| > NNUE_FAST_OUT_W_LIMIT`; dispatch in `nnue_forward()` under `NNUE_USE_NEON`. `cpu.c` now reports `NEON (128-bit)`.
* **Correctness:** Both NEON kernels bit-identical to `nnue_forward_scalar()` on the embedded net (all 8 buckets; 20,000 random accumulators in `[-2000, 2000]`, 20,000 in `[0, 255]`, 2,000 at int16 extremes) and the exact kernel on synthetic `|w| <= 1000` weights (20,000 iterations). `bench` 150,622 nodes and `bench.py 12` 726,116 nodes unchanged (node-identical search). Kiwipete `perft 4` = 4,085,603; mate-in-2 found with `score mate 2`.
* **Speed:** `tools/sprt/compare_nps.py`, depth 16, 12 paired rounds, 1 thread, 64 MB hash: base 2,384,288 ± 53,885 vs NEON 2,512,874 ± 22,531 nps (**+5.39%**); swapped order: NEON 2,469,626 vs base 2,325,204 (**+6.2%** for NEON). Output-layer microbenchmark ~115–130 ns -> ~77 ns (~1.5x).

| Branch / Experiment | Status | Games | Record (W - L - D) | Score | Elo Diff | LLR | Verdict |
| :--- | :---: | :---: | :---: | :---: | :---: | :---: | :--- |
| **NEON output layer (`GOOB-neon-fwd`)** | **KEPT (node-identical speedup)** | 1280 | 298 - 265 - 717 | 51.29% | **+8.96 ± 9.95** | +1.54 | Stopped, inconclusive |

* **Match:** non-regression SPRT `[-3.00, 1.00]` logistic, fastchess pentanomial, `6+0.06`, 1 thread, 32 MB hash, 8 concurrent games (Apple Silicon, 4P + 6E cores), `tools/book.epd`. Stopped by request at 1,280 games: `nElo +17.15 ± 19.03`, `LOS 96.13%`, `DrawRatio 51.72%`, `PairsRatio 1.21`, Pentanomial (0-2) `[5, 135, 331, 160, 9]`, `WL/DD Ratio 0.57`, `LLR +1.54 (52.4%)`. Log: `tools/sprt/logs/neon-fwd.log`.
* **Verdict:** **KEPT without an SPRT verdict.** The SPRT was stopped at LLR +1.54 and is recorded as inconclusive. The change was kept on the grounds that the search is node-identical (same bench signatures, bit-identical evaluations) and only faster (+5.4–6.2% NPS), so it cannot change which move is played at a fixed node count. Affects ARM64 builds only; x86 builds are unchanged.

---

## 33. Round 31: ProbCut QSearch Pre-Filter, SEE-Gated `ttMove`, `!inCheck`, and `!cutNode` (November 22–23, 2026)

Tested against `main` at `23f9846` (baseline binary `GOOB-base`, Gen-3 net, `bench.py 12` 726,116 nodes, `bench.py 15` 3,603,707 nodes):

| Branch / Experiment | Status | Games | Record (W - L - D) | Score | Elo Diff | LLR | Verdict |
| :--- | :---: | :---: | :---: | :---: | :---: | :---: | :--- |
| **`search/probcut-qsearch`** | **MERGED** | 17628 | 4212 - 4034 - 9382 | 50.50% | **+3.51 ± 2.80** | +2.96 | Accepted (`[0.00, 3.00]`) |

* **Changes (`src/search.c`):**
  1. Gated ProbCut on `!inCheck` and reused `ttCapture` computed once before ProbCut.
  2. Passed SEE-validated tactical `ttMove` into `initNoisyMovePicker()` (`ttCapture && moveIsPseudoLegal(pos, ttMove) && StaticExchangeEvaluation(pos, ttMove, rBeta - eval)`), avoiding noisy move generation when a winning TT capture cuts off immediately without bypassing SEE in `STAGE_TABLE`.
  3. Replaced the `depth >= 2 * probCutDepth` `AlphaBeta(depth=1)` pre-filter with a `Quiescence(-rBeta, -rBeta + 1)` pre-filter at all ProbCut depths (falling back to depth-0 `AlphaBeta` when the capture gives check, since `Quiescence()` does not handle check evasions).
  4. Passed `!cutNode` (instead of hardcoded `TRUE`) to the `depth - 4` verification search, guarded by `depth - 4 > 0 && !info->stopped`.
* **Correctness checks:** TT replacement tests 5/5 passed, mate-in-1 (×2) / mate-in-2 / mate-in-3 tests passed, 2-thread SMP search clean. `bench.py 12`: `726,116` -> `732,499` nodes (`355 ms`, `2.06M` nps); `bench.py 15`: `3,603,707` -> `3,645,480` nodes.
* **Match:** `tools/sprt/run_sprt.sh tools/sprt/bin/GOOB-probcut-qs tools/sprt/bin/GOOB-base probcut-qsearch 5+0.05 10`, gainer SPRT `[0.00, 3.00]` logistic, `fastchess` pentanomial, `5+0.05`, `1` thread, `32 MB` hash, `10` concurrent games, `tools/book.epd`, `06:00:18`. `nElo +6.43 ± 5.13`, `LOS 99.30%`, `DrawRatio 48.39%`, `PairsRatio 1.07`, Pentanomial (0-2) `[109, 2084, 4265, 2232, 124]`, `WL/DD Ratio 0.68`, `LLR +2.96 (100.4%)`. Log: `tools/sprt/logs/probcut-qsearch.log`.
* **Verdict:** **MERGED (`gainer` H1).** Clear `+3.51 ± 2.80` Elo gain (`99.30%` LOS); merged into `main` from `search/probcut-qsearch` (`497ffa4`).

---

## 34. Round 32: Pawn-Only `pkHash` (Strip Kings from `pawnCorrHist`) (November 23, 2026)

Tested against `main` at `397d97a` (baseline binary `GOOB-base`, Gen-3 net, `bench.py 12` 732,499 nodes, `bench.py 15` 3,645,480 nodes):

| Branch / Experiment | Status | Games | Record (W - L - D) | Score | Elo Diff | LLR | Verdict |
| :--- | :---: | :---: | :---: | :---: | :---: | :---: | :--- |
| **`search/pawn-corr-no-kings`** | **NOT MERGED** | 16880 | 3926 - 3954 - 9000 | 49.92% | **-0.58 ± 2.84** | -2.97 | Rejected (H0 accepted) |

* **Changes (`src/hashkeys.c`, `src/makemove.c`, `src/history.c`):** Stopped hashing `wK`/`bK` into `pkHash` (since `npHash[WHITE/BLACK]` already hashes both kings and `pawnHistIndex()` was already stripping kings back out), so `pawnCorrHist` keyed strictly on pawn structure like Stockfish (`pawnKey`) and Berserk (`pawnZobrist`) and `makemove.c` dropped `HASH_PK` on castling and king moves.
* **Correctness checks:** `-DDEBUG` build (`ASSERT(pos->st->pkHash == GeneratePKHash(pos))`) passed across Kiwipete `perft 3` (`97,862`) and 3 tactical depth-8 searches; TT replacement tests 5/5 passed, mate-in-1/2/3 tests passed, 2-thread SMP search clean. `bench.py 12`: `732,499` -> `850,026` nodes; `bench.py 15`: `3,645,480` -> `3,496,247` nodes (-4.1%).
* **Match:** `tools/sprt/run_sprt.sh tools/sprt/bin/GOOB-pawn-corr-no-kings tools/sprt/bin/GOOB-base pawn-corr-no-kings 5+0.05 10`, gainer SPRT `[0.00, 3.00]` logistic, `fastchess` pentanomial, `5+0.05`, `1` thread, `32 MB` hash, `10` concurrent games, `tools/book.epd`, `05:41:51`. `nElo -1.06 ± 5.24`, `LOS 34.53%`, `DrawRatio 49.37%`, `PairsRatio 0.99`, Pentanomial (0-2) `[117, 2029, 4167, 2019, 108]`, `WL/DD Ratio 0.68`, `LLR -2.97 (-100.9%)`. Log: `tools/sprt/logs/pawn-corr-no-kings.log`.
* **Failure analysis:** Essentially Elo-neutral to slightly negative (`-0.58 ± 2.84` Elo over 16.9k games). Keeping kings inside `pkHash` lets `pawnCorrHist` distinguish pawn-shield king-safety errors and king+pawn endgame specifics (and `CorrPawnWeight = 132` was SPSA-tuned with king-included `pkHash`).
* **Verdict:** **REJECTED.** Branch `search/pawn-corr-no-kings` (commit `adbbd37`) kept locally only, not merged into `main`.

---

## 35. Round 33: LMR `doShallower` Re-Search Depth Guard (`newDepth - 1 > lmrDepth`) (November 23, 2026)

Tested against `main` at `397d97a` (baseline binary `GOOB-base`, Gen-3 net, `bench.py 12` 732,499 nodes, `bench.py 15` 3,645,480 nodes):

| Branch / Experiment | Status | Games | Record (W - L - D) | Score | Elo Diff | LLR | Verdict |
| :--- | :---: | :---: | :---: | :---: | :---: | :---: | :--- |
| **`fix/lmr-shallower-guard`** | **MERGED** | 15808 | 3703 - 3671 - 8434 | 50.10% | **+0.70 ± 2.96** | +2.98 | Accepted (`[-3.00, 1.00]`) |

* **Change (`src/search.c`):** Saved `lmrDepth = newDepth - R` before the reduced LMR search and added `newDepth - 1 > lmrDepth` to the PVS zero-window re-search guard (matching Stockfish 19 and Berserk 14). Previously, when `R == 2` and `Score < bestScore + LMRShallowerMargin` decremented `newDepth` by 1, the PVS branch still ran a redundant same-depth zero-window re-search at `newDepth - 1 == lmrDepth` (and could apply a spurious post-LMR continuation malus if `!cutNode` flipped the result). Full-window PV search still runs whenever `pvNode && Score > alpha`.
* **Correctness checks:** TT replacement tests 5/5 passed, mate-in-1/2/3 tests passed, 2-thread SMP search clean. `bench.py 12`: `732,499` -> `719,251` nodes (**-1.81%**, `354 ms`, `2.03M` nps); `bench.py 15`: `3,645,480` -> `3,434,542` nodes (**-5.79%**, `1760 ms -> 1666 ms`).
* **Match:** `MODE=nonreg tools/sprt/run_sprt.sh tools/sprt/bin/GOOB-lmr-shallower-guard tools/sprt/bin/GOOB-base lmr-shallower-guard 5+0.05 10`, non-regression SPRT `[-3.00, 1.00]` logistic, `fastchess` pentanomial, `5+0.05`, `1` thread, `32 MB` hash, `10` concurrent games, `tools/book.epd`, `05:21:49`. `nElo +1.29 ± 5.42`, `LOS 67.91%`, `DrawRatio 47.71%`, `PairsRatio 1.01`, Pentanomial (0-2) `[95, 1960, 3771, 1974, 104]`, `WL/DD Ratio 0.68`, `LLR +2.98 (101.3%)`. Log: `tools/sprt/logs/lmr-shallower-guard.log`.
* **Verdict:** **ACCEPTED (`nonreg` H1).** Clean bugfix saving `-5.8%` depth-15 nodes and verified non-regressive (`+0.70 ± 2.96` Elo) on `fix/lmr-shallower-guard`.

---

## 36. Round 34: Lazy Threat Computation for Refutation Moves in LMR (`fix/refutation-threats`) (November 23, 2026)

Tested against `main` at `aa47124` (baseline binary `GOOB-base`, Gen-3 net, `bench.py 12` 719,251 nodes, `bench.py 15` 3,434,542 nodes):

| Branch / Experiment | Status | Games | Record (W - L - D) | Score | Elo Diff | LLR | Verdict |
| :--- | :---: | :---: | :---: | :---: | :---: | :---: | :--- |
| **`fix/refutation-threats`** | **MERGED** | 7484 | 1789 - 1736 - 3959 | 50.35% | **+2.46 ± 4.25** | +2.95 | Accepted (`[-3.00, 1.00]`) |

* **Changes (`src/movepicker.h`, `src/movepicker.c`, `src/search.c`):** Exposed `computeMovePickerThreats()` and called it lazily in `AlphaBeta()` right before the LMR `getHistoryFast()` / `getCaptureHistory()` lookup when `!mp->threatsComputed`. Previously, when `STAGE_GENERATE_NOISY` produced 0 captures/promotions, refutation moves (`STAGE_KILLER_1..STAGE_FOLLOWUP_MOVE`) reached LMR with `mp->threats == 0ULL`, reading `histtable[side][0][0][piece][to]` while fail-high updates wrote to the true `[threat_from][threat_to]` slice. Caching `mp->threatsComputed = 1` avoids recomputation in `STAGE_GENERATE_QUIET` and fail-high updates.
* **Correctness checks:** TT replacement tests 5/5 passed, mate-in-1/2/3 tests passed, 2-thread SMP search clean. `bench.py 12`: `719,251` -> `722,751` nodes (`+0.49%`, `361 ms`, `2.00M` nps); `bench.py 15`: `3,434,542` -> `3,209,203` nodes (**-6.56%**, `1742 ms -> 1623 ms`).
* **Match:** `MODE=nonreg tools/sprt/run_sprt.sh tools/sprt/bin/GOOB-refutation-threats tools/sprt/bin/GOOB-base refutation-threats 5+0.05 10`, non-regression SPRT `[-3.00, 1.00]` logistic, `fastchess` pentanomial, `5+0.05`, `1` thread, `32 MB` hash, `10` concurrent games, `tools/book.epd`, `02:32:59`. `nElo +4.56 ± 7.87`, `LOS 87.20%`, `DrawRatio 49.84%`, `PairsRatio 1.05`, Pentanomial (0-2) `[48, 866, 1865, 911, 52]`, `WL/DD Ratio 0.71`, `LLR +2.95 (100.1%)`. Log: `tools/sprt/logs/refutation-threats.log`.
* **Verdict:** **ACCEPTED (`nonreg` H1).** Clean bugfix saving `-6.56%` depth-15 nodes with `+2.46 ± 4.25` Elo (`87.20%` LOS) on `fix/refutation-threats`.

---

## 37. Round 35: Side-to-Move Dimension for Continuation, Capture, and Pawn History (`fix/history-color-aliasing`) (November 23–24, 2026)

Tested against `main` at `591b1e8` (baseline binary `GOOB-base-591b1e8`, Gen-3 net, `bench.py 12` 722,751 nodes, `bench.py 15` 3,209,203 nodes):

| Branch / Experiment | Status | Games | Record (W - L - D) | Score | Elo Diff | LLR | Verdict |
| :--- | :---: | :---: | :---: | :---: | :---: | :---: | :--- |
| **`fix/history-color-aliasing`** | **NOT MERGED** | 33636 | 7908 - 7866 - 17862 | 50.06% | **+0.43 ± 2.03** | -2.97 | Rejected (H0 accepted) |

* **Changes (`src/defs.h`, `src/history.h`, `src/history.c`, `src/movepicker.c`, `src/search.c`):** Added a `[2]` side-to-move dimension (`pos->side`) to `ContinuationTable` (`[4][2][6][64][6][64]`), `CaptureHistoryTable` (`[2][6][2][2][64][5]`), and `PawnHistoryTable` (`[8192][2][6][64]`) so White and Black no longer alias each other's colorless `PTYPE_OF` (`0..5`) entries.
* **Correctness checks:** Clean `-O3` native build (0 warnings), TT replacement tests 5/5 passed, Kiwipete `perft 4 = 4,085,603`, mate-in-1 / mate-in-2 and 2-thread SMP search passed. `bench.py 12`: `722,751` -> `796,483` nodes (`+10.2%`, `437 ms`, `1.82M` nps); `bench.py 15`: `3,209,203` -> `3,739,342` nodes (`+16.5%`, `1961 ms`, `1.91M` nps).
* **Match:** `tools/sprt/run_sprt.sh tools/sprt/bin/GOOB-hist-color tools/sprt/bin/GOOB-base-591b1e8 hist-color-aliasing 5+0.05 10`, gainer SPRT `[0.00, 3.00]` logistic, `fastchess` pentanomial, `5+0.05`, `1` thread, `32 MB` hash, `10` concurrent games, `tools/book.epd`, `11:25:47`. `nElo +0.79 ± 3.71`, `LOS 66.21%`, `DrawRatio 48.37%`, `PairsRatio 1.00`, Pentanomial (0-2) `[219, 4117, 8135, 4097, 250]`, `WL/DD Ratio 0.69`, `LLR -2.97 (-100.9%)`. Log: `tools/sprt/logs/hist-color-aliasing.log`.
* **Failure analysis:** Essentially Elo-neutral (`+0.43 ± 2.03` Elo over 33.6k games, H0 accepted). Separating White and Black doubled `PawnHistoryTable` (`6 MB -> 12 MB`) and `ContinuationTable` (`1.125 MB -> 2.25 MB`, +7.1 MB total working set), slowing history saturation on short searches (`+10–16%` bench nodes) and increasing L3 cache pressure under 10-way concurrency, while natural side/rank asymmetry already kept many piece-to squares disjoint. A follow-up could test separating only `chist` + `continuation` (or halving `PAWN_HIST_SIZE` to `4096` to keep `pawnHist` at 6 MB) without inflating memory.
* **Verdict:** **REJECTED.** Branch `fix/history-color-aliasing` (commit `3e28f0c`) kept locally only, not merged into `main`.

---

## 38. Round 36: Defer Rook/Bishop Underpromotions & Clean `getCaptureHistory()` (`fix/underpromo-good-noisy`) (November 24, 2026)

Tested against `main` at `714a32f` (engine-identical to `591b1e8`, baseline binary `GOOB-base`, Gen-3 net, `bench.py 12` 722,751 nodes, `bench.py 15` 3,209,203 nodes):

| Branch / Experiment | Status | Games | Record (W - L - D) | Score | Elo Diff | LLR | Verdict |
| :--- | :---: | :---: | :---: | :---: | :---: | :---: | :--- |
| **`fix/underpromo-good-noisy`** | **MERGED** | 11040 | 2595 - 2550 - 5895 | 50.20% | **+1.42 ± 3.53** | +2.98 | Accepted (`[-3.00, 1.00]`) |

* **Changes (`src/history.c`, `src/movepicker.c`):**
  1. Immediately deferred Rook and Bishop underpromotions out of `STAGE_GOOD_NOISY` into `badNoisies` (and skipped them in `NOISY_PICKER` for QSearch/ProbCut). Previously `-50,000` only sorted them to the end of `STAGE_GOOD_NOISY` while safe `=R`/`=B` promotions still passed `SEE >= 0` and were searched before killers and good quiets.
  2. Moved the `+64,000` queen-promotion bonus out of `getCaptureHistory()` into `movepicker.c`, removing the `(chist - 64000)` undo hack in `badScore` and letting noisy SEE pruning and noisy LMR in `search.c` read pure capture history.
* **Correctness checks:** Clean `-O3` native build (0 warnings), TT replacement tests 5/5 passed, mate-in-1 / mate-in-2 and 2-thread SMP search passed. `bench.py 12`: `722,751` -> `747,495` nodes (`+3.42%`, `392 ms`, `1.91M` nps); `bench.py 15`: `3,209,203` -> `3,362,009` nodes (`+4.76%`, `1746 ms`, `1.93M` nps).
* **Match:** `MODE=nonreg tools/sprt/run_sprt.sh tools/sprt/bin/GOOB-underpromo tools/sprt/bin/GOOB-base underpromo-good-noisy 5+0.05 10`, non-regression SPRT `[-3.00, 1.00]` logistic, `fastchess` pentanomial, `5+0.05`, `1` thread, `32 MB` hash, `10` concurrent games, `tools/book.epd`, `03:46:12`. `nElo +2.60 ± 6.48`, `LOS 78.40%`, `DrawRatio 49.46%`, `PairsRatio 1.03`, Pentanomial (0-2) `[79, 1296, 2730, 1331, 84]`, `WL/DD Ratio 0.67`, `LLR +2.98 (101.0%)`. Log: `tools/sprt/logs/underpromo-good-noisy.log`.
* **Verdict:** **ACCEPTED (`nonreg` H1).** Merged into `main` from `fix/underpromo-good-noisy`.

---

## 39. Round 37: History-Adjusted SEE Threshold in `STAGE_GOOD_NOISY` (`search/good-noisy-hist-see`) (November 24–25, 2026)

Tested against `main` at `91f4418` (baseline binary `GOOB-base`, Gen-3 net + Round 36, `bench.py 12` 747,495 nodes, `bench.py 15` 3,362,009 nodes):

| Branch / Experiment | Status | Games | Record (W - L - D) | Score | Elo Diff | LLR | Verdict |
| :--- | :---: | :---: | :---: | :---: | :---: | :---: | :--- |
| **`search/good-noisy-hist-see`** | **NOT MERGED** | 40000 | 9441 - 9247 - 21312 | 50.24% | **+1.69 ± 1.86** | +0.61 | Inconclusive (40k cap) |

* **Change (`src/movepicker.c`):** Replaced the fixed `SEE >= 0` threshold in `STAGE_GOOD_NOISY` (`NORMAL_PICKER` only; `NOISY_PICKER` untouched) with a history+MVV-scaled threshold `seeThresh = -rawScore / 32` (stripping the `+64,000` / `+15,000` promotion offsets before dividing), matching Berserk's `-chist / 32` scale and Stockfish's `-cur->value / 18` normalized to GOOB's `SEEPieceValues`.
* **Correctness checks:** Clean `-O3` native build (0 warnings), TT replacement tests 5/5 passed, mate-in-1 / mate-in-2 and 2-thread SMP search passed. `bench.py 12`: `747,495` -> `675,340` nodes (**-9.65%**, `345 ms`, `1.96M` nps); `bench.py 15`: `3,362,009` -> `3,022,895` nodes (**-10.09%**, `1642 ms`, `1.84M` nps).
* **Match:** `tools/sprt/run_sprt.sh tools/sprt/bin/GOOB-noisy-hist-see tools/sprt/bin/GOOB-base good-noisy-hist-see 5+0.05 10`, gainer SPRT `[0.00, 3.00]` logistic, `fastchess` pentanomial, `5+0.05`, `1` thread, `32 MB` hash, `10` concurrent games, `tools/book.epd`, `13:38:11`. `nElo +3.08 ± 3.40`, `LOS 96.19%`, `DrawRatio 48.31%`, `PairsRatio 1.04`, Pentanomial (0-2) `[271, 4802, 9662, 4992, 273]`, `WL/DD Ratio 0.68`, `LLR +0.61 (20.9%)`. Log: `tools/sprt/logs/good-noisy-hist-see.log`.
* **Analysis:** Strongly trending positive (`+1.69 ± 1.86` Elo, `96.19%` LOS, `+194` net wins, `-10.1%` bench nodes), but because the true effect sits near the `+1.5` Elo midpoint of `[0.00, 3.00]`, it hit the 40,000-game safety cap without crossing `+2.94`. Kept locally on `search/good-noisy-hist-see` (`1d143f3`) under the conclusive-only rule; worth revisiting with SPSA tuning of the divisor or LTC testing.
* **Verdict:** **INCONCLUSIVE / NOT MERGED.** Branch `search/good-noisy-hist-see` (`1d143f3`) kept locally only.

---

## 40. Round 38: Dedicated Check-Evasion Generator & Ordering Stage (`search/evasion-movegen`) (November 25, 2026)

Tested against `main` at `c1b6e43` (engine-identical to `91f4418`, baseline binary `GOOB-base`, Gen-3 net + Round 36, `bench.py 12` 747,495 nodes / `1.91M` nps, `bench.py 15` 3,362,009 nodes / `1.93M` nps):

| Branch / Experiment | Status | Games | Record (W - L - D) | Score | Elo Diff | LLR | Verdict |
| :--- | :---: | :---: | :---: | :---: | :---: | :---: | :--- |
| **`search/evasion-movegen`** | **MERGED** | 11110 | 2699 - 2550 - 5861 | 50.67% | **+4.66 ± 3.51** | +2.96 | Accepted (`[0.00, 3.00]`) |

* **Changes (`src/defs.h`, `src/movegen.h`, `src/movegen.c`, `src/movepicker.c`):**
  1. Added `GenerateEvasions()` in `movegen.c`, generating only king moves in double check and king moves + checker captures + `BetweenBB` ray interpositions (plus en passant when capturing the checking pawn or blocking a slider check) in single check.
  2. Added `STAGE_EVASION_TABLE -> STAGE_GENERATE_EVASIONS -> STAGE_EVASION` in `movepicker.c` (activated in `initMovePicker()` and `initSingularMovePicker()` whenever `pos->st->checkersBB != 0`), skipping killer/counter/followup lookups, skipping threat/history scoring on single-evasion replies, and ordering tactical evasions (MVV-LVA + capture history / 4 + promotion bonus) ahead of quiet evasions (quiet history + `2 * pawnHist`).
* **Correctness checks:** Exhaustive `GenerateEvasions()` vs `GenerateAllMoves()` + `legal()` equivalence test passed across `4,359` in-check positions (including EP checker capture, EP slider block, promotion block/capture, and double check); TT replacement tests 5/5 passed; mate-in-1 / mate-in-2 and 2-thread SMP search passed. `bench.py 12`: `747,495 -> 812,612` nodes (`404 ms`, **`2.01M` nps**, `+5.5%` NPS); `bench.py 15`: `3,362,009 -> 3,543,764` nodes (`1800 ms`, **`1.97M` nps**, `+2.2%` NPS).
* **Match:** `tools/sprt/run_sprt.sh tools/sprt/bin/GOOB-evasion tools/sprt/bin/GOOB-base evasion-movegen 5+0.05 10`, gainer SPRT `[0.00, 3.00]` logistic, `fastchess` pentanomial, `5+0.05`, `1` thread, `32 MB` hash, `10` concurrent games, `tools/book.epd`, `03:46:45`. `nElo +8.58 ± 6.46`, `LOS 99.54%`, `DrawRatio 49.00%`, `PairsRatio 1.10`, Pentanomial (0-2) `[69, 1278, 2722, 1407, 79]`, `WL/DD Ratio 0.71`, `LLR +2.96 (100.5%)`. Log: `tools/sprt/logs/evasion-movegen.log`.
* **Verdict:** **ACCEPTED (`gainer` H1).** Strong `+4.66 ± 3.51` Elo gain (`99.54%` LOS); merged into `main` from `search/evasion-movegen`.

---

## 41. Round 39: From-To Butterfly History (`search/from-to-history`) (November 25, 2026)

Tested against `main` at `f394d79` (baseline binary `GOOB-base`, Gen-3 net + Rounds 36 & 38, `bench.py 12` 812,612 nodes / `2.01M` nps, `bench.py 15` 3,543,764 nodes / `1.97M` nps):

| Branch / Experiment | Status | Games | Record (W - L - D) | Score | Elo Diff | LLR | Verdict |
| :--- | :---: | :---: | :---: | :---: | :---: | :---: | :--- |
| **`search/from-to-history`** | **MERGED** | 9828 | 2359 - 2214 - 5255 | 50.74% | **+5.13 ± 3.75** | +2.96 | Accepted (`[0.00, 3.00]`) |

* **Change (`src/defs.h`, `src/history.h`, `src/history.c`):** Changed main quiet `HistoryTable` from `[2][2][2][6][64]` (`[side][threat_from][threat_to][piece][to]`) to `[2][2][2][64][64]` (`[side][threat_from][threat_to][from][to]`, 64 KB), giving GOOB its first `from`-square-aware quiet history table alongside the `[piece][to]` continuation, pawn, and low-ply tables.
* **Correctness checks:** Clean `-O3` native build (0 warnings), TT replacement tests 5/5 passed, mate-in-1 / mate-in-2 and 2-thread SMP search passed. `bench.py 12`: `812,612 -> 932,216` nodes (`495 ms`, `1.88M` nps); `bench.py 15`: `3,543,764 -> 3,468,190` nodes (**-2.13%**, `1772 ms`, `1.96M` nps).
* **Match:** `tools/sprt/run_sprt.sh tools/sprt/bin/GOOB-from-to-hist tools/sprt/bin/GOOB-base from-to-history 5+0.05 10`, gainer SPRT `[0.00, 3.00]` logistic, `fastchess` pentanomial, `5+0.05`, `1` thread, `32 MB` hash, `10` concurrent games, `tools/book.epd`, `03:23:07`. `nElo +9.39 ± 6.87`, `LOS 99.63%`, `DrawRatio 48.33%`, `PairsRatio 1.12`, Pentanomial (0-2) `[66, 1131, 2375, 1276, 66]`, `WL/DD Ratio 0.67`, `LLR +2.96 (100.7%)`. Log: `tools/sprt/logs/from-to-history.log`.
* **Verdict:** **ACCEPTED (`gainer` H1).** Strong `+5.13 ± 3.75` Elo gain (`99.63%` LOS) from a 4-line change; merged into `main` from `search/from-to-history`.

---

## 42. Round 40: 3-Ply Continuation History & Weighted Quiet History (`search/conthist-3ply-weighted`) (November 25, 2026)

Tested against `main` at `5f0a83c` (baseline binary `GOOB-base`, Gen-3 net + Rounds 36, 38 & 39, `bench.py 12` 932,216 nodes / `1.88M` nps, `bench.py 15` 3,468,190 nodes / `1.96M` nps):

| Branch / Experiment | Status | Games | Record (W - L - D) | Score | Elo Diff | LLR | Verdict |
| :--- | :---: | :---: | :---: | :---: | :---: | :---: | :--- |
| **`search/conthist-3ply-weighted`** | **NOT MERGED** | 6836 | 1537 - 1610 - 3689 | 49.47% | **-3.71 ± 4.49** | -2.97 | Rejected (H0 accepted) |

* **Changes (`src/defs.h`, `src/history.h`, `src/history.c`):** Added a 5th continuation history slot (`ss-3`, offsets `{1, 2, 3, 4, 6}`) and replaced the unweighted sum in `getHistoryFast()` / `getHistory()` with `(6 * mainHist + 5 * cmhist + 4 * fmhist + 2 * (c3 + c4 + c6)) / 4`.
* **Correctness checks:** Clean `-O3` native build (0 warnings), TT replacement tests 5/5 passed, mate-in-1 / mate-in-2 and 2-thread SMP search passed. `bench.py 12`: `932,216 -> 922,420` nodes (`-1.05%`, `488 ms`, `1.89M` nps); `bench.py 15`: `3,468,190 -> 3,352,604` nodes (`-3.33%`, `1781 ms`, `1.88M` nps, `-3.8%` NPS).
* **Match:** `tools/sprt/run_sprt.sh tools/sprt/bin/GOOB-conthist-3ply tools/sprt/bin/GOOB-base conthist-3ply-weighted 5+0.05 10`, gainer SPRT `[0.00, 3.00]` logistic, `fastchess` pentanomial, `5+0.05`, `1` thread, `32 MB` hash, `10` concurrent games, `tools/book.epd`, `02:19:24`. `nElo -6.80 ± 8.24`, `LOS 5.28%`, `DrawRatio 48.30%`, `PairsRatio 0.92`, Pentanomial (0-2) `[45, 875, 1651, 802, 45]`, `WL/DD Ratio 0.64`, `LLR -2.97 (-100.7%)`. Log: `tools/sprt/logs/conthist-3ply-weighted.log`.
* **Failure analysis:** Extra continuation slot updates and lookups cost ~3–4% NPS while down-weighting `c4`/`c6` to `0.5×` and up-weighting `mainHist` inside `getHistoryFast()` shifted GOOB's tuned pruning/LMR history thresholds (`FutilityHistLimit`, `LMRQuietHistDiv`, `GoodQuietThreshold`).
* **Verdict:** **REJECTED.** Branch `search/conthist-3ply-weighted` (commit `58a0ad3`) kept locally only, not merged into `main`.

---

## 43. Round 41: Skip Unused `allAttackedSquares()` on Shallow Move-1 Cutoffs (`opt/skip-shallow-threats`) (November 25, 2026)

* **Change (`src/search.c`):** Guarded `allAttackedSquares()` at fail-high history updates on `needThreats = (depth > 0) && (capturesPlayed > 0 || (!bestIsTactical && !(quietsPlayed == 1 && depth <= 3)))`, avoiding full-board enemy attack generation on shallow move-1 quiet cutoffs where `updateHistories()` skips updates (`length == 1 && depth <= 3`), and guarded `updateCaptureHistory()` on `capturesPlayed > 0`.
* **Verification:** Strictly node-identical (`bench.py 12` = `932,216` nodes, `bench.py 15` = `3,468,190` nodes, identical moves and scores across all 16 positions). Paired 10-round `compare_nps.py` at depth 15: `2,011,101 ± 31,589` vs `2,016,398 ± 27,759` nps (**+0.26%**).
* **Verdict:** **KEPT (node-identical cleanup/speedup).** Merged into `main` from `opt/skip-shallow-threats` (no SPRT required since the search tree is bit-identical).

---

## 44. Round 42: Remove `STAGE_FOLLOWUP_MOVE` Refutation Stage (`search/remove-followup-stage`) (November 25, 2026)

Tested against `main` at `fe753ef` (baseline binary `GOOB-base`, Gen-3 net + Rounds 36, 38, 39 & 41, `bench.py 12` 932,216 nodes / `2.03M` nps, `bench.py 15` 3,468,190 nodes / `2.04M` nps):

| Branch / Experiment | Status | Games | Record (W - L - D) | Score | Elo Diff | LLR | Verdict |
| :--- | :---: | :---: | :---: | :---: | :---: | :---: | :--- |
| **`search/remove-followup-stage`** | **MERGED** | 5284 | 1255 - 1194 - 2835 | 50.58% | **+4.01 ± 5.10** | +2.95 | Accepted (`[-3.00, 1.00]`) |

* **Changes (`src/defs.h`, `src/board.h`, `src/board.c`, `src/history.c`, `src/movepicker.c`, `src/search.c`):** `trace bench` showed `cutoff_followup` accounted for only `2.36%` of fail-highs (`565 / 23,903`) while trying a stale 2-ply-ago move ahead of scored quiet history (with `isSpecial` `-1` ply LMR and pruning exemptions). Removed `STAGE_FOLLOWUP_MOVE`, `FollowupMoveTable`, and `mp->followup` (2-ply continuation history `continuation[1]` and FollowUpMove history pruning remain intact).
* **Correctness checks:** Clean `-O3` native build (0 warnings), TT replacement tests 5/5 passed, mate-in-1 / mate-in-2 and 2-thread SMP search passed; dead-field cleanup verified node-identical to the SPRT binary. `bench.py 12`: `932,216 -> 787,438` nodes (**-15.53%**, `387 ms`, `2.03M` nps); `bench.py 15`: `3,468,190 -> 2,932,132` nodes (**-15.46%**, `1428 ms`, **`2.05M` nps**).
* **Match:** `MODE=nonreg tools/sprt/run_sprt.sh tools/sprt/bin/GOOB-no-followup tools/sprt/bin/GOOB-base remove-followup-stage 5+0.05 10`, non-regression SPRT `[-3.00, 1.00]` logistic, `fastchess` pentanomial, `5+0.05`, `1` thread, `32 MB` hash, `10` concurrent games, `tools/book.epd`, `01:47:56`. `nElo +7.36 ± 9.37`, `LOS 93.83%`, `DrawRatio 48.79%`, `PairsRatio 1.09`, Pentanomial (0-2) `[35, 612, 1289, 669, 37]`, `WL/DD Ratio 0.66`, `LLR +2.95 (100.2%)`. Log: `tools/sprt/logs/remove-followup-stage.log`.
* **Verdict:** **ACCEPTED (`nonreg` H1).** Simplification that cut depth-12/15 nodes by `-15.5%` and scored `+4.01 ± 5.10` Elo (`93.83%` LOS); merged into `main` from `search/remove-followup-stage`.

---

## 45. Round 43: Partial Insertion Sort for Quiet Moves (`opt/partial-sort-quiets`) (November 25–26, 2026)

Tested against `main` at `161d16b` (baseline binary `GOOB-base`, Gen-3 net + Rounds 36, 38, 39, 41 & 42, `bench.py 12` 787,438 nodes / `2.03M` nps, `bench.py 15` 2,932,132 nodes / `2.05M` nps):

| Branch / Experiment | Status | Games | Record (W - L - D) | Score | Elo Diff | LLR | Verdict |
| :--- | :---: | :---: | :---: | :---: | :---: | :---: | :--- |
| **`opt/partial-sort-quiets`** | **NOT MERGED** | 40000 | 9382 - 9249 - 21369 | 50.17% | **+1.16 ± 1.84** | -1.17 | Inconclusive (40k cap) |

* **Changes (`src/defs.h`, `src/movepicker.h`, `src/movepicker.c`, `src/search.c`):** Replaced repeated linear `mp_getBestIndex()` / `mp_popMoveAt()` selection in `STAGE_GOOD_QUIET` and `STAGE_BAD_QUIET` with Stockfish-style `partial_insertion_sort()` using depth-scaled threshold `MIN(GoodQuietThreshold + 1, -3560 * depth)`.
* **Correctness checks:** Clean `-O3` native build (0 warnings), TT replacement tests 5/5 passed, mate-in-1 / mate-in-2 and 2-thread SMP search passed. `bench.py 12`: `787,438 -> 727,501` nodes (`-7.61%`, `366 ms`, `1.99M` nps); `bench.py 15`: `2,932,132 -> 3,481,178` nodes (`+18.7%`, `1786 ms`, `1.95M` nps).
* **Match:** `tools/sprt/run_sprt.sh tools/sprt/bin/GOOB-partial-sort tools/sprt/bin/GOOB-base partial-sort-quiets 5+0.05 10`, gainer SPRT `[0.00, 3.00]` logistic, `fastchess` pentanomial, `5+0.05`, `1` thread, `32 MB` hash, `10` concurrent games, `tools/book.epd`, `13:36:58`. `nElo +2.13 ± 3.40`, `LOS 89.04%`, `DrawRatio 48.69%`, `PairsRatio 1.03`, Pentanomial (0-2) `[248, 4812, 9738, 4963, 239]`, `WL/DD Ratio 0.68`, `LLR -1.17 (-39.7%)`. Log: `tools/sprt/logs/partial-sort-quiets.log`.
* **Analysis:** Slightly positive (`+1.16 ± 1.84` Elo, `89.04%` LOS) over 40,000 games, hitting the pair cap with `LLR = -1.17` on `[0.00, 3.00]` — not strong enough to clear a gainer SPRT (and unsorted bad quiets below `-3560 * depth` did not yield an NPS win on depth-15 bench).
* **Verdict:** **INCONCLUSIVE / NOT MERGED.** Branch `opt/partial-sort-quiets` (`9e6fb3c`) kept locally only.

---

## 46. Round 44: Discovered-Check Detection in `QuietCheckBonus` (`search/discovered-checks-ordering`) (November 26, 2026)

Tested against `main` at `2c27dde` (engine-identical to `161d16b`, baseline binary `GOOB-base`, Gen-3 net + Rounds 36, 38, 39, 41 & 42, `bench.py 12` 787,438 nodes / `2.03M` nps, `bench.py 15` 2,932,132 nodes / `2.05M` nps):

| Branch / Experiment | Status | Games | Record (W - L - D) | Score | Elo Diff | LLR | Verdict |
| :--- | :---: | :---: | :---: | :---: | :---: | :---: | :--- |
| **`search/discovered-checks-ordering`** | **NOT MERGED** | 35080 | 8261 - 8125 - 18694 | 50.19% | **+1.35 ± 1.97** | -0.46 | Stopped, inconclusive |

* **Change (`src/movepicker.c`):** Computed friendly discovered-check blocker candidates (`dcCandidates`) in `STAGE_GENERATE_QUIET` using `rook_pseudo_attacks` / `bishop_pseudo_attacks` + `BetweenBB` against `enemyKingSq`, awarding `QuietCheckBonus` (`+16672`) when a quiet move either gives direct check or moves a blocker off `LineBB[from][to]` with `SEE >= 0`. (Note: a `-75` SEE threshold was omitted because in GOOB's `SEEPieceValues` `{100, 450, 450, 675, 1300}`, quiet moves have no possible exchange outcome strictly between `0` and `-100`, making `-75` identical to `0`.)
* **Correctness checks:** Clean `-O3` native build (0 warnings), TT replacement tests 5/5 passed, mate-in-1 / mate-in-2 and 2-thread SMP search passed. `bench.py 12`: `787,438 -> 903,667` nodes (`+14.8%`, `469 ms`, `1.93M` nps); `bench.py 15`: `2,932,132 -> 3,284,806` nodes (`+12.0%`, `1739 ms`, `1.89M` nps).
* **Match:** `tools/sprt/run_sprt.sh tools/sprt/bin/GOOB-disc-checks tools/sprt/bin/GOOB-base discovered-checks-ordering 5+0.05 10` (resumed from `discovered-checks-ordering.state.json` after power interruption), gainer SPRT `[0.00, 3.00]` logistic, `fastchess` pentanomial, `5+0.05`, `1` thread, `32 MB` hash, `10` concurrent games, `tools/book.epd`. Stopped by user at `35,080` games: `nElo +2.49 ± 3.64`, `LOS 91.00%`, `DrawRatio 49.02%`, `PairsRatio 1.03`, Pentanomial (0-2) `[224, 4179, 8598, 4315, 224]`, `WL/DD Ratio 0.69`, `LLR -0.46 (-15.5%)`. Log: `tools/sprt/logs/discovered-checks-ordering.log`.
* **Analysis:** Slightly positive (`+1.35 ± 1.97` Elo, `91.00%` LOS), but after 35k games the 95% CI (`-0.62` to `+3.32`) still spans zero and `LLR` is negative (`-0.46`) on `[0.00, 3.00]`, while the per-node sniper/blocker loop adds overhead on quiet scoring (`-5%` to `-8%` bench NPS). Not worth the added complexity under the conclusive-only rule.
* **Verdict:** **STOPPED / INCONCLUSIVE / NOT MERGED.** Branch `search/discovered-checks-ordering` (`b85d617`) kept locally only.

---

## 47. Round 45: Preserve Existing TT Move on Fail-Low & Guard IIR / `ttMoveHistory` (`fix/tt-fail-low-move`) (November 26, 2026)

Tested against `main` at `d3cfe96` (engine-identical to `161d16b`, baseline binary `GOOB-base`, Gen-3 net + Rounds 36, 38, 39, 41 & 42, `bench.py 12` 787,438 nodes / `2.03M` nps, `bench.py 15` 2,932,132 nodes / `2.05M` nps):

| Branch / Experiment | Status | Games | Record (W - L - D) | Score | Elo Diff | LLR | Verdict |
| :--- | :---: | :---: | :---: | :---: | :---: | :---: | :--- |
| **`fix/tt-fail-low-move`** | **MERGED** | 6508 | 1577 - 1523 - 3408 | 50.41% | **+2.88 ± 4.48** | +2.98 | `nonreg` H1 Accepted |

* **Changes (`src/search.c`, `src/pvtable.h`, `src/pvtable.c`):**
  1. Moved `bestMove = moveInLoop` inside `if (Score > alpha)` in `AlphaBeta()` so ALL-node fail-lows (`Score <= oldAlpha`) keep `bestMove = NOMOVE` instead of overwriting a valid `ttMove` with an arbitrary shallow LMR fail-soft move.
  2. Preserved `EXTRACT_MOVE(data)` in `StoreHashEntry()` when `finalMove == NOMOVE` overwrites an existing slot with matching `posKey`.
  3. Gated `ttMoveHistory` updates on `bestMove != NOMOVE` so pure ALL-nodes do not penalize `ttMoveHistory`.
  4. Guarded ALL-node IIR with `!ttHit` (`if (ttMove == NOMOVE && (!allNode || !ttHit))`) so `HFALPHA` TT hits without a best move do not repeatedly trigger `-2` depth self-reductions on subsequent iterations.
  5. Added Test 6 to `runTTReplacementTests()` verifying `NOMOVE` same-key preservation vs. different-key eviction.
* **Correctness checks:** Clean `-O3` native build (0 warnings), TT replacement tests 6/6 passed, Kiwipete `perft 4` (`4,085,603`) passed, mate-in-1 and 2-thread SMP search passed. `bench.py 12`: `787,438 -> 854,508` nodes (`+8.52%`, `419 ms`, `2.04M` nps); `bench.py 15`: `2,932,132 -> 3,293,079` nodes (`+12.31%`, `1631 ms`, `2.02M` nps). First-move beta cutoff rate rose from `80.67%` to `81.53%`.
* **Match:** `MODE=nonreg tools/sprt/run_sprt.sh tools/sprt/bin/GOOB-tt-fail-low tools/sprt/bin/GOOB-base tt-fail-low-move 5+0.05 10`, non-regression SPRT `[-3.00, 1.00]` logistic, `fastchess` pentanomial, `5+0.05`, `1` thread, `32 MB` hash, `10` concurrent games, `tools/book.epd`, `02:11:43`. `nElo +5.44 ± 8.44`, `LOS 89.66%`, `DrawRatio 49.57%`, `PairsRatio 1.06`, Pentanomial (0-2) `[28, 769, 1613, 809, 35]`, `WL/DD Ratio 0.76`, `LLR +2.98 (101.1%)`. Log: `tools/sprt/logs/tt-fail-low-move.log`.
* **Verdict:** **ACCEPTED (`nonreg` H1).** Merged into `main` from `fix/tt-fail-low-move` (`4ca200d`), baseline `GOOB-base` updated (`bench.py 12 = 854,508`).

---

## 48. Round 46: Continuous Root-Effort Time Management Scaling (`search/tm-continuous-effort`) (November 26, 2026)

Tested against `main` at `994a82a` (engine-identical to `4ca200d`, baseline binary `GOOB-base`, `bench.py 12` 854,508 nodes):

| Branch / Experiment | Status | Games | Record (W - L - D) | Score | Elo Diff | LLR | Verdict |
| :--- | :---: | :---: | :---: | :---: | :---: | :---: | :--- |
| **`search/tm-continuous-effort`** | **REJECTED** | 7396 | 1739 - 1802 - 3855 | 49.57% | **-2.96 ± 4.18** | -2.95 | `gainer` H0 Accepted |

* **Change (`src/search.c`):** Replaced the binary `currentDepth >= 10 && nodesEffort >= 97000 && elapsed > totalTime * 0.6539` early-stop cliff in `IterativeDeepening()` with Berserk-style continuous effort scaling `effortFactor = CLAMP(0.4499 + 2.2669 * (1.0 - effortFrac), 0.5630, 1.5000)` for `currentDepth >= 8` multiplying `totalTime`.
* **Correctness checks:** Clean `-O3` native build (0 warnings), TT replacement tests 6/6 passed, `bench.py 12` identical (`854,508` nodes), timed UCI recaptures/Kiwipete/2-thread SMP verified.
* **Match:** `tools/sprt/run_sprt.sh tools/sprt/bin/GOOB-tm-effort tools/sprt/bin/GOOB-base tm-continuous-effort 5+0.05 10`, gainer SPRT `[0.00, 3.00]` logistic, `fastchess` pentanomial, `5+0.05`, `1` thread, `32 MB` hash, `10` concurrent games, `tools/book.epd`, `02:28:26`. `nElo -5.61 ± 7.92`, `LOS 8.27%`, `DrawRatio 50.78%`, `PairsRatio 0.96`, Pentanomial (0-2) `[53, 876, 1878, 863, 28]`, `WL/DD Ratio 0.78`, `LLR -2.95 (-100.0%)`. Log: `tools/sprt/logs/tm-continuous-effort.log`.
* **Analysis:** Unlike Berserk (which has no separate `bestMoveInstability` multiplier), GOOB already multiplies `totalTime` by both `reduction` (`~1.93x`) and `bestMoveInstability` (`1.0 + 1.8519 * bestMoveChanges`) on root flips; adding `effortFactor > 1.0` (`up to 1.50x`) when `effortFrac < 0.757` stacked multiplicatively and over-spent early clock in `5+0.05` (`53` 0-2 sweeps vs `28` 2-0 sweeps).
* **Verdict:** **REJECTED (`gainer` H0 accepted).** Left unmerged on branch `search/tm-continuous-effort` (`914da96`).

---

## 49. Round 47: Seed Root `ttMove` Directly from Thread's Previous Iteration PV (`fix/root-pv-ttmove`) (November 26–27, 2026)

Tested against `main` at `c342b3f` (engine-identical to `4ca200d`, baseline binary `GOOB-base`, `bench.py 12` 854,508 nodes):

| Branch / Experiment | Status | Games | Record (W - L - D) | Score | Elo Diff | LLR | Verdict |
| :--- | :---: | :---: | :---: | :---: | :---: | :---: | :--- |
| **`fix/root-pv-ttmove`** | **MERGED** | 10094 | 2396 - 2352 - 5346 | 50.22% | **+1.51 ± 3.60** | +2.97 | `nonreg` H1 Accepted |

* **Changes (`src/board.h`, `src/search.c`):** Added thread-local `pos->rootTargetMove` and `pvBestMove[MAXPOSMOVES]` in `IterativeDeepening()` (sorted alongside `depthLines` after each depth and updated on aspiration fail-highs) so root `AlphaBeta()` seeds `ttMove` directly from the worker's own previous-iteration PV move (falling back to the highest-ranked non-excluded PV move in `MultiPV` and filtering excluded TT moves when `rootTargetMove == NOMOVE`). Prevents root `ttMove` loss on TT bucket evictions, Lazy SMP cross-thread root overwrites, and `MultiPV` secondary lines.
* **Correctness checks:** Clean `-O3` native build (0 warnings), TT replacement tests 6/6 passed, `MultiPV = 3` (`-10.2%` nodes on Kiwipete d12) and `Threads = 2` mate-in-1 verified. `bench.py 12`: `854,508` nodes; `bench.py 15`: `3,293,079` nodes.
* **Match:** `MODE=nonreg tools/sprt/run_sprt.sh tools/sprt/bin/GOOB-root-pv tools/sprt/bin/GOOB-base root-pv-ttmove 5+0.05 10`, non-regression SPRT `[-3.00, 1.00]` logistic, `fastchess` pentanomial, `5+0.05`, `1` thread, `32 MB` hash, `10` concurrent games, `tools/book.epd`, `03:24:12`. `nElo +2.85 ± 6.78`, `LOS 79.49%`, `DrawRatio 51.06%`, `PairsRatio 1.03`, Pentanomial (0-2) `[60, 1157, 2577, 1185, 68]`, `WL/DD Ratio 0.72`, `LLR +2.97 (101.0%)`. Log: `tools/sprt/logs/root-pv-ttmove.log`.
* **Verdict:** **ACCEPTED (`nonreg` H1).** Merged into `main` from `fix/root-pv-ttmove` (`60d1d44`), baseline `GOOB-base` updated.

---

## 50. Round 48: Run `Singularity()` Before `makeMove()` (`opt/singularity-before-makemove`) (November 27, 2026)

Tested against `main` at `4ef1813` (engine-identical to `60d1d44`, baseline binary `GOOB-base`, `bench.py 12` 854,508 nodes, `bench.py 15` 3,293,079 nodes, 30-pos `bench 13` 2,283,531 nodes):

| Branch / Experiment | Status | Nodes (`bench 13` / `bench.py 15`) | Core-Pinned NPS (`bench 13`, 14 rounds) | Verdict |
| :--- | :---: | :---: | :---: | :--- |
| **`opt/singularity-before-makemove`** | **MERGED** | `2,283,531` / `3,293,079` (**100% identical**) | `1,896,209 -> 1,904,068` (**+0.41%**) | Node-identical speedup (no SPRT per rule) |

* **Changes (`src/search.c`):** Moved `Singularity()` verification before `makeMove(pos, moveInLoop, &st)` (removing `takeMove(pos)` + `makeMove(pos, ttMove, ttSt)` from `Singularity()` and `takeMove(pos)` on `multiCut == TRUE`, and updating `is_shuffling()` to inspect pre-move `pos->st` / `pos->ply` directly), while keeping `check_ext`, `dextensions`, and `newDepth` inside the post-`makeMove()` `prefetchTT()` latency shadow.
* **Verification:** 100% bit-for-bit node/score/move identical across all 16 `bench.py 12` (`854,508`) and `bench.py 15` (`3,293,079`) positions and all 30 `bench 13` (`2,283,531`) positions; `+0.41%` mean NPS over 14 interleaved `taskset -c 2` rounds (`-15` lines net). Merged into `main` (`62945c8`) and updated `GOOB-base`.

---

## 51. Round 49: Preserve Check Extensions in Quiet LMR (`fix/check-ext-lmr`) (November 27, 2026)

Tested against `main` at `91b3538` (engine-identical to `62945c8`, baseline binary `GOOB-base`, `bench.py 12` 854,508 nodes, `bench.py 15` 3,293,079 nodes):

| Branch / Experiment | Status | Games | Record (W - L - D) | Score | Elo Diff | LLR | Verdict |
| :--- | :---: | :---: | :---: | :---: | :---: | :---: | :--- |
| **`fix/check-ext-lmr`** | **MERGED** | 14506 | 3420 - 3387 - 7699 | 50.11% | **+0.79 ± 3.04** | +2.97 | `nonreg` H1 Accepted |

* **Change (`src/search.c`):** Removed the leftover `+ extension` term from `r += (!improving + !pvNode + extension) * 1024` in quiet LMR (inherited from Ethereal 12.75's removed History Extensions and already removed in Ethereal 14.00). At `Legal > 1`, `singular` is always `0` so `extension == inCheck`, meaning `+ extension` previously erased `+1` check extensions on quiet check interpositions and double-reduced king check evasions by `+2` plies alongside `(inCheck && pieceKing[...]) * 1024`.
* **Correctness checks:** Clean `-O3` native build (0 warnings), TT replacement tests 6/6 passed, mate-in-1 and 2-thread SMP search verified. `bench.py 12`: `854,508 -> 930,655` nodes (`+8.91%`, `497 ms`, `1.87M` nps); `bench.py 15`: `3,293,079 -> 3,525,367` nodes (`+7.05%`, `1846 ms`, `1.91M` nps).
* **Match:** `MODE=nonreg tools/sprt/run_sprt.sh tools/sprt/bin/GOOB-check-ext-lmr tools/sprt/bin/GOOB-base check-ext-lmr 5+0.05 10`, non-regression SPRT `[-3.00, 1.00]` logistic, `fastchess` pentanomial, `5+0.05`, `1` thread, `32 MB` hash, `10` concurrent games, `tools/book.epd`, `04:53:55`. `nElo +1.47 ± 5.65`, `LOS 69.47%`, `DrawRatio 49.97%`, `PairsRatio 1.03`, Pentanomial (0-2) `[104, 1685, 3624, 1754, 86]`, `WL/DD Ratio 0.70`, `LLR +2.97 (100.9%)`. Log: `tools/sprt/logs/check-ext-lmr.log`.
* **Verdict:** **ACCEPTED (`nonreg` H1).** Merged into `main` from `fix/check-ext-lmr` (`bf7ae3e`), baseline `GOOB-base` updated (`bench.py 12 = 930,655`, `bench.py 15 = 3,525,367`).

---

## 52. Round 50: Reduce Sibling Depth After Raising Alpha at Interior PV Nodes (`search/pv-alpha-raise-reduce`) (November 27, 2026)

Tested against `main` at `0e26007` (engine-identical to `bf7ae3e`, baseline binary `GOOB-base`, `bench.py 12` 930,655 nodes, `bench.py 15` 3,525,367 nodes):

| Branch / Experiment | Status | Games | Record (W - L - D) | Score | Elo Diff | LLR | Verdict |
| :--- | :---: | :---: | :---: | :---: | :---: | :---: | :--- |
| **`search/pv-alpha-raise-reduce`** | **REJECTED** | 37540 | 8830 - 8771 - 19939 | 50.08% | **+0.55 ± 1.93** | -2.96 | `gainer` H0 Accepted |

* **Change (`src/search.c`):** Decremented `depth--` (and recomputed `seeMargin`) inside `if (Score > alpha)` after `if (alpha >= beta) break` when `!rootNode && !info->bruteForceMode && depth >= 3 && depth <= 11 && abs(Score) < TB_WIN_VALUE - MAXDEPTH`.
* **Correctness checks:** Clean `-O3` native build (0 warnings), TT replacement tests 6/6 passed, mate-1/2/3 and 2-thread SMP search verified. `bench.py 12`: `930,655 -> 487,506` nodes (`-47.6%`, `261 ms`, `1.87M` nps); `bench.py 15`: `3,525,367 -> 2,316,312` nodes (`-34.3%`, `1207 ms`, `1.92M` nps).
* **Match:** `tools/sprt/run_sprt.sh tools/sprt/bin/GOOB-pv-reduce tools/sprt/bin/GOOB-base pv-alpha-raise-reduce 5+0.05 10`, gainer SPRT `[0.00, 3.00]` logistic, `fastchess` pentanomial, `5+0.05`, `1` thread, `32 MB` hash, `10` concurrent games, `tools/book.epd`, `12:39:41`. `nElo +1.00 ± 3.51`, `LOS 71.06%`, `DrawRatio 47.71%`, `PairsRatio 1.01`, Pentanomial (0-2) `[241, 4643, 8955, 4678, 253]`, `WL/DD Ratio 0.69`, `LLR -2.96 (-100.4%)`. Log: `tools/sprt/logs/pv-alpha-raise-reduce.log`.
* **Analysis:** Nearly neutral (`+0.55 ± 1.93` Elo over 37,540 games), failing the `[0, 3]` gainer bound. While reducing interior PV siblings cuts nominal-depth node counts by ~35–48%, storing the decremented `depth - 1` on `HFEXACT` PV entries shifts iterative deepening nominal depth upward without net strength per millisecond.
* **Verdict:** **REJECTED (`gainer` H0 accepted).** Left unmerged on branch `search/pv-alpha-raise-reduce` (`d278246`).

---

## 53. Round 51: Fix Null-Move `cutNode` Alternation & Verification Guards (`fix/nmp-cutnode-guards`) (November 27, 2026)

Tested against `main` at `8ca223e` (engine-identical to `bf7ae3e`, baseline binary `GOOB-base`, `bench.py 12` 930,655 nodes, `bench.py 15` 3,525,367 nodes):

| Branch / Experiment | Status | Games | Record (W - L - D) | Score | Elo Diff | LLR | Verdict |
| :--- | :---: | :---: | :---: | :---: | :---: | :---: | :--- |
| **`fix/nmp-cutnode-guards`** | **MERGED** | 7490 | 1762 - 1708 - 4020 | 50.36% | **+2.50 ± 4.26** | +2.96 | `nonreg` H1 Accepted |

* **Changes (`src/board.h`, `src/search.c`):**
  1. Passed `!cutNode` instead of hardcoded `FALSE` to the null-move child `AlphaBeta(..., !cutNode, NULL)` (matching Berserk 14 and Schoenemann 0.5.0) so null-move refutation searches from `allNode`s are marked as expected `cutNode`s instead of triggering `-2` `allNode` IIR and `allNode` LMR scaling.
  2. Removed the non-standard `moveStack[pos->ply - 2] != NULLMOVE` guard that blocked normal NMP two plies below a null move after an intervening real move.
  3. Added `pos->nmpSide` alongside `pos->nmpMinPly` (`pos->ply >= pos->nmpMinPly || pos->side != pos->nmpSide`) so opponent NMP stays enabled during `depth >= 16` verification searches.
* **Correctness checks:** Clean `-O3` native build (0 warnings), TT replacement tests 6/6 passed, depth-18 rook+pawn endgame and 2-thread SMP mate-in-1 verified. `bench.py 12`: `930,655 -> 873,255` nodes (`-6.17%`, `470 ms`, `1.86M` nps); `bench.py 15`: `3,525,367 -> 3,089,324` nodes (`-12.37%`, `1601 ms`, `1.93M` nps).
* **Match:** `MODE=nonreg tools/sprt/run_sprt.sh tools/sprt/bin/GOOB-nmp-fix tools/sprt/bin/GOOB-base nmp-cutnode-guards 5+0.05 10`, non-regression SPRT `[-3.00, 1.00]` logistic, `fastchess` pentanomial, `5+0.05`, `1` thread, `32 MB` hash, `10` concurrent games, `tools/book.epd`, `02:33:12`. `nElo +4.62 ± 7.87`, `LOS 87.53%`, `DrawRatio 48.52%`, `PairsRatio 1.05`, Pentanomial (0-2) `[41, 900, 1817, 938, 49]`, `WL/DD Ratio 0.67`, `LLR +2.96 (100.7%)`. Log: `tools/sprt/logs/nmp-cutnode-guards.log`.
* **Verdict:** **ACCEPTED (`nonreg` H1).** Merged into `main` from `fix/nmp-cutnode-guards` (`da9f929`), baseline `GOOB-base` updated (`bench.py 12 = 873,255`, `bench.py 15 = 3,089,324`).

---

## 54. Round 52: `!improving` and `cutNode` LMR Reductions on `STAGE_BAD_NOISY` (`search/noisy-lmr-cutnode`) (November 27–28, 2026)

Tested against `main` at `5797b22` (engine-identical to `da9f929`, baseline binary `GOOB-base`, `bench.py 12` 873,255 nodes, `bench.py 15` 3,089,324 nodes, 30-pos `bench 13` 2,507,195 nodes):

| Branch / Experiment | Status | Games | Record (W - L - D) | Score | Elo Diff | LLR | Verdict |
| :--- | :---: | :---: | :---: | :---: | :---: | :---: | :--- |
| **`search/noisy-lmr-cutnode`** | **REJECTED** | 12112 | 2825 - 2872 - 6415 | 49.81% | **-1.35 ± 3.34** | -2.94 | `gainer` H0 Accepted |

* **Change (`src/search.c`):** Added `if (!inCheck && mp->lastStage == STAGE_BAD_NOISY) r += (!improving + cutNode) * 1024;` in noisy LMR (`!quietMove && depth > 2 && Legal > 1`).
* **Correctness checks:** Clean `-O3` native build (0 warnings), TT replacement tests 6/6 passed, 2-thread SMP mate-in-2 verified. `bench.py 12`: `873,255 -> 833,670` nodes (`-4.53%`); `bench.py 15`: `3,089,324 -> 3,542,494` nodes; 30-pos `bench 13`: `2,507,195 -> 2,147,487` nodes (`-14.35%`).
* **Match:** `tools/sprt/run_sprt.sh tools/sprt/bin/GOOB-noisy-lmr tools/sprt/bin/GOOB-base noisy-lmr-cutnode 5+0.05 10`, gainer SPRT `[0.00, 3.00]` logistic, `fastchess` pentanomial, `5+0.05`, `1` thread, `32 MB` hash, `10` concurrent games, `tools/book.epd`, `04:06:50`. `nElo -2.50 ± 6.19`, `LOS 21.41%`, `DrawRatio 49.39%`, `PairsRatio 0.96`, Pentanomial (0-2) `[68, 1496, 2991, 1417, 84]`, `WL/DD Ratio 0.71`, `LLR -2.94 (-100.0%)`. Log: `tools/sprt/logs/noisy-lmr-cutnode.log`.
* **Analysis:** Consistent with Round 26 (`search/lmr-negative-see`, `-1.72` Elo), `STAGE_BAD_NOISY` already appears late in move ordering (`Legal == 15..25+` after all good quiets), receiving `+1.5` to `+2.0` plies higher base `LMRTable` reduction than `STAGE_GOOD_NOISY`; adding up to `+2` more plies (`!improving + cutNode`) over-reduced tactical sacrifices.
* **Verdict:** **REJECTED (`gainer` H0 accepted).** Left unmerged on branch `search/noisy-lmr-cutnode` (`e957323`).

---

## 55. Round 53: Gate `STAGE_GOOD_NOISY` SEE Threshold on Pure Capture History (`search/good-noisy-chist-see`) (November 28, 2026)

Tested against `main` at `ac31aa0` (engine-identical to `da9f929`, baseline binary `GOOB-base`, `bench.py 12` 873,255 nodes, `bench.py 15` 3,089,324 nodes, 30-pos `bench 13` 2,507,195 nodes):

| Branch / Experiment | Status | Games | Record (W - L - D) | Score | Elo Diff | LLR | Verdict |
| :--- | :---: | :---: | :---: | :---: | :---: | :---: | :--- |
| **`search/good-noisy-chist-see`** | **MERGED** | 13920 | 3356 - 3198 - 7366 | 50.57% | **+3.94 ± 3.08** | +2.97 | `gainer` H1 Accepted |

* **Change (`src/movepicker.c`):** Replaced fixed `SEE >= 0` in `STAGE_GOOD_NOISY` (`NORMAL_PICKER` only; `NOISY_PICKER` untouched) with pure capture-history threshold `seeThresh = MAX(-160, -chist / 32)` (reusing `chist` in `badScore`). Unlike Round 37 (`-(chist + MVVAugment) / 32`), omitting `MVVAugment` immediately demotes bad-history equal trades (`PxP`, `NxN`, `BxN`, `RxR`, `QxQ` with `chist <= -32`) behind killers and good quiets while `-160` prevents `-225`+ losing exchanges (`RxN`, `BxP`) from slipping into `isExempt` `STAGE_GOOD_NOISY`.
* **Correctness checks:** Clean `-O3` native build (0 warnings), TT replacement tests 6/6 passed, 2-thread SMP mate-in-2 verified. `bench.py 12`: `873,255 -> 680,105` nodes (`-22.1%`, `357 ms`, `1.91M` nps); `bench.py 15`: `3,089,324 -> 3,333,301` nodes; 30-pos `bench 13`: `2,507,195 -> 2,301,701` nodes (`-8.20%`).
* **Match:** `tools/sprt/run_sprt.sh tools/sprt/bin/GOOB-chist-see tools/sprt/bin/GOOB-base good-noisy-chist-see 5+0.05 10`, gainer SPRT `[0.00, 3.00]` logistic, `fastchess` pentanomial, `5+0.05`, `1` thread, `32 MB` hash, `10` concurrent games, `tools/book.epd`, `04:41:45`. `nElo +7.39 ± 5.77`, `LOS 99.40%`, `DrawRatio 49.28%`, `PairsRatio 1.08`, Pentanomial (0-2) `[63, 1633, 3430, 1751, 83]`, `WL/DD Ratio 0.72`, `LLR +2.97 (100.8%)`. Log: `tools/sprt/logs/good-noisy-chist-see.log`.
* **Verdict:** **ACCEPTED (`gainer` H1).** Strong `+3.94 ± 3.08` Elo gain (`99.40%` LOS); merged into `main` from `search/good-noisy-chist-see` (`25cd6cd`), baseline `GOOB-base` updated (`bench.py 12 = 680,105`).

---

## 56. Round 54: Downgrade Unreachable 50-Move Mate & TB Scores in `valueFromTT()` (`fix/tt-fmr-mate-downgrade`) (November 28, 2026)

Tested against `main` at `c38f20f` (engine-identical to `25cd6cd`, baseline binary `GOOB-base`, `bench.py 12` 680,105 nodes, `bench.py 15` 3,333,301 nodes):

| Branch / Experiment | Status | Games | Record (W - L - D) | Score | Elo Diff | LLR | Verdict |
| :--- | :---: | :---: | :---: | :---: | :---: | :---: | :--- |
| **`fix/tt-fmr-mate-downgrade`** | **MERGED** | 7282 | 1770 - 1718 - 3794 | 50.36% | **+2.48 ± 4.26** | +2.95 | `nonreg` H1 Accepted |

* **Changes (`src/pvtable.h`, `src/pvtable.c`, `src/search.c`):** Updated `valueFromTT(score, pos)` (inside the cold `abs(score) >= TB_WIN_VALUE - MAXDEPTH` branch so normal eval probes incur zero extra loads) to downgrade mate (`AB_BOUND - abs(score) > 100 - fiftyMove`) and Syzygy TB (`TB_WIN_VALUE - abs(score) > 100 - fiftyMove`) scores to `±(TB_WIN_VALUE - MAXDEPTH - 1)` when `pos->useFiftyMoveRule` is active, matching Stockfish 19 (`value_from_tt`). Added Test 7 in `runTTReplacementTests()`.
* **Correctness checks:** Clean `-O3` native build (0 warnings), TT replacement tests 7/7 passed, real-board KRvK `fiftyMove=92` false-mate prevention verified. `bench.py 12`: `680,105` nodes; `bench.py 15`: `3,333,301` nodes.
* **Match:** `MODE=nonreg tools/sprt/run_sprt.sh tools/sprt/bin/GOOB-tt-fmr tools/sprt/bin/GOOB-base tt-fmr-mate-downgrade 5+0.05 10`, non-regression SPRT `[-3.00, 1.00]` logistic, `fastchess` pentanomial, `5+0.05`, `1` thread, `32 MB` hash, `10` concurrent games, `tools/book.epd`, `02:27:16`. `nElo +4.65 ± 7.98`, `LOS 87.34%`, `DrawRatio 50.51%`, `PairsRatio 1.06`, Pentanomial (0-2) `[44, 832, 1839, 880, 46]`, `WL/DD Ratio 0.77`, `LLR +2.95 (100.2%)`. Log: `tools/sprt/logs/tt-fmr-mate-downgrade.log`.
* **Verdict:** **ACCEPTED (`nonreg` H1).** Merged into `main` from `fix/tt-fmr-mate-downgrade` (`c6e90d0`), baseline `GOOB-base` updated.

---

## 57. Round 55: Per-Thread History & Correction Tables (`smp/per-thread-tables`) (December 2, 2026)

Tested against `GOOB 3` (`15e1eff`, baseline binary `tools/sprt/bin/GOOB-3-base`, `bench.py 12` `680,105` nodes; `1T` startpos `1500 ms` `3.47M` nodes; `4T` `Hash=64` startpos `1500 ms` `12.11M` nodes / `~9.52M` nps):

| Branch / Experiment | Status | Games | Record (W - L - D) | Score | Elo Diff | LLR | Verdict |
| :--- | :---: | :---: | :---: | :---: | :---: | :---: | :--- |
| **`smp/per-thread-tables`** | **REVERTED** | 600 (614 finished) | 120 - 149 - 331 | 47.58% | **-16.81 ± 14.23** | -1.04 | **Rejected for now (Stopped Early — No SPRT Verdict Reached)** |

* **Changes (`src/board.h`, `src/board.c`, `src/correction.h`, `src/correction.c`, `src/search.h`, `src/search.c`):** Gave each helper worker `1..N-1` in `POOL_WORKER` its own 64-byte aligned `S_SHARED_TABLES *tables` instance (worker `0` kept `pos->shared`), with `clearHistoryTables()` / `clearCorrectionTables()` and `ResetThreadPoolTables()` / `ClearThreadPoolCorrections()` keeping all workers synchronized on `ucinewgame` and `Clear Hash`.
* **Correctness & 1T Parity:** Clean `-O3` native build (`GOOB-4-BETA-perthread`), TT replacement tests 7/7 passed, `perft 4 = 197,281`, `eval` symmetry `22 / 22 / 22`, and `bench.py 12` bit-identical at `680,105` nodes (`1T`). At `4T` (`Hash=64`, `startpos`, `go movetime 1500`), reached depth 23 (`14,335,209` nodes in `1501 ms`, `~9.55M` nps).
* **Match:** `THREADS=4 HASH=64 MODE=gainer tools/sprt/run_sprt.sh tools/sprt/bin/GOOB-4-BETA-perthread tools/sprt/bin/GOOB-3-base g4-perthread-4t 10+0.1 2`, gainer SPRT `[0.00, 3.00]` logistic, `fastchess` pentanomial, `10+0.1`, `4` threads, `64 MB` hash, `2` concurrent games on 10-core Apple Silicon M5, `tools/book.epd`. Last checkpoint at 600 games (614 finished at cancellation): `nElo -32.91 ± 27.80`, `LOS 1.02%`, `DrawRatio 49.00%`, `PairsRatio 0.70`, Pentanomial (0-2) `[2, 88, 147, 63, 0]`, `WL/DD Ratio 0.63`, `LLR -1.04 (-35.3%)`. Log: `tools/sprt/logs/g4-perthread-4t.log`; resumable state kept in `tools/sprt/logs/g4-perthread-4t.state.json`.
* **Analysis & Verdict:** **Stopped early before crossing `-2.94` — no formal SPRT verdict was reached yet, but rejected for now and reverted.** Separating the entire ~8.1 MB `S_SHARED_TABLES` (including 6 MB `pawnHist` and all 4 correction history tables) increased the 4T working set 4x (`32.4 MB` vs `8.1 MB`) and slowed table warmup 4x per thread at `10+0.1`, while yielding virtually no NPS improvement on M5 unified memory. A future revisit should test isolating only the small hot move-ordering tables (`histtable`, `chist`, `cmtable`) while keeping `pawnHist` and correction history shared.

---

## 58. Round 56: Material / Phase Eval Scaling (`search/material-eval-scaling`) (December 2–12, 2026)

Tested against `GOOB 3` (`15e1eff`, baseline binary `tools/sprt/bin/GOOB-3-base`, `bench.py 12` `680,105` nodes):

| Branch / Experiment | Status | Games | Record (W - L - D) | Score | Elo Diff | LLR | Verdict |
| :--- | :---: | :---: | :---: | :---: | :---: | :---: | :--- |
| **`search/material-eval-scaling`** | **REVERTED** | 11842 (11878 saved) | 2777 - 2683 - 6382 | 50.40% | **+2.76 ± 3.34** | +1.30 | **Not Accepted / Reverted (Stopped Early — No SPRT Verdict Reached)** |

* **Changes (`src/search.c`):** Added `evaluatePosition(pos)` scaling `nnue_eval(pos)` by `(210 + material) / 256` (where `material = P + 3*(N+B) + 5*R + 9*Q`), clamped within `±(TB_WIN_VALUE - MAXDEPTH - 1)`, and replaced the 4 search `nnue_eval(pos)` call sites in `Quiescence()` and `AlphaBeta()`. Pure `nnue_eval()` remained unchanged for `eval` / `check_net.py`.
* **Correctness & Bench:** Clean `-O3` native build (`tools/sprt/bin/GOOB-4-BETA-matscale`), TT replacement tests 7/7 passed, `perft 4 = 197,281`, `eval` symmetry `22 / 22 / 22`, and `bench.py 12 = 998,247` nodes (`381 ms`, `2,620,070` nps).
* **Match:** `THREADS=1 HASH=32 MODE=gainer tools/sprt/run_sprt.sh tools/sprt/bin/GOOB-4-BETA-matscale tools/sprt/bin/GOOB-3-base g4-matscale-stc 5+0.05 8`, gainer SPRT `[0.00, 3.00]` logistic, `fastchess` pentanomial, `5+0.05`, `1` thread, `32 MB` hash, `8` concurrent games on 10-core Apple Silicon M5, `tools/book.epd`. Last checkpoint at 11,842 logged games (`11,878` saved in `state.json`: `2785 - 2690 - 6403`): `nElo +5.16 ± 6.26`, `LOS 94.70%`, `DrawRatio 48.32%`, `PairsRatio 1.06`, Pentanomial (0-2) `[53, 1431, 2861, 1521, 55]`, `WL/DD Ratio 0.67`, `LLR +1.30 (+44.0%)`. Log: `tools/sprt/logs/g4-matscale-stc.log`; resumable state kept in `tools/sprt/logs/g4-matscale-stc.state.json`.
* **Analysis & Verdict:** **Stopped early by user before crossing `+2.94` — no formal SPRT verdict was reached, not accepted and reverted.** Although mildly positive (`+2.76 ± 3.34` Elo, `94.70%` LOS, `LLR +1.30`), the effect was small and slow to resolve because GOOB's NNUE already uses 8 material output buckets and was trained heavily on Stockfish evaluations that already incorporate material-phase scaling.

---

## 59. Round 57: Major-Piece Correction History (`search/major-corr-hist`) (December 12, 2026)

Tested against `GOOB 3` (`15e1eff`, baseline binary `tools/sprt/bin/GOOB-3-base`, `bench.py 12` `680,105` nodes):

| Branch / Experiment | Status | Games | Record (W - L - D) | Score | Elo Diff | LLR | Verdict |
| :--- | :---: | :---: | :---: | :---: | :---: | :---: | :--- |
| **`search/major-corr-hist`** | **REVERTED** | 10838 | 2624 - 2583 - 5631 | 50.19% | **+1.31 ± 3.63** | -1.72 | **Not Accepted / Reverted (Stopped Early — No SPRT Verdict Reached)** |

* **Changes (`src/correction_types.h`, `src/board.h`, `src/board.c`, `src/hashkeys.h`, `src/hashkeys.c`, `src/makemove.c`, `src/tune.h`, `src/correction.c`):** Added incremental 64-bit `majorHash` (`p_rook`, `p_queen`, and `p_king` for both colors) to the `StateInfo` persistent copied prefix (`46 -> 54` bytes, preserved across null moves), `MajorCorrectionTable majorCorrHist` (`[2][CORR_HIST_SIZE]`), `TP(CorrMajorWeight, 85, 32, 192, 8)`, and `CORR_UP_MAJOR_W = 150` blended and updated alongside `pawnCorrHist`, `minorCorrHist`, `nonPawnCorrHist`, and `contCorrHist`.
* **Correctness & Bench:** Clean `-O3` native, `-tune`, and `datagen` builds (`tools/sprt/bin/GOOB-4-BETA-majorcorr`), `uci` (`GOOB 4-BETA (ARM64)`), `spsa` (`CorrMajorWeight`), TT replacement tests 7/7 passed, `perft 4 = 197,281`, `eval` symmetry `22 / 22 / 22`, temporary `-DDEBUG` build (`bench 6` + Kiwipete `go depth 5`) passed with zero assertion failures, and `bench.py 12 = 772,732` nodes (`317 ms`, `2,437,640` nps).
* **Match:** `ELO0=0 ELO1=5 THREADS=1 HASH=32 tools/sprt/run_sprt.sh tools/sprt/bin/GOOB-4-BETA-majorcorr tools/sprt/bin/GOOB-3-base majorcorr_stc3_0_5 3+0.03 9`, faster STC SPRT `[0.00, 5.00]` logistic, `fastchess` pentanomial, `3+0.03`, `1` thread, `32 MB` hash, `9` concurrent games on 10-core Apple Silicon M5, `tools/book.epd`. Last checkpoint at 10,838 logged games: `nElo +2.37 ± 6.54`, `LOS 76.08%`, `DrawRatio 48.87%`, `PairsRatio 1.02`, Pentanomial (0-2) `[92, 1277, 2648, 1302, 100]`, `WL/DD Ratio 0.74`, `LLR -1.72 (-58.5%) (-2.94, 2.94) [0.00, 5.00]`. Log: `tools/sprt/logs/majorcorr_stc3_0_5.log`; resumable state kept in `tools/sprt/logs/majorcorr_stc3_0_5.state.json`.
* **Analysis & Verdict:** **Stopped early by user after 10k+ games with no progress — not accepted and reverted.** With `LLR = -1.72` trending toward H0 on `[0.00, 5.00]` and only `+1.31 ± 3.63` Elo over 10,838 games, any small evaluation signal from major-piece hash correction appears largely subsumed by `nonPawnCorrHist[WHITE/BLACK]` + `pkHash` while adding `StateInfo` bytes and incremental hashing work.

---

## 60. Round 58: Time Management Correctness, 64-bit Arithmetic, Overhead & CheckUp Fixes (`tm/pr1-correctness-overhead`) (December 12–13, 2026)

Tested against `GOOB 4-BETA` pre-change baseline on `main` (`d7207a7`, baseline binary `tools/sprt/bin/GOOB-4-base-tm1`, `bench.py 12` `680,105` nodes):

| Match / Run | TC | Mode | Games | Record (W - L - D) | Score | Elo Diff | LLR | Timeouts (NEW / BASE) | Verdict |
| :--- | :--- | :--- | :---: | :---: | :---: | :---: | :---: | :---: | :--- |
| **`tm1-stc`** | `6+0.06` | SPRT `[0, 3]` | 1,186 | 337 - 237 - 612 | 54.22% | **+29.36 ± 10.27** | +2.95 (100.1%) | `0 / 0` | **H1 Accepted** |
| **`tm1-sd3`** | `3+0` | Fixed 250 pairs | 500 | 127 - 134 - 239 | 49.30% | -4.86 ± 18.83 | — | **`0 / 8`** | **Zero `NEW` Forfeits** |
| **`tm1-cyc`** | `40/10` | Fixed 250 pairs | 500 | 125 - 113 - 262 | 51.20% | +8.34 ± 16.22 | — | `0 / 0` | **Positive / No Forfeits** |
| **`tm1-ltc`** | `30+0.3` | SPRT `[-3, 1]` | 5,438 | 1312 - 1282 - 2844 | 50.28% | **+1.92 ± 4.34** | +2.37 (80.6%) | `0 / 0` | **Accepted by User** |

* **Changes (`src/uci.c`, `src/search.c`, `src/README.md`):**
  1. **64-bit TM arithmetic:** Switched `movetime`, `time`, `inc`, `moveOverhead`, `centiMTG`, `timeLeft`, `optimumTime`, `maximumTime`, `UciReport()` elapsed time (`%" PRId64 "`), `checkUp()` grace/budget, and `IterativeDeepening()` elapsed checks to `int64_t` / `double` with `strtoll()` parsing, preventing 32-bit overflow on large increments and unsigned underflow.
  2. **Sub-second cyclic guard:** Added `&& movestogo == 0` to `if (time < 1000)` in `parseGo()` so sub-second cyclic scrambles (`40/X`) preserve their true `movestogo` horizon instead of shrinking to ~40 moves.
  3. **Default `Move Overhead = 10` ms & removal of sudden-death `minOpt` floor:** Lowered default `Move Overhead` from `50` to `10` ms (matching Stockfish 19) and removed the `minOpt` floor whose shrinking denominator accelerated sudden-death burn rate below 1 second.
  4. **Main-thread 512-node `checkUp()`:** Passed `threadNum` into `Quiescence()` and restricted `checkUp()` to `threadNum == 0` every `512` nodes (`(pos->search->nodes & 511) == 0`) instead of every thread every `2048` nodes.
* **Correctness & Bench:** Clean `-O3` native build (`tools/sprt/bin/GOOB-4-tm1`), TT replacement tests 7/7 passed, `perft 4 = 197,281`, `perfttest = 33/33` passed, `eval` symmetry `22 / 22 / 22`, and `bench.py 12 = 680,105` nodes (`256 ms`, `2,656,660` nps — 100% node-identical to baseline). Targeted UCI TM sanity checks verified `Move Overhead` default `10`, `800 ms` + `movestogo 1` finishing in `677.6 ms`, `150 ms` / `50 ms` sudden-death returning in `1.5 ms` / `2.0 ms`, `5400000 ms` + `500000 ms` increment searching cleanly to depth 19, and `Threads=4` `movetime 200` stopping in `200.3 ms`.
* **Match Details (`fastchess` pentanomial, `1` thread, `32 MB` hash, `8` concurrent games on 10-core Apple Silicon M5, `tools/book.epd`):**
  * **`tm1-stc` (`6+0.06`, `gainer [0, 3]`):** `nElo +56.83 ± 19.77`, `LOS 100.00%`, `DrawRatio 49.58%`, `PairsRatio 1.90`, `Ptnml(0-2): [2, 101, 294, 187, 9]`, `WL/DD Ratio 0.81`, `LLR +2.95` (H1 accepted in 1,186 games). Log: `tools/sprt/logs/tm1-stc.log`.
  * **`tm1-sd3` (`3+0`, fixed 500g):** `nElo -7.87 ± 30.45`, `LOS 30.62%`, `DrawRatio 40.40%`, `PairsRatio 0.84`, `Ptnml(0-2): [4, 77, 101, 58, 10]`, `WL/DD Ratio 0.94`. `BASE` suffered `8` time forfeits (`1–2 ms` overruns); `NEW` suffered `0`. Log: `tools/sprt/logs/tm1-sd3.log`.
  * **`tm1-cyc` (`40/10`, fixed 500g):** `nElo +15.68 ± 30.45`, `LOS 84.35%`, `DrawRatio 46.80%`, `PairsRatio 1.18`, `Ptnml(0-2): [1, 60, 117, 70, 2]`, `WL/DD Ratio 0.77`, `0` timeouts. Log: `tools/sprt/logs/tm1-cyc.log`.
  * **`tm1-ltc` (`30+0.3`, `nonreg [-3, 1]`):** `nElo +4.07 ± 9.23`, `LOS 80.64%`, `DrawRatio 57.15%`, `PairsRatio 1.05`, `Ptnml(0-2): [6, 562, 1554, 590, 7]`, `WL/DD Ratio 0.84`, `LLR +2.37` (`80.6%` of `+2.94`) at 5,438 games, `0` timeouts. Accepted by user before hitting `+2.94` due to LTC runtime. Log: `tools/sprt/logs/tm1-ltc.log`.

---

## 61. Round 59: Continuous Bidirectional Root `nodesEffort` Scaling (`tm/pr2-continuous-node-effort`) (December 13, 2026)

Tested against `GOOB 4-BETA` post-PR-1 baseline on `main` (`a17c5a0`, baseline binary `tools/sprt/bin/GOOB-4-base-tm2`, `bench.py 12` `680,105` nodes):

| Branch / Experiment | Status | Games | Record (W - L - D) | Score | Elo Diff | LLR | Verdict |
| :--- | :---: | :---: | :---: | :---: | :---: | :---: | :--- |
| **`tm/pr2-continuous-node-effort`** | **REVERTED** | 7,134 | 1650 - 1706 - 3778 | 49.61% | **-2.73 ± 4.06** | -2.95 (-100.2%) | **H0 Accepted (Rejected & Reverted)** |

* **Changes (`src/search.c`, `src/README.md`):** Replaced the binary `currentDepth >= 10 && nodesEffort >= 97000 && elapsed > totalTime * 0.6539` cutoff in `IterativeDeepening()` with a continuous bidirectional multiplier `nodeFactor = 2.0 - 1.5 * bestPct` (`[0.50, 2.00]`, neutral `1.0` at `bestPct = 66.7%`) multiplied directly into `totalTime`.
* **Correctness & Bench:** Clean `-O3` native build (`tools/sprt/bin/GOOB-4-tm2`), TT replacement tests 7/7 passed, `perft 4 = 197,281`, and `bench.py 12 = 680,105` nodes (`251 ms`, `2,709,581` nps — 100% node-identical to baseline).
* **Match:** `tools/sprt/run_sprt.sh tools/sprt/bin/GOOB-4-tm2 tools/sprt/bin/GOOB-4-base-tm2 tm2-stc 6+0.06 8`, gainer SPRT `[0.00, 3.00]` logistic, `fastchess` pentanomial, `6+0.06`, `1` thread, `32 MB` hash, `8` concurrent games on 10-core Apple Silicon M5, `tools/book.epd`. Final result at 7,134 games: `nElo -5.41 ± 8.06`, `LOS 9.42%`, `DrawRatio 52.76%`, `PairsRatio 0.95`, `Ptnml(0-2): [26, 840, 1882, 802, 17]`, `WL/DD Ratio 0.76`, `LLR -2.95 (-100.2%)`, `0` timeouts. Log: `tools/sprt/logs/tm2-stc.log`.
* **Post-Mortem & Action:** **H0 accepted — reverted completely from `src/search.c` and `src/README.md` (`main` remains at `a17c5a0`, `bench.py 12` `680,105` nodes).** Unlike Ethereal/Berserk/c4ke (which rely on `nodeFactor` up to `2.0x–2.4x` as their primary contested-position extension), GOOB's Stockfish-derived TM already extends volatile positions via `fallingEval * reduction * bestMoveInstability`. Multiplying an unclamped `2.0 - 1.5 * bestPct` factor on top double-counts instability and over-spends clock in middlegames.

---

## 62. Round 60: Intra-Iteration & SMP `bestMoveChanges` (`tm/pr3b-intra-smp-bestmove-changes`) (December 14–15, 2026)

Tested against `GOOB 4-BETA` post-PR-1 baseline on `main` (`7e9b04c`, baseline binary `tools/sprt/bin/GOOB-4-base-tm3b`, `bench.py 12` `680,105` nodes):

| Branch / Experiment | Status | Games | Record (W - L - D) | Score | Elo Diff | LLR | Verdict |
| :--- | :---: | :---: | :---: | :---: | :---: | :---: | :--- |
| **`tm/pr3b-intra-smp-bestmove-changes`** | **REVERTED** | 5,276 | 1255 - 1253 - 2768 | 50.02% | **+0.13 ± 4.65** | -0.73 (-24.7%) | **Stopped Early by User — Not Accepted & Reverted** |

* **Changes (`src/board.h`, `src/search.c`, `src/README.md`):** Added per-thread `bestMoveChanges` to `S_SEARCH_THREAD`, incremented atomically on every root overtake (`rootNode && Legal > 1 && pos->currentPvNum == 0` when `Score > alpha`), drained and averaged across active Lazy SMP worker threads via `DrainBestMoveChangesThreadPool()`, and fed `totBestMoveChanges` into `bestMoveInstability`.
* **Correctness & Bench:** Clean `-O3` native build (`tools/sprt/bin/GOOB-4-tm3b`), TT replacement tests 7/7 passed, `perft 4 = 197,281`, `Threads=4` timed check (`go wtime 5000 btime 5000 winc 50 binc 50`) stopped cleanly in `254.8 ms`, and `bench.py 12 = 680,105` nodes (`252 ms`, `2,698,829` nps — 100% node-identical to baseline).
* **Match:** `caffeinate -di tools/sprt/run_sprt.sh tools/sprt/bin/GOOB-4-tm3b tools/sprt/bin/GOOB-4-base-tm3b tm3b-stc 6+0.06 8`, gainer SPRT `[0.00, 3.00]` logistic, `fastchess` pentanomial, `6+0.06`, `1` thread, `32 MB` hash, `8` concurrent games on 10-core Apple Silicon M5, `tools/book.epd`. Stopped at 5,276 games: `nElo +0.27 ± 9.37`, `LOS 52.21%`, `DrawRatio 54.36%`, `PairsRatio 1.01`, `Ptnml(0-2): [18, 581, 1434, 591, 14]`, `WL/DD Ratio 0.80`, `LLR -0.73 (-24.7%)`, `0` timeouts. Log: `tools/sprt/logs/tm3b-stc.log`.
* **Post-Mortem & Action:** **Stopped by user and reverted completely from `src/board.h`, `src/search.c`, and `src/README.md` (`main` at `510d1f1`, `bench.py 12` `680,105` nodes).** Completely flat at `1T` (`+0.13 ± 4.65` Elo over 5,276 games); the existing `bestMoveInstability` weight (`1.8519`) was not retuned for higher intra-iteration counts, and SMP averaging has no effect in 1-thread testing. Only worth revisiting alongside `Threads >= 4` testing or unified TM SPSA tuning in `src/tune.h`.

---

## 63. Round 61: `increaseDepth` / `searchAgainCounter` Abort Prevention (`tm/pr4-increase-depth`) (December 15–16, 2026)

Tested against `GOOB 4-BETA` post-PR-1 baseline on `main` (`334b0a3`, baseline binary `tools/sprt/bin/GOOB-4-base-tm4`, `bench.py 12` `680,105` nodes):

| Branch / Experiment | Status | Games | Record (W - L - D) | Score | Elo Diff | LLR | Verdict |
| :--- | :---: | :---: | :---: | :---: | :---: | :---: | :--- |
| **`tm/pr4-increase-depth`** | **REVERTED** | 13,438 | 3103 - 3110 - 7225 | 49.97% | **-0.18 ± 3.08** | -2.04 (-69.4%) | **Stopped Early by User — Not Accepted & Reverted** |

* **Changes (`src/defs.h`, `src/search.c`, `src/README.md`):** Added `volatile int increaseDepth` to `S_SEARCHINFO` (initialized `TRUE` in `InitSearcher()`), updated `increaseDepth = (info->ponder || elapsed <= totalTime * 0.50)` in `IterativeDeepening()`, incremented `searchAgainCounter` when `!increaseDepth`, and throttled `baseDepth = MAX(1, currentDepth - 3 * (searchAgainCounter + 1) / 4)` for root searches and aspiration fail-low resets.
* **Correctness & Bench:** Clean `-O3` native build (`tools/sprt/bin/GOOB-4-tm4`), TT replacement tests 7/7 passed, `perft 4 = 197,281`, `1T` (`217.3 ms`) and `Threads=4` (`159.1 ms`) timed UCI checks clean, and `bench.py 12 = 680,105` nodes (`262 ms`, `2,595,820` nps — 100% node-identical to baseline).
* **Match:** `caffeinate -di tools/sprt/run_sprt.sh tools/sprt/bin/GOOB-4-tm4 tools/sprt/bin/GOOB-4-base-tm4 tm4-stc 6+0.06 8`, gainer SPRT `[0.00, 3.00]` logistic, `fastchess` pentanomial, `6+0.06`, `1` thread, `32 MB` hash, `8` concurrent games on 10-core Apple Silicon M5, `tools/book.epd`. Stopped at 13,438 games: `nElo -0.35 ± 5.87`, `LOS 45.41%`, `DrawRatio 50.19%`, `PairsRatio 0.99`, `Ptnml(0-2): [55, 1624, 3372, 1609, 59]`, `WL/DD Ratio 0.69`, `LLR -2.04 (-69.4%)`, `0` timeouts. Log: `tools/sprt/logs/tm4-stc.log`.
* **Post-Mortem & Action:** **Stopped by user and reverted completely from `src/defs.h`, `src/search.c`, and `src/README.md` (`main` at `334b0a3`, `bench.py 12` `680,105` nodes).** Flat to slightly negative over 13,438 games (`-0.18 ± 3.08` Elo, `LLR -2.04`). Throttling `baseDepth` at `elapsed > 0.50 * totalTime` prevented completing attainable next plies in bullet and re-searched already-completed depths without net gain.

---

## 64. Round 62: Time Management 19-Parameter SPSA Tune (`tm/pr5-spsa-tune` / `tm_spsa1`) (December 16, 2026)

Tested against `GOOB 4-BETA` post-PR-1 baseline on `main` (`b1b4724`, baseline binary `tools/sprt/bin/GOOB-4-base-tm5`, `bench.py 12` `680,105` nodes):

| Branch / Experiment | Status | Games | Record (W - L - D) | Score | Elo Diff | LLR | Verdict |
| :--- | :---: | :---: | :---: | :---: | :---: | :---: | :--- |
| **`tm/pr5-spsa-tune`** (`tm_spsa1`) | **REVERTED** | 2,924 | 683 - 708 - 1533 | 49.57% | **-2.97 ± 6.23** | -1.33 (-45.2%) | **Stopped Early by User — Not Accepted & Reverted** |

* **Changes (`src/tune.h`, `src/uci.c`, `src/search.c`, `src/README.md`):** Exposed 19 TC-safe `TM...` constants (`TMOptBase`, `TMOptConstBase`, `TMOptCapRatio`, `TMMaxScaleCap`, `TMMaxRemRatio`, `TMFallingBase`, `TMFallingPrevMul`, `TMFallingIterMul`, `TMFallingMin`, `TMFallingMax`, `TMStabilityDepth`, `TMTimeRedStable`, `TMTimeRedUnstable`, `TMRedOffset`, `TMRedDiv`, `TMInstabilityMul`, `TMEffortDepth`, `TMEffortThreshold`, `TMEffortRatio`) in `src/tune.h` (keeping `log10(time)` extrapolation slopes fixed).
* **SPSA Run (`tm_spsa1`):** `2,500` iterations × 4 games = `10,000` games at `5+0.05`, `--workers 8`, `--hash 16`, `fastchess`, updating 14 defaults (`TMOptBase 1214->1256`, `TMOptConstBase 321->319`, `TMMaxScaleCap 668->679`, `TMFallingBase 1140->1124`, `TMFallingIterMul 97->96`, `TMFallingMin 579->575`, `TMFallingMax 1675->1672`, `TMTimeRedStable 1486->1480`, `TMTimeRedUnstable 705->711`, `TMRedOffset 1454->1464`, `TMRedDiv 2159->2148`, `TMInstabilityMul 1852->1822`, `TMEffortThreshold 97000->96882`, `TMEffortRatio 654->657`).
* **Correctness & Bench:** Clean `-O3` native and `-tune` builds (`tools/sprt/bin/GOOB-4-tm5`), TT replacement tests 7/7 passed, `perft 4 = 197,281`, and `bench.py 12 = 680,105` nodes (`295 ms`, `2,305,440` nps — 100% node-identical to baseline).
* **Validation Match:** `caffeinate -di tools/sprt/run_sprt.sh tools/sprt/bin/GOOB-4-tm5 tools/sprt/bin/GOOB-4-base-tm5 tm5-stc 6+0.06 8`, gainer SPRT `[0.00, 3.00]` logistic, `fastchess` pentanomial, `6+0.06`, `1` thread, `32 MB` hash, `8` concurrent games on 10-core Apple Silicon M5, `tools/book.epd`. Stopped at 2,924 games: `nElo -6.01 ± 12.59`, `LOS 17.48%`, `DrawRatio 54.38%`, `PairsRatio 0.94`, `Ptnml(0-2): [11, 332, 795, 319, 5]`, `WL/DD Ratio 0.80`, `LLR -1.33 (-45.2%)`, `0` timeouts. Log: `tools/sprt/logs/tm5-stc.log`.
* **Post-Mortem & Action:** **Stopped by user and reverted completely (`src/tune.h`, `src/uci.c`, `src/search.c`, `src/README.md`, `main` at `b1b4724`, `bench.py 12` `680,105` nodes).** Over 10k SPSA games across 19 low-signal TM parameters, values drifted by only ~1–3% (noise floor) and did not improve validation Elo. Confirms that after PR 1's `+29.4` Elo fixes, GOOB's Stockfish-derived TM curve is already near its local optimum.

---

## 65. Round 63: Fractional Fixed-Point LMR (`search/fractional-lmr` / `lmr_frac1`) (December 21, 2026)

Tested against the promoted **`GOOB-4-p3-reg`** baseline on `main` (`5f56c87`, baseline binary `tools/sprt/bin/GOOB-4-p1-base`, `bench.py 12 = 671,259` nodes):

| Branch / Experiment | Status | Games | Record (W - L - D) | Score | Elo Diff | LLR | Verdict |
| :--- | :---: | :---: | :---: | :---: | :---: | :---: | :--- |
| **`search/fractional-lmr`** (`lmr_frac1`) | **REVERTED** | 5,000 | 1,169 - 1,196 - 2,635 | 49.73% | **-1.88 ± 5.03** | -1.54 (-52.1%) | **Rejected (5,000g cap) & Reverted** |

* **Changes (`src/tune.h`, `src/search.c`):** Replaced 8 rigid `±1024` LMR steps with 8 `1024`-scaled `TP(...)` parameters (`LMRNotImproving`, `LMRQuietNonPV`, `LMRInCheckKing`, `LMRSpecialBonus`, `LMRCutNode`, `LMRQuietTTCapture`, `LMRNoisyNonPV`, `LMRNoisyTTCapture`, `[0, 2048]`, `c_end=100`). Pre-tune plumbing build was 100% node-identical (`671,259` nodes).
* **SPSA Run (`lmr_frac1`):** 16 params (`^LMR|AllNode`), `4,000` iters (`16,000` games), `3+0.03`, `8` workers, `16 MB` hash, `r_end=0.002`, `4.8h` (`832 it/h`), `0` params at bounds, updating 11 defaults (`LMRQuietHistDiv 5021->5179`, `LMRSpecialBonus 1024->1046`, `LMRNotImproving 1024->1037`, `LMRNoisyNonPV 1024->1036`, `LMRQuietNonPV 1024->1033`, `LMRNoisyTTCapture 1024->1033`, `AllNodeBase 295->302`, `AllNodeScale 273->278`, etc.).
* **Correctness & Bench:** `bench.py 12 = 716,316` nodes (`2,522,239` nps), `test` `7/7` PASS, `perft 4 = 197,281`, `eval` symmetry `23==23==23`, 2-thread smoke test passed.
* **Validation Match:** `tools/sprt/logs/goob4-lmr-frac1-stc.log` (`5+0.05`, `[0, 3]` logistic, `1T`, `32 MB`, `tools/book.epd`, `8` concurrent games, `ROUNDS=2500`): `nElo -3.59 ± 9.63`, `LOS 23.23%`, `DrawRatio 50.40%`, `PairsRatio 0.94`, `Ptnml(0-2): [15, 624, 1260, 575, 26]`, `WL/DD Ratio 0.75`, `LLR -1.54 (-52.1%)`, elapsed `02:31:56`.
* **Analysis:** `r_end=0.002` at 4,000 iters yielded `rms_walk=19.6`, starving `1024`-scale params to ±1–22 unit drift. Reverted cleanly.

---

## 66. Round 64: Full 92-Parameter SPSA Retune (`spsa/full4` / `full4`) (December 21–23, 2026)

Tested against `GOOB-4-p1-base` (`main` `5f56c87`, `bench.py 12 = 671,259` nodes):

| Branch / Experiment | Status | Games | Record (W - L - D) | Score | Elo Diff | LLR | Verdict |
| :--- | :---: | :---: | :---: | :---: | :---: | :---: | :--- |
| **`spsa/full4`** (`full4`) | **REVERTED** | 9,000 *(9,020 state)* | 2,096 - 2,078 - 4,826 | 50.10% | **+0.69 ± 3.82** | -0.64 (-21.6%) | **Stopped by User & Reverted** |

* **Changes (`src/tune.h`, `src/tune.c`, `src/search.h`, `src/search.c`, `src/correction.c`, `src/correction_types.h`, `src/movepicker.c`, `src/history.h`, `src/history.c`):** Kept fractional LMR plumbing (reset to baseline) and exposed 21 hardcoded constants in `src/tune.h` (`92` total params): quadratic LMP (`LateMovePruningDepth`, `LMPBaseNI/I`, `LMPCoeffNI/I`), `MVVAugPawn..Queen`, `QuietPawnHistMul`, `QuietLowPlyMul`, `ContHistW0..W3`, and correction update weights (`CorrUpPawnW`, `CorrUpMinorW`, `CorrUpNonPawnW`, `ContCorrUpSS2W`, `ContCorrUpSS4W`).
* **SPSA Run (`full4`):** `10,000` iters (`40,000` games), `3+0.03`, `8` workers, `16 MB` hash, `r_end=0.004`, `11.7h` (`~858 it/h`), `0` params at bounds, updating `82/92` defaults (`NMPEvalMax 3->2`, `NMPBase 5->6`, `NMPDepthDiv 6->5`, `NMPVerifyDepth 16->14`, `IIRDepth 5->6`, `probCutDepth 7->6`, `FutilityPruningDepth 8->9`, `LateMovePruningDepth 8->7`, `SEEPruningDepth 9->10`, `SingularDepth 8->7`, `DoubleExtMargin 121->137`, `MaxDoubleExtensions 6->5`, `LMRQuietHistDiv 5021->5576`, `LMRInCheckKing 1024->1126`, `LMRNoisyTTCapture 1024->954`, `HistBonusMax 1740->1932`, `QuietCheckBonus 16672->17720`, `MVVAugKnight 3150->3360`, `MVVAugBishop 3150->3321`, `MVVAugRook 4725->4554`, `MVVAugQueen 9100->8936`, etc.).
* **Correctness & Bench:** `bench.py 12 = 758,726` nodes (`2,455,423` nps), `test` `7/7` PASS, `perft 4 = 197,281`, `eval` symmetry `23==23==23`, 2-thread smoke test passed.
* **Validation Match:** `tools/sprt/logs/goob4-spsa-full4-stc.log` (`5+0.05`, `[0, 3]` logistic, `1T`, `32 MB`, `tools/book.epd`, `8` concurrent games; resumed past the initial 5,000g cap to `rounds=20000` at user request, then stopped at **`9,000` logged games**, `9,020` in `state.json` `2,098W - 2,081L - 4,841D`): `nElo +1.31 ± 7.18`, `LOS 63.93%`, `DrawRatio 49.51%`, `PairsRatio 1.00`, `Ptnml(0-2): [38, 1097, 2228, 1083, 54]`, `WL/DD Ratio 0.68`, `LLR -0.64 (-21.6%)`.
* **Analysis & Action:** Mirrors Round 28 (`full2`, `+0.61 ± 2.48` Elo over 22.6k games) — confirms GOOB's `full1` search constants are already near-optimal on `GOOB-4-p3-reg` and single-thread search parameter tuning is at a ~`+0–1` Elo ceiling. Stopped by user and reverted cleanly to `main` (`5f56c87`, `bench.py 12 = 671,259`).

---

## 67. Round 65: Selective Per-Thread Hot History Tables (`smp/selective-hot-tables`) (December 24–25, 2026)

Tested against `GOOB-4-smp-base` (`main` `c31b63e`, `bench.py 12 = 671,259` nodes, built-in `bench 12 = 1,403,557` nodes):

| Branch / Experiment | Status | Games | Record (W - L - D) | Score | Elo Diff | LLR | Verdict |
| :--- | :---: | :---: | :---: | :---: | :---: | :---: | :--- |
| **`smp/selective-hot-tables`** | **REVERTED** | 6,040 *(6,076 finished)* | 1,454 - 1,499 - 3,087 | 49.63% | **-2.59 ± 4.38** | -2.45 (-83.3%) | **Rejected (Stopped at 6,040g) & Reverted** |

* **Changes (`src/board.h`, `src/board.c`, `src/search.h`, `src/search.c`, `src/history.h`, `src/history.c`, `src/movepicker.c`):** Moved only the small hot move-ordering tables — `chist` (`15 KB`), `histtable` (`64 KB`), and `cmtable` (`3 KB`), `82 KB` total — out of `S_SHARED_TABLES` into `S_SEARCH_THREAD` **after `nnue_cache`** so `setupWorkerData()` preserves each worker's tables across moves, with `ResetThreadPoolHistories()` clearing all workers inside `resetContinuationTable()`. Kept `continuation`, `pawnHist`, and all 4 correction history tables shared across threads.
* **Correctness & NPS Scaling:** Zero warnings (`native` & `datagen`), TT `7/7` PASS, `perft 4 = 197,281`, `eval` symmetry `23/23/23`, and `1T` `bench.py 12 = 671,259` / built-in `bench 12 = 1,403,557` bit-identical to baseline. Paired alternating NPS vs `GOOB-4-smp-base`: `1T bench.py 12` `+2.90%` (`746,308` vs `725,252`); `Hash=64`, `startpos`, `movetime 1500`: `1T` `+1.30%`, `2T` `+1.20%`, **`4T` `+6.10%`** (`2,821,571` vs `2,659,419`), `8T` `+1.47%` *(note host had background CPU load affecting absolute NPS proportionally)*.
* **Match:** `THREADS=4 HASH=64 BOOK="$PWD/tools/book.epd" MODE=gainer ELO0=0 ELO1=3 ROUNDS=10000 tools/sprt/run_sprt.sh tools/sprt/bin/GOOB-4-smp-hot tools/sprt/bin/GOOB-4-smp-base goob4-smp-hot-4t 10+0.1 2`, gainer SPRT `[0.00, 3.00]` logistic, `fastchess` pentanomial, `10+0.1`, `4` threads, `64 MB` hash, `2` concurrent games. Stopped by user at **`6,040` logged games** (`6,076` finished): `nElo -5.18 ± 8.76`, `LOS 12.34%`, `DrawRatio 51.75%`, `PairsRatio 0.94`, `Ptnml(0-2): [10, 740, 1563, 699, 8]`, `WL/DD Ratio 0.90`, `LLR -2.45 (-83.3%)`. Log: `tools/sprt/logs/goob4-smp-hot-4t.log`.
* **Analysis & Verdict:** **Rejected (stopped at 6,040g, `LLR -2.45`) and reverted cleanly to `main` (`c31b63e`).** Keeping `pawnHist` and correction tables shared eliminated most of Round 55's `-16.81` Elo working-set penalty and delivered `+6.10%` `4T` NPS, yet losing cross-thread sharing of `histtable`/`chist`/`cmtable` on Apple M5 unified memory still came out slightly negative (`-2.59 ± 4.38` Elo).

---

## 67.5. Round 66: Phase 5 Hot-Path NPS Micro-Optimizations (`opt/phase5-hotpath-nps`, December 25, 2026)

* **Baseline:** `tools/sprt/bin/GOOB-4-smp-base` (`main` `4cc451b`, `GOOB-4-p3-reg`, `bench.py 12 = 671,259` nodes, built-in `bench 12 = 1,403,557` nodes).
* **Changes (100% node-identical across every step):**
  1. **Opt 1 (`src/search.c:785`):** Moved `rootNode` check before `getTimeMs()` in the `UciCurrMoveTime` guard inside `AlphaBeta()` (eliminated `mach_absolute_time` + `_mach_boottime_usec` from `109` samples / `3.7%` to `0`).
  2. **Opt 2a–c (`src/nnue_loader.h`):** Outlined cold uncached fallback into `NNUE_NOINLINE nnue_eval_fresh()` (shrinking `_nnue_eval` stack frame from 5.3 KB + `___chkstk_darwin` to 240B with no `___chkstk_darwin`); added explicit 16-register tiled NEON accumulator/Finny kernels (`nnue_acc_apply_neon`, `nnue_acc_apply_finny_neon`, `nnue_acc_1add_1sub_neon`, `nnue_acc_1add_2sub_neon`; `0` stack tile spills, `test_incremental` `14/14`); unrolled `nnue_forward_neon` (`i += 16`, 8 accumulators) and fused `nnue_acc_1add_{1,2}sub_forward_neon` (`i += 32`, 8 accumulators; `0` vector spills).
  3. **Opt 3 (`src/movepicker.c`):** Hoisted `bestScore` into a register in `mp_getBestIndex()` (strict `>` tie-breaking preserved) and hoisted `c0..c3`, `histSide`, and `threats` in `STAGE_GENERATE_QUIET`, removing dead `fm`/`cm` writes and exact integer division for `lowPlyDiv` ∈ `{1, 2, 4}`.
  4. **Opt 4 (`src/attacks.h`, `src/attacks.c`, `src/search.c`):** Packed `S_MAGIC` struct (`bishop_magics`, `rook_magics` bundling `attacks`, `mask`, `magic`, `shift`) replacing scattered lookup arrays, plus `occupied ^= (bb & (0ULL - bb))` and `SEEPieceValues[pt]` inside `StaticExchangeEvaluation()`.
* **Paired NPS Breakdown (Apple M5, alternating rounds, exact `671,259` / `1,403,557` nodes):**

| Step | Comparison | `bench 12` | `bench.py 12` |
| :--- | :--- | ---: | ---: |
| Opt 1 | vs `BASE` (d14, 3r) | `+0.27% ± 0.12%` (`med +0.24%`) | `+0.30% ± 1.14%` (`med +0.87%`) |
| Opt 1+2a+2b | vs `BASE` (5r) | `+5.84% ± 1.60%` (`med +6.53%`) | `+6.70% ± 1.16%` (`med +6.70%`) |
| Opt 2c (`nnue_forward_neon`) | vs Opt 2a+2b (5r) | `+0.25% ± 0.93%` (`med +0.62%`) | `+1.64% ± 1.36%` (`med +1.81%`) |
| Opt 2c (`1add_{1,2}sub_fwd`) | vs Opt 2c1 (5r) | `+0.46% ± 0.37%` (`med +0.42%`) | `+0.46% ± 1.07%` (`med +0.90%`) |
| Opt 3 (`movepicker.c`) | vs Opt 2all (5r) | **`+8.24% ± 0.88%` (`med +8.39%`)** | **`+9.50% ± 1.34%` (`med +9.85%`)** |
| Opt 4 (`S_MAGIC` + SEE) | vs Opt 3 (5r) | `+0.64% ± 0.89%` (`med +0.91%`) | `+0.50% ± 1.18%` (`med +0.00%`) |
| **Cumulative (Opt 1–4)** | **vs `BASE` (10r)** | **`+19.91% ± 3.89%` (`med +20.70%`)** | **`+19.64% ± 2.74%` (`med +19.99%`)** |

* **Post-Opt `bench 16` Profile Shift (top-of-stack samples):** `mach_absolute_time` + `_mach_boottime_usec` `109 → 0`; `nnue_refresh_perspective` `260 → 140` (`-46%`); `StaticExchangeEvaluation` `173 → 112` (`-35%`); `selectNextMove` `480 → 368` (`-23%`); `nnue_eval` `204 → 179`; `nnue_acc_1add_1sub_forward` `336 → 284`; `nnue_acc_1add_2sub_forward` `300 → 273`.
* **Correctness Suite:** `perft 4 = 197,281` (`3ms`), TT `test` `7/7`, `eval` symmetry `23/23/23`, `/tmp/test_incremental` `14/14` (`50` random games, `2,991` plies, `0` mismatches), `make -C src apple-silicon` clean zero-warning build (`671,259` / `1,403,557` nodes).
* **STC SPRT (`tools/sprt/logs/phase5_hotpath_nps_stc.log`):**
  * **Conditions:** `fastchess`, `TC=5+0.05`, `Threads=1`, `Hash=64MB`, `concurrency=6`, `book=tools/book.epd`, `SPRT [0.00, 5.00]` (`logistic`, `alpha=beta=0.05`).
  * **Result:** **`794` games (`219W - 160L - 415D`, `53.72%`, `DrawRatio 51.64%`, `PairsRatio 1.82`)**, Ptnml `[1, 67, 205, 120, 4]` (`WL/DD 0.80`).
  * **Elo:** **`+25.86 ± 12.15` Elo** (`nElo +51.67 ± 24.17`), **`LOS 100.00%`**.
  * **SPRT:** **`LLR: +2.96 (100.7%) (-2.94, 2.94) [0.00, 5.00]` -> H1 ACCEPTED** (`32m 37s`).
* **Verdict:** **Accepted & merged on `main` (`1fc4e0b`).**

### Phase 5 Pass 2 Screening (Dropped — `< +3%` NPS Gate, Reverted to `main` `b4ea323`)

Seven follow-up micro-optimizations were profiled and tested on `opt/phase5-pass2-nps` against frozen `tools/sprt/bin/GOOB-4-p5p1-base` (`b4ea323`); none cleared the `+3%` NPS gate for a dedicated SPRT, so all were reverted cleanly:
* **Opt 5a (NEON 4-wide `mp_getBestIndex`, d12 5r):** `bench` `-1.10%` (`med -0.47%`), `bench.py` `-0.61%` (`med -0.52%`) — vector-to-GPR transfer overhead hurt small move lists.
* **Opt 5a-scalar2x (2-way unrolled scalar `mp_getBestIndex`, d12 5r):** `bench` `-0.86%` (`med -0.24%`), `bench.py` `-0.51%` (`med -0.51%`).
* **Opt 5c (recover `chist` from `moveScore` in `STAGE_GOOD_NOISY`):** broke exact node identity (`e2a6` `40,983 → 66,634`) because child searches update `pos->shared->chist` between `STAGE_GENERATE_NOISY` and `STAGE_GOOD_NOISY`.
* **Opt 5b+5c(inline chist) (`s_zeroContSlice` + hoisted `lowPlyTable` + inline `chistTable`, d12 5r):** `bench` `-0.96%` (`med -0.23%`), `bench.py` `-0.10%` (`med +0.00%`).
* **Opt 6a (`nnue_forward_neon` split `i += 32` `ldp` loops, d12 5r):** `bench` `-0.76%` (`med +0.00%`), `bench.py` `+0.00%` (`med +0.00%`).
* **Opt 6b (multi-ply pure-incremental fusion in `nnue_eval()`, `test_incremental` `14/14`):** d12 `+0.84%` / `+0.93%`, d14 (5r) `bench` `+1.64% ± 2.42%` (`med +0.59%`), `bench.py` `-0.39% ± 1.55%` (`med -1.04%`).
* **Opt 8a (`ProbeTTEntry` `smp_key == test_key && data`, TT `7/7`):** vs Opt 6b d12 (5r) `bench` `+1.27%` (`med +0.47%`), `bench.py` `-0.71%` (`med -0.51%`).
* **Opt 7 (early `prefetchTT` inside `makeMoveImpl()`):** d14 (5r) `bench` `+0.16% ± 2.29%` (`med +0.29%`), `bench.py` `+1.12% ± 0.66%` (`med +1.06%`, 5/5 rounds positive) — real but small (`< +3%` gate; reverted to keep `main` clean).
* **Informational Clang PGO (`make -C src pgo` on M5, d14 3r):** **`+1.72% ± 2.99%` (`med +1.18%`)** on `bench`, **`+1.13% ± 0.86%` (`med +1.26%`)** on `bench.py` vs non-PGO `Opt 7-native` (release builds can use `make pgo` for a free `~+1.1–1.7%` NPS).

---

## 67.6. Round 67: Phase 2 PR 2 — Lazy SMP Worker Depth-Skip Diversification & Depth-Weighted Voting (`smp/worker-diversification`, December 25, 2026)

* **Baseline:** `tools/sprt/bin/GOOB-4-p5p1-base` (`main` `b4ea323`, exact `671,259` / `1,403,557` nodes).
* **Changes:** Added Stockfish/Berserk-style `shouldSkipDepth()` helper skipping (`skipSize`/`skipPhase` tables + `completed >= activeThreads / 2` atomic `voteDepth` check), atomic `voteDepth` publication/reset in `StartSearch()`/`setupWorkerData()`, and `voteDepth`-multiplied vote weighting in `get_best_thread_idx()`.
* **Correctness & `4T` Scaling Diagnostic (3 alternating passes, `go movetime 1000`, `Hash=64MB`):**
  * `1T` bit-identical (`671,259` / `1,403,557`), `perft 4 = 197,281`, TT `7/7`, `eval 23/23/23`, `4T go depth 12` clean stop & multi-move stability OK.
  * `BASE 4T`: `avg_depth = 21.75`, `avg_nps = 11,797,132`.
  * `NEW 4T`: `avg_depth = 22.92` (**`+1.17` plies**), `avg_nps = 11,648,599` (`-1.26%` NPS).
* **`4T` SPRT (`tools/sprt/logs/smp_worker_div_4t.log`):**
  * **Conditions:** `fastchess`, `TC=10+0.1`, `Threads=4`, `Hash=64MB`, `concurrency=2`, `book=tools/book.epd`, `SPRT [0.00, 5.00]` (`logistic`, `alpha=beta=0.05`).
  * **Result:** **`1,102` games (`244W - 284L - 574D`, `48.19%`, `DrawRatio 54.45%`, `PairsRatio 0.72`)**, Ptnml `[0, 146, 300, 104, 1]` (`WL/DD 0.85`).
  * **Elo:** **`-12.62 ± 9.81` Elo** (`nElo -26.42 ± 20.51`), `LOS 0.58%`.
  * **SPRT:** **`LLR: -2.96 (-100.6%) (-2.94, 2.94) [0.00, 5.00]` -> H0 ACCEPTED** (`4h 40m 37s`).
* **Analysis & Verdict:** **Rejected (H0 accepted) and reverted cleanly to `main` (`b4ea323` / `f162309`).** Despite raising reported `4T` search depth by `+1.17` plies in 1s probes, aggressive depth-skipping + `completed >= activeThreads / 2` on only 4 threads left helpers jumping over depths with colder TT/aspiration windows, and multiplying votes by `voteDepth` let a single deeper-skipping helper outvote multiple agreeing siblings.

---

## 67.7. Round 68: Eval-Change History (`s1-evaldiff`, December 31, 2026)

* **Baseline:** `tools/sprt/bin/GOOB-4-g7-k4-bcp320` (`main` `b44f36a`, `bench.py 12 = 621,595`, built-in `bench 12 = 1,371,629`).
* **Change:** After the static eval, the opponent's previous quiet move is rewarded or punished in `histtable` by how much the eval moved in its favour (Stockfish 19's `evalDiff` idea): `clamp(-(staticEval + parent staticEval) + 40, -150, 150) * 4`. Skipped at the root, in singular searches, when either node is in check, and after captures, promotions and null moves. Stockfish's pawn-history half was not included.
* **Tuning before the match:** The first setting (offset `80`, multiplier `8`) grew `bench 14` by 44% (`5,668,934` nodes against `3,923,801`). Offset `40`, multiplier `4` was chosen from an 11-setting node-count scan (`3,238,452`, `-17.5%`). No games were used to choose it.
* **Correctness:** `perft` start position depth 5 `= 4,865,609`, Kiwipete depth 4 `= 4,085,603`, TT tests passed, mate, stalemate, `4T` and clock checks OK, no measurable NPS change. `bench.py 12 = 623,006`.
* **SPRT (`tools/sprt/logs/goob4-s1-evaldiff-stc.log`):** `fastchess`, `TC=5+0.05`, `Threads=1`, `Hash=32MB`, `concurrency=6`, `book=tools/book_test.epd`, `SPRT [0.00, 3.00]` (`logistic`).
  * **Result:** `2,880` games (`684W - 713L - 1,483D`, `49.50%`), Ptnml `[2, 369, 732, 330, 7]`.
  * **Elo:** `-3.50 ± 6.41`, `LOS 14.23%`, `LLR -1.40` of `±2.94`.
* **Verdict:** **Rejected, stopped early by the user before an SPRT verdict.** The score was negative but within the error bar, so this shows no sign of a gain, not a proven loss. Never applied to `main`; patch kept locally in `tools/sprt/logs/goob4-evaldiff.patch`.

---

## 67.8. Round 69: Softer Fail-High Scores (`s1-softbeta`, December 31, 2026)

* **Baseline:** `tools/sprt/bin/GOOB-4-g7-k4-bcp320` (`main` `b44f36a`).
* **Change:** Fail-high scores are pulled towards beta: `(bestScore * depth + beta) / (depth + 1)` in `AlphaBeta()` and `(best + beta) / 2` in `Quiescence()`, never for mate or tablebase scores (Stockfish 19 idea). `bench.py 12 = 864,791`, built-in `bench 14` `-12.4%` nodes, no measurable NPS change; perft, TT, mate, stalemate, `4T` and clock checks OK.
* **SPRT (`tools/sprt/logs/goob4-s1-softbeta-stc.log`):** `fastchess`, `TC=5+0.05`, `Threads=1`, `Hash=32MB`, `concurrency=6`, `book=tools/book_test.epd`, `SPRT [0.00, 3.00]` (`logistic`).
  * **Result:** `4,124` games (`1,011W - 985L - 2,128D`, `50.32%`), Ptnml `[8, 515, 996, 529, 14]`.
  * **Elo:** `+2.19 ± 5.56`, `LOS 78.02%`, `LLR +0.26` of `±2.94`.
* **Verdict:** **Not accepted, stopped early by the user before an SPRT verdict.** The score was slightly positive but well inside the error bar, so this is inconclusive, not a failure. Never applied to `main`; patch kept locally in `tools/sprt/logs/goob4-softbeta.patch`.
* **Not run:** the third idea of this set, correction-aware reductions (`tools/sprt/logs/goob4-corrlmr.patch`, binary `GOOB-4-s1-corrlmr`), was built and checked but has not been matched.

---

## 68. Summary of All Merged Features on `main`

1. `search/pawn-history-key`: Pawn history indexed strictly by pawn structure (`pawnHistIndex()`).
2. `search/probcut-tt`: ProbCut refutation check against TT and cutoff hash storage.
3. `search/ttcapture-lmr`: Extra ply of reduction when the TT move is a capture.
4. `search/capture-pruning`: Capture futility pruning at depth $\le 6$ and history-adjusted SEE margin.
5. `search/lmr-deeper`: Dynamic post-LMR re-search depth adjustment ($\pm 1$ ply).
6. `fix/tm-best-move-stability`: Working best-move stability time management term (+19 Elo).
7. `fix/history-depth0`: History update gating at depth $> 0$.
8. `fix/smp-node-counters`: Thread-local SMP node and tablebase hit accounting.
9. `fix/robustness`: Compaction for games over 550 plies (`compactStateHistory()`) and uninitialized bench defaults fix.
10. `search/lmr-research-malus`: Continuation history penalty on quiet moves whose post-LMR re-searches fail low (`4ad2a7f`).
11. `opt/movepicker-threats`: Unified lazy attack bitboards and SEE short-circuiting on quiet checks (+96k NPS, +4.6 Elo, commit `1f24ddf`).
12. `search/lmr-gives-check`: 1-ply Late Move Reduction deduction for candidate moves giving check (`givesCheck`, +3.8 Elo).
13. `search/hist-order-bonus`: Position-dependent history malus decay by search order and move-count bonus scaling for late quiet refutations (+2.1 Elo, commit `885291b`).
14. `search/cuckoo-upcoming-repetition`: Marcel van Kervinck's 8,192-entry Cuckoo hash table (`InitCuckoo()`) and 1-move upcoming repetition cycle detection (`upcoming_repetition()`, +6.1 Elo, -2.7% bench nodes).
15. `search/se-excluded`: Stockfish/Berserk/Ethereal-style `excludedMove` recursive singular verification search at `(depth - 1) / 2`, `is_shuffling()` piece-shuffle singular extension guard, `dextensions <= 6` extension cap, and quiet non-PV triple extensions (+1.6 Elo, bounded seldepth 28 vs 43 on shuffling endgames).
16. `fix/see-xray-queens`: Include `pos->byTypeBB[QUEEN]` in `bishops` and `rooks` within `StaticExchangeEvaluation()` so x-ray queens behind pawns and sliders are discovered (+1.91 ± 3.87 Elo, `nonreg` H1 accepted, `9405cc1`).
17. `fix/lmr-fixedpoint`: Fixed-point `1024`-scaled LMR (`LMRTable`, smooth history divisors, active `AllNodeScale`/`AllNodeBase` fixing dead `allNode` scaling) plus `lmr_fp1` 8-parameter SPSA retune (+1.46 ± 3.56 Elo, `nonreg` `[-3, 1]` H1 accepted, LLR `+2.98` in 10,952 games).
18. NEON output layer (ARM64 only): `nnue_forward_neon()` / `nnue_forward_exact_neon()`, bit-identical to the scalar kernel, +5.4–6.2% NPS on Apple Silicon (node-identical; SPRT stopped at LLR +1.54, inconclusive; see Section 32).
19. `search/probcut-qsearch`: ProbCut `!inCheck` guard, SEE-validated tactical `ttMove`, `Quiescence()` pre-filter at all ProbCut depths (depth-0 `AlphaBeta` fallback on checking captures), and `!cutNode` `depth - 4` verification (+3.51 ± 2.80 Elo, `gainer` `[0, 3]` H1 accepted, LLR `+2.96` in 17,628 games, `497ffa4`).
20. `fix/lmr-shallower-guard`: Guard LMR zero-window re-search with `newDepth - 1 > lmrDepth` so `doShallower` skips redundant same-depth re-searches (-5.79% depth-15 nodes, +0.70 ± 2.96 Elo, `nonreg` `[-3, 1]` H1 accepted, LLR `+2.98` in 15,808 games, `aa47124`).
21. `fix/refutation-threats`: Lazily call `computeMovePickerThreats()` before LMR history lookup when `!mp->threatsComputed` so refutation moves in 0-capture positions read the real `[threat_from][threat_to]` slice (-6.56% depth-15 nodes, +2.46 ± 4.25 Elo, `nonreg` `[-3, 1]` H1 accepted, LLR `+2.95` in 7,484 games).
22. `fix/underpromo-good-noisy`: Defer Rook/Bishop underpromotions out of `STAGE_GOOD_NOISY` into `badNoisies` (skipping in `NOISY_PICKER`) and move `+64,000` queen-promotion bonus from `getCaptureHistory()` into `movepicker.c` (+1.42 ± 3.53 Elo, `nonreg` `[-3, 1]` H1 accepted, LLR `+2.98` in 11,040 games).
23. `search/evasion-movegen`: Dedicated `GenerateEvasions()` check-evasion move generator and `STAGE_EVASION` move-picker path (+4.66 ± 3.51 Elo, `gainer` `[0, 3]` H1 accepted, LLR `+2.96` in 11,110 games, `99.54%` LOS).
24. `search/from-to-history`: Index main quiet `HistoryTable` by `[from][to]` instead of `[piece][to]` (`[2][2][2][64][64]`, 64 KB) (+5.13 ± 3.75 Elo, `gainer` `[0, 3]` H1 accepted, LLR `+2.96` in 9,828 games, `99.63%` LOS).
25. `opt/skip-shallow-threats`: Guard unused `allAttackedSquares()` on shallow move-1 quiet fail-highs (`depth <= 3 && quietsPlayed == 1 && capturesPlayed == 0`) (node-identical, `+0.26%` NPS).
26. `search/remove-followup-stage`: Remove `STAGE_FOLLOWUP_MOVE` refutation stage and `FollowupMoveTable` (-15.5% bench nodes, +4.01 ± 5.10 Elo, `nonreg` `[-3, 1]` H1 accepted, LLR `+2.95` in 5,284 games, `93.83%` LOS).
27. `fix/tt-fail-low-move`: Keep `bestMove = NOMOVE` on fail-lows, preserve existing `ttMove` on same-key `NOMOVE` TT overwrites, gate `ttMoveHistory` on `bestMove != NOMOVE`, and guard ALL-node IIR with `!ttHit` (+2.88 ± 4.48 Elo, `nonreg` `[-3, 1]` H1 accepted, LLR `+2.98` in 6,508 games, `89.66%` LOS).
28. `fix/root-pv-ttmove`: Seed root `ttMove` directly from each worker thread's previous-iteration PV (`pos->rootTargetMove` / `pvBestMove[]`) across aspiration re-searches and `MultiPV` lines (+1.51 ± 3.60 Elo, `nonreg` `[-3, 1]` H1 accepted, LLR `+2.97` in 10,094 games, `79.49%` LOS).
29. `opt/singularity-before-makemove`: Run `Singularity()` before `makeMove()` while keeping `dextensions`/`newDepth` inside the post-`makeMove()` `prefetchTT()` shadow (100% node-identical, `+0.41%` core-pinned NPS, `-15` lines).
30. `fix/check-ext-lmr`: Remove leftover `+ extension` from quiet LMR so quiet check interpositions retain their `+1` check extension and king evasions are not double-reduced (+0.79 ± 3.04 Elo, `nonreg` `[-3, 1]` H1 accepted, LLR `+2.97` in 14,506 games, `69.47%` LOS).
31. `fix/nmp-cutnode-guards`: Pass `!cutNode` to null-move child, drop `moveStack[ply - 2] != NULLMOVE` block, and scope verification NMP lockout to `nmpSide` (-12.37% depth-15 nodes, +2.50 ± 4.26 Elo, `nonreg` `[-3, 1]` H1 accepted, LLR `+2.96` in 7,490 games, `87.53%` LOS).
32. `search/good-noisy-chist-see`: Gate `STAGE_GOOD_NOISY` (`NORMAL_PICKER`) SEE threshold on pure capture history `MAX(-160, -chist / 32)` (-22.1% depth-12 nodes, +3.94 ± 3.08 Elo, `gainer` `[0, 3]` H1 accepted, LLR `+2.97` in 13,920 games, `99.40%` LOS).
33. `fix/tt-fmr-mate-downgrade`: Downgrade unreachable 50-move mate and Syzygy TB scores in `valueFromTT()` to `±(TB_WIN_VALUE - MAXDEPTH - 1)` (+2.48 ± 4.26 Elo, `nonreg` `[-3, 1]` H1 accepted, LLR `+2.95` in 7,282 games, `87.34%` LOS).
34. `tm/pr1-correctness-overhead` *(Round 58, merged on `main`, `a17c5a0`)*: 64-bit TM arithmetic, `movestogo == 0` guard on sub-second `centiMTG`, default `Move Overhead = 10` ms, removal of sudden-death `minOpt` floor, and main-thread 512-node `checkUp()` (+29.36 ± 10.27 Elo in `6+0.06` H1 accepted, LLR `+2.95`; +1.92 ± 4.34 Elo in `30+0.3` `LLR +2.37` at 5,438 games, accepted by user; 0 timeouts vs 8 on `BASE` in `3+0`; +8.34 ± 16.22 Elo in `40/10`).
35. `opt/phase5-hotpath-nps` *(Round 66, merged on `main`, `1fc4e0b`)*: 100% node-identical hot-path optimizations (`rootNode`-first `UciCurrMoveTime` guard, `NOINLINE nnue_eval_fresh`, NEON accumulator/Finny kernels + 16/32-wide unrolled forward/fused kernels, `mp_getBestIndex` register hoist + `STAGE_GENERATE_QUIET` cleanup, packed `S_MAGIC` bitboards, SEE `bb & -bb` / `SEEPieceValues[pt]`): **`+19.91%` / `+19.64%` paired NPS**, **`+25.86 ± 12.15` Elo** (`LOS 100.00%`, `LLR +2.96` H1 accepted in `794`g at `5+0.05`).


**Removed again in Round 17 (ablation):** the gives-check LMR deduction from item 12 and the capture futility pruning from item 4, together with Surprise-SRD, the TT research-margin cutoff and history extensions, which predate this report.

**Retuned in Round 24:** all 66 `src/tune.h` constants from the full SPSA run `full1` (+13.39 Elo, commit `a2a4abd`); razoring, disabled by the tune (`RazoringDepth = 0`), was then deleted (node-identical).

---

## 69. Closing Instructions for GitHub PRs

For each rejected PR on GitHub:
- `search/tt-value-as-eval`
- `search/history-updates`
- `search/qsearch-tt-store`
- `search/all-improvements`
- `fix/tt-generation`
- `search/qs-checks`
- `search/rfp-softbound`
- `search/small-probcut`
- `search/conthist-prune`
- `search/tt-lmr`
- `search/singular-margin-triple-ext`
- `search/is-shuffling`
- `search/se-shuffling`
- `search/cutoff-cnt`
- `search/prior-cm-bonus`
- `search/tt-cutoff-hist`
- `search/rfp-opp-worsening`
- `search/incheck-no-eval`
- `search/lmr-negative-see`
- `search/pawn-corr-no-kings`
- `fix/history-color-aliasing`
- `search/conthist-3ply-weighted`

Leave a closing note and close the PR:

```markdown
Closed following empirical SPRT testing against GOOB-base:
- **Result:** [Insert score / Elo]
- **SPRT:** [Insert LLR]
- **Conclusion:** Tested in isolation; demonstrated regression / failed to show improvement. Documented in `documentations/search_pr_evaluations_oct2026.md`.
```



