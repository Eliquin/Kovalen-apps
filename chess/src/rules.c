/*
 * rules.c - Chess for Kovalen: the rules of the game.
 *
 * The board is 64 bytes, one per square (chess.h). Moves are generated
 * pseudo-legally from offset tables (knight, king, the sliding rays),
 * then made in place; a move that leaves the mover's king attacked is
 * taken back and refused. Make and unmake are exact inverses, so the
 * engine searches one position without copying it.
 *
 * The Zobrist hash covers every piece on its square, the side to move,
 * the castling rights and the en passant file (only when a pawn could
 * really take there, so that positions that are the same for the rules
 * hash the same - this is what repetition is about). It is kept up to
 * date by make; the self-test checks it against position_hash() after
 * every move of every perft.
 */
#include "chess.h"

#include <stdio.h>
#include <string.h>

/* --------------------------------------------------------------- zobrist -- */

static uint64_t z_piece[16][64];    /* [PIECE(c, k)][square] */
static uint64_t z_castle[16];
static uint64_t z_ep[8];
static uint64_t z_black;

static uint64_t splitmix(uint64_t *s)
{
    uint64_t z = (*s += 0x9E3779B97F4A7C15ull);
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
    return z ^ (z >> 31);
}

void rules_init(void)
{
    uint64_t s = 0x4B6F76616C656E43ull;     /* "KovalenC" */
    for (int p = 0; p < 16; p++)
        for (int sq = 0; sq < 64; sq++)
            z_piece[p][sq] = splitmix(&s);
    for (int i = 0; i < 16; i++)
        z_castle[i] = splitmix(&s);
    for (int i = 0; i < 8; i++)
        z_ep[i] = splitmix(&s);
    z_black = splitmix(&s);
}

/* An en passant square counts only if a pawn of the side to move stands
 * beside the pawn that just moved two squares. */
static bool ep_capturable(const struct position *p)
{
    if (p->ep < 0)
        return false;
    int f = FILE_OF(p->ep);
    int r = p->turn == WHITE ? 4 : 3;           /* where our taking pawn stands */
    uint8_t ours = PIECE(p->turn, PAWN);
    return (f > 0 && p->sq[SQ(f - 1, r)] == ours) || (f < 7 && p->sq[SQ(f + 1, r)] == ours);
}

uint64_t position_hash(const struct position *p)
{
    uint64_t h = 0;
    for (int sq = 0; sq < 64; sq++)
        if (p->sq[sq] != EMPTY)
            h ^= z_piece[p->sq[sq]][sq];
    h ^= z_castle[p->castling & 15];
    if (ep_capturable(p))
        h ^= z_ep[FILE_OF(p->ep)];
    if (p->turn == BLACK)
        h ^= z_black;
    return h;
}

/* ------------------------------------------------------------- set up -- */

void position_start(struct position *p)
{
    bool ok = position_from_fen(p, "rnbqkbnr/pppppppp/8/8/8/8/PPPPPPPP/RNBQKBNR w KQkq - 0 1");
    (void)ok;                                   /* a constant: the self-test checks it */
}

static int kind_from_char(char c)
{
    switch (c | 0x20) {
    case 'p': return PAWN;
    case 'n': return KNIGHT;
    case 'b': return BISHOP;
    case 'r': return ROOK;
    case 'q': return QUEEN;
    case 'k': return KING;
    default:  return EMPTY;
    }
}

/* A non-negative decimal number up to `max`, then a space or the end. */
static bool fen_number(const char **s, unsigned max, unsigned *out)
{
    const char *c = *s;
    unsigned v = 0;
    if (*c < '0' || *c > '9')
        return false;
    while (*c >= '0' && *c <= '9') {
        v = v * 10 + (unsigned)(*c - '0');
        if (v > max)
            return false;
        c++;
    }
    if (*c != ' ' && *c != '\0')
        return false;
    *s = c;
    *out = v;
    return true;
}

bool position_from_fen(struct position *out, const char *fen)
{
    if (fen == NULL)
        return false;
    struct position p;
    memset(&p, 0, sizeof p);
    p.ep = NO_SQUARE;
    p.king[0] = p.king[1] = NO_SQUARE;
    const char *s = fen;
    int rank = 7, file = 0;
    for (;; s++) {
        char c = *s;
        if (c == ' ')
            break;
        if (c == '/') {
            if (file != 8 || rank == 0)
                return false;
            rank--;
            file = 0;
        } else if (c >= '1' && c <= '8') {
            file += c - '0';
            if (file > 8)
                return false;
        } else {
            int k = kind_from_char(c);
            if (k == EMPTY || file > 7)
                return false;
            int colour = (c >= 'a') ? BLACK : WHITE;
            int sq = SQ(file, rank);
            if (k == PAWN && (rank == 0 || rank == 7))
                return false;
            if (k == KING) {
                if (p.king[colour] != NO_SQUARE)
                    return false;
                p.king[colour] = (int8_t)sq;
            }
            p.sq[sq] = PIECE(colour, k);
            file++;
        }
    }
    if (rank != 0 || file != 8 || p.king[WHITE] == NO_SQUARE || p.king[BLACK] == NO_SQUARE)
        return false;
    s++;
    if (*s != 'w' && *s != 'b')
        return false;
    p.turn = *s == 'w' ? WHITE : BLACK;
    s++;
    if (*s++ != ' ')
        return false;
    if (*s == '-') {
        s++;
    } else {
        for (; *s != ' ' && *s != '\0'; s++) {
            unsigned bit = *s == 'K' ? CASTLE_WK : *s == 'Q' ? CASTLE_WQ
                         : *s == 'k' ? CASTLE_BK : *s == 'q' ? CASTLE_BQ : 0;
            if (bit == 0 || (p.castling & bit))
                return false;
            p.castling |= (uint8_t)bit;
        }
    }
    /* Rights only where the king and the rook still stand. */
    if ((p.castling & CASTLE_WK) && (p.sq[SQ(4, 0)] != PIECE(WHITE, KING) || p.sq[SQ(7, 0)] != PIECE(WHITE, ROOK)))
        return false;
    if ((p.castling & CASTLE_WQ) && (p.sq[SQ(4, 0)] != PIECE(WHITE, KING) || p.sq[SQ(0, 0)] != PIECE(WHITE, ROOK)))
        return false;
    if ((p.castling & CASTLE_BK) && (p.sq[SQ(4, 7)] != PIECE(BLACK, KING) || p.sq[SQ(7, 7)] != PIECE(BLACK, ROOK)))
        return false;
    if ((p.castling & CASTLE_BQ) && (p.sq[SQ(4, 7)] != PIECE(BLACK, KING) || p.sq[SQ(0, 7)] != PIECE(BLACK, ROOK)))
        return false;
    if (*s++ != ' ')
        return false;
    if (*s == '-') {
        s++;
    } else {
        if (s[0] < 'a' || s[0] > 'h' || (s[1] != '3' && s[1] != '6'))
            return false;
        int f = s[0] - 'a', r = s[1] - '1';
        /* The square behind a pawn of the side that just moved, empty. */
        if ((p.turn == WHITE) != (r == 5))
            return false;
        int pawn_sq = SQ(f, p.turn == WHITE ? 4 : 3);
        if (p.sq[SQ(f, r)] != EMPTY || p.sq[pawn_sq] != PIECE(p.turn ^ 1, PAWN))
            return false;
        p.ep = (int8_t)SQ(f, r);
        s += 2;
    }
    /* The move counters are optional, as many tools leave them out. */
    unsigned half = 0, full = 1;
    if (*s == ' ') {
        s++;
        if (!fen_number(&s, 9999, &half))
            return false;
        if (*s == ' ') {
            s++;
            if (!fen_number(&s, 9999, &full) || full == 0)
                return false;
        }
    }
    if (*s != '\0')
        return false;
    p.halfmove = (uint16_t)half;
    p.fullmove = (uint16_t)full;
    /* The side that just moved can't have left its king attacked. */
    if (square_attacked(&p, p.king[p.turn ^ 1], p.turn))
        return false;
    p.hash = position_hash(&p);
    *out = p;
    return true;
}

void position_to_fen(const struct position *p, char *out, size_t size)
{
    static const char letters[] = " pnbrqk";
    char buf[100];
    size_t n = 0;
    for (int rank = 7; rank >= 0; rank--) {
        int gap = 0;
        for (int file = 0; file < 8; file++) {
            uint8_t pc = p->sq[SQ(file, rank)];
            if (pc == EMPTY) {
                gap++;
                continue;
            }
            if (gap)
                buf[n++] = (char)('0' + gap);
            gap = 0;
            char c = letters[KIND_OF(pc)];
            buf[n++] = COLOUR_OF(pc) == WHITE ? (char)(c - 32) : c;
        }
        if (gap)
            buf[n++] = (char)('0' + gap);
        if (rank)
            buf[n++] = '/';
    }
    buf[n] = '\0';
    char castle[5];
    size_t c = 0;
    if (p->castling & CASTLE_WK) castle[c++] = 'K';
    if (p->castling & CASTLE_WQ) castle[c++] = 'Q';
    if (p->castling & CASTLE_BK) castle[c++] = 'k';
    if (p->castling & CASTLE_BQ) castle[c++] = 'q';
    if (c == 0)
        castle[c++] = '-';
    castle[c] = '\0';
    char ep[3] = "-";
    if (p->ep >= 0) {
        ep[0] = (char)('a' + FILE_OF(p->ep));
        ep[1] = (char)('1' + RANK_OF(p->ep));
        ep[2] = '\0';
    }
    snprintf(out, size, "%s %c %s %s %u %u", buf, p->turn == WHITE ? 'w' : 'b', castle, ep,
             (unsigned)p->halfmove, (unsigned)p->fullmove);
}

/* ------------------------------------------------------------- attacks -- */

static const int8_t knight_d[8][2] = { {1,2},{2,1},{2,-1},{1,-2},{-1,-2},{-2,-1},{-2,1},{-1,2} };
static const int8_t king_d[8][2]   = { {1,0},{1,1},{0,1},{-1,1},{-1,0},{-1,-1},{0,-1},{1,-1} };
/* The rays: the first four straight (rook), the last four diagonal (bishop). */
static const int8_t ray_d[8][2]    = { {1,0},{0,1},{-1,0},{0,-1},{1,1},{-1,1},{-1,-1},{1,-1} };

static inline bool on_board(int f, int r)
{
    return (unsigned)f < 8 && (unsigned)r < 8;
}

bool square_attacked(const struct position *p, int sq, int by)
{
    int f = FILE_OF(sq), r = RANK_OF(sq);
    /* A pawn of `by` attacks from one rank behind, as seen from it. */
    int pr = r - (by == WHITE ? 1 : -1);
    uint8_t pawn = PIECE(by, PAWN);
    if (on_board(f - 1, pr) && p->sq[SQ(f - 1, pr)] == pawn)
        return true;
    if (on_board(f + 1, pr) && p->sq[SQ(f + 1, pr)] == pawn)
        return true;
    for (int i = 0; i < 8; i++) {
        int nf = f + knight_d[i][0], nr = r + knight_d[i][1];
        if (on_board(nf, nr) && p->sq[SQ(nf, nr)] == PIECE(by, KNIGHT))
            return true;
        nf = f + king_d[i][0];
        nr = r + king_d[i][1];
        if (on_board(nf, nr) && p->sq[SQ(nf, nr)] == PIECE(by, KING))
            return true;
    }
    for (int d = 0; d < 8; d++) {
        uint8_t slider = PIECE(by, d < 4 ? ROOK : BISHOP), queen = PIECE(by, QUEEN);
        int nf = f + ray_d[d][0], nr = r + ray_d[d][1];
        while (on_board(nf, nr)) {
            uint8_t pc = p->sq[SQ(nf, nr)];
            if (pc != EMPTY) {
                if (pc == slider || pc == queen)
                    return true;
                break;
            }
            nf += ray_d[d][0];
            nr += ray_d[d][1];
        }
    }
    return false;
}

bool in_check(const struct position *p)
{
    return square_attacked(p, p->king[p->turn], p->turn ^ 1);
}

/* ------------------------------------------------------------ generate -- */

static int add_pawn_moves(move_t *out, int n, int from, int to, int flags, bool promotes)
{
    if (promotes) {
        out[n++] = MOVE(from, to, QUEEN, flags);
        out[n++] = MOVE(from, to, KNIGHT, flags);
        out[n++] = MOVE(from, to, ROOK, flags);
        out[n++] = MOVE(from, to, BISHOP, flags);
    } else {
        out[n++] = MOVE(from, to, 0, flags);
    }
    return n;
}

int moves_pseudo(const struct position *p, move_t *out, bool captures_only)
{
    int n = 0, us = p->turn, them = us ^ 1;
    int up = us == WHITE ? 1 : -1;
    for (int from = 0; from < 64; from++) {
        uint8_t pc = p->sq[from];
        if (pc == EMPTY || COLOUR_OF(pc) != us)
            continue;
        int f = FILE_OF(from), r = RANK_OF(from);
        switch (KIND_OF(pc)) {
        case PAWN: {
            int r1 = r + up;
            bool promotes = r1 == (us == WHITE ? 7 : 0);
            for (int df = -1; df <= 1; df += 2) {
                if (!on_board(f + df, r1))
                    continue;
                int to = SQ(f + df, r1);
                uint8_t t = p->sq[to];
                if (t != EMPTY && COLOUR_OF(t) == them)
                    n = add_pawn_moves(out, n, from, to, FLAG_CAPTURE, promotes);
                else if (to == p->ep)
                    out[n++] = MOVE(from, to, 0, FLAG_CAPTURE | FLAG_EP);
            }
            /* Pushes: a promotion counts with the captures (the engine's
             * quiescence wants it). */
            if (p->sq[SQ(f, r1)] == EMPTY) {
                if (!captures_only || promotes)
                    n = add_pawn_moves(out, n, from, SQ(f, r1), 0, promotes);
                int r2 = r + 2 * up;
                if (!captures_only && r == (us == WHITE ? 1 : 6) && p->sq[SQ(f, r2)] == EMPTY)
                    out[n++] = MOVE(from, SQ(f, r2), 0, 0);
            }
            break;
        }
        case KNIGHT:
        case KING: {
            const int8_t (*d)[2] = KIND_OF(pc) == KNIGHT ? knight_d : king_d;
            for (int i = 0; i < 8; i++) {
                int nf = f + d[i][0], nr = r + d[i][1];
                if (!on_board(nf, nr))
                    continue;
                uint8_t t = p->sq[SQ(nf, nr)];
                if (t == EMPTY) {
                    if (!captures_only)
                        out[n++] = MOVE(from, SQ(nf, nr), 0, 0);
                } else if (COLOUR_OF(t) == them) {
                    out[n++] = MOVE(from, SQ(nf, nr), 0, FLAG_CAPTURE);
                }
            }
            if (KIND_OF(pc) == KING && !captures_only) {
                int home = us == WHITE ? 0 : 7;
                unsigned ks = us == WHITE ? CASTLE_WK : CASTLE_BK;
                unsigned qs = us == WHITE ? CASTLE_WQ : CASTLE_BQ;
                if ((p->castling & (ks | qs)) && from == SQ(4, home) &&
                    !square_attacked(p, from, them)) {
                    if ((p->castling & ks) && p->sq[SQ(5, home)] == EMPTY &&
                        p->sq[SQ(6, home)] == EMPTY && !square_attacked(p, SQ(5, home), them))
                        out[n++] = MOVE(from, SQ(6, home), 0, FLAG_CASTLE);
                    if ((p->castling & qs) && p->sq[SQ(3, home)] == EMPTY &&
                        p->sq[SQ(2, home)] == EMPTY && p->sq[SQ(1, home)] == EMPTY &&
                        !square_attacked(p, SQ(3, home), them))
                        out[n++] = MOVE(from, SQ(2, home), 0, FLAG_CASTLE);
                    /* The square the king lands on is checked by make. */
                }
            }
            break;
        }
        default: {
            int k = KIND_OF(pc);
            int d0 = k == BISHOP ? 4 : 0, d1 = k == ROOK ? 4 : 8;
            for (int d = d0; d < d1; d++) {
                int nf = f + ray_d[d][0], nr = r + ray_d[d][1];
                while (on_board(nf, nr)) {
                    uint8_t t = p->sq[SQ(nf, nr)];
                    if (t != EMPTY) {
                        if (COLOUR_OF(t) == them)
                            out[n++] = MOVE(from, SQ(nf, nr), 0, FLAG_CAPTURE);
                        break;
                    }
                    if (!captures_only)
                        out[n++] = MOVE(from, SQ(nf, nr), 0, 0);
                    nf += ray_d[d][0];
                    nr += ray_d[d][1];
                }
            }
            break;
        }
        }
    }
    return n;
}

/* --------------------------------------------------------- make/unmake -- */

/* Rights lost when anything moves from or to these squares. */
static uint8_t castle_mask(int sq)
{
    switch (sq) {
    case SQ(0, 0): return (uint8_t)~CASTLE_WQ;
    case SQ(7, 0): return (uint8_t)~CASTLE_WK;
    case SQ(4, 0): return (uint8_t)~(CASTLE_WK | CASTLE_WQ);
    case SQ(0, 7): return (uint8_t)~CASTLE_BQ;
    case SQ(7, 7): return (uint8_t)~CASTLE_BK;
    case SQ(4, 7): return (uint8_t)~(CASTLE_BK | CASTLE_BQ);
    default:       return 0xFF;
    }
}

bool move_make(struct position *p, move_t m, struct undo *u)
{
    int from = MOVE_FROM(m), to = MOVE_TO(m), flags = MOVE_FLAGS(m), promo = MOVE_PROMO(m);
    int us = p->turn;
    uint8_t pc = p->sq[from];
    uint64_t h = p->hash;

    u->captured = EMPTY;
    u->castling = p->castling;
    u->ep = p->ep;
    u->halfmove = p->halfmove;
    u->hash = p->hash;

    if (ep_capturable(p))
        h ^= z_ep[FILE_OF(p->ep)];
    h ^= z_castle[p->castling];

    if (flags & FLAG_EP) {
        int cap = SQ(FILE_OF(to), RANK_OF(from));
        u->captured = p->sq[cap];
        p->sq[cap] = EMPTY;
        h ^= z_piece[u->captured][cap];
    } else if (p->sq[to] != EMPTY) {
        u->captured = p->sq[to];
        h ^= z_piece[u->captured][to];
    }
    uint8_t placed = promo ? PIECE(us, promo) : pc;
    p->sq[from] = EMPTY;
    p->sq[to] = placed;
    h ^= z_piece[pc][from] ^ z_piece[placed][to];

    if (flags & FLAG_CASTLE) {
        int rank = RANK_OF(from);
        int rf = to > from ? 7 : 0, rt = to > from ? 5 : 3;
        uint8_t rook = p->sq[SQ(rf, rank)];
        p->sq[SQ(rf, rank)] = EMPTY;
        p->sq[SQ(rt, rank)] = rook;
        h ^= z_piece[rook][SQ(rf, rank)] ^ z_piece[rook][SQ(rt, rank)];
    }
    if (KIND_OF(pc) == KING)
        p->king[us] = (int8_t)to;

    p->castling &= castle_mask(from) & castle_mask(to);
    h ^= z_castle[p->castling];
    p->ep = NO_SQUARE;
    if (KIND_OF(pc) == PAWN && (to - from == 16 || from - to == 16))
        p->ep = (int8_t)((from + to) / 2);
    p->halfmove = (KIND_OF(pc) == PAWN || u->captured != EMPTY) ? 0 : (uint16_t)(p->halfmove + 1);
    if (us == BLACK)
        p->fullmove++;
    p->turn = (uint8_t)(us ^ 1);
    h ^= z_black;
    if (ep_capturable(p))
        h ^= z_ep[FILE_OF(p->ep)];
    p->hash = h;

    if (square_attacked(p, p->king[us], us ^ 1)) {
        move_unmake(p, m, u);
        return false;
    }
    return true;
}

void move_unmake(struct position *p, move_t m, const struct undo *u)
{
    int from = MOVE_FROM(m), to = MOVE_TO(m), flags = MOVE_FLAGS(m);
    p->turn ^= 1;
    int us = p->turn;
    uint8_t pc = MOVE_PROMO(m) ? PIECE(us, PAWN) : p->sq[to];
    p->sq[from] = pc;
    p->sq[to] = EMPTY;
    if (flags & FLAG_EP)
        p->sq[SQ(FILE_OF(to), RANK_OF(from))] = u->captured;
    else
        p->sq[to] = u->captured;
    if (flags & FLAG_CASTLE) {
        int rank = RANK_OF(from);
        int rf = to > from ? 7 : 0, rt = to > from ? 5 : 3;
        p->sq[SQ(rf, rank)] = p->sq[SQ(rt, rank)];
        p->sq[SQ(rt, rank)] = EMPTY;
    }
    if (KIND_OF(pc) == KING)
        p->king[us] = (int8_t)from;
    p->castling = u->castling;
    p->ep = u->ep;
    p->halfmove = u->halfmove;
    if (us == BLACK)
        p->fullmove--;
    p->hash = u->hash;
}

int moves_legal(const struct position *p, move_t *out)
{
    move_t all[MAX_MOVES];
    int n = moves_pseudo(p, all, false), legal = 0;
    struct position work = *p;
    for (int i = 0; i < n; i++) {
        struct undo u;
        if (move_make(&work, all[i], &u)) {
            move_unmake(&work, all[i], &u);
            out[legal++] = all[i];
        }
    }
    return legal;
}

/* ------------------------------------------------------------- names -- */

void move_uci(move_t m, char out[6])
{
    static const char promo[] = "  nbrq ";
    out[0] = (char)('a' + FILE_OF(MOVE_FROM(m)));
    out[1] = (char)('1' + RANK_OF(MOVE_FROM(m)));
    out[2] = (char)('a' + FILE_OF(MOVE_TO(m)));
    out[3] = (char)('1' + RANK_OF(MOVE_TO(m)));
    out[4] = MOVE_PROMO(m) ? promo[MOVE_PROMO(m)] : '\0';
    out[5] = '\0';
}

void move_san(const struct position *p, move_t m, char out[12])
{
    static const char letter[] = "  NBRQK";
    int from = MOVE_FROM(m), to = MOVE_TO(m), kind = KIND_OF(p->sq[from]);
    char s[16];
    size_t n = 0;
    if (MOVE_FLAGS(m) & FLAG_CASTLE) {
        n = (size_t)snprintf(s, sizeof s, "%s", to > from ? "O-O" : "O-O-O");
    } else {
        if (kind == PAWN) {
            if (MOVE_FLAGS(m) & FLAG_CAPTURE)
                s[n++] = (char)('a' + FILE_OF(from));
        } else {
            s[n++] = letter[kind];
            /* Which of two alike pieces: file, else rank, else both. */
            move_t legal[MAX_MOVES];
            int count = moves_legal(p, legal);
            bool other = false, same_file = false, same_rank = false;
            for (int i = 0; i < count; i++) {
                int f2 = MOVE_FROM(legal[i]);
                if (MOVE_TO(legal[i]) != to || f2 == from || p->sq[f2] != p->sq[from])
                    continue;
                other = true;
                same_file |= FILE_OF(f2) == FILE_OF(from);
                same_rank |= RANK_OF(f2) == RANK_OF(from);
            }
            if (other) {
                if (!same_file)
                    s[n++] = (char)('a' + FILE_OF(from));
                else if (!same_rank)
                    s[n++] = (char)('1' + RANK_OF(from));
                else {
                    s[n++] = (char)('a' + FILE_OF(from));
                    s[n++] = (char)('1' + RANK_OF(from));
                }
            }
        }
        if (MOVE_FLAGS(m) & FLAG_CAPTURE)
            s[n++] = 'x';
        s[n++] = (char)('a' + FILE_OF(to));
        s[n++] = (char)('1' + RANK_OF(to));
        if (MOVE_PROMO(m)) {
            s[n++] = '=';
            s[n++] = letter[MOVE_PROMO(m)];
        }
    }
    struct position after = *p;
    struct undo u;
    if (move_make(&after, m, &u) && in_check(&after)) {
        move_t reply[MAX_MOVES];
        s[n++] = moves_legal(&after, reply) == 0 ? '#' : '+';
    }
    s[n] = '\0';
    /* The longest real one is "Qa1xb2+" or "exd8=Q+": 7-8 characters. */
    memcpy(out, s, n + 1 < 12 ? n + 1 : 12);
    out[11] = '\0';
}

/* --------------------------------------------------------------- game -- */

/* Neither side can mate: K v K, K+minor v K, K+B v K+B with bishops
 * on squares of one colour. */
static bool too_little_material(const struct position *p)
{
    int minors = 0, bishops_light = 0, bishops_dark = 0;
    for (int sq = 0; sq < 64; sq++) {
        int k = KIND_OF(p->sq[sq]);
        if (k == PAWN || k == ROOK || k == QUEEN)
            return false;
        if (k == KNIGHT)
            minors++;
        if (k == BISHOP) {
            minors++;
            if ((FILE_OF(sq) + RANK_OF(sq)) & 1)
                bishops_light++;
            else
                bishops_dark++;
        }
    }
    if (minors <= 1)
        return true;
    return minors == bishops_light || minors == bishops_dark;
}

static void game_judge(struct game *g)
{
    move_t legal[MAX_MOVES];
    const struct position *p = &g->pos;
    if (moves_legal(p, legal) == 0) {
        g->result = in_check(p) ? (p->turn == WHITE ? RESULT_BLACK_MATES : RESULT_WHITE_MATES)
                                : RESULT_STALEMATE;
        return;
    }
    if (p->halfmove >= 100) {
        g->result = RESULT_FIFTY;
        return;
    }
    if (too_little_material(p)) {
        g->result = RESULT_MATERIAL;
        return;
    }
    /* The same position a third time, looking back only as far as the
     * last capture or pawn move, and only at the same side to move. */
    int seen = 1;
    for (int i = g->plies - 2; i >= 0 && i >= g->plies - p->halfmove; i -= 2)
        if (g->seen[i] == p->hash)
            seen++;
    g->result = seen >= 3 ? RESULT_REPETITION : RESULT_NONE;
}

void game_new(struct game *g)
{
    memset(g, 0, sizeof *g);
    position_start(&g->pos);
    g->start = g->pos;
    g->seen[0] = g->pos.hash;
}

bool game_from_fen(struct game *g, const char *fen)
{
    struct position p;
    if (!position_from_fen(&p, fen))
        return false;
    memset(g, 0, sizeof *g);
    g->pos = g->start = p;
    g->seen[0] = p.hash;
    game_judge(g);
    return true;
}

bool game_play(struct game *g, move_t m)
{
    if (g->result != RESULT_NONE || g->plies >= MAX_PLIES)
        return false;
    move_t legal[MAX_MOVES];
    int n = moves_legal(&g->pos, legal);
    for (int i = 0; i < n; i++) {
        if (legal[i] != m)
            continue;
        bool made = move_make(&g->pos, m, &g->undo[g->plies]);
        (void)made;                             /* legal: it is made */
        g->move[g->plies++] = m;
        g->seen[g->plies] = g->pos.hash;
        game_judge(g);
        if (g->result == RESULT_NONE && g->plies >= MAX_PLIES)
            g->result = RESULT_FIFTY;           /* unreachable: the 50-move rule ends it first */
        return true;
    }
    return false;
}

bool game_take_back(struct game *g)
{
    if (g->plies == 0)
        return false;
    g->plies--;
    move_unmake(&g->pos, g->move[g->plies], &g->undo[g->plies]);
    g->result = RESULT_NONE;
    return true;
}

const char *result_text(enum result r)
{
    switch (r) {
    case RESULT_WHITE_MATES: return "Checkmate: White wins";
    case RESULT_BLACK_MATES: return "Checkmate: Black wins";
    case RESULT_STALEMATE:   return "Stalemate: a draw";
    case RESULT_REPETITION:  return "Draw by threefold repetition";
    case RESULT_FIFTY:       return "Draw by the fifty-move rule";
    case RESULT_MATERIAL:    return "Draw: neither side can mate";
    default:                 return "";
    }
}
