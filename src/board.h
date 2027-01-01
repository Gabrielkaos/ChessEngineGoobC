// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2022-2026 Gabriel Montes

#ifndef BOARD_H
#define BOARD_H


#include "defs.h"
#include "trace.h"
#include "correction_types.h"
#include <stddef.h>
#include <string.h>

/* Must match the l1_size (per-perspective accumulator width) of the
   exported NNUE net. Update this to match whatever L1 size you train
   with — nnue_init() refuses to load a file whose l1_size disagrees
   (see nnue_loader.h). */
#ifndef NNUE_HIDDEN_SIZE
#define NNUE_HIDDEN_SIZE 1024
#endif
#define NNUE_ACC_SIZE NNUE_HIDDEN_SIZE

#ifndef NNUE_PAIRWISE
#define NNUE_PAIRWISE 0
#endif

#ifndef NNUE_MIRROR
#define NNUE_MIRROR 1
#endif
#ifndef NNUE_KING_BUCKETS
#define NNUE_KING_BUCKETS 4
#endif

typedef struct {
    uint8_t piece_remove[2];
    uint8_t from[2];
    uint8_t piece_add[2];
    uint8_t to[2];
    uint8_t remove_count;
    uint8_t add_count;
    uint8_t refresh[COLOR_NB];  /* 1 when side's king crossed a mirror or king-bucket boundary */
} DirtyPiece;

/* Threat inputs, by set id of tools/nnue_project/metal_trainer/threats.h:
 *   0 = off (default; nets up to GOOBNNUE v3, including the production net)
 *   7 = enemy piece types attacking each piece, and whether an own pawn defends it
 *   3 = every piece type attacking or defending each piece
 * They feed only the first NNUE_THR_WIDTH neurons, which keeps updates cheap. */
#ifndef NNUE_THREATS
#define NNUE_THREATS 0
#endif
#if NNUE_THREATS != 0 && NNUE_THREATS != 3 && NNUE_THREATS != 7
#error "NNUE_THREATS must be 0, 3 or 7"
#endif
#ifndef NNUE_THR_WIDTH
#define NNUE_THR_WIDTH 512
#endif

#if NNUE_THREATS
#define NNUE_THR_CODES (NNUE_THREATS == 7 ? 7 : 12)
/* Everything the input features depend on, packed as bitboards so that the
 * difference between any two positions is a handful of XORs. */
typedef struct {
    int8_t pieces[BOARD_NUMS_SQ];
    U64 p0, p1, p2;             /* bits 0..2 of the piece type on each square (0 = empty) */
    U64 col;                    /* black pieces */
    U64 rel[NNUE_THR_CODES];    /* non-king pieces attacked by an enemy P N B R Q K, then defended by an own P (set 3: P N B R Q K) */
} NNUE_State;
#endif

typedef struct {
    ALIGN64 int16_t accumulation[COLOR_NB][NNUE_ACC_SIZE];
#if NNUE_THREATS
    NNUE_State state;
#endif
    uint8_t computed[COLOR_NB];
    uint8_t flip[COLOR_NB];     /* 0 or 7: horizontal square XOR mask for perspective */
    uint8_t bucket[COLOR_NB];   /* 0..NNUE_KING_BUCKETS-1: own-king bucket for perspective */
} NNUE_Accumulator;

/* Finny table entry: caches accumulator and piece bitboards per (perspective, flip, bucket) */
typedef struct {
    ALIGN64 int16_t acc[NNUE_ACC_SIZE];
#if NNUE_THREATS
    NNUE_State state;
#else
    U64 pieceBB[COLOR_NB][PIECE_TYPE_NB];
#endif
    uint32_t gen;
} NNUE_CacheEntry;

typedef struct {
    //per-thread counters, written only by the owning thread and summed by
    //NodesSearchedThreadPool()/TbHitsThreadPool() for reports and limits
    U64 nodes;
    U64 tbhits;
    int eval_stack[MAXDEPTH];
    int reduction_stack[MAXDEPTH];
    int dextensions[MAXDEPTH];
    int excludedMove[MAXDEPTH];
    int moveStack[MAXDEPTH];
    int pieceStack[MAXDEPTH];
    int pvArray[MAXDEPTH];
    int searchKillers[2][MAXDEPTH];
    LowPlyHistoryTable lowPlyHistory;
    int rootEffortMove[MAXPOSMOVES];
    U64 rootEffortNodes[MAXPOSMOVES];
    int rootEffortCount;
    int quietsTried[MAXDEPTH][MAXPOSMOVES];
    int capturesTried[MAXDEPTH][MAXPOSMOVES];
    S_MOVEPICKER movePickers[MAXDEPTH];
    S_MOVEPICKER singularMovePickers[MAXDEPTH];
    uint8_t accIdx[MAXDEPTH];   /* accumulator slot index per ply; null moves alias their parent */
    ALIGN64 NNUE_Accumulator nnue_accumulators[MAXDEPTH];
    DirtyPiece dirtyPieces[MAXDEPTH];
    int ttMoveHistory;
#ifdef TRACE
    SearchTrace trace;
#endif
    ALIGN64 NNUE_CacheEntry nnue_cache[COLOR_NB][2][NNUE_KING_BUCKETS];
} S_SEARCH_THREAD;

static inline S_SEARCH_THREAD* alloc_search_thread(void) {
    size_t size = (sizeof(S_SEARCH_THREAD) + 63) & ~(size_t)63;
    S_SEARCH_THREAD *ptr = (S_SEARCH_THREAD*) goob_aligned_alloc(64, size);
    if (ptr) {
        memset(ptr, 0, sizeof(S_SEARCH_THREAD));
        for (int i = 0; i < MAXDEPTH; ++i) ptr->accIdx[i] = (uint8_t)i;
    }
    return ptr;
}

static inline void free_search_thread(S_SEARCH_THREAD *ptr) {
    if (ptr) goob_aligned_free(ptr);
}


//Board structure
typedef struct {
    ALIGN64 ContinuationTable    continuation;
    ALIGN64 CaptureHistoryTable  chist;
    ALIGN64 HistoryTable         histtable;
    ALIGN64 CounterMoveTable     cmtable;
    ALIGN64 PawnCorrectionTable  pawnCorrHist;
    ALIGN64 NonPawnCorrectionTable nonPawnCorrHist;
    ALIGN64 MinorCorrectionTable minorCorrHist;
    ALIGN64 PawnHistoryTable     pawnHist;
    ALIGN64 ContCorrectionTable  contCorrHist;
} S_SHARED_TABLES;

typedef struct StateInfo {
    /* Persistent prefix copied by makeMove / makeNullMove (up to repetition) */
    U64 posKey;
    U64 pkHash;
    U64 npHash[COLOR_NB];
    U64 minorHash;
    int16_t fiftyMove;
    int16_t pliesFromNull;
    uint8_t castleRights;
    uint8_t enPas;
    /* Per-ply state recomputed or populated lazily (NOT copied from parent) */
    int16_t repetition;
    uint8_t capturedPiece;
    uint8_t checkersComputed;
    uint8_t pinsComputed;
    U64 checkersBB;
    U64 blockersForKing;
    struct StateInfo *previous;
} StateInfo;

//Board structure
typedef struct S_BOARD {
    //important board things
    int8_t pieces[BOARD_NUMS_SQ]; // pieces stored in 64 square board array (values 0..15 fit)
    U64 byTypeBB[PIECE_TYPE_NB];  // bitboards by piece type: ALL_PIECES=0, PAWN=1..KING=6
    U64 byColorBB[COLOR_NB];      // occupancy for WHITE=0, BLACK=1
    uint8_t kingSq[COLOR_NB];     // cached king squares (0..63, or NO_SQ if absent)
    int side; //side to move
    StateInfo *st;
    StateInfo stateTable[MAXGAMESMOVES];
    S_SEARCH_THREAD *search;
    int hisPly; //total number of moves played on the board
    int gamePlyOffset; //plies dropped from stateTable by compactStateHistory(); game ply = hisPly + gamePlyOffset
    int useFiftyMoveRule; //flag


    //for search
    int ply; //search ply
    int seldepth;

    int tbHit;
    int tbRootMoveCount;
    int tbRootMoves[MAXPOSMOVES];

    int excludedRootMoveCount;
    int excludedRootMoves[MAXPOSMOVES];

    int currentPvNum;
    int rootTargetMove;

    




    int nmpMinPly;   // null-move verification: ply threshold below which NMP is disabled
    int nmpSide;     // side to move whose NMP is disabled during verification


    S_SHARED_TABLES *shared;





} S_BOARD;

#define pieces_cp(pos, c, pt)    ((pos)->byColorBB[(c)] & (pos)->byTypeBB[(pt)])

#include "correction.h"

//board.c
extern void resetContinuationTable(S_BOARD *pos);
extern void initStacks(S_BOARD *pos);
extern int checkBoard(const S_BOARD *pos);
extern void ResetBoard(S_BOARD *pos);
extern int ParseFEN(char *fen ,S_BOARD *pos);
extern void PrintBoard(const S_BOARD *pos);
extern void updateListMaterial(S_BOARD *pos);
extern void MirrorBoard(S_BOARD *pos);
extern void HMirrorBoard(S_BOARD *pos);
extern void update_slider_blockers(const S_BOARD *pos, int c);
extern void set_check_info(S_BOARD *pos);
extern void compactStateHistory(S_BOARD *pos);

#endif