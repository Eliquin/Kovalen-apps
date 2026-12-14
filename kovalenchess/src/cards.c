/*
 * cards.c - KovalenChess: the cards, the deck, the hands and the turn.
 *
 * The game's state (struct bstate) is the chess position plus the hands,
 * the shared deck (with the random state that shuffles it, so a take
 * back restores the very same draws), the pawns each side has lost (for
 * Revive) and the effects standing on pieces (Shield, Fortress, Thorns,
 * Freeze, Disarm), kept per square and carried along when the piece
 * moves. Effects end by ply number, so nothing needs clearing as time
 * passes; Fortress also ends when its piece moves.
 *
 * Every action is checked the same way: it is applied to a copy of the
 * state, and refused if it breaks a rule there - most of all if it
 * leaves the mover's own king attacked. The lists of legal actions are
 * built from candidates that pass that check, so the window, the
 * computer and the self-test can never disagree about what is legal.
 *
 * Normal moves are made by rules.c's move_make (so everything perft
 * proved still holds); card moves place pieces directly and then fix
 * up the king squares, castling rights, en passant, counters and hash.
 */
#include "cards.h"

#include <stdio.h>
#include <string.h>

const struct card_info card_info[CARD_KINDS] = {
    [CARD_SHIELD]          = { "Shield", "One of your pieces (not the king) can't be captured on the opponent's next move.", FAMILY_GUARD, true },
    [CARD_FORTRESS]        = { "Fortress", "One of your pieces can't be captured while it stays still, for 3 enemy moves.", FAMILY_GUARD, true },
    [CARD_THORNS]          = { "Thorns", "If your piece is captured within 2 enemy moves, the capturer is removed too.", FAMILY_GUARD, true },
    [CARD_KNIGHT_LEAP]     = { "Knight's Leap", "Move one of your pieces like a knight.", FAMILY_MOVE, false },
    [CARD_QUEENS_BLESSING] = { "Queen's Blessing", "Move a knight or a bishop like a queen.", FAMILY_MOVE, false },
    [CARD_ROOK_TRAINING]   = { "Rook Training", "Move a bishop like a rook.", FAMILY_MOVE, false },
    [CARD_BISHOP_TRAINING] = { "Bishop Training", "Move a rook like a bishop.", FAMILY_MOVE, false },
    [CARD_LANCE]           = { "Lance", "A rook or queen jumps over one piece in its path.", FAMILY_MOVE, false },
    [CARD_CHARGE]          = { "Charge", "A pawn advances up to 3 squares on a clear path.", FAMILY_PAWN, false },
    [CARD_SIDESTEP]        = { "Sidestep", "A pawn steps one square sideways.", FAMILY_PAWN, false },
    [CARD_BACKSTEP]        = { "Backstep", "A pawn steps one square back.", FAMILY_PAWN, false },
    [CARD_PAWN_STRIKE]     = { "Pawn Strike", "A pawn captures the piece straight ahead of it.", FAMILY_PAWN, false },
    [CARD_FIELD_PROMOTION] = { "Field Promotion", "A pawn on the opponent's half promotes at once.", FAMILY_PAWN, false },
    [CARD_QUICK_STEP]      = { "Quick Step", "Move a piece (not a pawn), then step it one more square, no capture.", FAMILY_MOVE, false },
    [CARD_BLINK]           = { "Blink", "A piece (not the king) jumps to an empty square up to 2 away.", FAMILY_SPECIAL, false },
    [CARD_SWAP]            = { "Swap", "Two of your pieces (not the king) trade places.", FAMILY_SPECIAL, false },
    [CARD_ROYAL_ESCAPE]    = { "Royal Escape", "Your king moves 2 squares in a line, not through check.", FAMILY_SPECIAL, false },
    [CARD_REVIVE]          = { "Revive", "A lost pawn returns on an empty square of your second rank.", FAMILY_PAWN, false },
    [CARD_FREEZE]          = { "Freeze", "An enemy piece (not the king) can't move on its next turn.", FAMILY_HEX, true },
    [CARD_DISARM]          = { "Disarm", "An enemy piece (not the king) can't capture on its next turn.", FAMILY_HEX, true },
};

/* How long each status lasts, in plies after the one it is played on:
 * the opponent's next turn is +1, their turn after that +3, and so on. */
#define SHIELD_PLIES   1
#define FORTRESS_PLIES 5
#define THORNS_PLIES   3
#define HEX_PLIES      1

static inline bool active(uint16_t until, uint16_t ply)
{
    return until != 0 && until >= ply;
}

static inline bool on_board(int f, int r)
{
    return (unsigned)f < 8 && (unsigned)r < 8;
}

static const int8_t dirs[8][2] = { {1,0},{0,1},{-1,0},{0,-1},{1,1},{-1,1},{-1,-1},{1,-1} };
static const int8_t jumps[8][2] = { {1,2},{2,1},{2,-1},{1,-2},{-1,-2},{-2,-1},{-2,1},{-1,2} };

static uint64_t next_random(uint64_t *s)
{
    uint64_t z = (*s += 0x9E3779B97F4A7C15ull);
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
    return z ^ (z >> 31);
}

/* ------------------------------------------------------ hand and deck -- */

bool hand_has(const struct bstate *s, int side, int card)
{
    for (int i = 0; i < s->hand_count[side]; i++)
        if (s->hand[side][i] == card)
            return true;
    return false;
}

static bool hand_take(struct bstate *s, int side, int card)
{
    for (int i = 0; i < s->hand_count[side]; i++)
        if (s->hand[side][i] == card) {
            memmove(&s->hand[side][i], &s->hand[side][i + 1], (size_t)(s->hand_count[side] - i - 1));
            s->hand_count[side]--;
            return true;
        }
    return false;
}

static void draw(struct bstate *s, int side)
{
    if (s->deck_left == 0) {
        /* A new deck: every kind twice, shuffled (Fisher-Yates). */
        for (int i = 0; i < DECK_SIZE; i++)
            s->deck[i] = (uint8_t)(1 + i / 2);
        for (int i = DECK_SIZE - 1; i > 0; i--) {
            int j = (int)(next_random(&s->rng) % (uint64_t)(i + 1));
            uint8_t t = s->deck[i]; s->deck[i] = s->deck[j]; s->deck[j] = t;
        }
        s->deck_left = DECK_SIZE;
        s->decks++;
    }
    uint8_t card = s->deck[--s->deck_left];
    if (s->hand_count[side] < HAND_MAX)
        s->hand[side][s->hand_count[side]++] = card;
    /* else: a full hand, the card is lost */
}

/* --------------------------------------------------------- effects -- */

static bool capturable(const struct bstate *s, int sq)
{
    uint8_t pc = s->pos.sq[sq];
    return pc != EMPTY && KIND_OF(pc) != KING && !active(s->fx[sq].shield, s->ply) &&
           !active(s->fx[sq].fortress, s->ply);
}

static void fx_move(struct bstate *s, int from, int to)
{
    s->fx[to] = s->fx[from];
    s->fx[to].fortress = 0;                 /* it moved: no longer a fortress */
    memset(&s->fx[from], 0, sizeof s->fx[from]);
}

/* A piece is taken on sq by the piece now standing (or about to stand)
 * on mover_sq: its effects go, a pawn counts as lost. True if it had
 * Thorns in force (the caller removes the capturer unless a king). */
static bool taken(struct bstate *s, int sq)
{
    uint8_t pc = s->pos.sq[sq];
    bool thorns = active(s->fx[sq].thorns, s->ply);
    if (KIND_OF(pc) == PAWN)
        s->pawns_lost[COLOUR_OF(pc)]++;
    memset(&s->fx[sq], 0, sizeof s->fx[sq]);
    return thorns;
}

static void remove_piece(struct bstate *s, int sq)
{
    uint8_t pc = s->pos.sq[sq];
    if (KIND_OF(pc) == PAWN)
        s->pawns_lost[COLOUR_OF(pc)]++;
    s->pos.sq[sq] = EMPTY;
    memset(&s->fx[sq], 0, sizeof s->fx[sq]);
}

/* ------------------------------------------------------ normal moves -- */

/* A normal move, already known to be legal chess: false if the effects
 * or Thorns make it illegal here. */
static bool apply_move(struct bstate *s, move_t m)
{
    int us = s->pos.turn, from = MOVE_FROM(m), to = MOVE_TO(m);
    if (active(s->fx[from].frozen, s->ply))
        return false;
    bool thorned = false;
    if (MOVE_FLAGS(m) & FLAG_CAPTURE) {
        int cap = (MOVE_FLAGS(m) & FLAG_EP) ? SQ(FILE_OF(to), RANK_OF(from)) : to;
        if (active(s->fx[from].disarmed, s->ply) || !capturable(s, cap))
            return false;
        thorned = taken(s, cap) && KIND_OF(s->pos.sq[from]) != KING;
    }
    struct undo u;
    if (!move_make(&s->pos, m, &u))
        return false;
    fx_move(s, from, to);
    if (MOVE_FLAGS(m) & FLAG_CASTLE) {
        int rank = RANK_OF(from);
        fx_move(s, SQ(to > from ? 7 : 0, rank), SQ(to > from ? 5 : 3, rank));
    }
    if (thorned) {
        remove_piece(s, to);
        s->pos.hash = position_hash(&s->pos);
        if (square_attacked(&s->pos, s->pos.king[us], us ^ 1))
            return false;               /* the capturer's fall opens the king */
    }
    return true;
}

int moves_allowed(const struct bstate *s, move_t *out)
{
    move_t all[MAX_MOVES];
    int n = moves_legal(&s->pos, all), k = 0;
    for (int i = 0; i < n; i++) {
        struct bstate t = *s;
        if (apply_move(&t, all[i]))
            out[k++] = all[i];
    }
    return k;
}

/* -------------------------------------------------------- card moves -- */

/* After a card move: kings, castling rights for every square touched,
 * no en passant, the counters, the side, the hash; false if the mover's
 * king is attacked. */
static bool finish(struct bstate *s, int us, int a, int b)
{
    struct position *p = &s->pos;
    for (int sq = 0; sq < 64; sq++)
        if (KIND_OF(p->sq[sq]) == KING)
            p->king[COLOUR_OF(p->sq[sq])] = (int8_t)sq;
    if (a >= 0)
        p->castling &= castle_mask(a);
    if (b >= 0)
        p->castling &= castle_mask(b);
    /* Rights also go if a card moved the king or rook off its square. */
    if (p->sq[SQ(4, 0)] != PIECE(WHITE, KING)) p->castling &= (uint8_t)~(CASTLE_WK | CASTLE_WQ);
    if (p->sq[SQ(4, 7)] != PIECE(BLACK, KING)) p->castling &= (uint8_t)~(CASTLE_BK | CASTLE_BQ);
    if (p->sq[SQ(7, 0)] != PIECE(WHITE, ROOK)) p->castling &= (uint8_t)~CASTLE_WK;
    if (p->sq[SQ(0, 0)] != PIECE(WHITE, ROOK)) p->castling &= (uint8_t)~CASTLE_WQ;
    if (p->sq[SQ(7, 7)] != PIECE(BLACK, ROOK)) p->castling &= (uint8_t)~CASTLE_BK;
    if (p->sq[SQ(0, 7)] != PIECE(BLACK, ROOK)) p->castling &= (uint8_t)~CASTLE_BQ;
    p->ep = NO_SQUARE;
    p->halfmove = 0;
    if (us == BLACK)
        p->fullmove++;
    p->turn = (uint8_t)(us ^ 1);
    p->hash = position_hash(p);
    /* Pawns never on a back rank (promotions were done by the caller). */
    for (int f = 0; f < 8; f++)
        if (KIND_OF(p->sq[SQ(f, 0)]) == PAWN || KIND_OF(p->sq[SQ(f, 7)]) == PAWN)
            return false;
    return !square_attacked(p, p->king[us], us ^ 1);
}

/* Move the piece from -> to (empty, or an enemy to capture), with
 * promotion if a pawn lands on its last rank; the effects follow. False
 * if a rule says no. Thorns are applied here. */
static bool relocate(struct bstate *s, int from, int to, int promo)
{
    int us = s->pos.turn;
    uint8_t pc = s->pos.sq[from];
    if (pc == EMPTY || COLOUR_OF(pc) != us || active(s->fx[from].frozen, s->ply))
        return false;
    bool thorned = false;
    uint8_t there = s->pos.sq[to];
    if (there != EMPTY) {
        if (COLOUR_OF(there) == us || !capturable(s, to) || active(s->fx[from].disarmed, s->ply))
            return false;
        thorned = taken(s, to) && KIND_OF(pc) != KING;
    }
    bool last = RANK_OF(to) == (us == WHITE ? 7 : 0);
    if (KIND_OF(pc) == PAWN && last) {
        if (promo < KNIGHT || promo > QUEEN)
            return false;
        pc = PIECE(us, promo);
    } else if (promo != 0) {
        return false;
    }
    s->pos.sq[to] = pc;
    s->pos.sq[from] = EMPTY;
    fx_move(s, from, to);
    if (thorned)
        remove_piece(s, to);
    return true;
}

/* A move card, its geometry already found by the generator (or, from
 * kgame_play, checked against it): false if illegal here. */
static bool apply_card(struct bstate *s, const struct action *a)
{
    int us = s->pos.turn, them = us ^ 1;
    switch (a->card) {
    case CARD_REVIVE: {
        if (s->pawns_lost[us] == 0 || a->to < 0 || s->pos.sq[a->to] != EMPTY ||
            RANK_OF(a->to) != (us == WHITE ? 1 : 6))
            return false;
        s->pos.sq[a->to] = PIECE(us, PAWN);
        s->pawns_lost[us]--;
        memset(&s->fx[a->to], 0, sizeof s->fx[a->to]);
        return finish(s, us, -1, -1);
    }
    case CARD_SWAP: {
        uint8_t x = s->pos.sq[a->from], y = s->pos.sq[a->to];
        if (a->from == a->to || x == EMPTY || y == EMPTY || COLOUR_OF(x) != us || COLOUR_OF(y) != us ||
            KIND_OF(x) == KING || KIND_OF(y) == KING || active(s->fx[a->from].frozen, s->ply) ||
            active(s->fx[a->to].frozen, s->ply))
            return false;
        s->pos.sq[a->from] = y;
        s->pos.sq[a->to] = x;
        struct effects t = s->fx[a->from];
        s->fx[a->from] = s->fx[a->to];
        s->fx[a->to] = t;
        s->fx[a->from].fortress = s->fx[a->to].fortress = 0;
        return finish(s, us, a->from, a->to);
    }
    case CARD_FIELD_PROMOTION: {
        uint8_t pc = s->pos.sq[a->from];
        int r = RANK_OF(a->from);
        if (pc != PIECE(us, PAWN) || (us == WHITE ? r < 4 : r > 3) || a->promo < KNIGHT ||
            a->promo > QUEEN || active(s->fx[a->from].frozen, s->ply))
            return false;
        s->pos.sq[a->from] = PIECE(us, a->promo);
        return finish(s, us, a->from, -1);
    }
    case CARD_QUICK_STEP: {
        /* First a normal move (any the effects allow, not castling or
         * en passant), then one king's step to an empty square. */
        move_t legal[MAX_MOVES];
        int n = moves_allowed(s, legal);
        move_t first = MOVE_NONE;
        for (int i = 0; i < n; i++)
            if (MOVE_FROM(legal[i]) == a->from && MOVE_TO(legal[i]) == a->via &&
                !(MOVE_FLAGS(legal[i]) & (FLAG_CASTLE | FLAG_EP)) && MOVE_PROMO(legal[i]) == 0)
                first = legal[i];
        if (first == MOVE_NONE || KIND_OF(s->pos.sq[a->from]) == PAWN)
            return false;
        int df = FILE_OF(a->to) - FILE_OF(a->via), dr = RANK_OF(a->to) - RANK_OF(a->via);
        if (df < -1 || df > 1 || dr < -1 || dr > 1 || (df == 0 && dr == 0))
            return false;
        if (!relocate(s, a->from, a->via, 0) || s->pos.sq[a->via] == EMPTY)
            return false;                   /* Thorns took it: no step */
        if (s->pos.sq[a->to] != EMPTY)
            return false;
        s->pos.sq[a->to] = s->pos.sq[a->via];
        s->pos.sq[a->via] = EMPTY;
        fx_move(s, a->via, a->to);
        return finish(s, us, a->from, a->to);
    }
    case CARD_ROYAL_ESCAPE: {
        int k = a->from;
        if (s->pos.sq[k] != PIECE(us, KING))
            return false;
        int df = FILE_OF(a->to) - FILE_OF(k), dr = RANK_OF(a->to) - RANK_OF(k);
        if ((df != 0 && df != 2 && df != -2) || (dr != 0 && dr != 2 && dr != -2) || (df == 0 && dr == 0))
            return false;
        int mid = SQ(FILE_OF(k) + df / 2, RANK_OF(k) + dr / 2);
        if (s->pos.sq[mid] != EMPTY || square_attacked(&s->pos, mid, them))
            return false;
        if (!relocate(s, k, a->to, 0))
            return false;
        return finish(s, us, k, a->to);
    }
    default:
        if (a->from < 0 || a->to < 0 || !relocate(s, a->from, a->to, a->promo))
            return false;
        return finish(s, us, a->from, a->to);
    }
}

/* ------------------------------------------------------- generation -- */

struct list {
    struct action *out;
    int n, max;
    const struct bstate *s;
};

/* Add a card move if it is legal (tried on a copy); a pawn reaching its
 * last rank (or Field Promotion) adds one action per promotion piece. */
static void add(struct list *l, int card, int from, int to, int via)
{
    const struct bstate *s = l->s;
    int us = s->pos.turn;
    bool promotes = card == CARD_FIELD_PROMOTION ||
                    (card != CARD_SWAP && from >= 0 && KIND_OF(s->pos.sq[from]) == PAWN &&
                     RANK_OF(to) == (us == WHITE ? 7 : 0));
    static const uint8_t kinds[4] = { QUEEN, ROOK, BISHOP, KNIGHT };
    for (int i = 0; i < (promotes ? 4 : 1); i++) {
        struct action a = { .card = (uint8_t)card, .target = -1, .from = (int8_t)from,
                            .to = (int8_t)to, .via = (int8_t)via,
                            .promo = promotes ? kinds[i] : 0, .move = MOVE_NONE };
        struct bstate t = *s;
        if (l->n < l->max && apply_card(&t, &a))
            l->out[l->n++] = a;
    }
}

/* Slides from `from` along dirs[d0..d1). */
static void slides(struct list *l, int card, int from, int d0, int d1)
{
    int f = FILE_OF(from), r = RANK_OF(from);
    for (int d = d0; d < d1; d++)
        for (int nf = f + dirs[d][0], nr = r + dirs[d][1]; on_board(nf, nr);
             nf += dirs[d][0], nr += dirs[d][1]) {
            add(l, card, from, SQ(nf, nr), -1);
            if (l->s->pos.sq[SQ(nf, nr)] != EMPTY)
                break;
        }
}

static void card_moves(struct list *l, int card)
{
    const struct bstate *s = l->s;
    const struct position *p = &s->pos;
    int us = p->turn, up = us == WHITE ? 1 : -1;
    if (card == CARD_REVIVE) {
        int rank = us == WHITE ? 1 : 6;
        for (int f = 0; f < 8; f++)
            if (p->sq[SQ(f, rank)] == EMPTY)
                add(l, card, -1, SQ(f, rank), -1);
        return;
    }
    for (int from = 0; from < 64; from++) {
        uint8_t pc = p->sq[from];
        if (pc == EMPTY || COLOUR_OF(pc) != us || active(s->fx[from].frozen, s->ply))
            continue;
        int k = KIND_OF(pc), f = FILE_OF(from), r = RANK_OF(from);
        switch (card) {
        case CARD_KNIGHT_LEAP:
            if (k != KNIGHT)
                for (int i = 0; i < 8; i++)
                    if (on_board(f + jumps[i][0], r + jumps[i][1]))
                        add(l, card, from, SQ(f + jumps[i][0], r + jumps[i][1]), -1);
            break;
        case CARD_QUEENS_BLESSING:
            if (k == KNIGHT)
                slides(l, card, from, 0, 8);
            else if (k == BISHOP)
                slides(l, card, from, 0, 4);    /* the diagonals it has already */
            break;
        case CARD_ROOK_TRAINING:
            if (k == BISHOP)
                slides(l, card, from, 0, 4);
            break;
        case CARD_BISHOP_TRAINING:
            if (k == ROOK)
                slides(l, card, from, 4, 8);
            break;
        case CARD_LANCE:
            if (k == ROOK || k == QUEEN)
                for (int d = 0; d < (k == ROOK ? 4 : 8); d++) {
                    int nf = f + dirs[d][0], nr = r + dirs[d][1];
                    while (on_board(nf, nr) && p->sq[SQ(nf, nr)] == EMPTY) {
                        nf += dirs[d][0];
                        nr += dirs[d][1];
                    }
                    if (!on_board(nf, nr))
                        continue;
                    /* (nf, nr) is the piece jumped; beyond it, as a slide. */
                    for (nf += dirs[d][0], nr += dirs[d][1]; on_board(nf, nr);
                         nf += dirs[d][0], nr += dirs[d][1]) {
                        add(l, card, from, SQ(nf, nr), -1);
                        if (p->sq[SQ(nf, nr)] != EMPTY)
                            break;
                    }
                }
            break;
        case CARD_CHARGE:
            if (k == PAWN) {
                bool home = r == (us == WHITE ? 1 : 6);
                for (int step = 1; step <= 3; step++) {
                    if (!on_board(f, r + step * up) || p->sq[SQ(f, r + step * up)] != EMPTY)
                        break;
                    if (step == 3 || (step == 2 && !home))
                        add(l, card, from, SQ(f, r + step * up), -1);
                }
            }
            break;
        case CARD_SIDESTEP:
            if (k == PAWN)
                for (int df = -1; df <= 1; df += 2)
                    if (on_board(f + df, r) && p->sq[SQ(f + df, r)] == EMPTY)
                        add(l, card, from, SQ(f + df, r), -1);
            break;
        case CARD_BACKSTEP:
            if (k == PAWN && on_board(f, r - up) && p->sq[SQ(f, r - up)] == EMPTY)
                add(l, card, from, SQ(f, r - up), -1);
            break;
        case CARD_PAWN_STRIKE:
            if (k == PAWN && on_board(f, r + up) && p->sq[SQ(f, r + up)] != EMPTY)
                add(l, card, from, SQ(f, r + up), -1);
            break;
        case CARD_FIELD_PROMOTION:
            if (k == PAWN)
                add(l, card, from, from, -1);
            break;
        case CARD_QUICK_STEP:
            if (k != PAWN) {
                move_t legal[MAX_MOVES];
                int n = moves_allowed(s, legal);
                for (int i = 0; i < n; i++) {
                    if (MOVE_FROM(legal[i]) != from || (MOVE_FLAGS(legal[i]) & (FLAG_CASTLE | FLAG_EP)))
                        continue;
                    int via = MOVE_TO(legal[i]);
                    for (int d = 0; d < 8; d++)
                        if (on_board(FILE_OF(via) + dirs[d][0], RANK_OF(via) + dirs[d][1]))
                            add(l, card, from, SQ(FILE_OF(via) + dirs[d][0], RANK_OF(via) + dirs[d][1]), via);
                }
            }
            break;
        case CARD_BLINK:
            if (k != KING)
                for (int df = -2; df <= 2; df++)
                    for (int dr = -2; dr <= 2; dr++)
                        if ((df || dr) && on_board(f + df, r + dr) && p->sq[SQ(f + df, r + dr)] == EMPTY)
                            add(l, card, from, SQ(f + df, r + dr), -1);
            break;
        case CARD_SWAP:
            if (k != KING)
                for (int to = from + 1; to < 64; to++) {
                    uint8_t other = p->sq[to];
                    if (other != EMPTY && COLOUR_OF(other) == us && KIND_OF(other) != KING && other != pc)
                        add(l, card, from, to, -1);
                }
            break;
        case CARD_ROYAL_ESCAPE:
            if (k == KING)
                for (int d = 0; d < 8; d++)
                    if (on_board(f + 2 * dirs[d][0], r + 2 * dirs[d][1]))
                        add(l, card, from, SQ(f + 2 * dirs[d][0], r + 2 * dirs[d][1]), -1);
            break;
        default:
            break;
        }
    }
}

int actions_legal(const struct bstate *s, struct action *out, int max)
{
    move_t moves[MAX_MOVES];
    int n = moves_allowed(s, moves), k = 0;
    for (int i = 0; i < n && k < max; i++) {
        struct action a = { .card = CARD_NONE, .target = -1, .from = (int8_t)MOVE_FROM(moves[i]),
                            .to = (int8_t)MOVE_TO(moves[i]), .via = -1, .promo = (uint8_t)MOVE_PROMO(moves[i]),
                            .move = moves[i] };
        out[k++] = a;
    }
    struct list l = { out, k, max, s };
    int side = s->pos.turn;
    for (int card = 1; card < CARD_KINDS; card++)
        if (!card_info[card].status && hand_has(s, side, card))
            card_moves(&l, card);
    return l.n;
}

/* -------------------------------------------------------- status cards -- */

uint64_t status_targets(const struct bstate *s, int card)
{
    if (card <= CARD_NONE || card >= CARD_KINDS || !card_info[card].status || !hand_has(s, s->pos.turn, card))
        return 0;
    bool enemy = card == CARD_FREEZE || card == CARD_DISARM;
    int side = enemy ? s->pos.turn ^ 1 : s->pos.turn;
    uint64_t t = 0;
    for (int sq = 0; sq < 64; sq++) {
        uint8_t pc = s->pos.sq[sq];
        if (pc != EMPTY && COLOUR_OF(pc) == side && KIND_OF(pc) != KING)
            t |= 1ull << sq;
    }
    return t;
}

bool status_apply(struct bstate *s, int card, int target)
{
    if (target < 0 || target > 63 || !(status_targets(s, card) & (1ull << target)))
        return false;
    hand_take(s, s->pos.turn, card);
    struct effects *e = &s->fx[target];
    switch (card) {
    case CARD_SHIELD:   e->shield = (uint16_t)(s->ply + SHIELD_PLIES); break;
    case CARD_FORTRESS: e->fortress = (uint16_t)(s->ply + FORTRESS_PLIES); break;
    case CARD_THORNS:   e->thorns = (uint16_t)(s->ply + THORNS_PLIES); break;
    case CARD_FREEZE:   e->frozen = (uint16_t)(s->ply + HEX_PLIES); break;
    case CARD_DISARM:   e->disarmed = (uint16_t)(s->ply + HEX_PLIES); break;
    default: return false;
    }
    return true;
}

/* --------------------------------------------------------------- game -- */

bool action_equal(const struct action *a, const struct action *b)
{
    if (a->card != b->card)
        return false;
    if (a->card == CARD_NONE)
        return a->move == b->move;
    if (card_info[a->card].status)
        return a->target == b->target && a->move == b->move;
    return a->from == b->from && a->to == b->to && a->via == b->via && a->promo == b->promo;
}

/* What repetition compares: the position, both hands and the effects in
 * force (the deck's order is hidden and doesn't count). */
static uint64_t digest(const struct bstate *s)
{
    uint64_t h = s->pos.hash;
    for (int side = 0; side < 2; side++)
        for (int i = 0; i < s->hand_count[side]; i++) {
            uint64_t k = (uint64_t)(side * 32 + s->hand[side][i]) * 0x9E3779B97F4A7C15ull;
            h += k ^ (k >> 29);                     /* a sum: the order in the hand doesn't matter */
        }
    for (int sq = 0; sq < 64; sq++) {
        const struct effects *e = &s->fx[sq];
        unsigned bits = (unsigned)active(e->shield, s->ply) | (unsigned)active(e->fortress, s->ply) << 1 |
                        (unsigned)active(e->thorns, s->ply) << 2 | (unsigned)active(e->frozen, s->ply) << 3 |
                        (unsigned)active(e->disarmed, s->ply) << 4;
        if (bits) {
            uint64_t k = ((uint64_t)sq << 8 | bits) * 0xD6E8FEB86659FD93ull;
            h ^= k ^ (k >> 32);
        }
    }
    return h;
}

static bool too_little_material(const struct bstate *s)
{
    /* A pawn can come back by Revive: with one in a hand, play on. */
    if (hand_has(s, WHITE, CARD_REVIVE) || hand_has(s, BLACK, CARD_REVIVE))
        return false;
    int minors = 0, light = 0, dark = 0;
    for (int sq = 0; sq < 64; sq++) {
        int k = KIND_OF(s->pos.sq[sq]);
        if (k == PAWN || k == ROOK || k == QUEEN)
            return false;
        if (k == KNIGHT)
            minors++;
        if (k == BISHOP) {
            minors++;
            if ((FILE_OF(sq) + RANK_OF(sq)) & 1) light++; else dark++;
        }
    }
    return minors <= 1 || minors == light || minors == dark;
}

static void judge(struct kgame *g)
{
    static struct action buf[MAX_ACTIONS];  /* the main thread's only: too big for a stack */
    struct bstate *s = &g->now;
    if (actions_legal(s, buf, MAX_ACTIONS) == 0) {
        s->result = in_check(&s->pos) ? (s->pos.turn == WHITE ? RESULT_BLACK_MATES : RESULT_WHITE_MATES)
                                      : RESULT_STALEMATE;
        return;
    }
    if (s->pos.halfmove >= 100) {
        s->result = RESULT_FIFTY;
        return;
    }
    if (too_little_material(s)) {
        s->result = RESULT_MATERIAL;
        return;
    }
    int seen = 1;
    for (int i = g->plies - 2; i >= 0 && i >= g->plies - s->pos.halfmove; i -= 2)
        if (g->seen[i] == g->seen[g->plies])
            seen++;
    s->result = seen >= 3 ? RESULT_REPETITION : RESULT_NONE;
}

static void start(struct kgame *g, uint64_t seed)
{
    struct bstate *s = &g->now;
    s->ply = 1;
    s->rng = seed ? seed : 0x4B6F76616C656E43ull;
    draw(s, WHITE);
    draw(s, BLACK);
    g->plies = 0;
    g->seen[0] = digest(s);
}

void kgame_new(struct kgame *g, uint64_t seed)
{
    memset(&g->now, 0, sizeof g->now);
    position_start(&g->now.pos);
    start(g, seed);
}

bool kgame_from_fen(struct kgame *g, const char *fen, uint64_t seed)
{
    struct position p;
    if (!position_from_fen(&p, fen))
        return false;
    memset(&g->now, 0, sizeof g->now);
    g->now.pos = p;
    start(g, seed);
    g->now.hand_count[0] = g->now.hand_count[1] = 0;
    g->seen[0] = digest(&g->now);
    judge(g);
    return true;
}

/* Is a in the list of legal actions? (Card moves and normal moves.) */
static bool listed(const struct bstate *s, const struct action *a)
{
    static struct action buf[MAX_ACTIONS];
    int n = actions_legal(s, buf, MAX_ACTIONS);
    for (int i = 0; i < n; i++)
        if (action_equal(&buf[i], a))
            return true;
    return false;
}

bool kgame_play(struct kgame *g, const struct action *a)
{
    if (g->now.result != RESULT_NONE || g->plies >= MAX_PLIES || a->card >= CARD_KINDS)
        return false;
    struct bstate next = g->now;
    int us = next.pos.turn;
    if (a->card == CARD_NONE) {
        if (!listed(&next, a) || !apply_move(&next, a->move))
            return false;
    } else if (card_info[a->card].status) {
        if (!status_apply(&next, a->card, a->target))
            return false;
        move_t moves[MAX_MOVES];
        int n = moves_allowed(&next, moves);
        bool ok = false;
        for (int i = 0; i < n; i++)
            ok |= moves[i] == a->move;
        if (!ok || !apply_move(&next, a->move))
            return false;
    } else {
        if (!hand_has(&next, us, a->card) || !listed(&next, a))
            return false;
        hand_take(&next, us, a->card);
        if (!apply_card(&next, a))
            return false;                   /* can't happen: it was listed */
    }
    next.ply++;
    if (us == BLACK) {                      /* a full turn: both draw, White first */
        draw(&next, WHITE);
        draw(&next, BLACK);
    }
    g->before[g->plies] = g->now;
    g->played[g->plies] = *a;
    g->now = next;
    g->plies++;
    g->seen[g->plies] = digest(&g->now);
    judge(g);
    return true;
}

bool action_apply(struct bstate *s, const struct action *a)
{
    int us = s->pos.turn;
    bool ok;
    if (a->card == CARD_NONE)
        ok = apply_move(s, a->move);
    else if (card_info[a->card].status)
        ok = status_apply(s, a->card, a->target) && apply_move(s, a->move);
    else
        ok = hand_take(s, us, a->card) && apply_card(s, a);
    if (ok)
        s->ply++;
    return ok;
}

bool kgame_take_back(struct kgame *g)
{
    if (g->plies == 0)
        return false;
    g->plies--;
    g->now = g->before[g->plies];
    return true;
}

/* ------------------------------------------------------------- names -- */

static void square_name(int sq, char out[3])
{
    out[0] = (char)('a' + FILE_OF(sq));
    out[1] = (char)('1' + RANK_OF(sq));
    out[2] = '\0';
}

void action_name(const struct bstate *s, const struct action *a, char *out, size_t size)
{
    static const char letter[] = "  NBRQK";
    char move[12] = "", f[3], t[3], v[3];
    if (a->card == CARD_NONE || card_info[a->card].status) {
        struct bstate w = *s;
        if (a->card != CARD_NONE)
            status_apply(&w, a->card, a->target);
        move_san(&w.pos, a->move, move);
        if (a->card == CARD_NONE) {
            snprintf(out, size, "%s", move);
        } else {
            square_name(a->target, t);
            snprintf(out, size, "%s %s, %s", card_info[a->card].name, t, move);
        }
        return;
    }
    const char *name = card_info[a->card].name;
    square_name(a->to, t);
    if (a->card == CARD_REVIVE) {
        snprintf(out, size, "%s: %s", name, t);
        return;
    }
    square_name(a->from, f);
    char pl = letter[KIND_OF(s->pos.sq[a->from])];
    char pf[2] = { pl == ' ' ? '\0' : pl, '\0' };
    if (a->card == CARD_FIELD_PROMOTION) {
        snprintf(out, size, "%s: %s=%c", name, f, letter[a->promo]);
    } else if (a->card == CARD_SWAP) {
        char ql = letter[KIND_OF(s->pos.sq[a->to])];
        char qf[2] = { ql == ' ' ? '\0' : ql, '\0' };
        snprintf(out, size, "%s: %s%s-%s%s", name, pf, f, qf, t);
    } else if (a->card == CARD_QUICK_STEP) {
        square_name(a->via, v);
        snprintf(out, size, "%s: %s%s-%s-%s", name, pf, f, v, t);
    } else {
        bool takes = s->pos.sq[a->to] != EMPTY;
        if (a->promo)
            snprintf(out, size, "%s: %s%s%c%s=%c", name, pf, f, takes ? 'x' : '-', t, letter[a->promo]);
        else
            snprintf(out, size, "%s: %s%s%c%s", name, pf, f, takes ? 'x' : '-', t);
    }
}
