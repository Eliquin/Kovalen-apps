/*
 * sound.h - KovalenChess: the sounds of the moves and the cards (sound.c).
 */
#ifndef CHESS_SOUND_H
#define CHESS_SOUND_H

#include <stdbool.h>

enum sound { SOUND_MOVE, SOUND_CAPTURE, SOUND_CHECK, SOUND_END, SOUND_CARD, SOUND_COUNT };

bool sound_open(void);              /* false: no stream, the game is silent */
void sound_close(void);
bool sound_play(enum sound which);  /* false if not played (muted, no stream) */
void sound_set_muted(bool on);
bool sound_muted(void);
bool sound_check(void);             /* the self-test: a clip is taken */

#endif
