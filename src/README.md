# GOOB Chess Engine – Source Directory (`/src`)

This directory contains the complete C source code for **GOOB 4-BETA**, a high-performance, UCI-compliant chess engine developed by Gabriel Montes.

---

## Table of Contents
1. [Architectural Overview](#architectural-overview)
2. [File-by-File Reference](#file-by-file-reference)
3. [Subdirectories & Assets](#subdirectories--assets)
4. [Compilation & Multi-ISA Build System](#compilation--multi-isa-build-system)
5. [UCI Protocol & Supported Options](#uci-protocol--supported-options)
6. [Design Details & Key Invariants](#design-details--key-invariants)
7. [License Headers](#license-headers)

---

## Architectural Overview

* **Board Representation:** Little-Endian Rank-File (A1 = 0, H8 = 63) bitboards (`byTypeBB` for piece types 1..6, `byColorBB` for white/black occupancy) paired with an 8-bit mailbox array (`pieces[64]`).
* **State Management:** Linked [`StateInfo`](file:///home/gabriel/Desktop/ChessEngineGoobC/src/board.h#L83-L99) nodes (`pos->st->previous`). Rolling back moves via [`takeMove()`](file:///home/gabriel/Desktop/ChessEngineGoobC/src/makemove.c#L443-L485) restores the pointer without recomputing Zobrist keys, 50-move counters, castling permissions, or en-passant squares.
  The game history lives in `stateTable[MAXGAMESMOVES]` (550 states). When a `position ... moves` list outgrows it, [`compactStateHistory()`](file:///home/gabriel/Desktop/ChessEngineGoobC/src/board.c) keeps the newest 275 states (repetition detection never looks further back than the fifty-move counter) and `gamePlyOffset` keeps `hisPly + gamePlyOffset` equal to the real game ply for time management, WDL output and FENs.
* **Move Generation & Legality:** Pseudo-legal bulk bitboard generation with hardware PEXT (BMI2) attack lookups (and fallback to magic bitboards). Legality is tested dynamically on-the-fly via [`legal()`](file:///home/gabriel/Desktop/ChessEngineGoobC/src/makemove.c#L158-L229) using pin and king-ray masks without making/unmaking moves.
* **Evaluation:** Schoenemann-0.5.0 style NNUE architecture:
  * Topology: `(768xK -> 1024)x2 -> 1x8 buckets` (`K = NNUE_KING_BUCKETS`, default `4` factorized king buckets, or `1`) with Squared Clipped ReLU (SCReLU) activation.
  * Perspective horizontal king mirroring (`NNUE_MIRROR`, default `1`): when a perspective's own king is on files `e..h` (`(king_sq & 7) >= 4`), all piece squares for that perspective are horizontally mirrored (`sq ^= 7`), folding king files into `a..d` (`c1`/`g1` both map to `c1`).
  * Perspective king buckets (`NNUE_KING_BUCKETS`, default `4`, supports `1`, `4`, or `8`): when `NNUE_KING_BUCKETS=4`, each perspective's feature table is indexed by `bucket * 768 + feat768` using `NNUE_KingBucket[rel_ksq]` (`0`=castled corner `a1,b1,g1,h1`; `1`=back-rank center `c1..f1`; `2`=2nd rank `a2..h2`; `3`=ranks `3..8`; `K=8` splits `a2/b2/g2/h2`, `c2..f2`, rank 3, rank 4, ranks 5–6, and ranks 7–8). Ordinary king moves within the same `(flip, bucket)` pair remain $\mathcal{O}(1)$ incremental updates; crossing a mirror or king-bucket boundary triggers a single-perspective Finny table accumulator refresh (`dp->refresh[side]`).
  * Finny table accumulator cache (`pos->search->nnue_cache[color][flip][bucket]`): per-thread cache storing the last refreshed accumulator and piece bitboards for each `(color, flip, bucket)` slot so boundary refreshes apply only the bitboard diff (`cur ^ prev`) instead of summing all pieces on the board.
  * Optional threat inputs (`NNUE_THREATS=7`, default `0` = off as in the production net): 5,376 more features per perspective saying which enemy piece types attack each non-king piece (codes `0..5` = P N B R Q K) and whether an own pawn defends it (code `6`), indexed `code * 768 + color * 384 + piece_type * 64 + (sq ^ flip)` without king buckets. Their `int8` rows feed only the first `NNUE_THR_WIDTH` (`512`) neurons. `0` builds the piece-only architecture, `3` uses every attacker and defender type (9,216 features).
  * Quantized SIMD inference routines (AVX-512, AVX2, NEON, and scalar fallbacks) with `GOOBNNUE` v2/v3/v5 architecture trailer verification. The threat rows have hand-written kernels for NEON, AVX2 and AVX-512; x86 CPUs without AVX2 use plain loops.
* **Correction History:** Multi-table evaluation error correction indexed by pawn-king hash, minor-piece hash, dual non-pawn material hashes, and 2-ply / 4-ply continuation moves.
* **Search:** Alpha-Beta with Principal Variation Search (PVS), Iterative Deepening, Aspiration Windows, Singular Extensions (including double/triple extensions, shuffling guard, and multicut), ProbCut, Null Move Pruning with verification, Beta Pruning (RFP), IIR, Late Move Pruning (LMP), Futility Pruning, and SEE pruning.
* **Transposition Table:** 4-entry, 64-byte buckets (matching an x86 L1 cache line), lockless SMP key verification combining `posKey` and `smp_data`, and age/depth replacement.
* **Endgame Tablebases:** Syzygy 3–7 men support integrated via Fathom probe at root and interior nodes.
* **Parallel Search:** Lazy SMP with thread voting across threads wrapped by [`tinycthread`](file:///home/gabriel/Desktop/ChessEngineGoobC/src/tinycthread.c).

---

## File-by-File Reference

### Board & Move Representation
* **[`defs.h`](file:///home/gabriel/Desktop/ChessEngineGoobC/src/defs.h) / [`defs.c`](file:///home/gabriel/Desktop/ChessEngineGoobC/src/defs.c):** Global constants, piece types (`PAWN`..`KING`), piece colors (`WHITE`, `BLACK`), square enums (`A1`..`H8`), piece arrays, align64 allocation wrappers (`goob_aligned_alloc`, `goob_aligned_free`), bit-counting macros, search limits, and [`S_SEARCHINFO`](file:///home/gabriel/Desktop/ChessEngineGoobC/src/defs.h) carrying search parameters, limits (including `softNodeSet` / `softNodeLimit`), and programmatic search hooks (`silent`, `bestMove`, `bestScore` used by `tools/datagen.c`).
* **[`board.h`](file:///home/gabriel/Desktop/ChessEngineGoobC/src/board.h) / [`board.c`](file:///home/gabriel/Desktop/ChessEngineGoobC/src/board.c):** Defines [`S_BOARD`](file:///home/gabriel/Desktop/ChessEngineGoobC/src/board.h#L102-L142), [`StateInfo`](file:///home/gabriel/Desktop/ChessEngineGoobC/src/board.h#L83-L99), [`S_SEARCH_THREAD`](file:///home/gabriel/Desktop/ChessEngineGoobC/src/board.h#L33-L58), and [`S_SHARED_TABLES`](file:///home/gabriel/Desktop/ChessEngineGoobC/src/board.h#L69-L81). Implements FEN parsing ([`ParseFEN`](file:///home/gabriel/Desktop/ChessEngineGoobC/src/board.c#L153)), board resetting ([`ResetBoard`](file:///home/gabriel/Desktop/ChessEngineGoobC/src/board.c#L288)), board printing, vertical/color board mirroring ([`MirrorBoard`](file:///home/gabriel/Desktop/ChessEngineGoobC/src/board.c)), horizontal file mirroring ([`HMirrorBoard`](file:///home/gabriel/Desktop/ChessEngineGoobC/src/board.c)), material list updates, and stack initializations.
* **[`bitboards.h`](file:///home/gabriel/Desktop/ChessEngineGoobC/src/bitboards.h) / [`bitboards.c`](file:///home/gabriel/Desktop/ChessEngineGoobC/src/bitboards.c):** Bitboard lookup tables (`FileBBMask`, `RankBBMask`, `BetweenBB`, `LineBB`) and manipulation utilities (LSB extraction, clearing least significant bits, bitboard printing).
* **[`hashkeys.h`](file:///home/gabriel/Desktop/ChessEngineGoobC/src/hashkeys.h) / [`hashkeys.c`](file:///home/gabriel/Desktop/ChessEngineGoobC/src/hashkeys.c):** 64-bit Zobrist keys for positions (`posKey`), pawn-king structures (`pkHash`), non-pawn material keys per color (`npHash`), and minor pieces (`minorHash`).
* **[`makemove.h`](file:///home/gabriel/Desktop/ChessEngineGoobC/src/makemove.h) / [`makemove.c`](file:///home/gabriel/Desktop/ChessEngineGoobC/src/makemove.c):** Core board transition functions:
  * [`makeMove()`](file:///home/gabriel/Desktop/ChessEngineGoobC/src/makemove.c#L350) / [`makeMoveQSearch()`](file:///home/gabriel/Desktop/ChessEngineGoobC/src/makemove.c#L354): Shared inlined `makeMoveImpl()` copies only the 46-byte persistent prefix of [`StateInfo`](file:///home/gabriel/Desktop/ChessEngineGoobC/src/board.h#L112-L129), writes compact 12-byte [`DirtyPiece`](file:///home/gabriel/Desktop/ChessEngineGoobC/src/board.h#L27-L35) records directly into `pos->search->dirtyPieces[childPly]`, maintains cached `pos->kingSq[2]`, updates Zobrist hashes incrementally (skipping castling-key XORs when `castleRights == 0`), and checks repetitions. Pin masks (`blockersForKing`) are deferred lazily until `legal()` needs them, and `makeMoveQSearch()` also defers `checkersBB` so QSearch TT/stand-pat/delta cutoffs pay zero attack-table overhead.
  * [`takeMove()`](file:///home/gabriel/Desktop/ChessEngineGoobC/src/makemove.c#L358): Reverses piece positions and restores `pos->st = pos->st->previous`.
  * [`makeNullMove()`](file:///home/gabriel/Desktop/ChessEngineGoobC/src/makemove.c#L402) / [`takeNullMove()`](file:///home/gabriel/Desktop/ChessEngineGoobC/src/makemove.c#L440): Null-move transitions for Null Move Pruning; aliases `pos->search->accIdx[childPly]` to the parent's accumulator slot for zero-copy NNUE handling and defers pin computation lazily.
  * [`legal()`](file:///home/gabriel/Desktop/ChessEngineGoobC/src/makemove.h): Fast inlined on-the-fly pseudo-legal move validator with lazy check/pin population, cached `pos->kingSq[us]`, an ultra-fast non-pinned fast path (3 bitwise tests for ordinary non-king moves when not in check), king moves against occupied masks, check evasions (including en passant capturing the checking pawn or blocking a single checking slider ray via `BetweenBB`), castling checks, and king-slider pins.
  * [`moveIsTactical()`](file:///home/gabriel/Desktop/ChessEngineGoobC/src/makemove.h), [`moveEstimatedValue()`](file:///home/gabriel/Desktop/ChessEngineGoobC/src/makemove.h), and [`MoveBestCaseValue()`](file:///home/gabriel/Desktop/ChessEngineGoobC/src/makemove.h): Inlined tactical classification and move value estimators.
  * `update_slider_blockers()`: Computes the side to move's king blockers lazily on first `legal()` call, scanning snipers on the empty-board rays (`rook_pseudo_attacks` / `bishop_pseudo_attacks`) with an early exit when no enemy snipers exist.

### Attacks & Move Generation
* **[`attacks.h`](file:///home/gabriel/Desktop/ChessEngineGoobC/src/attacks.h) / [`attacks.c`](file:///home/gabriel/Desktop/ChessEngineGoobC/src/attacks.c):** Slider and leaper attack generation. Uses `_pext_u64` under BMI2 (`PEXT_ATTACKS`) with fallback to magic bitboards via packed per-square `S_MAGIC` entries (`bishop_magics`, `rook_magics` bundling `attacks`, `mask`, `magic`, and precomputed `shift`). Inlines `allAttackersToSquare()` and features ray pre-filtering in `attackersToKingSq()` using `bishop_pseudo_attacks` and `rook_pseudo_attacks` to bypass magic/PEXT table lookups when rays are empty.
* **[`movegen.h`](file:///home/gabriel/Desktop/ChessEngineGoobC/src/movegen.h) / [`movegen.c`](file:///home/gabriel/Desktop/ChessEngineGoobC/src/movegen.c):** Move generation routines. All three generators share one inline core, `generate()`, that is specialized at compile time for the side to move and the move type (all / noisy / quiet); moves are written through a local list cursor. The emission order is fixed (pawns, knights, bishops, rooks, queens, castling, king; within a piece captures before quiets) because the move picker breaks score ties by list position:
  * [`GenerateAllMoves()`](file:///home/gabriel/Desktop/ChessEngineGoobC/src/movegen.c#L204): Full pseudo-legal generator.
  * [`GenerateAllNoisy()`](file:///home/gabriel/Desktop/ChessEngineGoobC/src/movegen.c#L212): Captures and promotions only.
  * [`GenerateAllQuiet()`](file:///home/gabriel/Desktop/ChessEngineGoobC/src/movegen.c#L221): Non-tactical moves only; appends to the list after the noisy moves.
  * [`GenerateEvasions()`](file:///home/gabriel/Desktop/ChessEngineGoobC/src/movegen.c): Dedicated check-evasion generator (king moves always; in single check, captures of the checker, ray interpositions on `BetweenBB`, and en passant when capturing the checking pawn or blocking a slider check).
  * [`moveIsPseudoLegal()`](file:///home/gabriel/Desktop/ChessEngineGoobC/src/movegen.c#L230): Rapid pseudo-legality validator for TT, killer, counter and follow-up moves.

### Move Ordering & History Heuristics
* **[`movepicker.h`](file:///home/gabriel/Desktop/ChessEngineGoobC/src/movepicker.h) / [`movepicker.c`](file:///home/gabriel/Desktop/ChessEngineGoobC/src/movepicker.c):** Staged move selection:
  1. Hash move from Transposition Table.
  2. Winning & equal noisy moves:
     * Score = capture history + a victim bonus (`MVVAugment`: Pawn 700, Knight/Bishop 3150, Rook 4725, Queen 9100; quiet promotions count as a pawn victim). There is no attacker (LVA) term here.
     * Promotions are scored in `movepicker.c` (+64,000 for queen promotions, +15,000 for knight promotions, -50,000 for bishop/rook underpromotions) so `getCaptureHistory()` returns pure capture history for SEE pruning and LMR; bishop/rook underpromotions are deferred immediately out of `STAGE_GOOD_NOISY` into `STAGE_BAD_NOISY` (and skipped in `NOISY_PICKER` for QSearch/ProbCut).
     * Gated by Static Exchange Evaluation (`SEE >= MAX(-160, -chist / 32)` in the main search, `SEE >= threshold` in `NOISY_PICKER`); failures are deferred to the bad noisy stage.
  3. Killer moves 1 & 2 (with duplicate elimination ensuring `killer2 != killer1`).
  4. Counter move (keyed by opponent's previous move).
  5. Quiet moves: scored by butterfly + continuation + pawn history + root low-ply history + threat escape/entry bonuses + safe check bonuses. Caches unified threat bitboards on the move picker (`computeMovePickerThreats()`) to eliminate duplicate slider ray traversals, and short-circuits Static Exchange Evaluation for safe and losing check bonus candidates; loop invariants (4 continuation-history slices `c0..c3`, `histSide`, `threats`, `pawnHistIndex(pos)`, `pawnTable`, `lowPlyTable`, and `basePiece`) are hoisted out of the candidate loop, avoiding dead `fm`/`cm` writes and runtime division when `lowPlyDiv` is 1, 2, or 4. `mp_getBestIndex()` hoists `bestScore` into a register while preserving strict `>` tie-breaking. `AlphaBeta()` likewise defers `getHistoryFast()`/`getCaptureHistory()` until a pruning or LMR check reads them (skipping history lookups on move-1 cutoffs and lazily populating `computeMovePickerThreats()` before LMR lookups so refutation moves in 0-capture positions read the real threat slice), hoists node-invariant continuation/pawn indices, and passes `NULL` PV pointers to zero-window searches.
  6. Bad noisy moves (losing captures sorted by least material loss first: `(victimVal - attackerVal) * 16 + chist / 16` to maximize cutoff probability).
  7. Bad quiet moves (moves below `GoodQuietThreshold`).
  * **Check evasions (`STAGE_EVASION_TABLE` $\to$ `STAGE_GENERATE_EVASIONS` $\to$ `STAGE_EVASION`):** When `pos->st->checkersBB != 0`, switches to `GenerateEvasions()` (skipping killer/counter/followup lookups and skipping threat/history scoring on single-evasion replies), ordering tactical evasions (MVV-LVA + capture history / 4 + promotion bonus) ahead of quiet evasions (quiet history + `2 * pawnHist`).
* **[`history.h`](file:///home/gabriel/Desktop/ChessEngineGoobC/src/history.h) / [`history.c`](file:///home/gabriel/Desktop/ChessEngineGoobC/src/history.c):**
  * Butterfly history with threat context (`[side][threat_from][threat_to][from][to]`).
  * Capture history (`[piece][threat_from][threat_to][to][captured]`).
  * Continuation history across 4 slots (1, 2, 4, 6 plies back), including single-move continuation updates (`updateContinuationHistories`).
  * Low-ply butterfly history (first 5 plies near the root).
  * Pawn history indexed strictly by pawn structure Zobrist key (king zobrist keys stripped from `pkHash` via `pawnHistIndex()`).
  * Gravity formula updates: `entry += bonus - entry * abs(bonus) / D`. History updates are gated at depth $> 0$ to prevent inverted bonuses/maluses on horizon check evasions.
  * Position-dependent malus decay by search order (`actualMalus * HistMalusDecay / 1024`), penalizing earlier-tried quiet moves more heavily than late failures.
  * Move-count bonus scaling (`HistMoveCountBonusMul`) for cutoff moves found deep in the quiet search list (`quietsTried > HistMoveCountThreshold`).

### Evaluation & NNUE
* **[`nnue_loader.h`](file:///home/gabriel/Desktop/ChessEngineGoobC/src/nnue_loader.h) / [`nnue_loader.c`](file:///home/gabriel/Desktop/ChessEngineGoobC/src/nnue_loader.c):**
  * Schoenemann 0.5.0 NNUE architecture inference engine ([`nnue_eval()`](file:///home/gabriel/Desktop/ChessEngineGoobC/src/nnue_loader.c#L1099), `768 * NNUE_KING_BUCKETS` input features, `NNUE_HIDDEN_SIZE` hidden default `1024`, 8 material buckets) with compile-time horizontal king mirroring (`NNUE_MIRROR`, default `1`), optional Pairwise CReLU (`NNUE_PAIRWISE`, default `0`), and perspective king buckets (`NNUE_KING_BUCKETS`, default `4`, supports `1`, `4`, or `8`).
  * AVX-512, AVX2, NEON (ARM64) and scalar forward passes featuring 4- and 8-chain unrolled accumulators and exact/fast int16 dot-product kernels. On ARM64 (`__aarch64__` + `__ARM_NEON`, unless `-DNNUE_NO_SIMD`) `nnue_forward_neon()` is unrolled `i += 16` with 8 independent `int32x4_t` accumulators using the same int16 `w * v` then widening multiply-accumulate trick as AVX2 (`vmulq_s16` + `vmlal_s16`/`vmlal_high_s16`), with `nnue_forward_exact_neon()` for nets whose output weights exceed `NNUE_FAST_OUT_W_LIMIT`. Explicit 16-register tiled NEON accumulator kernels (`nnue_acc_apply_neon`, `nnue_acc_apply_finny_neon`) and 8-register incremental kernels (`nnue_acc_1add_1sub_neon`, `nnue_acc_1add_2sub_neon`) eliminate stack-tile spills during Finny refreshes. The cold uncached fallback in `nnue_eval()` is outlined into `NNUE_NOINLINE nnue_eval_fresh()` so `nnue_eval()` stays on a 240-byte stack frame without `___chkstk_darwin`. All NEON kernels are bit-identical to the scalar reference kernels.
  * Dual-perspective lazy accumulator updates through [`nnue_update_accumulators_to_ply()`](file:///home/gabriel/Desktop/ChessEngineGoobC/src/nnue_loader.h) with per-ply accumulator indirection (`accIdx[MAXDEPTH]`) for zero-copy null moves: uses a fused 1-ply update+forward fast path (`nnue_acc_1add_1sub_forward` / `nnue_acc_1add_2sub_forward` across AVX-512, AVX2, 8-chain unrolled `i += 32` NEON, and scalar) when the parent accumulator is already computed and no boundary was crossed, uses the synchronized dual-perspective path for multi-ply chains, and falls back to single-pass dual-store Finny-table cached refresh (`nnue_acc_apply_finny`) when a perspective's king crossed a boundary or exceeds `NNUE_REFRESH_THRESHOLD` (32 plies).
  * Specialized `restrict`-qualified SIMD update kernels for quiet moves (`1add_1sub`, unrolled across 8 256-bit AVX2 registers), captures (`1add_2sub`), fused 1-ply update+forward passes, and single-pass Finny cache refreshes, using cached `acc->flip[p]` (`0` or `7`) and `acc->bucket[p]` (`0..NNUE_KING_BUCKETS-1`).
  * Threat-input updates (`NNUE_THREATS != 0`, replaces the piece-only update paths above): `nnue_get_state()` stores piece bitboards plus one bitboard per relation code in each accumulator (`NNUE_State`), using Kogge-Stone fills for both sides at once (`nnue_all_attacks()`; NEON, AVX2, and AVX-512 with two directions per register; table lookups on CPUs without AVX2). `nnue_update_threat_acc()` starts each perspective from its nearest computed ancestor (up to 8 plies back) with the same mirror and bucket, or from the Finny entry; `nnue_delta()` turns the XOR of the two states into row changes, and `nnue_apply_both_fwd()` applies them and evaluates both perspectives in one pass. On ARM CPUs with `i8mm` the output layer uses byte dot products (`vusdotq_s32`); x86 uses the 16-bit `mullo` + `madd` form. The `universal` build picks the x86 kernels at startup through function pointers, like the other accumulator kernels; without AVX2, `nnue_can_fuse()` is false and the update and the forward pass run separately. `nnue_refresh_accumulator()` only marks accumulators as stale. NEON, scalar and x86 builds give identical results.
  * Precomputed 64-byte `s_piece_offset` table and bit-shift feature row addressing (`<< 10`).
  * Weight loading from embedded binary via [`incbin.h`](file:///home/gabriel/Desktop/ChessEngineGoobC/src/incbin.h) or external file (`EvalFile` UCI option), verifying the 48-byte `GOOBNNUE` v2/v3/v5 architecture trailer (`mirror`, `pairwise`, `king_buckets`, `hidden_size`, `output_buckets`, and for v5 the threat set and width) against the compiled engine flags and invalidating all threads' Finny caches (`nnue_clear_caches()`) before replacing active weights. On Linux the weights are allocated on 2 MB pages when the system allows it (`madvise`, as for the hash table), which is about 2% faster with a threat net and at most 1% with the production net.
* **[`correction_types.h`](file:///home/gabriel/Desktop/ChessEngineGoobC/src/correction_types.h), [`correction.h`](file:///home/gabriel/Desktop/ChessEngineGoobC/src/correction.h) / [`correction.c`](file:///home/gabriel/Desktop/ChessEngineGoobC/src/correction.c):** Four-table correction history blending pawn structure, minor pieces, non-pawn material per color, and 2-ply / 4-ply continuation corrections into static evaluations.

### Search & Transposition Table
* **[`search.h`](file:///home/gabriel/Desktop/ChessEngineGoobC/src/search.h) / [`search.c`](file:///home/gabriel/Desktop/ChessEngineGoobC/src/search.c):**
  * [`AlphaBeta()`](file:///home/gabriel/Desktop/ChessEngineGoobC/src/search.c#L231): PVS search implementation containing:
    * Mate distance pruning and Cuckoo upcoming repetition detection (`upcoming_repetition()`).
    * TT probing and cutoffs.
    * Syzygy tablebase WDL probing at interior nodes.
    * Hindsight depth adjustments (+1 extension / -1 reduction).
    * Beta Pruning / RFP ($D \le 9$).
    * Null Move Pruning (`!cutNode` child alternation, side-scoped verification search via `nmpSide` at $D \ge 16$).
    * Internal Iterative Reduction (IIR) with all-node bias (guarded by `!ttHit` on ALL-nodes so fail-low TT entries without a move do not repeatedly trigger extra reductions).
    * ProbCut ($D \ge 7$, non-PV, not in check) with TT refutation check (`!(ttHit && ttDepth >= depth - 3 && ttValue < rBeta)`), SEE-validated tactical `ttMove` ordering, `Quiescence()` pre-filtering at all ProbCut depths (falling back to depth-0 `AlphaBeta` if the capture gives check), `!cutNode` `depth - 4` verification, and verified cutoff storage in TT.
    * Quiet pruning: Futility Pruning, Late Move Pruning (LMP), CounterMove/Followup pruning.
    * Tactical pruning: history-adjusted SEE margin on captures.
    * Static Exchange Evaluation (SEE) pruning on quiet and noisy moves (using `bb & (0ULL - bb)` LSB isolation and direct `SEEPieceValues[pt]` lookup inside the exchange loop); `UciCurrMoveTime` reporting in `AlphaBeta()` short-circuits on `rootNode` before calling `getTimeMs()`.
    * Singular Extensions ($D \ge 8$, non-mate/TB TT move, verified via `excludedMove` recursive `AlphaBeta` at `(depth - 1) / 2`, margin scaled by fail-high `ttMoveHistory`), double and quiet non-PV triple extensions (capped at `dextensions <= 6` and guarded against back-and-forth piece shuffling via `is_shuffling()`), negative extensions, and multicut.
    * Check extensions.
    * Late Move Reduction (LMR) fixed-point (`1024`-scaled, `1024 = 1 ply`) table (`LMRTable[64][64]`) with smooth history scaling, `allNode` scaling (`AllNodeScale`/`AllNodeBase`), and adjustments for check evasions, PV, improving, cut nodes, and tactical TT moves (`ttCapture`).
    * Post-LMR re-search depth adjustments: $+1$ ply when beating the previous best score by `LMRDeeperMargin`, $-1$ ply when barely scraping past by less than `LMRShallowerMargin`, guarded by `newDepth - 1 > lmrDepth` so `doShallower` skips redundant same-depth zero-window re-searches.
    * Post-LMR re-search history penalty: quiet moves that trigger a full-depth re-search but fail low (`Score <= alpha`) receive a continuation history malus (`-stat_bonus(resDepth)`), penalizing false alarms.
  * [`Quiescence()`](file:///home/gabriel/Desktop/ChessEngineGoobC/src/search.c#L141): Stand-pat with 50-move deflation, delta pruning, and SEE-gated noisy move picking.
  * [`IterativeDeepening()`](file:///home/gabriel/Desktop/ChessEngineGoobC/src/search.c#L1190): Root iterative loop, Aspiration Windows, MultiPV support, per-thread previous-iteration PV root `ttMove` seeding (`pos->rootTargetMove`), soft time management (eval drop, best move flip instability via local `lastBestMoveDepth`, root effort), soft node limit (`info->softNodeSet` / `info->softNodeLimit` checked at iteration boundaries), single legal move cutoff, main-thread 512-node `checkUp()` time/node polling, and programmatic search hooks (`info->silent` suppresses all UCI output, while `info->bestMove` and `info->bestScore` export search outcomes to programmatic drivers like `tools/datagen.c`).
  * Thread pool management: [`EnsureThreadPool()`](file:///home/gabriel/Desktop/ChessEngineGoobC/src/search.c#L1705) and [`FreeThreadPool()`](file:///home/gabriel/Desktop/ChessEngineGoobC/src/search.c#L1787). Thread-local node and tablebase hit counters written atomically and aggregated via `NodesSearchedThreadPool()` and `TbHitsThreadPool()` to prevent SMP cache-line contention; root search termination includes a fallback safety net guaranteeing that reported best moves are non-null and legal before transmitting to UCI.
* **[`tune.h`](file:///home/gabriel/Desktop/ChessEngineGoobC/src/tune.h) / [`tune.c`](file:///home/gabriel/Desktop/ChessEngineGoobC/src/tune.c):** The tunable search constants (qsearch margins, aspiration window and its widening, hindsight, RFP, NMP formula, IIR, ProbCut, futility and history-pruning limits, SEE margins and the noisy SEE history divisor, singular beta margin, double/triple extension margins and the double-extension cap, ttMoveHistory, LMR formula and history divisors, the `stat_bonus()` history bonus formula, the low-ply/pawn history update shares, quiet move ordering terms (`GoodQuietThreshold`, safe check bonus, lesser-piece threat weight) and the correction history table weights) as one `TP(name, default, min, max, c_end)` table. Normal builds turn them into compile-time constants (an `enum`); `make tune` (`-DTUNE`) turns them into globals exposed as UCI spin options plus an `spsa` command, for the SPSA tuner in [`tools/spsa/`](file:///home/gabriel/Desktop/ChessEngineGoobC/tools/spsa). The constants that are not tuned (LMP table, counter/follow-up pruning depths, UCI reporting times, singular move limits) stay in `search.h`.
* **[`pvtable.h`](file:///home/gabriel/Desktop/ChessEngineGoobC/src/pvtable.h) / [`pvtable.c`](file:///home/gabriel/Desktop/ChessEngineGoobC/src/pvtable.c):** Transposition Table with 4-entry buckets (64 bytes per bucket, exactly matching an x86 L1 cache line). Uses lockless SMP key packing:
  $$\text{key}_{32} = \text{posKey} \oplus (\text{posKey} \gg 32) \oplus \text{smp\_data} \oplus (\text{smp\_data} \gg 32)$$
  Features inlined high-throughput lockless probing ([`ProbeTTEntry()`](file:///home/gabriel/Desktop/ChessEngineGoobC/src/pvtable.h#L56)) validating and extracting entry contents directly without stack spills or torn-read hazards (updating `generation` only when stale to avoid unnecessary cache-line dirtying in SMP), release-atomic key publication in [`StoreHashEntry()`](file:///home/gabriel/Desktop/ChessEngineGoobC/src/pvtable.h#L97) (`__atomic_store_n(..., __ATOMIC_RELEASE)`) that preserves any existing `ttMove` when overwriting the same position key with `NOMOVE` (fail-low ALL-node bounds), fast-path inlined mate/TB score scaling ([`valueFromTT()`](file:///home/gabriel/Desktop/ChessEngineGoobC/src/pvtable.h#L28) — downgrading mate/TB scores unreachable within `100 - fiftyMove` plies to `±(TB_WIN_VALUE - MAXDEPTH - 1)` when `useFiftyMoveRule` is active — and [`valueToTT()`](file:///home/gabriel/Desktop/ChessEngineGoobC/src/pvtable.h#L57)), a cached `hashMask` in `S_PVTABLE` avoiding per-probe decrements, 2 MB-aligned Transparent Huge Pages (`madvise(MADV_HUGEPAGE)`) on Linux when hash $\ge 2$ MB, and L1 cache hardware prefetching ([`prefetchTT()`](file:///home/gabriel/Desktop/ChessEngineGoobC/src/pvtable.h#L68)) triggered immediately after normal and null moves.

### Syzygy Tablebases (Fathom Integration)
* **[`syzygy.h`](file:///home/gabriel/Desktop/ChessEngineGoobC/src/syzygy.h) / [`syzygy.c`](file:///home/gabriel/Desktop/ChessEngineGoobC/src/syzygy.c):** GOOB bridge to the Fathom tablebase library. Manages root probing (`TBProbeRoot`) to filter winning/drawing subsets and interior node probing (`TBProbeWDLSearch`).
* **[`tbprobe.h`](file:///home/gabriel/Desktop/ChessEngineGoobC/src/tbprobe.h), [`tbprobe.c`](file:///home/gabriel/Desktop/ChessEngineGoobC/src/tbprobe.c), [`tbconfig.h`](file:///home/gabriel/Desktop/ChessEngineGoobC/src/tbconfig.h), [`tbchess.inc`](file:///home/gabriel/Desktop/ChessEngineGoobC/src/tbchess.inc), [`stdendian.h`](file:///home/gabriel/Desktop/ChessEngineGoobC/src/stdendian.h):** Fathom Syzygy probing engine (supports 3-4-5-6-7 men tablebases).

### System, Threading, Telemetry, and UCI
* **[`uci.h`](file:///home/gabriel/Desktop/ChessEngineGoobC/src/uci.h) / [`uci.c`](file:///home/gabriel/Desktop/ChessEngineGoobC/src/uci.c):** Universal Chess Interface loop. Parses commands (`position`, `go` with 64-bit time-management allocation, `setoption`, `ucinewgame`, `stop`, `ponderhit`, `evaluate`, `perft`, `trace`), formats search output, and computes Win-Draw-Loss (WDL) probabilities via a 3rd-order polynomial fit.
* **[`trace.h`](file:///home/gabriel/Desktop/ChessEngineGoobC/src/trace.h) / [`trace.c`](file:///home/gabriel/Desktop/ChessEngineGoobC/src/trace.c):** Comprehensive telemetry system tracking over 50 search counters (AB/QS nodes, TT hits/cutoffs, RFP, NMP, IIR, ProbCut, LMP, LMR, Surprise-SRD, move ordering cutoff stages, and NNUE accumulator refreshes `nnue_refresh_mg` / `nnue_refresh_eg`). Formats outputs in plain text and JSON.
* **[`perft.h`](file:///home/gabriel/Desktop/ChessEngineGoobC/src/perft.h) / [`perft.c`](file:///home/gabriel/Desktop/ChessEngineGoobC/src/perft.c):** Standard and bulk move generation testing (`perft`, `uperft`, and `perfttest` test suites).
* **[`cpu.h`](file:///home/gabriel/Desktop/ChessEngineGoobC/src/cpu.h) / [`cpu.c`](file:///home/gabriel/Desktop/ChessEngineGoobC/src/cpu.c):** Runtime CPU instruction set detection (POPCNT, BMI2, AVX2, AVX-512 on x86-64; hardware popcount and `NEON (128-bit)` reporting on ARM64).
* **[`thread.h`](file:///home/gabriel/Desktop/ChessEngineGoobC/src/thread.h), [`tinycthread.h`](file:///home/gabriel/Desktop/ChessEngineGoobC/src/tinycthread.h) / [`tinycthread.c`](file:///home/gabriel/Desktop/ChessEngineGoobC/src/tinycthread.c):** Cross-platform C11 threads emulation on POSIX `pthread` and Windows Win32 thread APIs.
* **[`recog.h`](file:///home/gabriel/Desktop/ChessEngineGoobC/src/recog.h):** Draw recognition used by the search ([`recog_draw()`](file:///home/gabriel/Desktop/ChessEngineGoobC/src/recog.h#L108) and Cuckoo 1-move cycle detection [`upcoming_repetition()`](file:///home/gabriel/Desktop/ChessEngineGoobC/src/recog.h#L17)): fifty-move rule (when `useFiftyMoveRule` is on), Stockfish-style repetition (a 2-fold inside the search tree or any 3-fold), insufficient material (bare kings, a lone minor, two knights) and the wrong-coloured-bishop / rook-pawn fortress once the defending king reaches the promotion corner.
* **[`io.h`](file:///home/gabriel/Desktop/ChessEngineGoobC/src/io.h) / [`io.c`](file:///home/gabriel/Desktop/ChessEngineGoobC/src/io.c):** Formatting and parsing for moves, squares, and FEN strings.
* **[`misc.h`](file:///home/gabriel/Desktop/ChessEngineGoobC/src/misc.h) / [`misc.c`](file:///home/gabriel/Desktop/ChessEngineGoobC/src/misc.c):** Monotonic 64-bit timing ([`getTimeMs()`](file:///home/gabriel/Desktop/ChessEngineGoobC/src/misc.c#L13)) via `clock_gettime(CLOCK_MONOTONIC)` on Linux and `GetTickCount64()` on Windows.
* **[`some_maths.h`](file:///home/gabriel/Desktop/ChessEngineGoobC/src/some_maths.h):** Utility math functions (`MIN`, `MAX`, `floorPowerOf2`).
* **[`validate.h`](file:///home/gabriel/Desktop/ChessEngineGoobC/src/validate.h) / [`validate.c`](file:///home/gabriel/Desktop/ChessEngineGoobC/src/validate.c):** Debug assertions for squares, moves, sides, and pieces.
* **[`main.c`](file:///home/gabriel/Desktop/ChessEngineGoobC/src/main.c):** Entry point. Initializes subsystems via [`AllInit()`](file:///home/gabriel/Desktop/ChessEngineGoobC/src/init.c#L49), loads the embedded NNUE network via [`nnue_init(NULL)`](file:///home/gabriel/Desktop/ChessEngineGoobC/src/nnue_loader.c) (exiting with status `1` if the embedded net fails to load), handles CLI arguments, and hands execution over to [`UCILoop()`](file:///home/gabriel/Desktop/ChessEngineGoobC/src/uci.c#L598).

---

## Subdirectories & Assets

* **[`bin/linux/`](file:///home/gabriel/Desktop/ChessEngineGoobC/src/bin/linux/):** Output directory for compiled Linux binaries (e.g., `GOOB-4-BETA-native`, `GOOB-4-BETA-universal`).
* **`bin/windows/`:** Output directory for compiled Windows `.exe` binaries (e.g., `GOOB-4-BETA-universal.exe`, `GOOB-4-BETA-x86-64-v3.exe`).
* **`bin/mac/`:** Output directory for compiled macOS binaries (e.g., `GOOB-4-BETA-apple-silicon`, `GOOB-4-BETA-native`).
* **`obj/<target>/<arch>/`:** Per-OS, per-ISA object directories (`obj/mac/`, `obj/linux/`, `obj/windows/`) so multi-OS builds never clobber each other's object files.
* **[`weights/`](file:///home/gabriel/Desktop/ChessEngineGoobC/src/weights/):** Quantized NNUE weights. Not tracked in git (see `.gitignore`), but required to build:
  * `quantised.bin`: Production network (`GOOBNNUE` v2, 6,326,336 bytes, `NNUE_MIRROR=1`, `NNUE_KING_BUCKETS=4`, no threat inputs), embedded into the binary at build time through `incbin` (`EVALFILE` in the makefile). `EvalFile` loads a different file at runtime. This is the GOOB 4 Phase 3.6 rescaled-label net, production since 2026-12-31 except for a few hours on 2027-01-01 (`tools/nnue_project/checkpoints/goob4_p3_g7_full598m_k4_bcp320_12B/quantised.bin`, sha256 `5637fb02…`, trained on the same `597.7M` Li+`gen1..7` for `12B` samples with `--base-cp-scale 320`, `+17.68 ± 7.82` Elo over `GOOB-4-g7-k4-base` at `5+0.05`, `2,006`g, `LLR +2.99`; `bench.py 12` = `621,595` nodes, built-in `bench 12` = `1,371,629` nodes). `quantised_goob4_g7_k4_bcp320_old.bin` is a read-only copy of it.
  * `quantised_goob4_thr7_w512_8B.bin`: Threat-input net (`GOOBNNUE` v5, 9,078,848 bytes, read-only), production for a few hours on 2027-01-01 (`tools/nnue_project/checkpoints/goob4_thr7_w512_warm_8B/quantised.bin`, sha256 `9e348d17…`). Build with `NNUE_THREATS=7 EVALFILE=weights/quantised_goob4_thr7_w512_8B.bin`; default builds refuse it. Against the production net it scored `+13.71 ± 6.86` Elo (`5+0.05`) and `+11.87 ± 6.35` (`30+0.3`) on an Apple M5, but `-6.56 ± 5.58` (`6+0.1`, rejected) on an AVX2 laptop, so it is not used. `bench.py 12` = `746,543` nodes, built-in `bench 12` = `1,318,891` nodes.
  * `quantised_goob4_g7_k4_old.bin`: Earlier GOOB 4 Phase 3.5 production network (`2026-12-29`–`2026-12-31`, 6,326,336 bytes, read-only) (`tools/nnue_project/checkpoints/goob4_p3_g7_full598m_k4_12B/quantised.bin`, sha256 `26773fef…`, trained on `597.7M` Li+`gen1..7` for `12B` samples, `+9.57 ± 5.60` Elo over `GOOB-4-p5p1-base` at `5+0.05`, `4,176`g, `LLR +2.95`; `bench.py 12` = `822,090` nodes, built-in `bench 12` = `1,801,425` nodes).
  * `quantised_goob4_p3_reg_old.bin`: Earlier GOOB 4 Phase 3.3 production network (`2026-12-21`–`2026-12-29`, `tools/nnue_project/checkpoints/goob4_p3_full381m_reg_8B/quantised.bin`, sha256 `ea941792…`, 6,326,336 bytes, read-only; `+17.20 ± 9.64` Elo over GOOB 3 Gen-3; `bench.py 12` = `671,259` nodes, built-in `bench 12` = `1,403,557` nodes).
  * `quantised_goob3_gen3_old.bin`: Previous GOOB 3 Gen-3 production network until 2026-12-21 (`tools/nnue_project/checkpoints/exp_r2_gen3/A`, sha256 `7f18a0fb…`, 6,326,336 bytes, read-only; `bench.py 12` = `680,105` nodes in GOOB 3 / `GOOB-4-phase3-base`).
  * `quantised_d1_50m_old.bin`: Previous production network until 2026-11-10 (`exp_datagen_d1_50m`, same architecture, 6,326,336 bytes, read-only; `bench.py 12` 1,083,787 nodes).
  * `quantised_mirror_1bkt_old.bin`: Previous Phase 3 accepted network (`NNUE_MIRROR=1, NNUE_KING_BUCKETS=1`, 1,607,744 bytes).
  * `quantised_phase1_control.bin`: Previous Phase 1 control fine-tuned unmirrored network (`NNUE_MIRROR=0, NNUE_KING_BUCKETS=1`).
  * `quantised_228_old.bin`: Original unmirrored 228M Lichess network (`NNUE_MIRROR=0, NNUE_KING_BUCKETS=1`).
* **`models/`:** An older release binary kept for comparison (untracked).
* **[`others/`](file:///home/gabriel/Desktop/ChessEngineGoobC/src/others/):** Commit history logs and development test outputs.

---

## Compilation & Multi-ISA Build System

The build system is managed via [`src/makefile`](file:///home/gabriel/Desktop/ChessEngineGoobC/src/makefile), which provides dedicated ISA targets for different CPU microarchitectures (with `NNUE_MIRROR ?= 1`, `NNUE_KING_BUCKETS ?= 4` supporting `1`, `4`, or `8`, `NNUE_HIDDEN_SIZE ?= 1024`, `NNUE_PAIRWISE ?= 0`, `NNUE_THREATS ?= 0`, `NNUE_THR_WIDTH ?= 512`, `EVALFILE ?= weights/quantised.bin`, and `STATIC ?= 0` to enable `-static` linking on Linux for portable release builds):

| Target | Description | Recommended Usage |
| :--- | :--- | :--- |
| `make universal` | Multi-ISA binary with runtime CPU dispatch (SSE4.2 $\to$ AVX2 $\to$ AVX-512) | **Default distribution binary (Linux / Windows)** |
| `make apple-silicon` | Apple Silicon `arm64` build (`-mcpu=apple-m1`, `-flto`, `-DPLATFORM_MAC`; `-arch arm64` added only when `$(CC)` is clang, since GCC rejects it; no `-DUSE_PEXT`) | **Default distribution binary (macOS M1–M5+)**; also a clang cross-build on Intel Macs |
| `make mac` | Builds the macOS default for the host: `apple-silicon` on Apple Silicon, `universal` on an Intel Mac (which gets the full x86 tier list) | macOS convenience target |
| `make native` | Optimized specifically for the host CPU (`-mcpu=native` on Apple Silicon, `-march=native` elsewhere; `-DUSE_PEXT` only on x86 hosts) | Local performance & benchmarking (e.g. M5 Mac) |
| `make x86-64-v4` | Requires AVX-512 (F, BW, VL, DQ) | High-end server / modern Intel & AMD Zen 4/5 |
| `make x86-64-v3` | Requires AVX2 + BMI2 (PEXT enabled) | Haswell / Zen 1 and newer |
| `make x86-64-v2` | Requires SSE4.2 + POPCNT | Nehalem and newer |
| `make x86-64` | Baseline 64-bit x86 (SSE2) | Legacy compatibility fallback |
| `make pgo` | Profile-Guided Optimization for `native` profiled on `bench 12` (GCC PGO in shared `obj/pgo` on Linux/Windows, Clang `llvm-profdata` on macOS) | Maximum local NPS |
| `make trace` | Builds `native` with `-DTRACE` for search telemetry | Use with `tools/trace_search.py` |
| `make tune` | Builds `native` with `-DTUNE` (`GOOB-4-BETA-native-tune`): `tune.h` constants become UCI options | SPSA tuning with `tools/spsa/spsa.py` |
| `make datagen` | Builds `tools/datagen` linked against native engine objects | Native self-play data generation (`tools/run_datagen.py`) |

### Compilation Examples
```bash
# Build native binary for local testing (default: NNUE_MIRROR=1, NNUE_KING_BUCKETS=4):
make -C src native

# Build portable Apple Silicon macOS binary (outputs src/bin/mac/GOOB-4-BETA-apple-silicon;
# `make mac` builds this on Apple Silicon and `universal` on an Intel Mac):
make apple-silicon

# Build host-tuned macOS binary (e.g. Apple M5, outputs src/bin/mac/GOOB-4-BETA-native):
make native

# Build native binary with a 1-bucket mirrored network:
make -C src native NNUE_MIRROR=1 NNUE_KING_BUCKETS=1 EVALFILE=weights/quantised_mirror_1bkt_old.bin

# Build native binary with an unmirrored 1-bucket network:
make -C src native NNUE_MIRROR=0 NNUE_KING_BUCKETS=1 EVALFILE=weights/quantised_phase1_control.bin

# Build native binary with the threat-input network:
make -C src native NNUE_THREATS=7 EVALFILE=weights/quantised_goob4_thr7_w512_8B.bin

# Build universal binary for distribution:
make -C src universal

# Build with search trace telemetry enabled:
make -C src trace

# Build with tunable search constants (UCI options) for SPSA:
make -C src tune

# Clean build artifacts:
make -C src clean
```

---

## UCI Protocol & Supported Options

GOOB communicates using standard UCI protocol commands (`uci`, `isready`, `ucinewgame`, `position`, `go`, `stop`, `quit`, `ponderhit`).

### Supported UCI Options
| Option Name | Type | Default | Description |
| :--- | :--- | :--- | :--- |
| `Threads` | spin | `1` (max 512) | Number of search threads (Lazy SMP). |
| `Hash` | spin | `64` (max 1024) | Transposition Table size in megabytes. |
| `MultiPV` | spin | `1` (max 256) | Number of principal variation lines to output. |
| `Move Overhead` | spin | `10` (0–5000) | Buffer in milliseconds to absorb GUI/network lag. |
| `Clear Hash` | button | — | Clears the Transposition Table. |
| `Ponder` | check | `false` | Enables pondering during opponent's time. |
| `UCI_AnalyseMode` | check | `false` | Optimizes search behavior for analysis GUIs. |
| `Skill Level` | spin | `20` (0–20) | Engine playing strength level (Stockfish multiPV blunder selection; 20 = full strength). |
| `UCI_LimitStrength` | check | `false` | Enables Elo rating capping via CCRL polynomial mapping to `Skill Level`. |
| `UCI_Elo` | spin | `1320` (1320–3190) | Target CCRL Elo rating when `UCI_LimitStrength` is active. |
| `BruteForceMode` | check | `false` | Disables prunings, reductions, and aspiration windows. |
| `useFiftyMoveRule` | check | `true` | Toggles the 50-move draw rule enforcement. |
| `EvalFile` | string | `<empty>` | Path to external NNUE `.bin` weights. |
| `SyzygyPath` | string | `<empty>` | Path to Syzygy 3-4-5-6-7 men `.rtbw` and `.rtbz` files. |
| `SyzygyProbeDepth` | spin | `1` (0–100) | Minimum search depth before querying Syzygy tablebases. |
| `Syzygy50MoveRule` | check | `true` | Enforces 50-move rule when probing Syzygy tables. |
| `SyzygyProbeLimit` | spin | `7` (0–7) | Maximum number of pieces for Syzygy probing. |
| `UCI_ShowWDL` | check | `false` | Output Win-Draw-Loss probabilities in search info lines. |
| `Personality` | combo | `Default` | Playing style presets (`Default`, `Tal`, `Karpov`, `Aggressive`, `Solid`, `Custom`). |
| `Contempt` | spin | `0` (-100–100) | Symmetrical draw score shift; positive values disfavor draws (bypassed during `UCI_AnalyseMode`). |
| `Aggressiveness` | spin | `100` (0–200) | Forward piece infiltration balance bias (100 = neutral). |
| `TradeAversion` | spin | `0` (-50–50) | Material complexity bias; positive values reward keeping queens on board. |
| *(tune.h parameters)* | spin | see `tune.h` | `make tune` builds only: one option per search constant in [`tune.h`](file:///home/gabriel/Desktop/ChessEngineGoobC/src/tune.h), named after the constant (e.g. `LMRBase`, `FutilityMargin`). |

### Special Non-UCI Commands
* `print`: Displays an ASCII representation of the board, current FEN, posKey, and checkers.
* `eval` or `evaluate`: Prints the static NNUE evaluation (`Eval`), vertical/color-mirrored evaluation (`Eval Mirrored`), and horizontal file-mirrored evaluation (`Eval H-Mirrored`).
* `perft <depth>`: Runs move generation perft to the specified depth.
* `uperft <depth>`: Fast bulk perft test.
* `perfttest`: Runs the built-in perft test suite across multiple positions.
* `test` (typed before `uci`): Runs the 7 transposition table bucket replacement, move-preservation, and 50-move mate-downgrade unit tests.
* `trace <bench|print|json|reset>`: Controls the search telemetry tracking system.
* `compiler`: Prints compiler flags and detected host ISA capabilities.
* `spsa` (`make tune` builds only, after `uci`): Prints the tunable search constants in OpenBench SPSA format (`name, int, value, min, max, c_end, r_end`).
* `bench [depth]`: As a command line argument (`GOOB-4-BETA-native bench 8`) or typed before `uci`: runs the 30-position fixed-depth benchmark (default depth 8) with the default UCI options. Its node count matches `trace bench` inside UCI mode.

---

## Design Details & Key Invariants

1. **Perspective Horizontal King Mirroring, King Buckets & Finny Table Cache:**
   In GOOB, features are indexed by `bucket * 768 + (color * 384 + piece_type * 64 + (square ^ flip))`, where `flip = 7` when `NNUE_MIRROR=1` and that perspective's own king is on files `e..h` (`0` otherwise), and `bucket = NNUE_KingBucket[rel_ksq]` when `NNUE_KING_BUCKETS=4` (`0` otherwise). Ordinary king moves that stay within the same `(flip, bucket)` pair are treated as simple 1-remove/1-add piece movements ($\mathcal{O}(1)$). Moves where a king crosses a mirror or bucket boundary trigger a single-perspective Finny table refresh (`dp->refresh[side]`) against `pos->search->nnue_cache[color][flip != 0][bucket]`.
2. **64-Byte Cache Alignment:**
   * Every Transposition Table bucket contains 4 entries of 16 bytes each ($4 \times 16 = 64$ bytes), matching the L1 cache line size of x86 processors.
   * `S_SEARCH_THREAD`, `NNUE_Accumulator`, and `NNUE_CacheEntry` structures use `ALIGN64` to avoid false sharing across multiple CPU cores in Lazy SMP.
3. **Lockless Transposition Table:**
   Rather than using mutexes or spinlocks across threads, GOOB stores a 32-bit checksum combining both 32-bit halves of the board's `posKey` with the packed 64-bit entry data (`smp_data`). If another thread partially overwrites the slot during reading, the test key check fails safely.
4. **Removed search features (November 2026 ablation):**
   Surprise-SRD, the TT research-margin cutoff, history extensions, the gives-check LMR reduction and capture futility pruning were removed after one-at-a-time removal SPRTs showed no measurable benefit (see `documentations/search_pr_evaluations_oct2026.md`, Round 17). [`SURPRISE_SRD.md`](../SURPRISE_SRD.md) is kept as a historical design note.
5. **LMR-Scaled Futility Pruning:**
   Instead of checking futility pruning conditions against the raw root `depth`, GOOB checks against the predicted `lmrDepth` (the depth after Late Move Reductions). This safely applies aggressive futility margins to moves deep in the move list which are already heavily reduced, generating significant node savings in wide branches.

---

## License Headers

GOOB is licensed under GPLv3 (see [`LICENSE`](../LICENSE)). Every GOOB-authored source file starts with a two-line [SPDX](https://spdx.org/licenses/) header:

```c
// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2022-2026 Gabriel Montes
```

* `nnue_loader.c` / `nnue_loader.h` are tagged `GPL-3.0-or-later AND AGPL-3.0-or-later`, because their inference code is adapted from Schoenemann (AGPL-3.0-or-later). Their full attribution block follows the SPDX line.
* Third-party files keep their original headers and are **not** relabelled: `incbin.h` (Dale Weiler), `tinycthread.c` / `tinycthread.h` (Marcus Geelnard, Evan Nemerson), and the Fathom files `tbprobe.c`, `tbprobe.h`, `tbconfig.h`, `tbchess.inc`, `stdendian.h`.
* New GOOB source files should start with the same header. Code adapted from another engine should also credit its source and license, as `search.h` does for Ethereal.
