/* notice_vita.h: un avviso a tutto schermo; torna quando si preme X. */
#pragma once
extern const char *g_notice_shot;      /* prove: dove salvare l'immagine (960x544 RGBA) */
extern const char *g_notice_step;      /* se l'avviso non si è potuto mostrare: dove e perché */
extern unsigned g_notice_error;
void notice(const char *title, const char *body, const char *foot);
void notice_end(void);
