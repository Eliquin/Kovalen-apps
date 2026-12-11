/*
 * selftest.c - Chess for Kovalen: the rules and the engine, checked.
 *
 * Perft (the number of move sequences of a given length) is the standard
 * test of a move generator: the counts below are the published ones for
 * the starting position and for the well-known test positions from the
 * Chess Programming Wiki's "Perft Results" page, which between them
 * cover castling, en passant (with pins), promotion and checks. Every
 * make is also checked for the hash (against a full recompute) and every
 * unmake for giving back the exact position.
 *
 * Then the ends of a game, FEN in and out (and malformed FEN refused),
 * move names, and the engine: mate in one and two found, a hanging queen
 * taken, every level answering with a legal move, and whole games of the
 * engine against itself ending properly.
 */
#include "chess.h"

#include <stdio.h>
#include <string.h>

static int failures;

static void check(bool ok, const char *what)
{
    printf("%s: %s\n", ok ? "ok" : "FAILED", what);
    if (!ok)
        failures++;
}

static bool hash_ok = true, unmake_ok = true;

static uint64_t perft(struct position *p, int depth)
{
    if (depth == 0)
        return 1;
    move_t m[MAX_MOVES];
    int n = moves_pseudo(p, m, false);
    uint64_t total = 0;
    for (int i = 0; i < n; i++) {
        struct position before = *p;
        struct undo u;
        if (!move_make(p, m[i], &u)) {
            if (memcmp(&before, p, sizeof before) != 0)
                unmake_ok = false;
            continue;
        }
        if (p->hash != position_hash(p))
            hash_ok = false;
        total += perft(p, depth - 1);
        move_unmake(p, m[i], &u);
        if (memcmp(&before, p, sizeof before) != 0)
            unmake_ok = false;
    }
    return total;
}

static void perft_check(const char *name, const char *fen, int depth, uint64_t want)
{
    struct position p;
    char line[200];
    if (!position_from_fen(&p, fen)) {
        snprintf(line, sizeof line, "perft %s: the FEN reads", name);
        check(false, line);
        return;
    }
    uint64_t got = perft(&p, depth);
    snprintf(line, sizeof line, "perft %s depth %d: %llu (published %llu)", name, depth,
             (unsigned long long)got, (unsigned long long)want);
    check(got == want, line);
}

/* Play "e2e4 e7e5 ..." in g; false at the first that isn't legal. */
static bool play_line(struct game *g, const char *line)
{
    char word[8];
    int used;
    while (sscanf(line, " %7s%n", word, &used) == 1) {
        line += used;
        move_t legal[MAX_MOVES];
        int n = moves_legal(&g->pos, legal);
        move_t found = MOVE_NONE;
        for (int i = 0; i < n; i++) {
            char uci[6];
            move_uci(legal[i], uci);
            if (strcmp(uci, word) == 0)
                found = legal[i];
        }
        if (found == MOVE_NONE || !game_play(g, found))
            return false;
    }
    return true;
}

static move_t engine_move(const char *fen, int depth, int *score)
{
    static struct game g;
    struct search_report r = { 0 };
    if (game_from_fen(&g, fen)) {
        struct search_limits lim = { .depth = depth };
        engine_search(&g, &lim, NULL, &r);
    }
    if (score != NULL)
        *score = r.score;
    return r.best;
}

static bool engine_plays(const char *fen, int depth, const char *want)
{
    char uci[6];
    move_t m = engine_move(fen, depth, NULL);
    move_uci(m, uci);
    return m != MOVE_NONE && strcmp(uci, want) == 0;
}

static bool san_is(const char *fen, const char *uci_want, const char *san_want)
{
    struct position p;
    if (!position_from_fen(&p, fen))
        return false;
    move_t legal[MAX_MOVES];
    int n = moves_legal(&p, legal);
    for (int i = 0; i < n; i++) {
        char uci[6], san[12];
        move_uci(legal[i], uci);
        if (strcmp(uci, uci_want) != 0)
            continue;
        move_san(&p, legal[i], san);
        return strcmp(san, san_want) == 0;
    }
    return false;
}

int chess_selftest(void)
{
    failures = 0;
    rules_init();
    engine_new_game();

    /* --- move generation ----------------------------------------------- */
    const char *start = "rnbqkbnr/pppppppp/8/8/8/8/PPPPPPPP/RNBQKBNR w KQkq - 0 1";
    perft_check("start", start, 1, 20);
    perft_check("start", start, 2, 400);
    perft_check("start", start, 3, 8902);
    perft_check("start", start, 4, 197281);
    const char *kiwipete = "r3k2r/p1ppqpb1/bn2pnp1/3PN3/1p2P3/2N2Q1p/PPPBBPPP/R3K2R w KQkq - 0 1";
    perft_check("kiwipete", kiwipete, 1, 48);
    perft_check("kiwipete", kiwipete, 2, 2039);
    perft_check("kiwipete", kiwipete, 3, 97862);
    perft_check("position 3", "8/2p5/3p4/KP5r/1R3p1k/8/4P1P1/8 w - - 0 1", 5, 674624);
    perft_check("position 4", "r3k2r/Pppp1ppp/1b3nbN/nP6/BBP1P3/q4N2/Pp1P2PP/R2Q1RK1 w kq - 0 1", 3, 9467);
    perft_check("position 5", "rnbq1k1r/pp1Pbppp/2p5/8/2B5/8/PPP1NnPP/RNBQK2R w KQ - 1 8", 3, 62379);
    perft_check("position 6", "r4rk1/1pp1qppp/p1np1n2/2b1p1B1/2B1P1b1/P1NP1N2/1PP1QPPP/R4RK1 w - - 0 10", 3, 89890);
    check(hash_ok, "the incremental hash equals a full recompute after every move");
    check(unmake_ok, "unmake gives back the exact position after every move");

    /* --- FEN -------------------------------------------------------------- */
    struct position p;
    char fen[100];
    bool round = true;
    const char *fens[] = { start, kiwipete, "8/8/8/8/8/8/8/K6k b - - 49 120",
                           "rnbqkbnr/ppp1p1pp/8/3pPp2/8/8/PPPP1PPP/RNBQKBNR w KQkq f6 0 3" };
    for (size_t i = 0; i < sizeof fens / sizeof fens[0]; i++) {
        round &= position_from_fen(&p, fens[i]);
        position_to_fen(&p, fen, sizeof fen);
        round &= strcmp(fen, fens[i]) == 0;
    }
    check(round, "FEN read and written back unchanged");
    const char *bad[] = {
        "", "8/8/8/8/8/8/8/8 w - - 0 1",                                  /* no kings */
        "rnbqkbnr/pppppppp/8/8/8/8/PPPPPPPP/RNBQKBNR x KQkq - 0 1",          /* side */
        "rnbqkbnr/pppppppp/9/8/8/8/PPPPPPPP/RNBQKBNR w KQkq - 0 1",          /* 9 */
        "rnbqkbnr/pppppppp/8/8/8/8/PPPPPPPP/RNBQKBN w KQkq - 0 1",           /* short rank */
        "rnbqkbnr/pppppppp/8/8/8/8/PPPPPPPP/RNBQKBNRR w KQkq - 0 1",         /* long rank */
        "rnbqkbnr/pppppppp/8/8/8/8/PPPPPPPP w KQkq - 0 1",                   /* 7 ranks */
        "kk6/8/8/8/8/8/8/K7 w - - 0 1",                                      /* two kings */
        "k7/8/8/8/8/8/8/K6P w - - 0 1",                                      /* pawn on rank 1 */
        "k6R/8/8/8/8/8/8/K7 w - - 0 1",                                      /* White to move, Black in check */
        "rnbqkbnr/pppppppp/8/8/8/8/PPPPPPPP/RNBQKBN1 w KQkq - 0 1",          /* right without the rook */
        "rnbqkbnr/pppppppp/8/8/8/8/PPPPPPPP/RNBQKBNR w KQkq e3 0 1",         /* ep with no pawn */
        "rnbqkbnr/pppppppp/8/8/8/8/PPPPPPPP/RNBQKBNR w KQkq - -1 1",         /* negative */
        "rnbqkbnr/pppppppp/8/8/8/8/PPPPPPPP/RNBQKBNR w KQkq - 0 0",          /* move 0 */
        "rnbqkbnr/pppppppp/8/8/8/8/PPPPPPPP/RNBQKBNR w KQkq - 0 1 extra",
        "rnbqkbnr/pppppppp/8/8/8/8/PPPPPPPP/RNBQKBNR w KKQkq - 0 1",
    };
    bool refused = true;
    for (size_t i = 0; i < sizeof bad / sizeof bad[0]; i++)
        if (position_from_fen(&p, bad[i])) {
            printf("  accepted: \"%s\"\n", bad[i]);
            refused = false;
        }
    check(refused, "malformed or impossible FEN refused");
    /* Every cut of a good FEN is refused or read: never more than that. */
    bool cuts = true;
    for (size_t len = 0; len < strlen(kiwipete); len++) {
        char cut[100];
        memcpy(cut, kiwipete, len);
        cut[len] = '\0';
        if (position_from_fen(&p, cut) && p.hash != position_hash(&p))
            cuts = false;
    }
    check(cuts, "every shortened FEN read safely");

    /* --- the ends of a game ---------------------------------------------- */
    static struct game g;
    game_new(&g);
    check(play_line(&g, "f2f3 e7e5 g2g4 d8h4") && g.result == RESULT_BLACK_MATES,
          "a quick checkmate ends the game: Black wins");
    check(!play_line(&g, "a2a3"), "no move after the end");
    check(game_take_back(&g) && g.result == RESULT_NONE && play_line(&g, "d8e7"),
          "take back reopens the game");
    check(game_from_fen(&g, "7k/5Q2/6K1/8/8/8/8/8 b - - 0 1") && g.result == RESULT_STALEMATE,
          "stalemate is a draw");
    game_new(&g);
    check(play_line(&g, "g1f3 g8f6 f3g1 f6g8 g1f3 g8f6 f3g1 f6g8") && g.result == RESULT_REPETITION,
          "the same position a third time is a draw");
    check(game_from_fen(&g, "8/8/4k3/8/8/4K3/8/5N2 w - - 0 1") && g.result == RESULT_MATERIAL,
          "king and knight against king is a draw");
    check(game_from_fen(&g, "8/8/4k3/8/8/4K3/8/5R2 w - - 99 80") && play_line(&g, "f1f2") &&
              g.result == RESULT_FIFTY, "the fiftieth move without a capture or pawn move draws");
    check(game_from_fen(&g, "4k3/8/8/8/8/8/8/R3K2R w KQ - 0 1") && play_line(&g, "e1g1") &&
              g.pos.sq[SQ(5, 0)] == PIECE(WHITE, ROOK) && g.pos.castling == 0,
          "castling moves the rook and ends the rights");
    check(game_from_fen(&g, "4k3/8/8/8/8/8/8/R3K2R w KQ - 0 1") && !play_line(&g, "e1e2 e8e7 e2e1 e7e8 e1g1"),
          "a king that has moved can't castle");
    check(game_from_fen(&g, "4k3/8/8/8/8/8/4r3/R3K2R w KQ - 0 1") && !play_line(&g, "e1g1") &&
              !play_line(&g, "e1c1"), "no castling while in check");
    check(game_from_fen(&g, "4k3/8/8/8/8/8/8/R3K2R w KQ - 0 1") && play_line(&g, "a1a8 e8d7 a8a1 d7e8") &&
              !play_line(&g, "e1c1") && play_line(&g, "e1g1"), "a rook that has moved loses its side's right");
    check(game_from_fen(&g, "4k3/8/8/3pP3/8/8/8/4K3 w - d6 0 1") && play_line(&g, "e5d6") &&
              g.pos.sq[SQ(3, 4)] == EMPTY, "en passant takes the pawn beside");
    check(game_from_fen(&g, "4k3/1P6/8/8/8/8/8/4K3 w - - 0 1") && play_line(&g, "b7b8n") &&
              g.pos.sq[SQ(1, 7)] == PIECE(WHITE, KNIGHT), "promotion to the piece chosen");

    /* --- move names -------------------------------------------------------- */
    check(san_is(start, "g1f3", "Nf3") && san_is(start, "e2e4", "e4") &&
              san_is("4k3/8/8/8/8/8/8/R3K2R w KQ - 0 1", "e1c1", "O-O-O") &&
              san_is("4k3/8/8/8/8/8/8/R5KR w - - 0 1", "a1a8", "Ra8+") &&
              san_is("6k1/5ppp/8/8/8/8/8/R5K1 w - - 0 1", "a1a8", "Ra8#") &&
              san_is("4k3/8/8/8/8/8/4K3/R6R w - - 0 1", "a1d1", "Rad1") &&
              san_is("4k3/1P6/8/8/8/8/8/4K3 w - - 0 1", "b7b8q", "b8=Q+") &&
              san_is("4k3/8/8/3pP3/8/8/8/4K3 w - d6 0 1", "e5d6", "exd6"),
          "moves named in standard notation");

    /* --- the engine --------------------------------------------------------- */
    check(engine_plays("6k1/5ppp/8/8/8/8/5PPP/R5K1 w - - 0 1", 3, "a1a8"), "the engine mates in one");
    check(engine_plays("r1bqkb1r/pppp1ppp/2n2n2/4p2Q/2B1P3/8/PPPP1PPP/RNB1K1NR w KQkq - 4 4", 3, "h5f7"),
          "the engine finds a mate in one in the opening");
    check(MOVE_TO(engine_move("6k1/8/8/8/8/8/1q6/K1Q5 w - - 0 1", 4, NULL)) == SQ(1, 1),
          "the engine takes a queen that gives check");
    check(engine_plays("1k6/8/1K6/8/8/8/8/7R w - - 0 1", 5, "h1h8"), "the engine mates with the rook");
    int mate_score = 0;
    move_t two = engine_move("6k1/8/8/8/8/8/8/KRR5 w - - 0 1", 5, &mate_score);
    check(two != MOVE_NONE && mate_score >= 30000 - 3, "the engine sees a mate in two (two rooks)");
    /* The judgement: each pair differs in one thing only. */
    struct position a, b;
    #define BETTER(fa, fb, what) \
        check(position_from_fen(&a, fa) && position_from_fen(&b, fb) && \
              engine_evaluate(&a) > engine_evaluate(&b), what)
    BETTER("4k3/8/3P4/8/8/8/8/4K3 w - - 0 1", "4k3/8/8/8/8/3P4/8/4K3 w - - 0 1",
           "a passed pawn is worth more the further it is");
    BETTER("4k3/8/8/8/8/8/2P1P3/4K3 w - - 0 1", "4k3/8/8/8/8/4P3/4P3/4K3 w - - 0 1",
           "two pawns apart beat doubled pawns");
    BETTER("4k3/p7/8/8/3P4/8/8/4K3 w - - 0 1", "4k3/2p5/8/8/3P4/8/8/4K3 w - - 0 1",
           "a pawn with no enemy pawn ahead counts as passed");
    BETTER("r2q2k1/5ppp/8/8/8/8/5PPP/R2Q2K1 w - - 0 1", "r2q2k1/5ppp/8/8/8/8/PPP5/R2Q2K1 w - - 0 1",
           "pawns in front of the castled king shelter it");
    BETTER("4k3/pp6/8/8/8/8/PP6/3RK3 w - - 0 1", "4k3/pp6/8/8/8/8/PP6/R3K3 w - - 0 1",
           "a rook on an open file beats one behind its pawn");
    check(position_from_fen(&a, start) && engine_evaluate(&a) > -20 && engine_evaluate(&a) < 20,
          "the start position judged about equal");

    /* Variety: the stronger levels open in more than one way. */
    char firsts[LEVELS * 8][6];
    int distinct = 0;
    for (int seed = 1; seed <= 8; seed++) {
        game_new(&g);
        struct search_limits lim;
        search_limits_for(3, (uint64_t)seed * 104729, &lim);
        lim.depth = 4;
        lim.time_ms = 0;
        lim.nodes = 0;
        struct search_report rep;
        engine_search(&g, &lim, NULL, &rep);
        char uci[6];
        move_uci(rep.best, uci);
        bool seen = false;
        for (int i = 0; i < distinct; i++)
            seen |= strcmp(firsts[i], uci) == 0;
        if (!seen)
            memcpy(firsts[distinct++], uci, sizeof uci);
    }
    printf("  Hard's first moves over 8 games: %d different\n", distinct);
    check(distinct >= 2, "the stronger levels vary their opening");

    bool levels = true;
    for (int level = 0; level < LEVELS; level++) {
        game_new(&g);
        struct search_limits lim;
        search_limits_for(level, 1234 + (uint64_t)level, &lim);
        lim.time_ms = lim.time_ms ? 300 : 0;    /* keep the test quick */
        struct search_report r;
        engine_search(&g, &lim, NULL, &r);
        bool ok = game_play(&g, r.best);
        char uci[6];
        move_uci(r.best, uci);
        printf("  %s: %s, depth %d, %llu nodes\n", level_names[level], uci, r.depth,
               (unsigned long long)r.nodes);
        levels &= ok;
    }
    check(levels, "every level answers the first move with a legal move");
    volatile int stop = 1;
    struct search_report r;
    game_new(&g);
    struct search_limits forever = { .depth = 40 };
    engine_search(&g, &forever, &stop, &r);
    check(r.best != MOVE_NONE && game_play(&g, r.best), "a search stopped at once still gives a legal move");

    /* Whole games, the engine against itself at the easy levels: every
     * move legal, the game ends by the rules. */
    bool games = true;
    for (int seed = 1; seed <= 4; seed++) {
        game_new(&g);
        engine_new_game();
        while (g.result == RESULT_NONE && g.plies < 600) {
            struct search_limits lim;
            search_limits_for(g.plies & 1, (uint64_t)seed * 7919 + (uint64_t)g.plies, &lim);
            engine_search(&g, &lim, NULL, &r);
            if (!game_play(&g, r.best)) {
                games = false;
                break;
            }
        }
        printf("  game %d: %d plies, %s\n", seed, g.plies,
               g.result ? result_text(g.result) : "NOT ENDED");
        games &= g.result != RESULT_NONE;
        while (game_take_back(&g))
            ;
        position_start(&p);
        games &= memcmp(&g.pos, &p, sizeof p) == 0;
    }
    check(games, "whole engine games end by the rules and take back to the start");
    return failures;
}
