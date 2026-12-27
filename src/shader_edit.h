/* BetterWiperBlades, created by Sheets and Claude. MIT License: see LICENSE. */
/* Builds the slider's versions of the wiper shader, in memory, from the copy the running game hands to its graphics
 * device. No game code is stored in this mod: only where to edit, and the numbers to put there. */
#ifndef SHADER_EDIT_H
#define SHADER_EDIT_H

#define SHADER_SIZE 4632 /* bytes: the wiper-mask pixel shader of game build 1.0.2.1 */
#define STEPS 11         /* 0 draws no streaks, 1..9 = 10..90 %, 10 = the game's own shader, untouched */
#define OWN (STEPS - 1)

extern unsigned char g_steps[STEPS][SHADER_SIZE];
extern const unsigned char SHADER_DIGEST[16];

/* 1 when every step is ready. 0 leaves the game's shader as the only one: wrong shader, or a check failed. */
int shader_edit_prepare(const unsigned char* game);

/* Is this 20-byte header ("DXBC" and its digest) the game's wiper shader, or one of ours made from it? */
int shader_edit_known(const unsigned char* header);

#endif
