#include <stdatomic.h>
#include <stdlib.h>
#include <stdio.h>
/* gl.c: il backend. Esegue i pacchetti con OpenGL: vitaGL sulla console, OpenGL di macOS per le prove
 * (gli stessi comandi e la stessa risoluzione). Gira tutto su un solo thread. */
#include "runtime.h"
#include "gfx.h"
#include "packet.h"
#include "smooth.h"
#include "panel.h"
#ifdef __vita__
#include <vitaGL.h>
#define VERTEX GL_CG_VERTEX_SHADER_EXT        /* sorgenti Cg: niente traduttore GLSL */
#define FRAGMENT GL_CG_FRAGMENT_SHADER_EXT
#else
#define GL_SILENCE_DEPRECATION
#include <OpenGL/gl.h>
#include <OpenGL/glext.h>
#define VERTEX GL_VERTEX_SHADER
#define FRAGMENT GL_FRAGMENT_SHADER
#endif
struct GlStats g_gl;
volatile u32 g_at[8];
u32 g_gl_test;
static const Packet *now;

#ifdef __vita__
static const char vs_src[] =
"void main(float4 p, float3 t, float4 c, uniform float4 s, uniform float4 k, float4 out pos : POSITION, float2 out uv : TEXCOORD0, float4 out vc : TEXCOORD1\n"
"#ifdef FOG\n  , float out fg : TEXCOORD2\n#endif\n"
") {\n"
"  pos = float4((p.xy * s.xy - 1.0) * p.w, p.z * p.w, p.w);\n"
"#ifdef LUT\n  uv = p.xy * s.xy * 0.5;\n#else\n  uv = t.xy;\n#endif\n"
"#ifdef FOG\n  fg = t.z;\n#endif\n"
"  vc = c * float4(k.xxx, 1.9921875);\n}\n";
/* Strisce trasformate qui: gli stessi conti e gli stessi arrotondamenti dei microprogrammi (sedicesimi di pixel, z intera). */
/* Indice delle ossa: floor prima di (int). Sulla console (int) arrotonda al più vicino, a metà verso il pari: (int)(1.5) dà 2 e le ossa dispari leggono quella dopo. Il Mac tronca. */
static const char hw_src[] =
"#ifdef SKIN\nuniform Bones {\n  float3x4 b[64];\n} bones : BUFFER[0];\n#endif\n"
"void main(float3 p, float2 t, float4 c,\n#ifdef SKIN\n  float4 w,\n#endif\n  uniform float4 s, uniform float4 k, uniform float4 m, uniform float4 q4, uniform float4 u[14], float4 out pos : POSITION, float2 out uv : TEXCOORD0, float4 out vc : TEXCOORD1\n"
"#ifdef FOG\n  , float out fg : TEXCOORD2\n#endif\n"
") {\n"
"#ifdef SKIN\n"
"  int i = (int)floor(w.x + 0.5), j = (int)floor(w.y + 0.5);\n"
"  float4 v = float4(p, 1.0);\n  float e = (w.z * 256.0 + w.w) / 65535.0;\n"
"  p = lerp(mul(bones.b[j], v), mul(bones.b[i], v), e);\n"
"#if defined(LIT) || defined(LINE)\n  float3 n = (c.xyz * 255.0 - 128.0) / 127.0;\n  n = lerp(mul((float3x3)bones.b[j], n), mul((float3x3)bones.b[i], n), e);\n#endif\n#endif\n"
"#ifdef LINE\n  p += n * u[6].x;\n#endif\n"
"  float4 h = p.x * u[0] + p.y * u[1] + p.z * u[2] + u[3];\n"
"  float3 q = floor(h.xyz * float3(16.0, 16.0, 1.0) / h.w);\n"
"  if (h.w > 0.0 && q.z < 98288.0) q.z = min(q.z, 65535.0);\n"          /* il GS schiaccia la profondità vicino all'occhio; oltre, il programma del gioco scarta il triangolo */
"  pos = float4(((q.xy - float2(u[8].w, u[9].w)) * 0.0625 * s.xy - 1.0) * h.w, q.z * 1.52587890625e-5 * h.w, h.w);\n"
"#ifndef LINE\n  t += u[6].yz;\n#endif\n"
"  uv = t * s.zw + t.yx * m.xy + k.zw;\n"
"#ifdef LIT\n"
"  float3 l = n.x * u[7].xyz + n.y * u[12].xyz + n.z * u[13].xyz;\n"
"  float3 o = floor(clamp((clamp(l.x * u[8].xyz + l.y * u[9].xyz + l.z * u[10].xyz, 0.0, 128.0) + u[11].xyz) * 128.0, 0.0, 128.0)) / 255.0;\n"
"  float a = 128.0;\n#else\n"
"#ifdef LINE\n  float3 o = float3(0.0, 0.0, 0.0);\n#else\n  float3 o = floor(min(c.xyz * 255.0 * u[5].xyz + 0.01, 255.0)) / 255.0;\n#endif\n"
"  float a = floor(min(c.w * 255.0 * u[5].w + 0.01, 255.0));\n#endif\n"
"  vc = float4(o * q4.xyz, a * q4.w);\n"
"#ifdef FOG\n  fg = floor(max(min((h.w * u[6].w + u[4].z) * u[4].x + 255.0, 255.0), u[4].y)) / 255.0;\n#endif\n"
"}\n";
static const char fs_src[] =                                             /* C, C3, C4: mezza precisione, che questa GPU calcola a coppie; per i colori basta (undici bit contro otto) */
"C4 main(float2 uv : TEXCOORD0, C4 vc : TEXCOORD1\n"
"#ifdef FOG\n  , C fg : TEXCOORD2, uniform C3 fc\n#endif\n"
"#if defined(TEX) || defined(LUT) || defined(FLAT)\n  , uniform sampler2D tx\n#endif\n"
"#ifdef LUT\n  , uniform sampler2D dp\n#endif\n"
"#if defined(GE) || defined(LT)\n  , uniform C ar\n#endif\n"
") : COLOR {\n"
"  C4 o = vc;\n"
"#ifdef PM\n  C4 x = tex2D(tx, uv);\n  o *= x;\n  o.rgb *= x.a;\n#elif defined(FLAT)\n  o.rgb *= (C3)tex2D(tx, uv).rgb;\n#elif defined(TEX)\n  o *= (C4)tex2D(tx, uv);\n#endif\n"
"#ifdef LUT\n  float d = tex2D(dp, uv).r;\n  o *= (C4)tex2D(tx, float2((floor(d * 65536.0) + 0.5) / 256.0, 0.5));\n#endif\n"
"#ifdef GE\n  if (o.a < ar) discard;\n#endif\n"
"#ifdef LT\n  if (o.a >= ar) discard;\n#endif\n"
"#ifdef FOG\n  o.rgb = lerp(fc, saturate(o.rgb), fg);\n#endif\n"
"#ifdef OVER\n  o.rgb = saturate(o.rgb) * o.a;\n#endif\n"
"  return saturate(o);\n}\n";
#else
static const char vs_src[] =
"#version 120\nattribute vec4 p; attribute vec3 t; attribute vec4 c; uniform vec4 s; uniform vec4 k; varying vec2 uv; varying vec4 vc; varying float fg;\n"
"void main() {\n  gl_Position = vec4((p.xy * s.xy - 1.0) * p.w, (p.z * 2.0 - 1.0) * p.w, p.w);\n"
"#ifdef LUT\n  uv = p.xy * s.xy * 0.5;\n#else\n  uv = t.xy;\n#endif\n"
"#ifdef FOG\n  fg = t.z;\n#endif\n"
"  vc = c * vec4(k.xxx, 1.9921875);\n}\n";
static const char hw_src[] =
"#version 120\nattribute vec3 p; attribute vec2 t; attribute vec4 c; uniform vec4 s; uniform vec4 k; uniform vec4 m; uniform vec4 q4; uniform vec4 u[14]; varying vec2 uv; varying vec4 vc; varying float fg;\n"
"#ifdef SKIN\nattribute vec4 w; uniform vec4 b[192];\n#endif\n"
"void main() {\n  vec3 P = p; vec2 T = t;\n"
"#ifdef SKIN\n"
"  int i = int(w.x * 3.0 + 0.5), j = int(w.y * 3.0 + 0.5);\n"
"  vec4 v = vec4(p, 1.0); float e = (w.z * 256.0 + w.w) / 65535.0;\n"
"  P = mix(vec3(dot(b[j], v), dot(b[j + 1], v), dot(b[j + 2], v)), vec3(dot(b[i], v), dot(b[i + 1], v), dot(b[i + 2], v)), e);\n"
"  vec3 n = (floor(c.xyz * 255.0 + 0.5) - 128.0) / 127.0;\n"
"  n = mix(vec3(dot(b[j].xyz, n), dot(b[j + 1].xyz, n), dot(b[j + 2].xyz, n)), vec3(dot(b[i].xyz, n), dot(b[i + 1].xyz, n), dot(b[i + 2].xyz, n)), e);\n#endif\n"
"#ifdef LINE\n  P += n * u[6].x;\n#endif\n"
"  vec4 h = P.x * u[0] + P.y * u[1] + P.z * u[2] + u[3];\n"
"  vec3 q = floor(h.xyz * vec3(16.0, 16.0, 1.0) / h.w);\n"
"  if (h.w > 0.0 && q.z < 98288.0) q.z = min(q.z, 65535.0);\n"
"  gl_Position = vec4(((q.xy - vec2(u[8].w, u[9].w)) * 0.0625 * s.xy - 1.0) * h.w, (q.z * 1.52587890625e-5 * 2.0 - 1.0) * h.w, h.w);\n"
"#ifndef LINE\n  T += u[6].yz;\n#endif\n"
"  uv = T * s.zw + T.yx * m.xy + k.zw;\n"
"#ifdef LIT\n"
"  vec3 l = n.x * u[7].xyz + n.y * u[12].xyz + n.z * u[13].xyz;\n"
"  vec3 o = floor(clamp((clamp(l.x * u[8].xyz + l.y * u[9].xyz + l.z * u[10].xyz, 0.0, 128.0) + u[11].xyz) * 128.0, 0.0, 128.0)) / 255.0;\n"
"  float a = 128.0;\n#else\n"
"#ifdef LINE\n  vec3 o = vec3(0.0);\n#else\n  vec3 o = floor(min(c.xyz * 255.0 * u[5].xyz + 0.01, 255.0)) / 255.0;\n#endif\n"
"  float a = floor(min(c.w * 255.0 * u[5].w + 0.01, 255.0));\n#endif\n"
"  vc = vec4(o * q4.xyz, a * q4.w);\n"
"#ifdef FOG\n  fg = floor(max(min((h.w * u[6].w + u[4].z) * u[4].x + 255.0, 255.0), u[4].y)) / 255.0;\n#endif\n"
"}\n";
static const char fs_src[] =
"#version 120\nvarying vec2 uv; varying vec4 vc; varying float fg; uniform vec3 fc; uniform sampler2D tx; uniform sampler2D dp; uniform float ar;\n"
"void main() {\n  vec4 o = vc;\n"
"#ifdef PM\n  vec4 x = texture2D(tx, uv);\n  o *= x;\n  o.rgb *= x.a;\n#elif defined(FLAT)\n  o.rgb *= texture2D(tx, uv).rgb;\n#elif defined(TEX)\n  o *= texture2D(tx, uv);\n#endif\n"
"#ifdef LUT\n  float d = texture2D(dp, uv).r;\n  o *= texture2D(tx, vec2((floor(d * 65536.0) + 0.5) / 256.0, 0.5));\n#endif\n"
"#ifdef GE\n  if (o.a < ar) discard;\n#endif\n"
"#ifdef LT\n  if (o.a >= ar) discard;\n#endif\n"
"#ifdef FOG\n  o.rgb = mix(fc, clamp(o.rgb, 0.0, 1.0), fg);\n#endif\n"
"#ifdef OVER\n  o.rgb = clamp(o.rgb, 0.0, 1.0) * o.a;\n#endif\n"
"  gl_FragColor = clamp(o, 0.0, 1.0);\n}\n";   /* il GS limita il colore prima di mescolarlo */
#endif

/* ---- programmi ----
 * vertici (dalla CPU, strisce illuminate, strisce colorate) x superficie x prova dell'alfa. Alle strisce servono tutte le superfici tranne LUT. */
enum { SF_PLAIN, SF_TEX, SF_FLAT, SF_OVER, SF_PM, SF_LUT, SURFACES };   /* FLAT: l'alfa della texture non conta; OVER: alfa oltre 1; PM: colore moltiplicato per l'alfa; LUT: tavolozza letta con la profondità */
typedef struct { GLuint id; GLint s, k, m, q, ar, u, fc, b; } Prog;
static int full_;                                                        /* prova: programmi in precisione piena (gl_bench) */
static Prog progs_[2][5][SURFACES][3][2];
#define progs progs_[full_]
                                 /* l'ultimo: con la nebbia */
/* La nebbia serve ai fondali: vertici della CPU e strisce colorate, su texture comuni. Gli altri si disegnano senza. */
static int foggy(int from, int sf) { (void)from; return sf != SF_LUT && sf != SF_PM; }
static int boned(int from) { return from && from != ZK_RIGID; }
#ifdef __vita__
/* Compilare sulla console costa circa mezzo secondo l'uno: i risultati restano in un file, per testo del sorgente. */
#define READY "ur0:data/zatch-shader.bin"
typedef struct { u64 key; u32 n; void *d; } Ready;
static Ready ready[128]; static u32 nready, ready_new;
static u64 text_hash(const char *t) { u64 h = 0xcbf29ce484222325ull ^ 1; for (; *t; t++) h = (h ^ (u8)*t) * 0x100000001b3ull; return h & ~1ull; }
static const Ready *ready_find(u64 key) { for (u32 k = 0; k < nready; k++) if (ready[k].key == key) return &ready[k]; return NULL; }
static void ready_add(u64 key, GLuint o) {
    static u8 b[128 << 10]; GLsizei n = 0;
    if (nready == 128) return;
    vglGetShaderBinary(o, sizeof b, &n, b);
    void *d = n > 0 ? malloc((size_t)n) : NULL;
    if (!d) return;
    memcpy(d, b, (size_t)n); ready[nready++] = (Ready){ key, (u32)n, d }; ready_new++;
}
static void ready_load(void) {
    FILE *f = fopen(READY, "rb"); u32 h[4];
    while (f && nready < 128 && fread(h, 16, 1, f) == 1 && h[3] == 0x31534e43 && h[2] && h[2] <= 128u << 10) {
        void *d = malloc(h[2]);
        if (!d || fread(d, 1, h[2], f) != h[2]) { free(d); break; }
        ready[nready++] = (Ready){ h[0] | (u64)h[1] << 32, h[2], d };
    }
    if (f) fclose(f);
}
static void ready_save(void) {
    FILE *f = ready_new ? fopen(READY, "wb") : NULL;
    for (u32 k = 0; k < nready; k++) if (f) { const u32 h[4] = { (u32)ready[k].key, (u32)(ready[k].key >> 32), ready[k].n, 0x31534e43 }; fwrite(h, 16, 1, f); fwrite(ready[k].d, 1, ready[k].n, f); }
    if (f) fclose(f);
    rt_log("shader: %u pronti, %u compilati adesso", nready - ready_new, ready_new);
    for (u32 k = 0; k < nready; k++) free(ready[k].d);
    nready = 0;
}
#endif
static GLuint shader(GLenum type, const char *src, int from, int sf, int test, int fog) {
    static const char *const sfs[SURFACES] = { "", "#define TEX\n", "#define FLAT\n", "#define TEX\n#define OVER\n", "#define TEX\n#define PM\n", "#define LUT\n" }, *const tests[3] = { "", "#define GE\n", "#define LT\n" };
    char b[5600];
    const char *body = src, *p = b;
    size_t h = 0;
    if (!strncmp(src, "#version", 8)) { h = (size_t)(strchr(src, '\n') - src) + 1; body = src + h; }
    /* solo ciò che cambia davvero qualcosa: così le varianti sono 45 invece di 150 */
    const int vertex = type == VERTEX;
#ifdef __vita__
    const char *const prec = vertex ? "" : full_ ? "#define C float\n#define C3 float3\n#define C4 float4\n" : "#define C half\n#define C3 half3\n#define C4 half4\n";
#else
    const char *const prec = "";
#endif
    snprintf(b, sizeof b, "%.*s%s%s%s%s%s%s%s", (int)h, src, prec, vertex && sf != SF_LUT ? "" : sfs[sf], !vertex ? "" : from == ZK_TOON ? "#define LIT\n" : from == ZK_LINE ? "#define LINE\n" : "", vertex && boned(from) ? "#define SKIN\n" : "", vertex ? "" : tests[test], fog ? "#define FOG\n" : "", body);
    GLuint o = glCreateShader(type);
    GLint ok = 0;
#ifdef __vita__
    const u64 key = text_hash(b) ^ vertex;
    const Ready *r = ready_find(key);
    if (r) { glShaderBinary(1, &o, 0, r->d, (GLsizei)r->n); return o; }
#endif
    glShaderSource(o, 1, &p, NULL);
    glCompileShader(o);
    glGetShaderiv(o, GL_COMPILE_STATUS, &ok);
    if (!ok) { char l[1000] = ""; glGetShaderInfoLog(o, sizeof l, NULL, l); rt_fatal(NULL, "shader %d %d %d: %s", from, sf, test, l); }
#ifdef __vita__
    ready_add(key, o);
#endif
    return o;
}
static void make_programs(void) {
#ifdef __vita__
    ready_load();
#endif
    for (int from = 0; from < 5; from++) for (int sf = 0; sf < (from ? SF_LUT : SURFACES); sf++) for (int test = 0; test < 3; test++) for (int fog = 0; fog <= foggy(from, sf); fog++) {
        Prog *g = &progs[from][sf][test][fog];
        g->id = glCreateProgram();
        glAttachShader(g->id, shader(VERTEX, from ? hw_src : vs_src, from, sf, test, fog));
        glAttachShader(g->id, shader(FRAGMENT, fs_src, from, sf, test, fog));
        glBindAttribLocation(g->id, 0, "p"); glBindAttribLocation(g->id, 1, "t"); glBindAttribLocation(g->id, 2, "c"); if (boned(from)) glBindAttribLocation(g->id, 3, "w");
        glLinkProgram(g->id);
        GLint ok = 0;
        glGetProgramiv(g->id, GL_LINK_STATUS, &ok);
        if (!ok) rt_fatal(NULL, "programma %d %d %d non collegato", from, sf, test);
        g->s = glGetUniformLocation(g->id, "s"); g->k = glGetUniformLocation(g->id, "k"); g->ar = glGetUniformLocation(g->id, "ar"); g->fc = fog ? glGetUniformLocation(g->id, "fc") : -1;
        g->b = boned(from) ? glGetUniformLocation(g->id, "b") : -1; g->u = from ? glGetUniformLocation(g->id, "u") : -1; g->m = from ? glGetUniformLocation(g->id, "m") : -1; g->q = from ? glGetUniformLocation(g->id, "q4") : -1;
        glUseProgram(g->id);
        if (sf) glUniform1i(glGetUniformLocation(g->id, "tx"), 0);
        if (sf == SF_LUT) glUniform1i(glGetUniformLocation(g->id, "dp"), 1);
    }
#ifdef __vita__
    ready_save();
#endif
}

/* ---- risorse ---- */
typedef struct { GLuint tex, fbo, depth; int w, h, dw, dh, deep; u8 mode; } Rt;
static Rt rt[RT_SLOTS + POOL];
static GLuint tex[TEX_SLOTS + ATLAS];
static u8 tex_mode[TEX_SLOTS + ATLAS];                                         /* filtro e avvolgimento impostati, +1 */
static GLuint vbo[3], ibo[3], hbo[3];
static u8 z_dirty[RT_SLOTS + POOL];
static int vbo_at;
/* stato GL corrente: -1 = ignoto */
static struct { int rt, blend, cmask, zt, zw, prog, hw, cull, uni, bone, nbone; u32 texid; int sc[4]; float aref; float sx, sy, su, sv, k, ou, ov, tu, tv; u8 tint[4]; int fogcol; } cur;
static void forget(void) { memset(&cur, 0xff, sizeof cur); cur.aref = -1; }

static void make_target(const PkCmd *c) {
    Rt *r = &rt[c->r.rt];
    if (r->fbo) { glDeleteFramebuffers(1, &r->fbo); glDeleteTextures(1, &r->tex); if (r->depth) glDeleteTextures(1, &r->depth); }
    *r = (Rt){ .w = c->r.w, .h = c->r.h, .dw = c->r.dw, .dh = c->r.dh, .deep = c->r.depth };
    glActiveTexture(GL_TEXTURE0);
    glGenTextures(1, &r->tex);
    glBindTexture(GL_TEXTURE_2D, r->tex);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, r->dw, r->dh, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR); glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE); glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glGenFramebuffers(1, &r->fbo);
    glBindFramebuffer(GL_FRAMEBUFFER, r->fbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, r->tex, 0);
    z_dirty[r - rt] = 1;
    if (r->deep) {
        GLuint rb;
        glGenRenderbuffers(1, &rb);
        glBindRenderbuffer(GL_RENDERBUFFER, rb);
        glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH_COMPONENT24, r->dw, r->dh);
        glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, rb);
#ifdef __vita__
        vglSetFramebufferStoreLoadMode(r->fbo, GL_TRUE, GL_TRUE);      /* la profondità serve dopo: nebbia, sfocatura, scene spezzate */
#endif
    }
    glDisable(GL_SCISSOR_TEST);
    glColorMask(1, 1, 1, 1); glDepthMask(1);
    glClearColor(0, 0, 0, 0);
    glClear(GL_COLOR_BUFFER_BIT | (r->deep ? GL_DEPTH_BUFFER_BIT : 0));
    glEnable(GL_SCISSOR_TEST);
    forget();
}
static void make_texture(const PkCmd *c, const u8 *texel) {
    GLuint *t = &tex[c->t.slot];
    if ((g_gl_test & 16) && *t) return;
    glActiveTexture(GL_TEXTURE0);
    if (!*t) glGenTextures(1, t);
    glBindTexture(GL_TEXTURE_2D, *t);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, c->t.w, c->t.h, 0, GL_RGBA, GL_UNSIGNED_BYTE, texel + c->t.at);
    tex_mode[c->t.slot] = 0;
    cur.texid = ~0u;
}
/* Le celle nuove dell'atlante. Sulla console si scrivono direttamente nella texture: chi disegna adesso non le legge (CELL_AGE), e nessuno aspetta. */
static void make_cells(const Packet *p) {
    static u32 *base[ATLAS];
    if (!p->ncell) return;
    glActiveTexture(GL_TEXTURE0);
    int bound = -1;
    for (u32 k = 0; k < p->ncell; k++) {
        const PkCell *c = &p->cell[k];
        GLuint *t = &tex[TEX_SLOTS + c->page];
        if (!*t) {
            glGenTextures(1, t); glBindTexture(GL_TEXTURE_2D, *t); bound = c->page;
            glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, ATLAS_W(c->page), ATLAS_H, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
#ifdef __vita__
            base[c->page] = vglGetTexDataPointer(GL_TEXTURE_2D);
#endif
        }
        const u8 *s = p->texel + c->at;
        if (base[c->page]) { const u32 W = ATLAS_W(c->page); u32 *o = base[c->page] + c->y * W + c->x; for (u32 y = 0; y < c->h; y++, o += W, s += c->w * 4u) memcpy(o, s, c->w * 4u); continue; }
        if (bound != c->page) { glBindTexture(GL_TEXTURE_2D, *t); bound = c->page; }
        glTexSubImage2D(GL_TEXTURE_2D, 0, c->x, c->y, c->w, c->h, GL_RGBA, GL_UNSIGNED_BYTE, s);
    }
    cur.texid = ~0u;
}
/* La profondità del bersaglio corrente come texture, sull'unità 1. In memoria è già giusta se dall'ultima chiusura nessuno l'ha scritta:
 * allora la scena resta aperta (chiuderla vuol dire salvare e ricaricare tutto lo schermo). */
static void depth_texture(Rt *r) {
    u8 *dirty = &z_dirty[r - rt];
    glActiveTexture(GL_TEXTURE1);
    if (!*dirty && r->depth) { glBindTexture(GL_TEXTURE_2D, r->depth); glActiveTexture(GL_TEXTURE0); return; }
    *dirty = 0;
#ifdef __vita__
    glFlush();                                                          /* chiude la scena: la profondità va in memoria */
    if (!r->depth) { glGenTextures(1, &r->depth); glBindTexture(GL_TEXTURE_2D, r->depth); vglTexImageDepthBuffer(GL_TEXTURE_2D); }
    else glBindTexture(GL_TEXTURE_2D, r->depth);
#else
    if (!r->depth) glGenTextures(1, &r->depth);
    glBindTexture(GL_TEXTURE_2D, r->depth);
    glCopyTexImage2D(GL_TEXTURE_2D, 0, GL_DEPTH_COMPONENT24, 0, 0, r->dw, r->dh, 0);
    glTexParameteri(GL_TEXTURE_2D, GL_DEPTH_TEXTURE_MODE, GL_LUMINANCE);
#endif
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST); glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glActiveTexture(GL_TEXTURE0);
    g_gl.scenes++;
}
static void set_target(int n) {
    if (cur.rt == n) return;
#ifdef __vita__
    if (cur.rt >= 0) z_dirty[cur.rt] = 0;                              /* cambiare bersaglio chiude la scena */
#endif
    cur.rt = n;
    glBindFramebuffer(GL_FRAMEBUFFER, rt[n].fbo);
    glViewport(0, 0, rt[n].dw, rt[n].dh);
    cur.sc[0] = -1;
    g_gl.scenes++;
}
static void set_mode(u8 *have, int nearest, int wrap) {
    u8 m = (u8)(1 + nearest + 2 * wrap);
    if (*have == m) return;
    if (!*have || ((*have - 1) & 1) != nearest) { GLint f = nearest ? GL_NEAREST : GL_LINEAR; glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, f); glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, f); }
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, wrap & 1 ? GL_CLAMP_TO_EDGE : GL_REPEAT);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, wrap & 2 ? GL_CLAMP_TO_EDGE : GL_REPEAT);
    *have = m;
}
static void attributes(const u8 *base);
static void layout(int hw);
/* Prove del banco (gl_bench): 512 tutte le texture 8x8, 1024 niente mescolanze, 2048 niente prove dell'alfa, 4096 un quarto dei pixel, 8192 niente
 * strisce della GPU, 16384 solo quelle, 32768 un solo indice su sei. */
static GLuint tiny; static int bench_rt;
static int skipped(const PkCmd *c) {
    return (g_gl_test & 1024 && c->d.blend) || (g_gl_test & 2048 && c->d.atest) || (g_gl_test & 8192 && c->d.hw) || (g_gl_test & 16384 && !c->d.hw)
        || (g_gl_test & 1 << 17 && c->d.hw == ZK_LINE) || (g_gl_test & 1 << 18 && c->d.blend && c->d.atest) || (g_gl_test & 1 << 19 && c->d.blend && !c->d.atest) || (g_gl_test & 1 << 20 && c->d.atest)
        || (g_gl_test & 1 << 21 && c->d.hw == ZK_RIGID) || (g_gl_test & 1 << 22 && (c->d.hw == ZK_TOON || c->d.hw == ZK_SKIN)) || (g_gl_test & 1 << 23 && c->d.rt != bench_rt);
}
/* ---- quanto si vede? ----
 * La GPU conta i pixel di un riquadro che passano la prova di profondità; la risposta si guarda una o due immagini dopo, senza aspettarla. */
enum { PROBES = 4 };
static struct { GLuint q; u32 area, busy, seq; } probes[PROBES];
static u32 probe_in, probe_seq;
static u32 covered(u32 a, u32 b, u32 to, u32 of) { return (2 * b * to + of - 1) / (2 * of) - (2 * a * to + of - 1) / (2 * of); }      /* pixel col centro fra a e b */
static int probe_begin(u32 area) {
    probe_seq++;
    if (!probes[0].q) for (int k = 0; k < PROBES; k++) glGenQueries(1, &probes[k].q);
    for (u32 k = 0; k < PROBES; k++) {                                     /* dalla più vecchia */
        u32 j = (probe_in + k) % PROBES; GLuint ok = 0, n = 0;
        if (!probes[j].busy) continue;
        glGetQueryObjectuiv(probes[j].q, GL_QUERY_RESULT_AVAILABLE, &ok);
        if (!ok) continue;
        glGetQueryObjectuiv(probes[j].q, GL_QUERY_RESULT, &n);
        probes[j].busy = 0;
        g_probe = n >= probes[j].area ? 256 : n * 256 / probes[j].area;
        if (g_probe_log) rt_log("sonda %u: %u (letta alla %u)", probes[j].seq, g_probe, probe_seq);
    }
    if (probes[probe_in % PROBES].busy || !area) return 0;
    probes[probe_in % PROBES].area = area; probes[probe_in % PROBES].busy = 1; probes[probe_in % PROBES].seq = probe_seq;
    glBeginQuery(GL_SAMPLES_PASSED, probes[probe_in++ % PROBES].q);
    return 1;
}
#ifdef __vita__
enum { BONES_APART = 1 };
#else
enum { BONES_APART = 0 };
#endif
#ifdef __vita__
static GLuint pbo;                                                      /* le ossa del pacchetto */
#endif
static const HwParams *uni_; static const float (*bone_)[3][4];         /* le matrici in uso: quelle del pacchetto o le intermedie */
#ifndef __vita__
static u32 cover_[5][12][3], cover_top; static int cover_from, cover_n;            /* COPERTURA=N: dall'immagine N, una su quattro */ static PkCmd cover_c;
#endif
static void draw(const PkCmd *c) {
    Rt *r = &rt[c->d.rt];
    int kind = c->d.tex == TEX_NONE ? 0 : c->d.lut ? 2 : 1, sf = !kind ? SF_PLAIN : kind == 2 ? SF_LUT : c->d.flat ? SF_FLAT : c->d.over ? SF_OVER : c->d.pm ? SF_PM : SF_TEX;
    int fog = c->d.fog && foggy(c->d.hw, sf), n = ((c->d.hw * SURFACES + sf) * 3 + c->d.atest) * 2 + fog;
    Prog *g = &progs[c->d.hw][sf][c->d.atest][fog];
    if ((g_gl_test & 1) || ((g_gl_test & 4) && c->d.lut) || ((g_gl_test & 64) && r->w <= 128)) return;
    if (UNLIKELY(g_gl_test >> 9) && skipped(c)) return;
    int change = cur.rt != c->d.rt || c->d.lut;
    u64 t0 = change ? host_usec() : 0;
    set_target(c->d.rt);
    if (c->d.lut) { depth_texture(r); g_gl.us[2] += host_usec() - t0; t0 = host_usec(); }
    if (cur.prog != n) { glUseProgram(g->id); cur.prog = n; cur.uni = -1; if (!BONES_APART) cur.bone = -1; cur.sx = -1; cur.aref = -1; cur.k = -1; cur.tu = 1e9f; cur.fogcol = -1; }
    if (fog) { const u8 *q = c->d.fogcol; int v = q[0] | q[1] << 8 | q[2] << 16; if (cur.fogcol != v) { glUniform3f(g->fc, (float)q[0] / 255, (float)q[1] / 255, (float)q[2] / 255); cur.fogcol = v; } }
    float sx = 2.0f / (float)r->w, sy = 2.0f / (float)r->h, k = kind ? 1.9921875f : 1.0f;
    if (cur.sx != sx || cur.sy != sy || cur.su != c->d.su || cur.sv != c->d.sv) { glUniform4f(g->s, sx, sy, c->d.su, c->d.sv); cur.sx = sx; cur.sy = sy; cur.su = c->d.su; cur.sv = c->d.sv; }
    int from = c->d.hw ? 1 + c->d.bank + (boned(c->d.hw) ? 64 : 0) : 0;                              /* 0 vertici di rec.c, 1 strisce del pacchetto, poi i banchi dei modelli fermi */
    if (cur.hw != from) { cur.hw = from; layout(from); }
    if (cur.cull != c->d.cull) { cur.cull = c->d.cull; if (!cur.cull) glDisable(GL_CULL_FACE); else { glEnable(GL_CULL_FACE); glCullFace(cur.cull == 1 ? GL_FRONT : GL_BACK); } }
    if (c->d.hw && cur.uni != c->d.uni) { glUniform4fv(g->u, 14, uni_[c->d.uni].u[0]); cur.uni = c->d.uni; }
#ifdef __vita__                                                            /* le ossa stanno già dove la GPU le legge: cambia solo il puntatore. Fra le costanti, ogni altra che cambia le farebbe ricopiare tutte (3 KB) */
    if (boned(c->d.hw) && cur.bone != c->d.bone) { glBindBufferRange(GL_UNIFORM_BUFFER, 0, pbo, c->d.bone * 48, 64 * 48); cur.bone = c->d.bone; }
#else
    if (boned(c->d.hw) && (cur.bone != c->d.bone || cur.nbone < c->d.nbone)) { glUniform4fv(g->b, c->d.nbone * 3, bone_[c->d.bone][0]); cur.bone = c->d.bone; cur.nbone = c->d.nbone; }
#endif
    if (cur.k != k || cur.ou != c->d.ou || cur.ov != c->d.ov) { glUniform4f(g->k, k, 0, c->d.ou, c->d.ov); cur.k = k; cur.ou = c->d.ou; cur.ov = c->d.ov; }
    if (c->d.hw && (cur.tu != c->d.tu || cur.tv != c->d.tv || memcmp(cur.tint, c->d.tint, 4))) {
        const u8 *q = c->d.tint;
        float f = kind ? 1.9921875f / 128 : 1 / 128.0f;
        glUniform4f(g->m, c->d.tu, c->d.tv, 0, 0); glUniform4f(g->q, (float)q[0] * f, (float)q[1] * f, (float)q[2] * f, (float)q[3] / 16384);
        cur.tu = c->d.tu; cur.tv = c->d.tv; memcpy(cur.tint, q, 4);
    }
    if (c->d.atest) { float a = ((float)c->d.aref * 2.0f - 1.0f) / 255.0f; if (cur.aref != a) { glUniform1f(g->ar, a); cur.aref = a; } }
    if (kind) {
        u32 id = c->d.tex;
        if (id & TEX_RT) {
            Rt *q = &rt[id & 63];
            if (cur.texid != id) glBindTexture(GL_TEXTURE_2D, q->tex);
            set_mode(&q->mode, c->d.nearest, (id & 63) < RT_SLOTS ? 3 : c->d.wrap);      /* i fogli si ripetono, come sulla PS2 */
        } else {
            if (cur.texid != id) glBindTexture(GL_TEXTURE_2D, g_gl_test & 512 && !c->d.lut ? tiny : tex[id]);
            set_mode(&tex_mode[id], c->d.lut ? 1 : c->d.nearest, c->d.lut ? 3 : c->d.wrap);
        }
        cur.texid = id;
    }
    if (cur.blend != c->d.blend) {
        static const GLenum f[12][2] = { { GL_ONE, GL_ZERO }, { GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA }, { GL_SRC_ALPHA, GL_ONE }, { GL_SRC_ALPHA, GL_ONE }, { GL_DST_ALPHA, GL_ONE }, { GL_DST_ALPHA, GL_ONE_MINUS_DST_ALPHA },
            { GL_ONE, GL_ONE }, { GL_ONE_MINUS_SRC_ALPHA, GL_SRC_ALPHA }, { GL_ZERO, GL_ONE }, { GL_DST_ALPHA, GL_ONE_MINUS_DST_ALPHA }, { GL_ONE, GL_ONE_MINUS_SRC_ALPHA }, { GL_ONE, GL_ONE } };
        if (!c->d.blend) glDisable(GL_BLEND);
        else {
            if (cur.blend <= 0) glEnable(GL_BLEND);
            glBlendEquationSeparate(c->d.blend == BL_SUB || c->d.blend == BL_SUB_ONE ? GL_FUNC_REVERSE_SUBTRACT : GL_FUNC_ADD, c->d.blend == BL_DATE_A ? GL_MIN : GL_FUNC_ADD);
            glBlendFuncSeparate(f[c->d.blend][0], f[c->d.blend][1], c->d.blend == BL_DATE_B ? GL_ZERO : GL_ONE, c->d.blend == BL_DATE_A ? GL_ONE : GL_ZERO);
        }
        cur.blend = c->d.blend;
    }
    if (cur.cmask != c->d.cmask) { u8 m = c->d.cmask; glColorMask(m & 1, m >> 1 & 1, m >> 2 & 1, m >> 3 & 1); cur.cmask = m; }
    int zt = c->d.ztest, zw = c->d.zwrite;
    if (cur.zt != zt || cur.zw != zw) {
        static const GLenum f[3] = { GL_ALWAYS, GL_GEQUAL, GL_GREATER };
        if (zt == ZT_ALWAYS && !zw) glDisable(GL_DEPTH_TEST); else glEnable(GL_DEPTH_TEST);
        glDepthFunc(f[zt]); glDepthMask((GLboolean)zw);
        cur.zt = zt; cur.zw = zw;
    }
    #define EDGE(v, to, of) (int)((2 * (u32)(v) * (u32)(to) + (u32)(of) - 1) / (2 * (u32)(of)))      /* i pixel col centro dentro, come i triangoli: per eccesso avanzava una riga nera sotto i riquadri */
    const int x0 = EDGE(c->d.sc[0], r->dw, r->w), y0 = EDGE(c->d.sc[1], r->dh, r->h), x1 = EDGE(c->d.sc[2], r->dw, r->w), y1 = EDGE(c->d.sc[3], r->dh, r->h);
#undef EDGE
    if (cur.sc[0] != x0 || cur.sc[1] != y0 || cur.sc[2] != x1 || cur.sc[3] != y1) { glScissor(x0, y0, x1 - x0, y1 - y0); cur.sc[0] = x0; cur.sc[1] = y0; cur.sc[2] = x1; cur.sc[3] = y1; }
    if (g_gl_test & 32) glScissor(0, 0, r->dw, r->dh);
    if (UNLIKELY(g_gl_test & 1 << 16)) glViewport(0, 0, 32, 32);
    if (g_gl_test & 4096) { glViewport(0, 0, r->dw / 2, r->dh / 2); glScissor(x0 / 2, y0 / 2, (x1 - x0) / 2, (y1 - y0) / 2); }
    if ((g_gl_test & 2) && !c->d.hw) {                                                /* vertici sciolti, dalla memoria: come prima degli indici */
        static PkVertex loose[65535];
        u32 m = c->d.count < 65535 ? c->d.count : 65535;
        for (u32 k = 0; k < m; k++) loose[k] = now->vert[now->index[c->d.first + k]];
        glBindBuffer(GL_ARRAY_BUFFER, 0);
        attributes((const u8 *)loose);
        glDrawArrays(GL_TRIANGLES, 0, (GLsizei)m);
        g_gl.draws++;
        return;
    }
    if (UNLIKELY(c->d.probe) && !probe_begin(covered(c->d.sc[0], c->d.sc[2], r->dw, r->w) * covered(c->d.sc[1], c->d.sc[3], r->dh, r->h))) return;
    z_dirty[c->d.rt] |= c->d.zwrite;
#ifndef __vita__
    static GLuint cq; const int cover = cover_from && cover_n >= cover_from && cover_n % 4 == 0; if (cover && !cq) glGenQueries(1, &cq);      /* prove: quanti pixel riempie ogni disegno */
    if (cover && !c->d.probe) glBeginQuery(GL_SAMPLES_PASSED, cq);
#endif
    glDrawElements(GL_TRIANGLES, (GLsizei)(g_gl_test & 32768 ? c->d.count / 18 * 3 : c->d.count), GL_UNSIGNED_SHORT, (const void *)(uintptr_t)(c->d.first * sizeof(u16)));
#ifndef __vita__
    if (cover && !c->d.probe) { GLuint n_; glEndQuery(GL_SAMPLES_PASSED); glGetQueryObjectuiv(cq, GL_QUERY_RESULT, &n_); cover_[c->d.hw][c->d.blend][c->d.atest] += n_; u32 bk_ = 0; if (n_ > 260000 && c->d.blend > 1 && !c->d.hw) for (u32 t_ = 0; t_ + 3 <= c->d.count; t_ += 3) { int z_ = 1; for (u32 q_ = 0; q_ < 3; q_++) { const u8 *v_ = now->vert[now->index[c->d.first + t_ + q_]].c; if (v_[0] | v_[1] | v_[2]) z_ = 0; } bk_ += (u32)z_; }
        if (n_ > 260000 && c->d.blend > 1) printf("NERI %u di %u\n", bk_, c->d.count / 3);
        if (n_ > 260000 && c->d.blend > 1) printf("GRANDE %d disegno %d hw%d bl%d tex%x zt%d zw%d nebbia%d flat%d over%d pm%d nearest%d wrap%d k%u indici %u schermi %.2f primo %u sc %d,%d,%d,%d tinta %u,%u,%u,%u\n", cover_n, (int)(c - now->cmd), c->d.hw, c->d.blend, c->d.tex, c->d.ztest, c->d.zwrite, c->d.fog, c->d.flat, c->d.over, c->d.pm, c->d.nearest, c->d.wrap, c->d.bank, c->d.count, n_ / 522240.0, c->d.first, c->d.sc[0], c->d.sc[1], c->d.sc[2], c->d.sc[3], c->d.tint[0], c->d.tint[1], c->d.tint[2], c->d.tint[3]); if (n_ > cover_top) { cover_top = n_; cover_c = *c; } }
#endif
    if (UNLIKELY(c->d.probe)) glEndQuery(GL_SAMPLES_PASSED);
    if (change) g_gl.us[1] += host_usec() - t0;
    g_gl.draws++;
}
static void attributes(const u8 *base) {
    glVertexAttribPointer(0, 4, GL_FLOAT, GL_FALSE, sizeof(PkVertex), base);
    glVertexAttribPointer(1, 3, GL_FLOAT, GL_FALSE, sizeof(PkVertex), base + 16);
    glVertexAttribPointer(2, 4, GL_UNSIGNED_BYTE, GL_TRUE, sizeof(PkVertex), base + 28);
}
static GLuint zbo, zib, zvb; static int direct_;                                  /* i vertici del pacchetto sono già nella memoria della GPU */
static GLuint loose_;                                                    /* il buffer dei vertici di rec.c */
static int slot_;                                                      /* quale terna di buffer usa il pacchetto */
static GLuint bbo[LOT_BANKS]; static u32 bank_ver[LOT_BANKS];
static void bind_bank(u32 k) {
    if (!bbo[k]) glGenBuffers(1, &bbo[k]);
    glBindBuffer(GL_ARRAY_BUFFER, bbo[k]);
#ifdef __vita__
    if (!bank_ver[k]) { bank_ver[k] = 1; vglBufferData(GL_ARRAY_BUFFER, lots_bank(k)); }
#else
    u32 ver = atomic_load(&g_bank_ver[k]);                             /* qui la GPU non legge la memoria del programma: si ricopia tutto */
    if (bank_ver[k] != ver) { bank_ver[k] = ver; glBufferData(GL_ARRAY_BUFFER, BANK_VERTS * sizeof(HwVertex), lots_bank(k), GL_STREAM_DRAW); }
#endif
}
static GLuint sbo[LOT_BANKS]; static u32 skin_ver[LOT_BANKS];
static void bind_skin(u32 k) {
    if (!sbo[k]) glGenBuffers(1, &sbo[k]);
    glBindBuffer(GL_ARRAY_BUFFER, sbo[k]);
#ifdef __vita__
    if (!skin_ver[k]) { skin_ver[k] = 1; vglBufferData(GL_ARRAY_BUFFER, lots_skin(k)); }
#else
    u32 ver = atomic_load(&g_bank_ver[k]);
    if (skin_ver[k] != ver) { skin_ver[k] = ver; glBufferData(GL_ARRAY_BUFFER, BANK_VERTS * sizeof(HwSkin), lots_skin(k), GL_STREAM_DRAW); }
#endif
    glVertexAttribPointer(3, 4, GL_UNSIGNED_BYTE, GL_FALSE, sizeof(HwSkin), NULL);
}
static void layout(int hw) {
    static int skinned;
    if (skinned != hw >> 6) { skinned = hw >> 6; if (skinned) glEnableVertexAttribArray(3); else glDisableVertexAttribArray(3); }
    if (skinned) { hw &= 63; bind_skin((u32)hw - 2); }
    if (hw > 1) bind_bank((u32)hw - 2); else glBindBuffer(GL_ARRAY_BUFFER, hw ? direct_ ? zbo : hbo[slot_] : loose_);
    if (!hw) { attributes(NULL); return; }
    glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, sizeof(HwVertex), NULL);
    glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, sizeof(HwVertex), (const void *)12);
    glVertexAttribPointer(2, 4, GL_UNSIGNED_BYTE, GL_TRUE, sizeof(HwVertex), (const void *)20);
}
void gl_init(void) {
    make_programs();
    glGenBuffers(3, vbo); glGenBuffers(3, ibo); glGenBuffers(3, hbo); glGenBuffers(1, &zbo); glGenBuffers(1, &zib); glGenBuffers(1, &zvb);
    for (GLuint k = 0; k < 3; k++) glEnableVertexAttribArray(k);
    glDisable(GL_CULL_FACE); glEnable(GL_SCISSOR_TEST);
#ifdef __vita__
    glDepthRangef(-1.0f, 1.0f);                                        /* la profondità è z/w, senza il giro 2z-1 che ne perde bit */
#endif
    forget();
}
void *gl_alloc(u32 size) {
#ifdef __vita__
    return vglAlloc(size, VGL_MEM_RAM);
#else
    (void)size;
    return NULL;
#endif
}
void *gl_alloc_still(u32 size) {                                         /* scritta una volta e letta sempre: la memoria della scheda */
#ifdef __vita__
    return vglAlloc(size, VGL_MEM_VRAM);
#else
    return malloc(size);
#endif
}
static int benching;
/* Un pacchetto si carica una volta e si può disegnare più volte: con le matrici di un istante intermedio, poi con le sue. */
static void gl_load(const Packet *p, int textures) {
    now = p; uni_ = p->uni; bone_ = (const float (*)[3][4])p->bone;
    u64 t0 = host_usec();
    glBindBuffer(GL_ARRAY_BUFFER, vbo[vbo_at]); glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, ibo[vbo_at]);
    slot_ = vbo_at;
    vbo_at = (vbo_at + 1) % 3;
#ifdef __vita__
    if (!pbo) glGenBuffers(1, &pbo);
    if (!p->gv) rt_fatal(NULL, "ossa fuori dalla memoria della GPU");
    glBindBuffer(GL_UNIFORM_BUFFER, pbo); vglBufferData(GL_UNIFORM_BUFFER, p->bone);
#endif
    cur.uni = -1; cur.bone = -1; cur.hw = -1;
    g_at[0]++; g_at[1] = 0; g_at[2] = 100; g_at[3] = p->ncmd; g_at[6] = p->nvert; g_at[7] = p->nindex;
    loose_ = vbo[slot_];
    int ready = 0;                                                     /* 1 indici, 2 vertici già dove la GPU li legge */
#ifdef __vita__
    if (p->gv) {
        ready = 1; glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, zib); vglBufferData(GL_ELEMENT_ARRAY_BUFFER, p->index);
        if (p->nvert <= PK_GV) { ready = 3; memcpy(p->gv, p->vert, p->nvert * sizeof(PkVertex)); glBindBuffer(GL_ARRAY_BUFFER, zvb); vglBufferData(GL_ARRAY_BUFFER, p->gv); loose_ = zvb; }
    }
#endif
    if (p->nvert && !(ready & 2)) glBufferData(GL_ARRAY_BUFFER, (GLsizeiptr)(p->nvert * sizeof(PkVertex)), p->vert, GL_STREAM_DRAW);
    if (p->nindex && !(ready & 1)) glBufferData(GL_ELEMENT_ARRAY_BUFFER, (GLsizeiptr)(p->nindex * sizeof(u16)), p->index, GL_STREAM_DRAW);
    direct_ = 0;
#ifdef __vita__
    if (p->nhv && !(g_gl_test & 128)) { direct_ = 1; glBindBuffer(GL_ARRAY_BUFFER, zbo); vglBufferData(GL_ARRAY_BUFFER, p->hv); }
#endif
    if (p->nhv && !direct_) { glBindBuffer(GL_ARRAY_BUFFER, hbo[slot_]); glBufferData(GL_ARRAY_BUFFER, (GLsizeiptr)(p->nhv * sizeof(HwVertex)), p->hv, GL_STREAM_DRAW); }
    g_gl.us[3] += host_usec() - t0;
    /* Sulla GPU a tasselli ogni uscita dalla scena principale ne salva e ricarica tutto lo schermo: le composizioni vanno prima.
     * Le texture non cambiano posto nello stesso pacchetto, quindi si possono caricare tutte subito. */
    if (textures) make_cells(p);
    for (u32 k = 0; textures && k < p->ncmd; k++) {
        const PkCmd *c = &p->cmd[k];
        if (c->op == OP_TEXTURE) make_texture(c, p->texel);
    }
}
/* L'ordine dei disegni. La GPU a tasselli scarta da sola i pixel opachi coperti, ma non quelli ritagliati o mescolati: fra due barriere vanno prima gli
 * opachi (raggruppati per stato, così se ne cambia meno), poi i ritagliati, poi il resto com'era. Barriera: ciò che non guarda la profondità, che legge
 * l'alfa già scritta, che cambia bersaglio o ritaglio. */
static int light_;                                                       /* la profondità di questa immagine non serve a nessuno (depth_mode) */
static u16 order[PK_CMDS];
static int stays(const PkCmd *c) {
    return c->op != OP_DRAW || !c->d.hw || c->d.ztest == ZT_ALWAYS || c->d.probe || c->d.lut || c->d.blend == BL_ADD_DST || c->d.blend == BL_MIX_DST || c->d.blend == BL_DATE_A || c->d.blend == BL_DATE_B || (c->d.tex != TEX_NONE && c->d.tex & TEX_RT);
}
static u64 looks(const PkCmd *c) { return (u64)c->d.uni << 48 | (u64)(c->d.hw & 7) << 45 | (u64)(c->d.bank & 31) << 40 | (u64)c->d.tex << 24 | (u64)(c->d.cull & 3) << 22 | (u64)(c->d.fog & 1) << 21 | (u64)(c->d.flat & 1) << 20 | (u64)(c->d.wrap & 15) << 16 | c->d.bone; }
static u32 arrange(const Packet *p) {
    static u16 a[3][PK_CMDS], next[PK_CMDS]; static struct { u64 key; u16 first, last; } g[PK_CMDS];
    u32 n = 0, m[3] = { 0 }, ng = 0; const PkCmd *f = NULL;
    for (u32 k = 0; k <= p->ncmd; k++) {
        const PkCmd *const c = k < p->ncmd ? &p->cmd[k] : NULL;
        if (c && c->op == OP_DRAW && c->early) continue;
        const int bar = !c || stays(c) || (f && (c->d.rt != f->d.rt || c->d.cmask != f->d.cmask || memcmp(c->d.sc, f->d.sc, sizeof c->d.sc)));
        if (bar) {
            for (u32 j = 0; j < ng; j++) for (u32 q = g[j].first; q != 0xffff; q = next[q]) order[n++] = (u16)q;
            for (int j = 1; j < 3; j++) { memcpy(order + n, a[j], m[j] * 2); n += m[j]; m[j] = 0; }
            ng = 0; f = NULL;
            if (!c) break;
            if (stays(c)) { order[n++] = (u16)k; continue; }
        }
        f = c;
        const int kind = c->d.blend || !c->d.zwrite || c->d.atest == AT_LT ? 2 : c->d.atest ? 1 : 0;
        if (kind) { a[kind][m[kind]++] = (u16)k; continue; }
        const u64 key = looks(c); u32 j = ng;
        while (j-- > 0 && g[j].key != key) { }
        next[k] = 0xffff;
        if (j == ~0u) { g[ng].key = key; g[ng].first = g[ng].last = (u16)k; ng++; } else { next[g[j].last] = (u16)k; g[j].last = (u16)k; }
    }
    return n;
}
int g_no_order;
/* Raggi e aloni dei colpi sfumano a zero ma il gioco continua a disegnarli: fino a dieci schermi di nero sommato in un'immagine. Non cambiano il colore;
 * cambierebbero l'alfa, quindi si saltano solo se in questa immagine nessuno la rilegge. */
static int alpha_read_; int g_no_black;
static void alpha_mode(const Packet *const *p, u32 n) {
    alpha_read_ = g_no_black || !p[n - 1]->end || (g_gl_test & 1 << 28) != 0;
    for (u32 j = 0; j < n && !alpha_read_; j++) for (u32 k = 0; k < p[j]->ncmd; k++) {
        const PkCmd *const c = &p[j]->cmd[k];
        if (c->op == OP_DRAW && (c->d.probe || c->d.blend == BL_ADD_DST || c->d.blend == BL_MIX_DST || c->d.blend == BL_DATE_A || c->d.blend == BL_DATE_B || (c->d.tex != TEX_NONE && c->d.tex & TEX_RT))) { alpha_read_ = 1; break; }
    }
}
static int all_black(const Packet *p, const PkCmd *c) {
    if (alpha_read_ || (c->d.blend != BL_ONE && c->d.blend != BL_ADD && c->d.blend != BL_SUB && c->d.blend != BL_SUB_ONE) || c->d.zwrite || c->d.fog || c->d.probe) return 0;
    if (c->d.hw) return !(c->d.tint[0] | c->d.tint[1] | c->d.tint[2]);
    if (c->d.count > 3000) return 0;
    const u16 *const e = p->index + c->d.first;
    for (u32 k = 0; k < c->d.count; k++) { const u8 *const v = p->vert[e[k]].c; if (v[0] | v[1] | v[2]) return 0; }
    return 1;
}
/* Il gioco chiude ogni immagine con un velo a schermo intero, per le dissolvenze: quasi sempre è del tutto trasparente. */
static int no_veil(const Packet *p, u32 k) {
    const PkCmd *const c = &p->cmd[k];
    if (c->d.hw || c->d.blend != BL_MIX || c->d.tex != TEX_NONE || c->d.atest || c->d.count != 6 || k + 1 >= p->ncmd || p->cmd[k + 1].op != OP_FRAME || !light_ || g_gl_test & 1 << 26) return 0;
    for (u32 q = 0; q < 6; q++) if (p->vert[p->index[c->d.first + q]].c[3]) return 0;
    return 1;
}
#ifndef __vita__
static void cover_out(void) {
    u32 all = 0; char b[800]; int k = 0;
    for (int h = 0; h < 5; h++) for (int l = 0; l < 12; l++) for (int a = 0; a < 3; a++) if (cover_[h][l][a]) { all += cover_[h][l][a]; if (cover_[h][l][a] > 5000 && k < 700) k += snprintf(b + k, sizeof b - (size_t)k, " | h%d b%d a%d %.2f", h, l, a, cover_[h][l][a] / 522240.0); }
    b[k] = 0; printf("COPERTURA %d schermi %.2f%s | grande h%d b%d a%d tex%x %.2f\n", cover_n, all / 522240.0, b, cover_c.d.hw, cover_c.d.blend, cover_c.d.atest, cover_c.d.tex, cover_top / 522240.0);
    memset(cover_, 0, sizeof cover_); cover_top = 0;
}
#endif
static void gl_pass(const Packet *p, int again) {
    if (again) { cur.uni = -1; cur.bone = -1; cur.hw = -1; }              /* i buffer sono quelli, le matrici no */
    for (u32 k = 0; k < p->ncmd; k++) {
        const PkCmd *c = &p->cmd[k];
        if (c->early && c->op != OP_TEXTURE) { if (c->op == OP_TARGET) { if (!again) make_target(c); } else draw(c); }
    }
    const int sorted = !g_no_order && p->ncmd <= PK_CMDS; const u32 n = sorted ? arrange(p) : p->ncmd;
    for (u32 q = 0; q < n; q++) {
        const u32 k = sorted ? order[q] : q;
        const PkCmd *c = &p->cmd[k];
        g_at[1] = k; g_at[2] = c->op;
        switch (c->op) {
        case OP_DRAW: if (!c->early && !(again && c->d.probe) && !no_veil(p, k) && !all_black(p, c)) draw(c); break;
        case OP_TEXTURE: break;
        case OP_TARGET: if (!c->early && !again) make_target(c); break;
        default: if (benching) break; { u64 t = host_usec(); gl_present(c->f.rt); g_gl.us[0] += host_usec() - t; }
        }
    }
    { static int nf; static u32 dr, ix, tri[6]; static int on = -1; if (on < 0) on = getenv("CONTI") != NULL;                 /* una riga a immagine: disegni e triangoli per tipo */
      if (on) { for (u32 k = 0; k < p->ncmd; k++) if (p->cmd[k].op == OP_DRAW) { dr++; ix += p->cmd[k].d.count; tri[p->cmd[k].d.hw] += p->cmd[k].d.count / 3; }
        if (p->end) { printf("CONTI %d disegni %u indici %u | cpu %u sagome %u rigidi %u fumetto %u scheletro %u\n", nf++, dr, ix, tri[0], tri[1], tri[2], tri[3], tri[4]); dr = ix = 0; memset(tri, 0, sizeof tri); } } }
    { static int nf; char *e = getenv("CMDS"); int at = nf; nf += (int)p->end; if (e && at == atoi(e)) for (u32 k = 0; k < p->ncmd; k++) { const PkCmd *c = &p->cmd[k]; if (c->op == OP_DRAW) printf("%u rt%d%s tex%x lut%d bl%d at%d zt%d zw%d cm%d hw%d u%u b%u c%u k%u sc %d,%d,%d,%d n%u\n", k, c->d.rt, c->early ? "E" : "", c->d.tex, c->d.lut, c->d.blend, c->d.atest, c->d.ztest, c->d.zwrite, c->d.cmask, c->d.hw, c->d.uni, c->d.bone, c->d.cull, c->d.bank, c->d.sc[0], c->d.sc[1], c->d.sc[2], c->d.sc[3], c->d.count); else printf("%u op%d\n", k, c->op); } }
    g_at[2] = 200;
}
/* La profondità serve in memoria solo se qualcuno la rilegge (LUT) o se si torna su un bersaglio già lasciato. Di solito no: la prima cosa disegnata la
 * riscrive tutta e alla fine dell'immagine non la guarda più nessuno. Caricarla e salvarla costa 4 MB di traffico a immagine. */
static void depth_mode(const Packet *const *p, u32 n) {
#ifdef __vita__
    static u8 kept[RT_SLOTS + POOL]; static u32 when;                  /* 0: come l'ha creato make_target; 1: non si salva */
    int left[RT_SLOTS + POOL] = { 0 }, first = -1, last = -1, keep = !p[n - 1]->end || g_gl_test & 1 << 27;
    for (u32 j = 0; j < n && !keep; j++) for (u32 k = 0; k < p[j]->ncmd && !keep; k++) {
        const PkCmd *const c = &p[j]->cmd[k];
        if (c->op == OP_TARGET) { kept[c->r.rt] = 0; continue; }
        if (c->op != OP_DRAW || c->early) continue;
        const Rt *const r = &rt[c->d.rt];
        if (c->d.lut || c->d.probe) keep = 1;
        if (c->d.rt == last) continue;
        if (last >= 0) left[last] = 1;
        last = c->d.rt;
        if (left[last]) keep = 1;
        if (!r->deep) continue;
        const PkVertex *const v = c->d.hw ? NULL : &p[j]->vert[p[j]->index[c->d.first]], *const w = c->d.hw ? NULL : &p[j]->vert[p[j]->index[c->d.first + c->d.count - 1]];
        if (first >= 0 || !v || c->d.ztest != ZT_ALWAYS || !c->d.zwrite || c->d.atest || c->d.count != 6 || c->d.sc[0] || c->d.sc[1] || c->d.sc[2] < r->w || c->d.sc[3] < r->h) { keep = 1; break; }
        float x0 = v->x, x1 = v->x, y0 = v->y, y1 = v->y; (void)w;
        for (u32 q = 1; q < 6; q++) { const PkVertex *const e = &p[j]->vert[p[j]->index[c->d.first + q]]; if (e->x < x0) x0 = e->x; if (e->x > x1) x1 = e->x; if (e->y < y0) y0 = e->y; if (e->y > y1) y1 = e->y; }
        if (x0 > 0 || y0 > 0 || x1 < r->w || y1 < r->h) keep = 1;
        first = c->d.rt;
    }
    when = keep ? 0 : when + 1;
    for (int k = 0; k < RT_SLOTS; k++) { const u8 want = first == k && when > 30; if (rt[k].fbo && rt[k].deep && kept[k] != want) { vglSetFramebufferStoreLoadMode(rt[k].fbo, !want, !want); kept[k] = want; } }
    light_ = when > 30; g_gl.light += (u32)light_;
#else
    (void)p; (void)n;
#endif
}
int g_smooth, g_smooth_steps = 2;
static SmoothBase base[8];
/* Tutta la scena una volta. first: la prima, che porta anche le texture e i bersagli. */
static void gl_scene(const Packet *const *p, u32 n, const SmoothPose *o, int first) {
    for (u32 k = 0; k < n; k++) {
        if (first || n > 1) gl_load(p[k], first);
        uni_ = o ? o->uni + base[k].uni : p[k]->uni; bone_ = o ? o->bone + base[k].bone : (const float (*)[3][4])p[k]->bone;
        gl_pass(p[k], !first);
#ifndef __vita__
        { static int on; if (!on++ && getenv("COPERTURA")) cover_from = atoi(getenv("COPERTURA")); if (p[k]->end) { if (cover_from && cover_n >= cover_from && cover_n % 4 == 0) cover_out(); cover_n++; } }
#endif
    }
}
/* I pacchetti di una scena: di solito uno. Se l'ultimo non la chiude (sono finiti i posti) si disegna quel che c'è. */
void gl_run(const Packet *const *p, u32 n) {
    static int whole = 1;                                              /* il primo pacchetto comincia una scena */
    const int end = (int)p[n - 1]->end;
    int first = 1;
    depth_mode(p, n); alpha_mode(p, n);
    if (g_smooth && whole && end) {
        SmoothPose o;
        if (g_smooth == 1) { gl_scene(p, n, NULL, 1); first = 0; }       /* prova: due volte la stessa */
        else {
            smooth_begin();
            for (u32 k = 0; k < n; k++) smooth_add(p[k], &base[k]);
            if (g_smooth == 4) {                                        /* prova: una scena sì e una no non si guarda e si ricava dalle vicine (glplay SERIE) */
                static u32 turn;
                const int skip = ++turn & 1, ok = !skip && smooth_pose(.5f, &o);
                gl_scene(p, n, ok ? &o : NULL, 1);
                if (!skip) smooth_end();
                return;
            }
            for (int k = 1; k < g_smooth_steps && smooth_pose((float)k / (float)g_smooth_steps, &o); k++) { gl_scene(p, n, &o, first); first = 0; }
            smooth_end();
        }
    } else if (g_smooth > 1) smooth_cut();
    if (g_smooth != 3 || first) gl_scene(p, n, NULL, first);            /* 3: per le prove, resta la foto dell'immagine intermedia */
    whole = end;
}
/* Mostra un bersaglio a schermo intero. */
static void screen_quad(GLuint t, int x, int y, int w, int h) {
    static const PkVertex q[3] = { { 0, 0, 0, 1, 0, 1, 1, { 255, 255, 255, 255 } }, { 4, 0, 0, 1, 2, 1, 1, { 255, 255, 255, 255 } }, { 0, 4, 0, 1, 0, -1, 1, { 255, 255, 255, 255 } } };
    glViewport(x, y, w, h); glScissor(x, y, w, h);
    glDisable(GL_CULL_FACE); glDisable(GL_BLEND); glDisable(GL_DEPTH_TEST); glColorMask(1, 1, 1, 1); glDepthMask(0);
    glUseProgram(progs[0][SF_TEX][0][0].id);
    glUniform4f(progs[0][SF_TEX][0][0].s, 1, 1, 0, 0); glUniform4f(progs[0][SF_TEX][0][0].k, 1, 0, 0, 0);
    glActiveTexture(GL_TEXTURE0); glBindTexture(GL_TEXTURE_2D, t);
    glBindBuffer(GL_ARRAY_BUFFER, 0);
    attributes((const u8 *)q);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    forget();
}
/* Il pannello EXTRA, sopra l'immagine finita. */
static void panel(void) {
    static GLuint t; static u32 was;
    const u32 ver = atomic_load(&g_panel_ver);
    if (!ver) return;
    glActiveTexture(GL_TEXTURE0);
    if (!t) { glGenTextures(1, &t); was = 0; }
    glBindTexture(GL_TEXTURE_2D, t);
    if (was != ver) {
        was = ver; glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, PANEL_W, PANEL_H, 0, GL_RGBA, GL_UNSIGNED_BYTE, panel_image(ver));
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST); glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE); glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    }
    screen_quad(t, (SCREEN_W - PANEL_W) / 2, (SCREEN_H - PANEL_H) / 2, PANEL_W, PANEL_H);
}
void gl_blit(int n) {
    glActiveTexture(GL_TEXTURE0); glBindTexture(GL_TEXTURE_2D, rt[n].tex);
    set_mode(&rt[n].mode, 0, 3);
    screen_quad(rt[n].tex, 0, 0, SCREEN_W, SCREEN_H);
    panel();
}
/* Un filmato, largo quanto lo schermo: sono 640x352 a pixel quadrati (lo dice il logo di Alchemy, che è regolare). 0 = ancora niente, nero. */
void gl_film(unsigned t) {
    enum { H = SCREEN_W * 352 / 640 };
    glDisable(GL_SCISSOR_TEST); glColorMask(1, 1, 1, 1); glClearColor(0, 0, 0, 1); glClear(GL_COLOR_BUFFER_BIT); glEnable(GL_SCISSOR_TEST);
    if (t) screen_quad(t, 0, (SCREEN_H - H) / 2, SCREEN_W, H); else forget();
    panel();
}
/* Il banco: lo stesso pacchetto ridisegnato più volte cambiando una cosa alla volta, aspettando ogni volta la GPU. */
void gl_bench(const Packet *p) {
    static const struct { u32 test; const char *what; } T[] = { { 0, "tutto" }, { 1, "niente" }, { 1 << 16, "in 32x32 pixel" }, { 512, "texture 8x8" }, { 1024, "senza mescolanze" }, { 2048, "senza prove alfa" },
        { 8192, "senza strisce" }, { 16384, "solo strisce" }, { 1 << 17, "senza sagome" }, { 1 << 18, "senza mescolanza+prova" }, { 1 << 19, "senza mescolanza sola" }, { 1024 | 2048, "solo opachi" }, { 1 << 21, "senza oggetti rigidi" },
        { 1 << 22, "senza personaggi" }, { 1 << 23, "solo bersaglio grande" }, { 1 << 24, "precisione piena" }, { 1 << 25, "ordine del gioco" }, { 1 << 26, "col velo trasparente" }, { 0, "tutto" }, { 1 << 27, "profondità salvata" }, { 1 << 28, "col nero sommato" } };
    { u32 most = 0; for (u32 k = 0, n[RT_SLOTS + POOL] = { 0 }; k < p->ncmd; k++) if (p->cmd[k].op == OP_DRAW && ++n[p->cmd[k].d.rt] > most) { most = n[p->cmd[k].d.rt]; bench_rt = p->cmd[k].d.rt; } }
    static u8 white[256];
    u32 old = g_gl_test;
#ifdef __vita__
    full_ = 1; make_programs(); full_ = 0;
#endif
    memset(white, 200, sizeof white);
    glGenTextures(1, &tiny); glActiveTexture(GL_TEXTURE0); glBindTexture(GL_TEXTURE_2D, tiny);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 8, 8, 0, GL_RGBA, GL_UNSIGNED_BYTE, white);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR); glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    forget();
    benching = 1;
    rt_log("BANCO: %u comandi, %u indici, %u vertici di rec, %u strisce", p->ncmd, p->nindex, p->nvert, p->nhv);
    for (u32 k = 0; k < sizeof T / sizeof *T; k++) {
        u64 cpu = 0, all = 0;
        for (int j = 0; j < 9; j++) {
            g_gl_test = old | T[k].test | 16;
            { const int o = g_no_order; full_ = g_gl_test >> 24 & 1; g_no_order = o | (int)(g_gl_test >> 25 & 1);
            u64 t0 = host_usec();
            forget(); gl_run(&p, 1); glFlush();
            u64 t1 = host_usec();
            glFinish();
            if (j >= 4) { cpu += t1 - t0; all += host_usec() - t0; }
            full_ = 0; g_no_order = o; }
        }
        rt_log("BANCO %-24s CPU %u.%02u ms, in tutto %u.%02u ms", T[k].what, (u32)(cpu / 5000), (u32)(cpu / 50 % 100), (u32)(all / 5000), (u32)(all / 50 % 100));
    }
    { u32 n[6][2] = { { 0 } }, bl[12][3] = { { 0 } }; for (u32 k = 0; k < p->ncmd; k++) if (p->cmd[k].op == OP_DRAW) { const PkCmd *c = &p->cmd[k]; n[c->d.hw][0]++; n[c->d.hw][1] += c->d.count / 3; bl[c->d.blend][c->d.atest]++; }
      rt_log("BANCO disegni/triangoli: cpu %u/%u sagome %u/%u rigidi %u/%u fumetto %u/%u scheletro %u/%u", n[0][0], n[0][1], n[1][0], n[1][1], n[2][0], n[2][1], n[3][0], n[3][1], n[4][0], n[4][1]);
      for (u32 k = 0; k < p->ncmd; k++) if (p->cmd[k].op == OP_DRAW && !p->cmd[k].d.hw) { const PkCmd *c = &p->cmd[k]; const PkVertex *v = &p->vert[p->index[c->d.first]]; rt_log("BANCO %u: tex %x mescolanza %d indici %u, primo vertice %d,%d alfa %d, leggera %u", k, c->d.tex, c->d.blend, c->d.count, (int)v->x, (int)v->y, v->c[3], g_gl.light); }
      for (int k = 0; k < 12; k++) if (bl[k][0] | bl[k][1] | bl[k][2]) rt_log("BANCO mescolanza %d: senza prova %u, >= %u, < %u", k, bl[k][0], bl[k][1], bl[k][2]); }
    g_gl_test = old; benching = 0; forget();
}
