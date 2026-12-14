/*
 * chess.h - Chess for Kovalen: what the parts share.
 *
 *   rules.c     the rules: the board, move generation, make and unmake,
 *               castling, en passant, promotion, Zobrist hashing, FEN,
 *               move names, and the end of a game (checkmate, stalemate,
 *               threefold repetition, the fifty-move rule, too little
 *               material to mate).
 *   engine.c    the computer: iterative deepening negamax with alpha-beta,
 *               quiescence, a transposition table and move ordering, run
 *               on its own thread so the window never stalls.
 *   art.c       the board and the pieces, drawn from shapes (no image
 *               files: the set is our own), plus the bars and buttons.
 *   main.c      the window: mouse and keys, the computer's turn, the
 *               promotion choice, the window part of the self-test.
 *   selftest.c  the rules and the engine checked (perft counts against
 *               the published numbers, endings, FEN, the engine's moves).
 *
 * rules.c, engine.c and selftest.c use only the C library, so they also
 * build on the host with sanitizers (make host-test-chess).
 */
#ifndef CHESS_H
#define CHESS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* --------------------------------------------------------------- board -- */

/* Square 0 is a1, 7 is h1, 63 is h8: rank * 8 + file. */
#define SQ(file, rank) ((rank) * 8 + (file))
#define FILE_OF(sq)    ((sq) & 7)
#define RANK_OF(sq)    ((sq) >> 3)
#define NO_SQUARE      (-1)

enum colour { WHITE = 0, BLACK = 1 };
enum kind { EMPTY = 0, PAWN, KNIGHT, BISHOP, ROOK, QUEEN, KING };
/* A square holds 0, or a piece: colour in bit 3, kind in bits 0-2. */
#define PIECE(c, k)   ((uint8_t)(((c) << 3) | (k)))
#define COLOUR_OF(pc) ((pc) >> 3)
#define KIND_OF(pc)   ((pc) & 7)

#define CASTLE_WK 1u
#define CASTLE_WQ 2u
#define CASTLE_BK 4u
#define CASTLE_BQ 8u

struct position {
    uint8_t  sq[64];
    uint8_t  turn;          /* WHITE or BLACK to move                    */
    uint8_t  castling;      /* CASTLE_*                                  */
    int8_t   ep;            /* the en passant target square, or -1       */
    int8_t   king[2];       /* where each king stands                    */
    uint16_t halfmove;      /* since the last capture or pawn move       */
    uint16_t fullmove;      /* starts at 1, grows after Black's move     */
    uint64_t hash;          /* Zobrist: pieces, side, castling, ep file  */
};

/* ---------------------------------------------------------------- moves -- */

/* A move: from (6 bits), to (6), promotion kind (3), flags (3). 0 is no
 * move: from == to never happens in a real one. */
typedef uint32_t move_t;
#define MOVE_NONE 0u
#define MOVE(from, to, promo, flags) \
    ((move_t)(from) | ((move_t)(to) << 6) | ((move_t)(promo) << 12) | ((move_t)(flags) << 15))
#define MOVE_FROM(m)  ((int)((m) & 63u))
#define MOVE_TO(m)    ((int)(((m) >> 6) & 63u))
#define MOVE_PROMO(m) ((int)(((m) >> 12) & 7u))
#define MOVE_FLAGS(m) ((int)(((m) >> 15) & 7u))
#define FLAG_CAPTURE 1
#define FLAG_EP      2
#define FLAG_CASTLE  4

/* More than any position has (the record is 218). */
#define MAX_MOVES 256

/* What make needs to take a move back. */
struct undo {
    uint8_t  captured, castling;
    int8_t   ep;
    uint16_t halfmove;
    uint64_t hash;
};

void rules_init(void);              /* the Zobrist keys; once, before all else */
void position_start(struct position *p);
/* FEN in; false (p untouched) for anything malformed or impossible:
 * a missing king, two kings of a colour, pawns on the first or last
 * rank, the side not to move in check, a bad en passant square. */
bool position_from_fen(struct position *p, const char *fen);
void position_to_fen(const struct position *p, char *out, size_t size);
uint64_t position_hash(const struct position *p);   /* from scratch */

bool square_attacked(const struct position *p, int sq, int by);
bool in_check(const struct position *p);            /* the side to move */
/* Pseudo-legal moves (may leave the king in check); captures only if asked. */
int  moves_pseudo(const struct position *p, move_t *out, bool captures_only);
int  moves_legal(const struct position *p, move_t *out);
/* Make a pseudo-legal move; false (and taken back) if it leaves the
 * mover's king in check. */
bool move_make(struct position *p, move_t m, struct undo *u);
void move_unmake(struct position *p, move_t m, const struct undo *u);
/* The castling rights kept when anything moves from or to sq. */
uint8_t castle_mask(int sq);
/* "e2e4", "e7e8q" (out: 6 bytes). */
void move_uci(move_t m, char out[6]);
/* Standard notation, "Nbd7", "exd6", "O-O", "exd8=Q+", "Qh5#" (out: 12). */
void move_san(const struct position *p, move_t m, char out[12]);

/* ----------------------------------------------------------------- game -- */

enum result {
    RESULT_NONE,
    RESULT_WHITE_MATES, RESULT_BLACK_MATES,
    RESULT_STALEMATE, RESULT_REPETITION, RESULT_FIFTY, RESULT_MATERIAL,
};

#define MAX_PLIES 1024      /* a game this long is drawn by the 75-move rule long before */

struct game {
    struct position pos;
    struct position start;
    int      plies;
    move_t   move[MAX_PLIES];
    struct undo undo[MAX_PLIES];
    uint64_t seen[MAX_PLIES + 1];   /* the hash before each ply, and now */
    enum result result;
};

void game_new(struct game *g);
bool game_from_fen(struct game *g, const char *fen);
/* Play a move if it is legal and the game is on; false otherwise. */
bool game_play(struct game *g, move_t m);
bool game_take_back(struct game *g);
const char *result_text(enum result r);

/* --------------------------------------------------------------- engine -- */

#define LEVELS 5
extern const char *const level_names[LEVELS];

struct search_limits {
    int      depth;         /* plies at most                              */
    uint64_t nodes;         /* 0: no limit                                */
    uint64_t time_ms;       /* 0: no limit                                */
    int      blunder;       /* centipawns: choose among moves this close to the best */
    int      variety;       /* centipawns of random bonus per move in the opening */
    uint64_t seed;
};

void search_limits_for(int level, uint64_t seed, struct search_limits *out);

struct search_report {
    move_t   best;
    int      score;         /* centipawns, for the side to move           */
    int      depth;
    uint64_t nodes;
};

/* The best move for the side to move in g (MOVE_NONE if the game is
 * over). *stop, if not NULL, is read now and then: set it to cut the
 * search short (the best so far is kept). Thread-safe for one search at
 * a time: the transposition table is the engine's own. */
void engine_search(const struct game *g, const struct search_limits *lim,
                   const volatile int *stop, struct search_report *out);
void engine_new_game(void);
/* The engine's judgement of a position, in centipawns for the side to
 * move (no search). */
int  engine_evaluate(const struct position *p);
/* For a search driven from outside (KovalenChess's card turns, cards.c):
 * engine_begin sets the limits and clears the tables of the last search;
 * engine_value is a normal alpha-beta search of p to `depth` (the side
 * to move's view); engine_stopped says a limit was hit (the value is
 * then worthless); engine_nodes counts the work. */
#define ENGINE_INF  32000
#define ENGINE_MATE 30000
void engine_begin(const struct search_limits *lim, const volatile int *stop);
int  engine_value(const struct position *p, int depth, int alpha, int beta);
bool engine_stopped(void);
uint64_t engine_nodes(void);

/* ------------------------------------------------------------- selftest -- */

/* The rules and the engine, printing "ok: ..." or "FAILED: ..." lines;
 * the number of failures. */
int chess_selftest(void);

#endif
