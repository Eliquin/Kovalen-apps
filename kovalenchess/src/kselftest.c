/*
 * kselftest.c - KovalenChess: the cards checked.
 *
 * Every card on a small position made for it: what it allows, what it
 * refuses (kings, frozen pieces, shields, back ranks, leaving the king
 * in check), and its effect after it is played. Then the deck (40 cards,
 * each kind twice, a new deck when it runs out), the hand limit, the
 * draws after every full turn, checkmate that a card can escape, take
 * back to the exact state, and whole games of the computer against
 * itself with cards, every action checked as legal.
 *
 * The chess rules and engine underneath are checked by chess_selftest()
 * (selftest.c), run first.
 */
#include "cards.h"

#include <stdio.h>
#include <string.h>

static int failures;

static void check(bool ok, const char *what)
{
    printf("%s: %s\n", ok ? "ok" : "FAILED", what);
    if (!ok)
        failures++;
}

static int sq(const char *name)
{
    return SQ(name[0] - 'a', name[1] - '1');
}

static struct kgame G;

/* A position, and these cards in the hand of the side to move. */
static bool setup(const char *fen, int card)
{
    if (!kgame_from_fen(&G, fen, 99))
        return false;
    G.now.hand[G.now.pos.turn][0] = (uint8_t)card;
    G.now.hand_count[G.now.pos.turn] = 1;
    return true;
}

static struct action A(int card, const char *from, const char *to, const char *via, int promo)
{
    struct action a = { .card = (uint8_t)card, .target = -1, .from = (int8_t)(from ? sq(from) : -1),
                        .to = (int8_t)(to ? sq(to) : -1), .via = (int8_t)(via ? sq(via) : -1),
                        .promo = (uint8_t)promo, .move = MOVE_NONE };
    return a;
}

static bool can(struct action a)
{
    static struct action list[MAX_ACTIONS];
    int n = actions_legal(&G.now, list, MAX_ACTIONS);
    for (int i = 0; i < n; i++)
        if (action_equal(&list[i], &a))
            return true;
    return false;
}

static move_t find_move(const struct bstate *s, const char *from, const char *to)
{
    move_t m[MAX_MOVES];
    int n = moves_allowed(s, m);
    for (int i = 0; i < n; i++)
        if (MOVE_FROM(m[i]) == sq(from) && MOVE_TO(m[i]) == sq(to))
            return m[i];
    return MOVE_NONE;
}

/* A normal move by squares; false if not allowed. */
static bool move(const char *from, const char *to)
{
    move_t m = find_move(&G.now, from, to);
    struct action a = { .card = CARD_NONE, .target = -1, .from = (int8_t)sq(from), .to = (int8_t)sq(to),
                        .via = -1, .move = m };
    return m != MOVE_NONE && kgame_play(&G, &a);
}

/* A status card on target, then the move from -> to. */
static bool status_then(int card, const char *target, const char *from, const char *to)
{
    struct bstate after = G.now;
    if (!status_apply(&after, card, sq(target)))
        return false;
    move_t m = find_move(&after, from, to);
    struct action a = { .card = (uint8_t)card, .target = (int8_t)sq(target), .from = (int8_t)sq(from),
                        .to = (int8_t)sq(to), .via = -1, .move = m };
    return m != MOVE_NONE && kgame_play(&G, &a);
}

static uint8_t at(const char *name)
{
    return G.now.pos.sq[sq(name)];
}

int kchess_selftest(void)
{
    failures = 0;
    rules_init();

    /* --- the deck ------------------------------------------------------- */
    kgame_new(&G, 12345);
    int count[CARD_KINDS] = { 0 };
    bool kinds_ok = true;
    kgame_new(&G, 777);
    for (int i = 0; i < DECK_SIZE - 2; i++)
        count[G.now.deck[i]]++;
    count[G.now.hand[WHITE][0]]++;
    count[G.now.hand[BLACK][0]]++;
    for (int c = 1; c < CARD_KINDS; c++)
        kinds_ok &= count[c] == 2;
    check(kinds_ok && G.now.deck_left == DECK_SIZE - 2 && G.now.hand_count[0] == 1 && G.now.hand_count[1] == 1,
          "a deck of 40, each of the 20 cards twice; one card each to start");
    static struct kgame other;              /* too big for a stack */
    kgame_new(&other, 778);
    check(memcmp(G.now.deck, other.now.deck, DECK_SIZE) != 0, "another seed shuffles another deck");

    /* Full turns draw, the hand stops at 5, a new deck follows the last. */
    kgame_new(&G, 4242);
    const char *line[] = { "g1", "f3", "g8", "f6", "f3", "g1", "f6", "g8", "b1", "c3", "b8", "c6",
                           "c3", "b1", "c6", "b8", "g1", "f3", "g8", "f6" };
    bool drew = true;
    for (int i = 0; i < 20 && drew; i += 2) {
        int before = G.now.hand_count[WHITE];
        drew = move(line[i], line[i + 1]);
        if (G.now.pos.turn == WHITE)        /* Black just moved: a full turn */
            drew &= G.now.hand_count[WHITE] == (before + 1 > HAND_MAX ? HAND_MAX : before + 1) ||
                    G.now.result != RESULT_NONE;
    }
    check(drew && G.now.hand_count[WHITE] == HAND_MAX && G.now.hand_count[BLACK] == HAND_MAX,
          "a card each after every full turn, and never more than 5");
    /* (The knight dance repeats the position, but the hands differ, so
     * it isn't a repetition: the game goes on.) */
    check(G.now.result == RESULT_NONE, "positions with different hands are not repetitions");
    kgame_new(&G, 1);
    G.now.deck_left = 1;
    G.now.hand_count[WHITE] = G.now.hand_count[BLACK] = 0;
    move("e2", "e4");
    move("e7", "e5");
    check(G.now.hand_count[WHITE] == 1 && G.now.hand_count[BLACK] == 1 && G.now.decks == 2 &&
              G.now.deck_left == DECK_SIZE - 1, "an empty deck is replaced by a new shuffled 40");

    /* --- the status cards ------------------------------------------------ */
    const char *duel = "4k3/8/8/3p4/4P3/8/8/4K3 w - - 0 1";   /* e4 and d5 attack each other */
    setup("4k3/8/8/3p4/4P3/8/8/4K3 b - - 0 1", CARD_SHIELD);     /* Black shields d5 */
    check(status_then(CARD_SHIELD, "d5", "e8", "e7") && !move("e4", "d5") && move("e1", "e2") &&
              move("e7", "e6") && move("e4", "d5"),
          "Shield: the piece can't be taken on the next move, and can after");
    check(setup(duel, CARD_SHIELD) && status_targets(&G.now, CARD_SHIELD) == (1ull << sq("e4")),
          "Shield: only your own pieces, never the king");
    setup("4k3/8/8/3p4/4P3/8/8/4K3 b - - 0 1", CARD_FORTRESS);
    check(status_then(CARD_FORTRESS, "d5", "e8", "e7") && !move("e4", "d5") && move("e1", "e2") &&
              move("e7", "e8") && !move("e4", "d5") && move("e2", "e1") && move("e8", "e7") &&
              !move("e4", "d5"), "Fortress: safe for three enemy moves while it stays");
    setup("4k3/8/8/3p4/8/4P3/8/4K3 b - - 0 1", CARD_FORTRESS);
    check(status_then(CARD_FORTRESS, "d5", "e8", "e7") && move("e1", "e2") && move("d5", "d4") &&
              move("e3", "d4"),
          "Fortress: ends when the piece moves");
    setup("4k3/8/8/3n4/4P3/8/8/4K3 b - - 0 1", CARD_THORNS);
    check(status_then(CARD_THORNS, "d5", "e8", "e7") && move("e4", "d5") && at("d5") == EMPTY &&
              G.now.pawns_lost[WHITE] == 1, "Thorns: the capturing pawn is removed too");
    setup("4k3/8/8/3n4/8/8/8/3QK3 b - - 0 1", CARD_THORNS);
    check(status_then(CARD_THORNS, "d5", "e8", "e7") && move("d1", "d5") && at("d5") == EMPTY,
          "Thorns: a queen that takes is lost");
    setup("4k3/8/8/3n4/4K3/8/P7/8 b - - 0 1", CARD_THORNS);
    check(status_then(CARD_THORNS, "d5", "e8", "e7") && move("e4", "d5") && at("d5") == PIECE(WHITE, KING),
          "Thorns: a king that takes survives");
    setup("4k3/8/8/3p4/4P3/8/8/4K3 w - - 0 1", CARD_FREEZE);
    check(status_targets(&G.now, CARD_FREEZE) == (1ull << sq("d5")) &&
              status_then(CARD_FREEZE, "d5", "e1", "e2") && !move("d5", "e4") && !move("d5", "d4") &&
              move("e8", "e7") && move("e2", "e1") && move("d5", "d4"),
          "Freeze: an enemy piece can't move on its next turn, then can");
    setup("4k3/8/8/3p4/4P3/8/8/4K3 w - - 0 1", CARD_DISARM);
    check(status_then(CARD_DISARM, "d5", "e1", "e2") && !move("d5", "e4") && move("d5", "d4"),
          "Disarm: an enemy piece can't capture on its next turn, but moves");

    /* --- the move cards --------------------------------------------------- */
    setup("4k3/8/8/8/8/8/8/R3K3 w - - 0 1", CARD_KNIGHT_LEAP);
    check(can(A(CARD_KNIGHT_LEAP, "a1", "b3", NULL, 0)) && can(A(CARD_KNIGHT_LEAP, "e1", "f3", NULL, 0)) &&
              !can(A(CARD_KNIGHT_LEAP, "a1", "a3", NULL, 0)), "Knight's Leap: rook and king jump like a knight");
    setup("4k3/8/8/8/8/8/8/1N2K3 w - - 0 1", CARD_QUEENS_BLESSING);
    check(can(A(CARD_QUEENS_BLESSING, "b1", "b7", NULL, 0)) && can(A(CARD_QUEENS_BLESSING, "b1", "h7", NULL, 0)),
          "Queen's Blessing: a knight slides like a queen");
    setup("4k3/8/8/8/8/8/8/2B1K3 w - - 0 1", CARD_ROOK_TRAINING);
    check(can(A(CARD_ROOK_TRAINING, "c1", "c8", NULL, 0)) && !can(A(CARD_ROOK_TRAINING, "c1", "d2", NULL, 0)),
          "Rook Training: a bishop moves straight (the diagonals stay normal moves)");
    setup("4k3/8/8/8/8/8/8/R3K3 w - - 0 1", CARD_BISHOP_TRAINING);
    check(can(A(CARD_BISHOP_TRAINING, "a1", "h8", NULL, 0)) && can(A(CARD_BISHOP_TRAINING, "a1", "g7", NULL, 0)) &&
              !can(A(CARD_BISHOP_TRAINING, "a1", "a3", NULL, 0)),
          "Bishop Training: a rook moves diagonally (its files stay normal moves)");
    setup("4k3/8/8/8/p7/8/P7/R3K3 w - - 0 1", CARD_LANCE);
    check(can(A(CARD_LANCE, "a1", "a3", NULL, 0)) && can(A(CARD_LANCE, "a1", "a4", NULL, 0)) &&
              !can(A(CARD_LANCE, "a1", "a5", NULL, 0)),
          "Lance: a rook jumps its own pawn, and may take the next piece");
    setup("4k3/8/8/8/n7/8/P7/R3K3 w - - 0 1", CARD_LANCE);
    check(can(A(CARD_LANCE, "a1", "a3", NULL, 0)) && !can(A(CARD_LANCE, "a1", "a5", NULL, 0)),
          "Lance: jumps one piece only");
    setup("4k3/8/8/8/8/8/n7/R3K3 w - - 0 1", CARD_LANCE);
    check(can(A(CARD_LANCE, "a1", "a8", NULL, 0)), "Lance: over an enemy too, to the end of the file");
    setup("4k3/8/8/8/8/8/3P4/4K3 w - - 0 1", CARD_CHARGE);
    check(can(A(CARD_CHARGE, "d2", "d5", NULL, 0)), "Charge: three squares on a clear path");
    setup("4k3/8/8/8/3p4/8/3P4/4K3 w - - 0 1", CARD_CHARGE);
    check(!can(A(CARD_CHARGE, "d2", "d5", NULL, 0)), "Charge: not through a piece");
    setup("4k3/8/3P4/8/8/8/8/4K3 w - - 0 1", CARD_CHARGE);
    check(can(A(CARD_CHARGE, "d6", "d8", NULL, QUEEN)) && !can(A(CARD_CHARGE, "d6", "d8", NULL, 0)),
          "Charge: to the last rank it promotes");
    setup("4k3/8/8/8/8/8/3P4/4K3 w - - 0 1", CARD_SIDESTEP);
    check(can(A(CARD_SIDESTEP, "d2", "c2", NULL, 0)) && can(A(CARD_SIDESTEP, "d2", "e2", NULL, 0)),
          "Sidestep: a pawn steps sideways");
    setup("4k3/8/8/8/8/3P4/8/4K3 w - - 0 1", CARD_BACKSTEP);
    check(can(A(CARD_BACKSTEP, "d3", "d2", NULL, 0)), "Backstep: a pawn steps back");
    setup("4k3/8/8/8/8/8/3P4/4K3 w - - 0 1", CARD_BACKSTEP);
    check(!can(A(CARD_BACKSTEP, "d2", "d1", NULL, 0)), "Backstep: never onto the first rank");
    setup("4k3/8/8/8/3q4/3P4/8/4K3 w - - 0 1", CARD_PAWN_STRIKE);
    check(can(A(CARD_PAWN_STRIKE, "d3", "d4", NULL, 0)), "Pawn Strike: takes the piece straight ahead");
    check(kgame_play(&G, &(struct action){ .card = CARD_PAWN_STRIKE, .target = -1, .from = (int8_t)sq("d3"),
                                           .to = (int8_t)sq("d4"), .via = -1 }) &&
              at("d4") == PIECE(WHITE, PAWN) && G.now.hand_count[WHITE] == 0,
          "a played card leaves the hand");
    setup("4k3/8/8/4P3/8/8/8/4K3 w - - 0 1", CARD_FIELD_PROMOTION);
    check(can(A(CARD_FIELD_PROMOTION, "e5", "e5", NULL, KNIGHT)), "Field Promotion: on the opponent's half");
    setup("4k3/8/8/8/4P3/8/8/4K3 w - - 0 1", CARD_FIELD_PROMOTION);
    check(!can(A(CARD_FIELD_PROMOTION, "e4", "e4", NULL, QUEEN)), "Field Promotion: not on your own half");
    setup("4k3/8/8/8/8/8/8/1N2K3 w - - 0 1", CARD_QUICK_STEP);
    check(can(A(CARD_QUICK_STEP, "b1", "d4", "c3", 0)) && !can(A(CARD_QUICK_STEP, "b1", "e5", "c3", 0)),
          "Quick Step: a move, then one square more");
    setup("4k3/8/8/8/8/8/8/1N2K3 w - - 0 1", CARD_BLINK);
    check(can(A(CARD_BLINK, "b1", "d3", NULL, 0)) && !can(A(CARD_BLINK, "b1", "e4", NULL, 0)) &&
              !can(A(CARD_BLINK, "e1", "e3", NULL, 0)), "Blink: up to 2 squares, never the king");
    setup("4k3/8/8/8/8/8/8/1N2KB2 w - - 0 1", CARD_SWAP);
    check(can(A(CARD_SWAP, "b1", "f1", NULL, 0)) && !can(A(CARD_SWAP, "b1", "e1", NULL, 0)),
          "Swap: two of your pieces, not the king");
    setup("4k3/8/8/8/8/8/P7/1N2K3 w - - 0 1", CARD_SWAP);
    check(!can(A(CARD_SWAP, "a2", "b1", NULL, 0)), "Swap: never puts a pawn on a back rank");
    setup("4k3/8/8/8/8/8/8/4K3 w - - 0 1", CARD_ROYAL_ESCAPE);
    check(can(A(CARD_ROYAL_ESCAPE, "e1", "e3", NULL, 0)) && can(A(CARD_ROYAL_ESCAPE, "e1", "c3", NULL, 0)),
          "Royal Escape: two squares in a line");
    setup("4k3/8/8/8/8/8/8/4K2r w - - 0 1", CARD_ROYAL_ESCAPE);
    check(!can(A(CARD_ROYAL_ESCAPE, "e1", "c1", NULL, 0)) && can(A(CARD_ROYAL_ESCAPE, "e1", "e3", NULL, 0)),
          "Royal Escape: not through or along an attacked line");
    setup("4k3/8/8/8/8/8/8/4K3 w - - 0 1", CARD_REVIVE);
    check(!can(A(CARD_REVIVE, NULL, "d2", NULL, 0)), "Revive: only with a pawn lost");
    G.now.pawns_lost[WHITE] = 1;
    check(can(A(CARD_REVIVE, NULL, "d2", NULL, 0)) && !can(A(CARD_REVIVE, NULL, "d3", NULL, 0)),
          "Revive: a lost pawn back on the second rank");

    /* --- rules for all cards ----------------------------------------------- */
    setup("4k3/4r3/8/8/8/8/4N3/4K3 w - - 0 1", CARD_BLINK);
    check(!can(A(CARD_BLINK, "e2", "c3", NULL, 0)), "no card may leave your own king in check");
    setup("4k3/8/8/8/8/8/8/R3K3 w - - 0 1", CARD_KNIGHT_LEAP);
    G.now.fx[sq("a1")].frozen = G.now.ply;
    check(!can(A(CARD_KNIGHT_LEAP, "a1", "b3", NULL, 0)), "a frozen piece takes no card either");
    /* Mate by normal moves, escaped by a card in hand. */
    const char *mate = "7k/8/8/8/8/8/5PPP/r5K1 w - - 0 1";
    static struct kgame m1;                 /* too big for a stack */
    kgame_from_fen(&m1, mate, 5);
    check(m1.now.result == RESULT_BLACK_MATES, "a back-rank mate with no cards is mate");
    setup(mate, CARD_KNIGHT_LEAP);
    G.now.result = RESULT_NONE;
    check(can(A(CARD_KNIGHT_LEAP, "g1", "e2", NULL, 0)), "... but Knight's Leap gets the king out");

    /* --- names, take back -------------------------------------------------- */
    char name[48];
    setup("4k3/8/8/8/8/8/P7/1N2K3 w - - 0 1", CARD_BLINK);
    struct action blink = A(CARD_BLINK, "b1", "d3", NULL, 0);
    action_name(&G.now, &blink, name, sizeof name);
    check(strcmp(name, "Blink: Nb1-d3") == 0, "actions are named (Blink: Nb1-d3)");
    struct bstate start_state = G.now;
    check(kgame_play(&G, &blink) && kgame_take_back(&G) && memcmp(&G.now, &start_state, sizeof start_state) == 0,
          "take back restores the exact state, hand and deck included");

    /* --- the computer -------------------------------------------------------- */
    setup("4k3/8/8/8/3q4/3P4/8/4K3 w - - 0 1", CARD_PAWN_STRIKE);
    struct search_limits lim = { .depth = 3 };
    struct kchoice c;
    kengine_choose(&G, &lim, NULL, &c);
    check(c.action.card == CARD_PAWN_STRIKE && c.action.to == sq("d4"), "the computer strikes a queen with a pawn");
    setup("4k3/8/8/8/8/2n5/8/2Q1K3 b - - 0 1", CARD_SHIELD);
    kengine_choose(&G, &lim, NULL, &c);
    check(c.action.card == CARD_SHIELD || (c.action.from == sq("c3")),
          "the computer saves an attacked knight (Shield, or moving it)");

    /* Whole games, the computer against itself at the two easy levels. */
    bool games = true;
    for (int seed = 1; seed <= 3; seed++) {
        kgame_new(&G, (uint64_t)seed * 31337);
        int cards = 0;
        while (G.now.result == RESULT_NONE && G.plies < 300) {
            struct search_limits l;
            search_limits_for(G.plies & 1, (uint64_t)seed * 7919 + (uint64_t)G.plies, &l);
            kengine_choose(&G, &l, NULL, &c);
            if (!kgame_play(&G, &c.action)) {
                char bad[48];
                action_name(&G.now, &c.action, bad, sizeof bad);
                printf("  game %d: the computer's %s was refused\n", seed, bad);
                games = false;
                break;
            }
            cards += c.action.card != CARD_NONE;
        }
        printf("  game %d: %d plies, %d cards played, %s\n", seed, G.plies, cards,
               G.now.result ? result_text(G.now.result) : "still going at 300 plies");
        while (kgame_take_back(&G))
            ;
        static struct kgame fresh;          /* too big for a stack */
        kgame_new(&fresh, (uint64_t)seed * 31337);
        games &= memcmp(&G.now, &fresh.now, sizeof fresh.now) == 0;
    }
    check(games, "whole games with cards: every action legal, all taken back to the start");
    return failures;
}
