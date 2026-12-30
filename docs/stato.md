# Stato (30 dicembre 2026, v1.0.0)

## Fatto e visto funzionare
- Titolo, menu, scena della storia, primo combattimento e pausa: sul Mac e su Vita3K (col VPK, ATTRIBUTE2=12).
- Testi e voci JP/EN indipendenti, cambio durante il gioco (runtime/lang.c, runtime/text.c). Il cambio al volo è provato sul Mac e sulla console.
- 60 immagini al secondo: la logica va già a passi da 1/60 e recupera i vblank passati; `zatch_vsync` (0x1d94a8) sveglia il ciclo a ogni vblank
  invece che ogni 2. Il timer di gioco scorre quasi uguale a 30 e a 60 (confronto a occhio, non misura).
- 16:9 vero: `zatch_lens` (0x2285a0) allarga la lente; rec.c restringe il 2D verso il centro. Schermate solo 2D: 4:3 al centro.
- HUD di combattimento ai bordi del 16:9: `zatch_gauge` (0x2031c8, runtime/text.c) sposta di `HUD_FAR` (guest.h) barra, ritratto e libro nella coda delle immagini, rec.c li
  riconosce e li ancora a sinistra o a destra senza deformarli. Restano al centro tempo, messaggi, «Clear Conditions», barra degli incantesimi (0x202d08) e pausa.

## Grafica: cose proprie di Zatch
- Bersagli 512x448 a 16 bit (menu, 3D) e 640x448 a 32 (storia). Q, S e T sono negativi: conta il rapporto.
- Il 2D è fatto di tessere 8x8 caricate una per una in una texture dichiarata 32x32 (il resto è spazzatura): atlante in rec.c, chiave sulla zona usata.
  Scena della storia sul Mac, tempo GL: 38 s -> 0,9 s.

## VU1 a mano (gfx/vu_zatch.c)
- Un solo microprogramma (443 istruzioni). In un vblank di combattimento: 12.000 vertici rigidi, 10.000 con lo scheletro, 3.600 lotti.
- Quattro vertici alla volta, pacchetto scritto dritto nella coda del GS. Il 93% dei vertici con lo scheletro ha un osso solo di peso 1: gli altri tre,
  che il microprogramma calcola sempre, si saltano. Forme mai viste e avvii che caricano le costanti restano al C generato.
- Sul Mac i pacchetti sono uguali bit per bit a quelli del C generato, in tutto ciò che il GS legge (2,79 milioni, dai menu al combattimento):
  `build/mac/vubench DUMP PRIMO ULTIMO`, con VUGEN=1 per il generato. Mai capitato nel dump: disegno a fumetto con facce tolte (avvio c).
- Su ARMv7 1/w è stimato (due passi di Newton): x e y cambiano al più di 1/16 di pixel, in circa 2 vertici su 1000; z al più di 4/16.
- Su Vita3K, stesso VPK, due corse per parte alternate, ultimi 5 s in combattimento: VU da 25 a 14-17 ms a immagine, da 25 a 37 immagini/s.
- Per confronto sulla console: `vumano=0` in prova.txt rimette il C generato.

## Lettura VIF1 (gfx/vif.c, feed_zatch)
- Il gioco manda poche sequenze sempre uguali e un solo formato di UNPACK (V4-32); un lotto è UNPACK a TOPS, FLUSHE, MSCNT. In un vblank denso: 2.570 lotti,
  2.460 DIRECT, 1,7 MB. Il resto dei comandi passa ancora da command().
- Un UNPACK si scrive man mano che arriva (prima, staccato dai suoi dati dal DMA, passava da un buffer), e un lotto arrivato intero non si copia:
  vu_zatch legge i vertici dal pacchetto, allineato solo a 4 (niente letture NEON con allineamento dichiarato su quei puntatori).
- Spente le strade dei modelli fermi di CNK (g_no_lots): su un milione di pezzi ne servivano 8, e la logica ne calcolava le impronte.
- Prove con vubench: stessi pacchetti e stessi DIRECT di prima sui vblank 0-4600 del primo combattimento, anche a messaggi da 8 KB (UNITI) o a pezzi
  da 24, 12 e 5 byte (UNITI, SPEZZA; vblank 4550-4600). VIFOLD=1 è la lettura di prima.
- Sul Mac VIF+VU: 0,30 -> 0,19 ms a vblank con messaggi da 8 KB. Su Vita3K, due corse per parte alternate: VU 15-17 -> 10 ms a immagine, da 36-37 a 50 immagini/s.
- Per confronto sulla console: `vifnuovo=0` in prova.txt (rimette anche i modelli fermi).

## Vertici pronti (gfx/vu_zatch.c, `gif_ready` in gfx/gs.c)
- Le strisce sfumate con ST escono dalla VU già come `PkVertex`; il GS toglie solo il centro e copia. Le altre forme passano ancora dal pacchetto GIF.
- `PRONTI=1 build/mac/vubench DUMP PRIMO ULTIMO`: x, y, z, nebbia e colore identici, w, u e v a meno di 3e-7. Foto GL: poche decine di valori diversi per immagine.
- Per confronto sulla console: `pronti=0`.

## Lista grafica letta sul posto (runtime/hw.c, runtime/pipe.c)
- La VU legge la lista dalla memoria del gioco: la copia costava 33-49 ms di EE a immagine. `sceGsSyncPath` del gioco aspetta che sia finita prima della successiva.
- Schede dei materiali (0x4cbf00), elementi 2D (0x3b4180-0x3b99d0) e tre pezzi piccoli stanno in posti fissi e il gioco li riscrive durante la lettura:
  `g_moving` li copia alla partenza, decine di KB. Senza, `lista=2` segnalava liste cambiate; ora due corse da 7000 vblank, fino a scontro avviato, senza segnalazioni.
- Restano, solo nella prova severa sul Mac (`ROTTI=1 zatch --catena`): il primo uso di una scheda e i cambi di schermata, 3 liste su 2298.
- Per confronto: `lista=0`.

## Lotti fermi trasformati dalla GPU (gfx/zlots.c)
- In combattimento il 98% della geometria sta sempre allo stesso indirizzo con lo stesso contenuto. Un lotto visto due volte uguale passa in un banco della
  GPU con i suoi indici; lo shader (`hw_src` in gl.c) rifà i conti di vu_zatch.c: matrice, ossa, luci, nebbia, contorno nero.
- `w` davanti alla camera è negativa: la matrice va moltiplicata per il segno di C (z/w = 32768 + C/w).
- Al GS vanno file di lotti con lo stesso stato (`HwRun`): 5000-8000 lotti a immagine diventano 600-1000 file, quasi sempre un solo tratto di indici.
- Strada breve (`vif1_pair`): lotto riconosciuto dall'indirizzo nell'etichetta DMA, senza leggerlo. Un lotto su quattro a immagine ricontrolla una riga di
  cache su sedici; tutti, per 8 immagini, appena uno risulta cambiato.
- Costanti e ossa si confrontano solo se vif.c ha scritto in quella parte della memoria VU (`g_zlot_const`, `g_zlot_bone`).
- Sagome nere rimandate alla fine del personaggio; alfa 127 su 128 vale opaca; erba e chiome con texture senza sfumature vere (`VEIL`) in una passata sola.
- Erba e reti con larghe sfumature (`SHAPE`): prima il pieno ritagliato, poi tutto mescolato senza scarto e senza profondità.
- Foto sul Mac, GPU contro CPU: poche centinaia di componenti su 1,5 milioni oltre 8 livelli. Per confronto sulla console: `gpu=0`.
- Aperto: nelle immagini di un colpo a segno (una ventina) raggi e alone hanno tinte e lunghezze diverse da `HWOFF=1`. Non è dovuto a lotti vecchi né all'erba.

## Costanti dei disegni (tools/build_vitagl.sh)
- vitaGL le tiene in un anello solo per tutte le immagini in coda, 2 MB di serie, e ricopia tutto il blocco (3,3 KB con le ossa) a ogni cambiamento. In media sono
  0,6 MB a immagine, 1,9 quando un colpo va a segno: le nuove coprivano quelle ancora da leggere (terreno nero, erba a rettangoli pieni). Ora 4 MB, e le ossa non ci passano più: lo shader le legge
  dal pacchetto (`BUFFER[0]` + `glBindBufferRange`), cambia solo il puntatore.
- Prova: con 700 KB il guasto compare subito in ogni scena. Sul Mac non si può vedere. Il VPK si ricollega da solo se cambia libvitaGL.a (`LINK_DEPENDS`).

## File di lotti, tessere, riquadri (29 dicembre, sera)
- File di lotti (`zlot_run`): i lotti fermi stanno uno dietro l'altro in memoria; una scheda per l'intera fila (circa 340 file per 4.700 lotti su 5.150) evita di leggere
  etichetta e scheda di ognuno. A ogni immagine un lotto su otto rilegge una riga e la sua etichetta: un cambiamento si vede entro 128 immagini, e fa controllare tutto.
- Tessere 2D (`vif1_tile`, `gif_tiles`): al GS uno stato solo e 80 byte a tessera.
- GPU (`gfx/gl.c`): mezza precisione nei pixel; opachi, poi ritagliati, poi mescolati (`arrange`); la profondità non si salva se nessuno la rilegge; saltati il velo finale
  trasparente e gli strati luminosi sfumati a nero (`all_black`: fino a 10 schermi di pixel in un'esplosione).
- I riquadri con i primi piani ridisegnano lo scenario da un'altra telecamera: con due insieme la geometria raddoppia.
- Prove sul Mac: `glplay` con `NOFILE`, `NOTESSERE`, `COLNERO`, `NOORDINE` torna alle strade di prima. File, tessere e nero: zero pixel diversi. L'ordine cambia
  circa 60 pixel in modo visibile su 522.000. `CONTI=1` conta i triangoli per immagine, `COPERTURA=N` i pixel riempiti.
- Sulla console `--traccia N` scrive i tempi di ogni immagine in `ur0:data/zatch-traccia.bin`; `--banco` sotto 30000 è un vblank. Le foto fermano il gioco circa un secondo: non misurare insieme.

## Logica nativa (runtime/gmath.c, `hle_di`/`hle_ei` in runtime/kernel.c)
- DiIntr/EIntr, prodotto, copia, identità, spostamento, normalizzazione, rotazioni e `sqrtf`: stessi risultati bit per bit.
- Prova: due corse `--lockstep` di 5600 vblank (fino a combattimento) e `--ram` alla fine, 32 MB identici. È sensibile: un ultimo bit sbagliato in `sqrtf` dà 121 differenze.

## Pannello EXTRA (runtime/panel.c)
- SELECT + START: testi e voci, giapponese o inglese, indipendenti. Scelta salvata in `ur0:data/zatch-opzioni.txt`; vale dal caricamento successivo. Sul Mac `PANNELLO=file.ppm`.
- In combattimento il gioco riusa la memoria del carattere: i 36 segni del pannello si copiano all'avvio, riconosciuti dall'impronta.
- Provato sulla console: aperto nell'avviso iniziale e in combattimento, giapponese, inglese e misto (testi inglesi, voci giapponesi); scelta riletta al riavvio.
  Le voci sono controllate dal registro e sul Mac, non ascoltate sulla console.

## Misure sulla console (combattimento avviato, vblank 5700-7000, due corse per parte alternate)
| | immagini/s | VU ms | GS ms | EE ms | vblank/s |
|---|---|---|---|---|---|
| prima (`pronti=0`, `lista=0`) | 14,0-14,5 | 39-41 | 60-62 | 61-63 | 42-49 |
| vertici pronti (`lista=0`) | 14,1-14,4 | 48-49 | 36 | 61 | 43-54 |
| anche lista sul posto | 14,2-17,1 | 43-52 | 26-33 | 50-62 | 60 |
- Le immagini al secondo quasi non cambiano: il 17,1 viene da una corsa con scene più leggere. Il ritmo lo fa la VU, e il gioco ne aspetta la fine.
- Il gioco va a velocità giusta: 16 s di cronometro in 16,7 s reali, contro circa 21 prima (la copia faceva perdere vblank, e la logica fa un passo a vblank contato).
- Confrontare solo a combattimento avviato: a pari vblank le due strade sono in punti diversi della presentazione.

Dopo lotti alla GPU, logica nativa e tessere veloci (29 dicembre, medie di una corsa ciascuna, vblank 4200-6700; velocità di gioco giusta, 60 vblank/s):
| | immagini/s | VU ms | GS ms | GL ms | EE ms |
|---|---|---|---|---|---|
| animazione e matrici native | 47,7 | 15,3 | 16,0 | 18,2 | 16,5 |
| tessere veloci (con campioni) | 53,1 | 15,0 | 10,5 | 16,9 | 15,6 |
| meno righe per lotto, `limite=0` | 54,3 | 12,8 | 11,1 | 17,9 | 14,1 |
| erba in due tempi | 51,2 | 13,7 | 11,2 | 18,0 | 15,1 |
| file di lotti, tessere, GPU alleggerita (vblank 4000-7000) | 56,3 | 9,2 | 9,0 | 15,1 | 11,8 |
- Ultima riga: 38 secondi su 50 a 58-60 immagini, il peggiore a 30. EE comprende l'attesa della VU, GL quella dello schermo.
- Nelle altre righe GL comprende 3,5-6,5 ms di attesa della GPU. Il banco (`banco=100000`, scena d'ingresso) dà 30 ms per l'immagine intera, 10 di CPU; senza strisce della GPU 7,7.

## Testi e voci inglesi, filmati
- `tools/english.py` prende dalla ISO americana testi, voci e scene (4913 file); 2358 sono identici nel disco giapponese e si leggono da lì.
  Il resto fa 276 MB contro 1984. Metà della ISO americana è `DAMY.DA`, riempimento.
- Confronto ISO intera / `.dat`: tutte le voci nelle quattro combinazioni di lingua, lette come le legge il gioco, 14596 letture e 126 scene miste identiche
  (`SCENE=CARTELLA PARTE=k PARTI=4 build/mac/zatch --mute --seconds 100 --usa FILE ELF ISO`: le opzioni vanno prima dei file).
- Filmati: non ce ne sono. Gli indici coprono tutto `OUT2.CAR` in entrambi i dischi (7867 e 7893 file) e nessun tipo è un video; niente intestazioni
  MPEG valide, niente nomi di IPU o MPEG nell'eseguibile. Le scene della storia sono immagini, testi e voce (`.vo`): H.264 e SceAvPlayer non servono.

## Storia dall'inizio alla fine
- 40 livelli. Le difficoltà finiscono in punti diversi: Easy al 18, Normal al 36, Hard al 40 (difficoltà a 0x49977c: 1, 0, 2). Tutte e tre arrivano a scena finale,
  salvataggio e titolo; per Normal visti in foto anche titoli di coda, «Congratulations» e sblocchi. Il 40 fuori da Hard torna al menu senza titoli di coda.
- Prove fatte livello per livello col giocatore automatico (avversari lasciati a zero di vita), non una partita unica giocata a mano. 13, 15, 16, 20, 23 e 26 passano
  al successivo col comando di vittoria lasciato nel gioco (byte 0x2771c8 = 1 e SU+L1+R1+L2+R2+TRIANGOLO); il 16 e il 20 anche giocando.
  15 e 26 («Toss Kido far away!») a caso scadono sempre: la loro condizione non è stata raggiunta giocando.
- Salvataggio: BISLPS-25440save00, 656 byte; livello a 0x1c, stato dei livelli da 0x30, CRC-32/BZIP2 a 0x28c.
- Giocatore automatico: `AUTO=N:seme-FINE` sul Mac, `run --auto N:seme-FINE --salva 1` sulla console (salvataggi in ur0:data/zatch-prova-save, mai quelli veri).
- Non sono difetti: la lastra gialla e grigia con cerchio rosso e fulmine è lo scudo Rashield (nodo `Plane01_NF_SS`), uguale nel disegnatore software.
- Piccolo difetto noto: nella domanda della memory card la barretta di «Yes» copre solo «Ye».

## Versus a due e PlayStation TV
- Il gioco apre le porte 0 e 1 di libpad; `g_pad2_*` (sif.c) riempie la seconda. Su PS TV (`sceKernelGetModel`) il giocatore 1 è il controller alla porta 1, il giocatore 2 il primo
  collegato fra le porte 2-4; L2/R2/L3/R3 veri con `sceCtrlPeekBufferPositive2`. Sulla Vita portatile non cambia niente.
- Provato sul Mac (`PAD2=1`, tasti del secondo pad col 2 davanti: `N:2O`): scelta del personaggio, lotta a schermo diviso, attacchi, incantesimi e pausa dal secondo pad.
  Su Vita3K con `pstv-mode` si avvia (fino alla domanda della memory card). Su una PS TV vera, con due controller, mai provato; tempi a schermo diviso mai misurati.
- Linee di velocità del colpo finale (0x117290, immagine 528x462): `zatch_veil` le segna con `VEIL_FAR` e restano larghe quanto lo schermo.
- Riga nera sotto i riquadri: in gl.c il ritaglio ora prende i pixel col centro dentro, come i triangoli.

## Da fare
- 60 immagini al secondo stabili: mancano i momenti con due riquadri insieme (VU 19 ms, EE 21) e le esplosioni più grandi (GPU, 20-30 schermi di pixel).
- Mai provate: altre modalità (arcade, minigiochi, galleria), voce «????» del menu Story (chiusa anche dopo aver finito Hard: condizione non trovata), audio su Vita3K, gruppi SE inglesi oltre la SPU.
- Lettura GS -> host 512x244 a ogni fotogramma non gestita (nessun effetto visto).
- vu_native.c, vu0_native.c, lots.c, models.c sono ancora quelli di CNK e qui non scattano; 
