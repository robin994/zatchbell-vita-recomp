/* models.h: vedi models.c */
#pragma once
#include <stdatomic.h>
#include "runtime.h"
enum { MODEL_READY = 1, MODEL_STALE = 2 };
typedef struct { const u8 *p; u32 n, slot; } ModelItem;            /* un lotto da leggere dov'è, o byte già in copia (slot = ~0u) */
typedef struct { const u8 *tag; u32 w[4]; const u8 *data, *copy; u32 n; } ModelNode;     /* n: byte in copia, 0 se è un lotto */
typedef struct { u32 addr, nnode, nitem; ModelNode *node; ModelItem *item; _Atomic u32 *state; u32 turn, seen; } Model;
extern int g_no_models;                                            /* prove: modelli=0 */
extern u32 g_model_image;                                          /* immagine in corso, contata da chi rilegge i modelli */
extern int g_model_any;                                            /* prove sul Mac: i lotti contano come fermi anche se la VU non li ha visti */
extern struct ModelStats { u32 sent, nodes, walked, built, stale, resets, refused, live, forgot; } g_models;
const Model *model_get(u32 addr);                                  /* dalla logica: il modello pronto, o NULL (e intanto si impara) */
void model_forget(const void *p, u32 n);                           /* il disco riscrive questa memoria */
int model_check(const Model *m, u32 step);                         /* dalla VU: un nodo ogni `step` è ancora com'era? */
u32 model_step(const Model *m);                                    /* ogni quanti nodi guardare questa volta */
int model_same_live(const Model *m);                               /* prove: tutti i nodi, percorrendo la lista vera */
void model_spoil(const Model *m);
