/*
 * kengine.c - KovalenChess: the computer's turn, cards included.
 *
 * The turn has two parts.
 *
 * 1. A status card, by rules of thumb (they protect or hinder for a
 *    move or two, which a search that knows nothing of them can't value):
 *    one of our pieces worth a minor piece or more is attacked and not
 *    safely defended - Fortress, Shield or Thorns on it; or one enemy
 *    piece alone attacks our most valuable piece - Freeze or Disarm it.
 *    The easy levels see this only half the time.
 *
 * 2. Every legal action of the turn - normal moves and move cards (only
 *    normal moves after a status card) - is tried and the position after
 *    it searched by the chess engine (engine.c), deeper each round while
 *    time and nodes allow. A move card costs a little (CARD_COST), so a
 *    card is spent only when it gains more than a move would. Effects
 *    and the cards in hand are not part of the look-ahead: they are in
 *    force for a move or two, and the hands are seen at the root.
 *
 * Levels are the chess levels (search_limits_for); the two easiest
 * choose at random among actions close to the best, as in chess.
 */
#include "cards.h"

#include <string.h>

#define CARD_COST   30          /* centipawns: a card in hand is worth keeping */
#define MINOR       300
#define VARIETY_PLIES 8

static const int worth[7] = { 0, 100, 320, 330, 500, 900, 0 };

static uint64_t rng(uint64_t *s)
{
    *s ^= *s << 13;
    *s ^= *s >> 7;
    *s ^= *s << 17;
    return *s;
}

/* The squares of `by`'s pieces that attack sq (pseudo-legal captures,
 * which is what attacking means). */
static uint64_t attackers(const struct position *p, int sq, int by)
{
    struct position w = *p;
    w.turn = (uint8_t)by;
    uint8_t keep = w.sq[sq];
    if (keep == EMPTY || COLOUR_OF(keep) == by)
        w.sq[sq] = PIECE(by ^ 1, PAWN);     /* something to capture there */
    move_t m[MAX_MOVES];
    int n = moves_pseudo(&w, m, true);
    uint64_t from = 0;
    for (int i = 0; i < n; i++)
        if (MOVE_TO(m[i]) == sq && !(MOVE_FLAGS(m[i]) & FLAG_EP))
            from |= 1ull << MOVE_FROM(m[i]);
    return from;
}

static int cheapest(const struct position *p, uint64_t set)
{
    int best = 100000;
    for (int sq = 0; sq < 64; sq++)
        if ((set >> sq) & 1) {
            int v = KIND_OF(p->sq[sq]) == KING ? 2000 : worth[KIND_OF(p->sq[sq])];
            if (v < best)
                best = v;
        }
    return best;
}

/* Part 1: a status card worth playing, or false. */
static bool pick_status(const struct bstate *s, uint64_t *seed, bool careless, int *card, int *target)
{
    const struct position *p = &s->pos;
    int us = p->turn, them = us ^ 1;
    if (careless && (rng(seed) & 1))
        return false;
    /* Our most valuable piece in danger. */
    int danger = -1, danger_value = 0;
    uint64_t danger_by = 0;
    for (int sq = 0; sq < 64; sq++) {
        uint8_t pc = p->sq[sq];
        if (pc == EMPTY || COLOUR_OF(pc) != us || KIND_OF(pc) == KING)
            continue;
        int v = worth[KIND_OF(pc)];
        if (v < MINOR)
            continue;
        uint64_t by = attackers(p, sq, them);
        if (by == 0)
            continue;
        bool defended = attackers(p, sq, us) != 0;
        if (defended && cheapest(p, by) >= v)
            continue;                       /* an even trade at worst */
        if (v > danger_value) {
            danger = sq;
            danger_value = v;
            danger_by = by;
        }
    }
    if (danger < 0)
        return false;
    static const int guards[3] = { CARD_FORTRESS, CARD_SHIELD, CARD_THORNS };
    for (int i = 0; i < 3; i++)
        if (status_targets(s, guards[i]) & (1ull << danger)) {
            *card = guards[i];
            *target = danger;
            return true;
        }
    /* One attacker alone, not the king: freeze it, or disarm it. */
    if ((danger_by & (danger_by - 1)) == 0) {
        int a = __builtin_ctzll(danger_by);
        static const int hexes[2] = { CARD_FREEZE, CARD_DISARM };
        for (int i = 0; i < 2; i++)
            if (status_targets(s, hexes[i]) & (1ull << a)) {
                *card = hexes[i];
                *target = a;
                return true;
            }
    }
    return false;
}

static struct {
    struct action list[MAX_ACTIONS];
    int  score[MAX_ACTIONS];
    int  bias[MAX_ACTIONS];
} R;                                        /* one search at a time (the engine's own rule) */

void kengine_choose(const struct kgame *g, const struct search_limits *lim,
                    const volatile int *stop, struct kchoice *out)
{
    memset(out, 0, sizeof *out);
    const struct bstate *s = &g->now;
    if (s->result != RESULT_NONE)
        return;
    uint64_t seed = lim->seed ? lim->seed : 0x2545F4914F6CDD1Dull;
    engine_begin(lim, stop);

    /* Part 1. */
    struct bstate base = *s;
    int scard = CARD_NONE, starget = -1;
    if (pick_status(s, &seed, lim->blunder > 0, &scard, &starget) && !status_apply(&base, scard, starget))
        scard = CARD_NONE;

    /* Part 2: the actions. */
    int n;
    if (scard != CARD_NONE) {
        move_t moves[MAX_MOVES];
        int m = moves_allowed(&base, moves);
        n = 0;
        for (int i = 0; i < m; i++) {
            struct action a = { .card = (uint8_t)scard, .target = (int8_t)starget,
                                .from = (int8_t)MOVE_FROM(moves[i]), .to = (int8_t)MOVE_TO(moves[i]),
                                .via = -1, .promo = (uint8_t)MOVE_PROMO(moves[i]), .move = moves[i] };
            R.list[n++] = a;
        }
        if (n == 0) {                       /* the card would leave no move: skip it */
            base = *s;
            scard = CARD_NONE;
        }
    }
    if (scard == CARD_NONE)
        n = actions_legal(&base, R.list, MAX_ACTIONS);
    if (n == 0)
        return;
    out->action = R.list[0];
    for (int i = 0; i < n; i++)
        R.bias[i] = (lim->variety > 0 && g->plies < VARIETY_PLIES)
                        ? (int)(rng(&seed) % (uint64_t)(lim->variety + 1)) : 0;

    for (int depth = 1; depth <= lim->depth; depth++) {
        int alpha = -ENGINE_INF, best = -ENGINE_INF, best_i = -1;
        for (int i = 0; i < n; i++) {
            struct bstate child = *s;
            if (!action_apply(&child, &R.list[i])) {
                R.score[i] = -ENGINE_INF;   /* can't happen: listed */
                continue;
            }
            int cost = (R.list[i].card != CARD_NONE && !card_info[R.list[i].card].status) ? CARD_COST : 0;
            int score;
            if (lim->blunder > 0 || alpha == -ENGINE_INF) {
                score = -engine_value(&child.pos, depth - 1, -ENGINE_INF, ENGINE_INF);
            } else {
                /* Only better than alpha matters (adjusted for this action's
                 * cost and bonus): a null window, then the real one. */
                int a = alpha + cost - R.bias[i];
                score = -engine_value(&child.pos, depth - 1, -a - 1, -a);
                if (score > a)
                    score = -engine_value(&child.pos, depth - 1, -ENGINE_INF, -a);
            }
            if (engine_stopped())
                break;
            if (score > -ENGINE_MATE + 1000 && score < ENGINE_MATE - 1000)
                score += R.bias[i] - cost;
            R.score[i] = score;
            if (score > best) {
                best = score;
                best_i = i;
            }
            if (score > alpha)
                alpha = score;
        }
        if (best_i < 0)
            break;                          /* stopped before any finished */
        out->action = R.list[best_i];
        out->score = best;
        out->depth = depth;
        /* Best first next round. */
        struct action t = R.list[0]; R.list[0] = R.list[best_i]; R.list[best_i] = t;
        int b = R.bias[0]; R.bias[0] = R.bias[best_i]; R.bias[best_i] = b;
        int sc = R.score[0]; R.score[0] = R.score[best_i]; R.score[best_i] = sc;
        if (engine_stopped())
            break;
        if (lim->blunder > 0 && depth == lim->depth) {
            int near[MAX_ACTIONS], k = 0;
            for (int i = 0; i < n; i++)
                if (R.score[i] >= best - lim->blunder && R.score[i] > -ENGINE_MATE + 1000)
                    near[k++] = i;
            if (k > 0)
                out->action = R.list[near[rng(&seed) % (uint64_t)k]];
        }
        if (best > ENGINE_MATE - 1000)
            break;                          /* a mate: no deeper look needed */
    }
    out->nodes = engine_nodes();
}
