#pragma once
void keys_parse(char *s);
void keys_auto(const char *s); /* il giocatore automatico delle prove */
u32 keys_now(void);            /* tasti premuti in questo vblank: primo pad nei 16 bit bassi, secondo negli alti */
