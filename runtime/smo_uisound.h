/* smo_uisound.h - PC port: the game's own menu sounds for the runtime's menus (smo_uisound.c) */
#ifndef SMO_UISOUND_H
#define SMO_UISOUND_H
enum { UISND_SELECT, UISND_DECIDE, UISND_BACK, UISND_OPEN, UISND_CHANGE, UISND_COUNT };
void uisnd_prepare(void);                                  /* reads them on a thread of its own (once) */
void uisnd_play(int which);                                /* any thread */
int uisnd_mix(float *lr, unsigned frames, int rate);       /* nnaudio.c: adds the playing sounds; 0 = none */
#endif
