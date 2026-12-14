/*
 * cards.h - KovalenChess: chess with cards (cards.c, kengine.c).
 *
 * The rules of chess (rules.c) are unchanged; cards add to them.
 *
 *   - One shared deck of 40 cards: 20 kinds, two of each, shuffled. When
 *     it runs out, a new shuffled 40 takes its place.
 *   - Each player draws one card at the start, then one after every full
 *     turn (White's move and Black's), White first. A hand holds 5; a
 *     card drawn into a full hand is lost.
 *   - On their turn a player may play one card, used once, on one piece:
 *       status cards (Shield, Fortress, Thorns on one of yours; Freeze,
 *       Disarm on one of the opponent's) are played, then the player
 *       makes a normal move;
 *       move cards (all the others) are the turn's move.
 *   - No card captures or touches a king unless it says so (Knight's
 *     Leap and Royal Escape move your own king). No action may leave your
 *     own king in check. A frozen or disarmed piece still gives check.
 *   - Checkmate: in check, and neither a normal move nor any card in hand
 *     gets out of it. Stalemate likewise, not in check.
 *   - Any card played resets the fifty-move count. A pawn never stands on
 *     the first or last rank: reaching the last rank by a card it
 *     promotes, and no card puts it on either back rank otherwise.
 */
#ifndef KCHESS_CARDS_H
#define KCHESS_CARDS_H

#include "chess.h"

enum card {
    CARD_NONE,
    CARD_SHIELD, CARD_FORTRESS, CARD_THORNS,
    CARD_KNIGHT_LEAP, CARD_QUEENS_BLESSING, CARD_ROOK_TRAINING, CARD_BISHOP_TRAINING, CARD_LANCE,
    CARD_CHARGE, CARD_SIDESTEP, CARD_BACKSTEP, CARD_PAWN_STRIKE, CARD_FIELD_PROMOTION,
    CARD_QUICK_STEP, CARD_BLINK, CARD_SWAP, CARD_ROYAL_ESCAPE, CARD_REVIVE,
    CARD_FREEZE, CARD_DISARM,
    CARD_KINDS                              /* 1..20 are cards */
};

enum card_family { FAMILY_GUARD, FAMILY_MOVE, FAMILY_PAWN, FAMILY_SPECIAL, FAMILY_HEX };

struct card_info {
    const char *name;
    const char *text;                       /* what it does, for the card's face */
    enum card_family family;
    bool status;                            /* played before a normal move */
};
extern const struct card_info card_info[CARD_KINDS];

#define DECK_SIZE  40
#define HAND_MAX   5

/* Effects on a square's piece (they move with it): the last ply on
 * which each is in force, 0 for none. A ply is one player's turn; the
 * game's first is ply 1. */
struct effects {
    uint16_t shield, fortress, thorns, frozen, disarmed;
};

struct bstate {
    struct position pos;
    uint16_t ply;                           /* the ply about to be played (1 at the start) */
    uint8_t  hand[2][HAND_MAX];
    uint8_t  hand_count[2];
    uint8_t  deck[DECK_SIZE];               /* deck[0..deck_left) still to draw, top last */
    uint8_t  deck_left;
    uint16_t decks;                         /* how many decks have been opened */
    uint64_t rng;                           /* the shuffles: the state carries them */
    uint8_t  pawns_lost[2];                 /* captured pawns, for Revive */
    struct effects fx[64];
    enum result result;
};

/* One turn. Normal: card 0, `move` set. Status card: card, target, and
 * `move` the normal move that follows. Move card: card, from, to (Swap:
 * the second piece; Field Promotion: to == from), via (Quick Step's
 * first stop, else -1), promo (a kind, or 0). Revive: from is -1. */
struct action {
    uint8_t card;
    int8_t  target, from, to, via;
    uint8_t promo;
    move_t  move;
};

#define MAX_ACTIONS 2048

struct kgame {
    struct bstate now;
    int plies;
    struct bstate before[MAX_PLIES];        /* the state before each ply: take back */
    struct action played[MAX_PLIES];
    uint64_t seen[MAX_PLIES + 1];           /* repetition: position, hands, effects */
};

/* A new game; the seed shuffles the deck (any value). */
void kgame_new(struct kgame *g, uint64_t seed);
/* A game from FEN with empty hands and a fresh deck (tests). */
bool kgame_from_fen(struct kgame *g, const char *fen, uint64_t seed);

/* Every legal action for the side to move, status cards excepted (they
 * are chosen with status_targets, then a normal move from status_apply's
 * state). Up to max; the count. */
int  actions_legal(const struct bstate *s, struct action *out, int max);
/* The normal moves the effects allow (frozen pieces stay, disarmed ones
 * don't capture, shielded ones can't be taken). */
int  moves_allowed(const struct bstate *s, move_t *out);
/* Where a status card can go: a bit per square (0 if not in hand). */
uint64_t status_targets(const struct bstate *s, int card);
/* Play a status card on target: the card leaves the hand. False if not
 * allowed (s unchanged). */
bool status_apply(struct bstate *s, int card, int target);
/* Play one action, checked against the rules first; false (nothing
 * changes) if it is not legal or the game is over. Draws and judges. */
bool kgame_play(struct kgame *g, const struct action *a);
bool kgame_take_back(struct kgame *g);
/* Apply an action known to be legal (from actions_legal, or a status
 * card and an allowed move) without the draws and the judging: the
 * computer's look-ahead. False if it turns out not to be legal. */
bool action_apply(struct bstate *s, const struct action *a);
bool hand_has(const struct bstate *s, int side, int card);
/* "Nf3", "Blink: Nb1-d3", "Shield on e4, then Nf3" (out: 48 bytes). */
void action_name(const struct bstate *s, const struct action *a, char *out, size_t size);
bool action_equal(const struct action *a, const struct action *b);

/* The computer: the best action for the side to move (a.card 0 and
 * a.move 0 if none). Status cards are judged by rules of thumb (protect
 * a piece under attack, freeze or disarm the attacker); moves and move
 * cards by search. */
struct kchoice {
    struct action action;
    int score, depth;
    uint64_t nodes;
};
void kengine_choose(const struct kgame *g, const struct search_limits *lim,
                    const volatile int *stop, struct kchoice *out);

int kchess_selftest(void);

#endif
