/*
 * engine.c - Chess for Kovalen: the computer player.
 *
 * Iterative deepening negamax with alpha-beta pruning and a quiescence
 * search (captures and promotions until the position is quiet), so it
 * never stops counting in the middle of an exchange. Moves are tried in
 * the order most likely to cut: the transposition table's move, then
 * captures by most valuable victim and least valuable attacker, then the
 * two killer moves of the ply, then by history. A side in check is
 * searched one ply deeper.
 *
 * The evaluation is material plus piece-square bonuses worked out from
 * the board's geometry (centre, advance, the king's shelter, and in the
 * endgame the king walking to the centre), blended by how much material
 * is left - our own tables, from first principles.
 *
 * Levels set the depth, the time and the nodes; the two easiest also
 * choose at random among the moves close to the best, so they play like
 * people who miss things, and a new game against them is not the same
 * game again.
 *
 * Runs on the caller's thread; main.c gives it a thread of its own. The
 * search state is one static block (one search at a time); the game is
 * only read.
 */
#include "chess.h"

#include <string.h>
#include <time.h>

const char *const level_names[LEVELS] = { "Beginner", "Easy", "Medium", "Hard", "Expert" };

#define INF       32000
#define MATE      30000
#define MATE_NEAR (MATE - 1000)     /* scores beyond this are mates */
#define MAX_PLY   64

/* ---------------------------------------------------------- evaluation -- */

static const int value[7] = { 0, 100, 320, 330, 500, 900, 0 };
/* How much each kind counts toward "the middlegame" (24 at the start). */
static const int phase_of[7] = { 0, 0, 1, 1, 2, 4, 0 };

/* Bonus tables, [kind][square] for White (Black reads them mirrored),
 * filled by eval_init(): middlegame and endgame. */
static int16_t pst_mg[7][64], pst_eg[7][64];
static bool eval_ready;

static int centre_distance(int sq)
{
    /* 0 on d4/e4/d5/e5 up to 6 in a corner */
    int f = FILE_OF(sq), r = RANK_OF(sq);
    int df = f < 4 ? 3 - f : f - 4, dr = r < 4 ? 3 - r : r - 4;
    return df + dr;
}

static void eval_init(void)
{
    for (int sq = 0; sq < 64; sq++) {
        int f = FILE_OF(sq), r = RANK_OF(sq), c = centre_distance(sq);
        int centre_file = (f == 3 || f == 4);
        /* Pawns: forward is good, more so in the endgame; the centre pawns
         * a little more; the f-h pawns in front of a castled king stay. */
        pst_mg[PAWN][sq] = (int16_t)(r == 0 || r == 7 ? 0 : (r - 1) * 5 + (centre_file ? 10 : 0) * (r >= 3) -
                                     ((f >= 5 && r >= 3) ? 6 : 0));
        pst_eg[PAWN][sq] = (int16_t)(r == 0 || r == 7 ? 0 : (r - 1) * 12);
        /* Knights love the centre and hate the rim. */
        pst_mg[KNIGHT][sq] = (int16_t)(20 - 8 * c + (r == 0 ? -10 : 0));
        pst_eg[KNIGHT][sq] = (int16_t)(15 - 6 * c);
        /* Bishops: long diagonals and out of the back rank. */
        pst_mg[BISHOP][sq] = (int16_t)(10 - 3 * c + (r == 0 ? -10 : 0) + (f == r || f == 7 - r ? 6 : 0));
        pst_eg[BISHOP][sq] = (int16_t)(8 - 3 * c);
        /* Rooks: the seventh rank, the centre files. */
        pst_mg[ROOK][sq] = (int16_t)((r == 6 ? 15 : 0) + (centre_file ? 5 : 0) - (f == 0 || f == 7 ? 3 : 0));
        pst_eg[ROOK][sq] = (int16_t)(r == 6 ? 10 : 0);
        /* The queen: a little central, not out too early (the eval
         * doesn't know "early"; the back rank bonus stands in). */
        pst_mg[QUEEN][sq] = (int16_t)(4 - c + (r == 0 ? 2 : 0));
        pst_eg[QUEEN][sq] = (int16_t)(10 - 3 * c);
        /* The king: home and to the side in the middlegame, the centre
         * in the endgame. */
        pst_mg[KING][sq] = (int16_t)(r == 0 ? (f == 1 || f == 2 || f == 6 ? 30 : f == 4 || f == 3 ? 0 : 10)
                                            : -20 * r);
        pst_eg[KING][sq] = (int16_t)(30 - 10 * c);
    }
    eval_ready = true;
}

/* For the side to move. */
static int evaluate(const struct position *p)
{
    int mg = 0, eg = 0, phase = 0;
    int bishops[2] = { 0, 0 };
    for (int sq = 0; sq < 64; sq++) {
        uint8_t pc = p->sq[sq];
        if (pc == EMPTY)
            continue;
        int k = KIND_OF(pc), c = COLOUR_OF(pc);
        int at = c == WHITE ? sq : (sq ^ 56);   /* Black: the board mirrored */
        int sign = c == WHITE ? 1 : -1;
        mg += sign * (value[k] + pst_mg[k][at]);
        eg += sign * (value[k] + pst_eg[k][at]);
        phase += phase_of[k];
        if (k == BISHOP)
            bishops[c]++;
    }
    if (bishops[WHITE] >= 2) { mg += 30; eg += 50; }
    if (bishops[BLACK] >= 2) { mg -= 30; eg -= 50; }
    if (phase > 24)
        phase = 24;
    int score = (mg * phase + eg * (24 - phase)) / 24;
    return p->turn == WHITE ? score : -score;
}

/* -------------------------------------------------------- the table -- */

#define TT_BITS 17
#define TT_SIZE (1u << TT_BITS)
enum { TT_EXACT = 1, TT_LOWER, TT_UPPER };

struct tt_entry {
    uint64_t key;
    move_t   move;
    int16_t  score;
    int8_t   depth;
    uint8_t  bound;
};

static struct {
    struct tt_entry tt[TT_SIZE];
    move_t killer[MAX_PLY][2];
    int    history[64][64];
    uint64_t path[MAX_PLIES + MAX_PLY + 1];     /* hashes: the game, then the search */
    int    path_len, irreversible;              /* where repetition looking stops */
    uint64_t nodes, node_limit, deadline_ns;
    const volatile int *stop;
    bool   stopped;
} S;

void engine_new_game(void)
{
    memset(S.tt, 0, sizeof S.tt);
}

static uint64_t now_ns(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

static bool out_of_time(void)
{
    if (S.stopped)
        return true;
    if ((S.nodes & 1023) == 0) {
        if ((S.stop != NULL && *S.stop) || (S.deadline_ns && now_ns() >= S.deadline_ns))
            S.stopped = true;
    }
    if (S.node_limit && S.nodes >= S.node_limit)
        S.stopped = true;
    return S.stopped;
}

/* Mate scores are stored relative to the node, not the root. */
static int to_tt(int score, int ply)
{
    return score > MATE_NEAR ? score + ply : score < -MATE_NEAR ? score - ply : score;
}

static int from_tt(int score, int ply)
{
    return score > MATE_NEAR ? score - ply : score < -MATE_NEAR ? score + ply : score;
}

/* ------------------------------------------------------- move order -- */

static void order(const struct position *p, move_t *m, int n, move_t first, int ply, int *keys)
{
    for (int i = 0; i < n; i++) {
        int key;
        if (m[i] == first)
            key = 1 << 30;
        else if (MOVE_FLAGS(m[i]) & FLAG_CAPTURE) {
            int victim = (MOVE_FLAGS(m[i]) & FLAG_EP) ? PAWN : KIND_OF(p->sq[MOVE_TO(m[i])]);
            key = (1 << 28) + victim * 16 - KIND_OF(p->sq[MOVE_FROM(m[i])]);
        } else if (MOVE_PROMO(m[i]) == QUEEN)
            key = (1 << 28) - 1;
        else if (ply < MAX_PLY && m[i] == S.killer[ply][0])
            key = (1 << 27) + 1;
        else if (ply < MAX_PLY && m[i] == S.killer[ply][1])
            key = 1 << 27;
        else
            key = S.history[MOVE_FROM(m[i])][MOVE_TO(m[i])];
        keys[i] = key;
    }
}

/* Bring the best remaining move to position i (selection: most nodes
 * cut after one or two moves, so a full sort would be wasted). */
static void pick(move_t *m, int *keys, int i, int n)
{
    int best = i;
    for (int j = i + 1; j < n; j++)
        if (keys[j] > keys[best])
            best = j;
    move_t tm = m[i]; m[i] = m[best]; m[best] = tm;
    int tk = keys[i]; keys[i] = keys[best]; keys[best] = tk;
}

/* ----------------------------------------------------------- search -- */

static bool repeated(const struct position *p)
{
    /* Once is enough inside the search: the side can repeat again. */
    int floor = S.path_len - 1 - p->halfmove;
    for (int i = S.path_len - 3; i >= 0 && i >= floor; i -= 2)
        if (S.path[i] == p->hash)
            return true;
    return false;
}

static int quiesce(struct position *p, int alpha, int beta, int ply)
{
    S.nodes++;
    if (out_of_time())
        return 0;
    int stand = evaluate(p);
    if (ply >= MAX_PLY - 1)
        return stand;
    if (stand >= beta)
        return stand;
    if (stand > alpha)
        alpha = stand;
    move_t m[MAX_MOVES];
    int keys[MAX_MOVES];
    int n = moves_pseudo(p, m, true);
    order(p, m, n, MOVE_NONE, MAX_PLY, keys);
    for (int i = 0; i < n; i++) {
        pick(m, keys, i, n);
        /* Delta: a capture that can't lift us near alpha isn't worth it. */
        int victim = (MOVE_FLAGS(m[i]) & FLAG_EP) ? PAWN : KIND_OF(p->sq[MOVE_TO(m[i])]);
        if (!MOVE_PROMO(m[i]) && stand + value[victim] + 200 < alpha)
            continue;
        struct undo u;
        if (!move_make(p, m[i], &u))
            continue;
        int score = -quiesce(p, -beta, -alpha, ply + 1);
        move_unmake(p, m[i], &u);
        if (S.stopped)
            return 0;
        if (score >= beta)
            return score;
        if (score > alpha)
            alpha = score;
    }
    return alpha;
}

static int negamax(struct position *p, int depth, int alpha, int beta, int ply)
{
    bool check = in_check(p);
    if (check && depth < 32)
        depth++;                                /* look further at checks */
    if (depth <= 0)
        return quiesce(p, alpha, beta, ply);
    S.nodes++;
    if (out_of_time())
        return 0;
    if (ply > 0 && (p->halfmove >= 100 || repeated(p)))
        return 0;
    if (ply >= MAX_PLY - 1)
        return evaluate(p);

    /* Mate distance: no line from here beats a mate already found. */
    if (alpha < -MATE + ply)
        alpha = -MATE + ply;
    if (beta > MATE - ply - 1)
        beta = MATE - ply - 1;
    if (alpha >= beta)
        return alpha;

    struct tt_entry *e = &S.tt[p->hash & (TT_SIZE - 1)];
    move_t tt_move = MOVE_NONE;
    if (e->key == p->hash) {
        tt_move = e->move;
        if (ply > 0 && e->depth >= depth) {
            int s = from_tt(e->score, ply);
            if (e->bound == TT_EXACT || (e->bound == TT_LOWER && s >= beta) ||
                (e->bound == TT_UPPER && s <= alpha))
                return s;
        }
    }

    move_t m[MAX_MOVES];
    int keys[MAX_MOVES];
    int n = moves_pseudo(p, m, false);
    order(p, m, n, tt_move, ply, keys);
    int best = -INF, legal = 0, alpha0 = alpha;
    move_t best_move = MOVE_NONE;
    for (int i = 0; i < n; i++) {
        pick(m, keys, i, n);
        struct undo u;
        if (!move_make(p, m[i], &u))
            continue;
        legal++;
        S.path[S.path_len++] = p->hash;
        int score;
        bool quiet = !(MOVE_FLAGS(m[i]) & FLAG_CAPTURE) && !MOVE_PROMO(m[i]);
        /* Late quiet moves first get a shallower look; a surprise is
         * searched again in full. */
        if (legal > 4 && depth >= 3 && quiet && !check && !in_check(p)) {
            score = -negamax(p, depth - 2, -alpha - 1, -alpha, ply + 1);
            if (score > alpha)
                score = -negamax(p, depth - 1, -beta, -alpha, ply + 1);
        } else if (legal > 1) {
            score = -negamax(p, depth - 1, -alpha - 1, -alpha, ply + 1);
            if (score > alpha && score < beta)
                score = -negamax(p, depth - 1, -beta, -alpha, ply + 1);
        } else {
            score = -negamax(p, depth - 1, -beta, -alpha, ply + 1);
        }
        S.path_len--;
        move_unmake(p, m[i], &u);
        if (S.stopped)
            return 0;
        if (score > best) {
            best = score;
            best_move = m[i];
        }
        if (score > alpha)
            alpha = score;
        if (alpha >= beta) {
            if (quiet && ply < MAX_PLY) {
                if (S.killer[ply][0] != m[i]) {
                    S.killer[ply][1] = S.killer[ply][0];
                    S.killer[ply][0] = m[i];
                }
                int *h = &S.history[MOVE_FROM(m[i])][MOVE_TO(m[i])];
                *h += depth * depth;
                if (*h > (1 << 26))
                    for (int a = 0; a < 64; a++)
                        for (int b = 0; b < 64; b++)
                            S.history[a][b] /= 2;
            }
            break;
        }
    }
    if (legal == 0)
        return check ? -MATE + ply : 0;
    e->key = p->hash;
    e->move = best_move;
    e->score = (int16_t)to_tt(best, ply);
    e->depth = (int8_t)depth;
    e->bound = best >= beta ? TT_LOWER : best > alpha0 ? TT_EXACT : TT_UPPER;
    return best;
}

/* ------------------------------------------------------------- root -- */

void search_limits_for(int level, uint64_t seed, struct search_limits *out)
{
    static const struct search_limits table[LEVELS] = {
        { .depth = 1,  .nodes = 20000,    .time_ms = 0,    .blunder = 180 },
        { .depth = 2,  .nodes = 60000,    .time_ms = 0,    .blunder = 50 },
        { .depth = 4,  .nodes = 400000,   .time_ms = 800,  .blunder = 0 },
        { .depth = 40, .nodes = 3000000,  .time_ms = 1500, .blunder = 0 },
        { .depth = 40, .nodes = 12000000, .time_ms = 4000, .blunder = 0 },
    };
    if (level < 0)
        level = 0;
    if (level >= LEVELS)
        level = LEVELS - 1;
    *out = table[level];
    out->seed = seed;
}

static uint64_t rng(uint64_t *s)
{
    *s ^= *s << 13;
    *s ^= *s >> 7;
    *s ^= *s << 17;
    return *s;
}

void engine_search(const struct game *g, const struct search_limits *lim,
                   const volatile int *stop, struct search_report *out)
{
    if (!eval_ready)
        eval_init();
    memset(out, 0, sizeof *out);
    if (g->result != RESULT_NONE)
        return;
    struct position p = g->pos;
    move_t root[MAX_MOVES];
    int n = moves_legal(&p, root);
    if (n == 0)
        return;
    out->best = root[0];                        /* never nothing, even if stopped at once */

    memset(S.killer, 0, sizeof S.killer);
    memset(S.history, 0, sizeof S.history);
    S.nodes = 0;
    S.node_limit = lim->nodes;
    S.deadline_ns = lim->time_ms ? now_ns() + lim->time_ms * 1000000ull : 0;
    S.stop = stop;
    S.stopped = false;
    /* The game's positions since the last capture or pawn move, for
     * repetitions; then the search adds its own. */
    S.path_len = 0;
    int from = g->plies - p.halfmove;
    for (int i = from < 0 ? 0 : from; i <= g->plies; i++)
        S.path[S.path_len++] = g->seen[i];

    int scores[MAX_MOVES];
    for (int depth = 1; depth <= lim->depth; depth++) {
        int alpha = -INF, best = -INF;
        move_t best_move = MOVE_NONE;
        /* Last iteration's best first. */
        for (int i = 0; i < n; i++)
            if (root[i] == out->best) {
                move_t t = root[0]; root[0] = root[i]; root[i] = t;
                break;
            }
        for (int i = 0; i < n; i++) {
            struct undo u;
            bool made = move_make(&p, root[i], &u);
            (void)made;                         /* legal moves only */
            S.path[S.path_len++] = p.hash;
            int score;
            if (lim->blunder > 0) {
                /* Every move's true score, to choose among the near-best. */
                score = -negamax(&p, depth - 1, -INF, INF, 1);
            } else if (i == 0) {
                score = -negamax(&p, depth - 1, -INF, -alpha, 1);
            } else {
                score = -negamax(&p, depth - 1, -alpha - 1, -alpha, 1);
                if (score > alpha)
                    score = -negamax(&p, depth - 1, -INF, -alpha, 1);
            }
            S.path_len--;
            move_unmake(&p, root[i], &u);
            if (S.stopped)
                break;
            scores[i] = score;
            if (score > best) {
                best = score;
                best_move = root[i];
            }
            if (score > alpha)
                alpha = score;
        }
        if (S.stopped && best_move == MOVE_NONE)
            break;                              /* nothing finished at this depth */
        /* A depth cut short still counts if its best beat the old one
         * (searched first, the old best's score is in). */
        out->best = best_move;
        out->score = best;
        out->depth = depth;
        if (S.stopped)
            break;
        if (lim->blunder > 0 && depth == lim->depth) {
            uint64_t s = lim->seed ? lim->seed : 0x2545F4914F6CDD1Dull;
            move_t near[MAX_MOVES];
            int k = 0;
            for (int i = 0; i < n; i++)
                if (scores[i] >= best - lim->blunder && best - scores[i] < MATE_NEAR)
                    near[k++] = root[i];
            /* Never walk into a mate the best move avoids. */
            if (k > 0)
                out->best = near[rng(&s) % (uint64_t)k];
        }
        if (best > MATE_NEAR || best < -MATE_NEAR)
            break;                              /* a mate found: no deeper look needed */
    }
    out->nodes = S.nodes;
}
