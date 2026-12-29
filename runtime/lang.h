#ifndef LANG_H
#define LANG_H
#include "guest.h"
/* Lingua dei testi e delle voci, una indipendente dall'altra: 0 giapponese (il disco del gioco), 1 inglese (il disco americano). */
extern int g_lang_text, g_lang_voice, g_lang_ready;
int lang_open(const char *usa_iso);                      /* 1 se è il disco giusto o il file di tools/english.py: chiamarla prima di kernel_run */
void lang_index(void);                                   /* l'ELF è in memoria: legge i due indici */
void lang_sync(void);                                    /* tra un fotogramma e l'altro: applica la scelta se è cambiata */
/* I settori da LANG_FIRST in su (contati da OUT2.CAR) sono virtuali: un pezzo del disco americano, di quello giapponese o costruito al volo. */
enum { LANG_FIRST = 0x100000, LANG_END = 0x200000 };
#define DISC_USA  (1ull << 40)                           /* scostamenti nel secondo disco */
#define DISC_VIRT (1ull << 41)                           /* scostamenti virtuali */
u32 lang_map(u64 off, u64 *real, const u8 **mem, u32 n); /* byte contigui da `off`; in *real lo scostamento vero, o in *mem i dati già pronti */
void lang_dump(const char *dir);
#endif
