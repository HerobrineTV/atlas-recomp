/* PC port: the overlay's own texts (F1 menu, key overview, pop-ups, joining box) in the game's language.
 * English is what the code writes; ui_tr gives the German text when the game runs in German (graphics.ini language,
 * SMO_LANGUAGE). Other languages stay English. */
#pragma once
#include <stddef.h>

int ui_german(void);
/* the text in the game's language: an exact entry, or a pattern whose '*' stand for the changing parts (names, numbers);
 * returns en itself when there is nothing to change, else buf */
const char *ui_tr(const char *en, char *buf, size_t cap);
/* the same for a format string (printf): only exact entries; the result lives as long as the program */
const char *ui_trf(const char *fmt);
