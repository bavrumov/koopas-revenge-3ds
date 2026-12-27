/* flash.h: the Flash 6 subset A Koopa's Revenge needs — the movie's data as
 * tools/gen.py emits it, AVM1 values, display objects, and the VM the
 * recompiled scripts call into. */
#ifndef FLASH_H
#define FLASH_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* ------------------------------------------------------------------ movie data */

enum { CH_NONE, CH_SHAPE, CH_MORPH, CH_SPRITE, CH_BUTTON, CH_TEXT, CH_SOUND };

typedef struct { float a, b, c, d, tx, ty; } FlMatrix;        /* tx, ty in stage pixels */
typedef struct { int16_t mul[4], add[4]; } FlCxform;           /* Flash 8.8: 256 = 1.0 */
typedef struct { int32_t xmin, xmax, ymin, ymax; } FlRect;     /* twips */

enum { EV_LOAD = 1, EV_ENTERFRAME = 2, EV_ROLLOVER = 4, EV_UNLOAD = 8 };

typedef struct {
    uint16_t mask;     /* EV_* */
    uint16_t script;   /* index into g_scripts */
} FlEvent;

enum { OP_PLACE = 1, OP_MOVE = 2, OP_REMOVE = 3 };
enum { PF_CHAR = 1, PF_MATRIX = 2, PF_CXFORM = 4, PF_RATIO = 8, PF_NAME = 16, PF_CLIP = 32 };

typedef struct {
    uint8_t type, flags;
    uint16_t depth;
    uint16_t ch;        /* character id */
    uint16_t ratio;
    uint16_t clipdepth;
    uint16_t name;      /* string index, 0 = none */
    uint16_t matrix;    /* index into g_matrices */
    uint16_t cxform;    /* index into g_cxforms */
    uint16_t ev_first, ev_count;
} FlOp;

typedef struct {
    uint16_t sound;     /* character id */
    uint8_t stop, nomultiple;
    uint16_t loops;
} FlSoundStart;

typedef struct {
    uint32_t op_first;
    uint16_t op_count;
    uint16_t label;     /* string index, 0 = none */
    uint16_t act_first, act_count;   /* into g_frame_actions */
    uint16_t snd_first, snd_count;   /* into g_sound_starts */
} FlFrame;

typedef struct {
    uint32_t frame_first;
    uint16_t nframes;
} FlSprite;

typedef struct {
    uint8_t states;     /* 1 up, 2 over, 4 down, 8 hit */
    uint16_t ch, depth;
    uint16_t matrix, cxform;
} FlButtonRec;

typedef struct {
    uint16_t cond;      /* BUTTON_CONDS bits */
    uint16_t script;
} FlButtonAct;

typedef struct {
    uint16_t rec_first, rec_count;
    uint16_t act_first, act_count;
} FlButton;

enum { FONT_SANS, FONT_SERIF, FONT_MONO };
enum { TF_MULTILINE = 1, TF_WORDWRAP = 2, TF_HTML = 4, TF_BORDER = 8, TF_BOLD = 16 };

typedef struct {
    FlRect bounds;
    uint8_t font, flags, align;
    uint16_t height;    /* twips */
    uint32_t color;     /* 0xRRGGBBAA */
    int16_t leading;    /* twips */
    uint16_t var;       /* string index of the variable name, 0 = none */
    uint16_t text;      /* string index of the initial text (plain) */
} FlText;

typedef struct {
    uint16_t w, h;      /* pixels */
    float ox, oy;       /* shape-space position of pixel (0,0), stage pixels */
    float px;           /* stage pixels per image pixel */
    uint32_t off, len;  /* zlib data in shapes.pak */
    float in_l, in_t, in_r, in_b;     /* a tile draws only its inner part (pixels, fractional) */
} FlImage;

typedef struct {
    FlRect bounds;
    uint16_t img_first, img_count;   /* tiles */
} FlShape;

typedef struct {
    uint16_t ratio;
    uint16_t shape;     /* index into g_shapes (a rendered state) */
} FlMorphState;

typedef struct {
    FlRect bounds;
    uint16_t st_first, st_count;
} FlMorph;

typedef struct {
    uint32_t off, len;  /* in sounds.pak */
    uint32_t rate;
    uint32_t samples;
    uint8_t music;      /* 1: ogg vorbis stream; 0: PCM16 mono */
} FlSound;

typedef struct {
    uint8_t kind;
    uint16_t idx;       /* into the table of its kind */
} FlChar;

typedef struct {
    int16_t x, y, w, h;     /* atlas rect, pixels */
    int16_t left, top;      /* rect offset from the pen on the baseline */
    float adv;
} FlGlyph;

typedef struct {
    uint8_t face, bold;
    uint16_t px;            /* em size in screen pixels */
    uint16_t img;           /* atlas image */
    int16_t ascent, descent;
    uint16_t glyph_first;   /* glyphs for chars 32..126 then 160..255 */
} FlFont;

typedef struct Vm Vm;
typedef void (*FlScript)(Vm *);

extern const FlChar g_chars[];
extern const int g_nchars;
extern const FlMatrix g_matrices[];
extern const FlCxform g_cxforms[];
extern const FlEvent g_events[];
extern const FlOp g_ops[];
extern const FlFrame g_frames[];
extern const uint16_t g_frame_actions[];
extern const FlSoundStart g_sound_starts[];
extern const FlSprite g_sprites[];        /* [0] is the root timeline */
extern const FlButtonRec g_button_recs[];
extern const FlButtonAct g_button_acts[];
extern const FlButton g_buttons[];
extern const FlText g_texts[];
extern const FlImage g_images[];
extern const int g_nimages;
extern const FlShape g_shapes[];
extern const FlMorphState g_morph_states[];
extern const FlMorph g_morphs[];
extern const FlSound g_sounds[];
extern const FlFont g_fonts[];
extern const int g_nfonts;
extern const FlGlyph g_glyphs[];
extern const char *const g_strings[];
extern const int g_nstrings;
extern const FlScript g_scripts[];
extern const int g_nscripts;
extern const float g_stage_w, g_stage_h, g_fps;
extern const uint32_t g_bgcolor;

/* ------------------------------------------------------------------ values */

typedef struct Str {
    struct Str *next;   /* intern chain */
    struct Str *key;    /* lowercase twin: identifiers are case-insensitive in SWF 6 */
    uint32_t hash;
    uint32_t len;
    char s[];
} Str;

Str *str_intern(const char *s, size_t len);
Str *str_c(const char *s);
extern Str **g_str;     /* g_strings, interned */

typedef enum { V_UNDEF, V_NULL, V_BOOL, V_NUM, V_STR, V_OBJ, V_CLIP } VType;

typedef struct Obj Obj;
typedef struct Clip Clip;

typedef struct {
    uint8_t t;
    union {
        double n;
        bool b;
        Str *s;
        Obj *o;
        struct { uint16_t idx; uint16_t gen; } c;
    } u;
} Value;

static inline Value v_undef(void) { Value v; v.t = V_UNDEF; v.u.n = 0; return v; }
static inline Value v_num(double n) { Value v; v.t = V_NUM; v.u.n = n; return v; }
static inline Value v_bool(bool b) { Value v; v.t = V_BOOL; v.u.n = 0; v.u.b = b; return v; }
static inline Value v_str(Str *s) { Value v; v.t = V_STR; v.u.s = s; return v; }
Value v_clip(Clip *c);
Value v_obj(Obj *o);

double to_num(Value v);
Str *to_str(Value v);
bool to_bool(Value v);
Clip *to_clip(Value v);   /* NULL unless a live clip */
bool abstract_eq(Value a, Value b);
Value abstract_less(Value a, Value b);   /* bool or undefined */
Str *num_to_str(double n);

/* ------------------------------------------------------------------ objects */

typedef struct {
    Str *name;          /* original case */
    Value v;
} Prop;

typedef struct {
    Prop *p;
    int n, cap;
} Props;

Value *props_get(Props *ps, Str *name);
void props_set(Props *ps, Str *name, Value v);
void props_clear(Props *ps);

enum { OBJ_PLAIN, OBJ_KEY, OBJ_MOUSE, OBJ_SHAREDOBJECT_CLASS, OBJ_SHAREDOBJECT, OBJ_MATH };

struct Obj {
    uint8_t kind;
    Props props;
    Str *so_name;       /* OBJ_SHAREDOBJECT */
};

/* ------------------------------------------------------------------ display */

enum { DO_SPRITE, DO_SHAPE, DO_MORPH, DO_BUTTON, DO_TEXT };

struct Clip {
    uint8_t type;       /* DO_* */
    bool alive;
    uint16_t gen;       /* pool generation, for Value references */
    uint16_t idx;
    uint16_t ch;        /* character id (0 = root) */
    uint16_t depth;
    uint16_t clipdepth;
    uint16_t ratio;
    uint16_t place_frame;   /* the parent frame whose PlaceObject made it */
    Str *name;
    Clip *parent;
    Clip **kids;        /* sorted by depth */
    int nkids, capkids;
    FlMatrix m;
    FlCxform cx;
    bool visible;
    bool script_moved;  /* _x etc. set by a script: the timeline no longer moves it */
    double xscale, yscale, rotation;   /* cached, as Flash keeps them */
    bool have_cached;
    /* sprites */
    int frame;          /* 1-based current frame */
    int nframes;
    const FlSprite *spr;
    bool playing;
    bool loaded;        /* load event dispatched */
    uint32_t born;      /* tick it was made in: it starts advancing on the next */
    Props vars;
    uint16_t ev_first, ev_count;
    /* buttons */
    uint8_t bstate;     /* 0 up, 1 over, 2 down */
    /* text */
    Str *text;
    uint32_t exec_order;
};

Clip *clip_new(int type, int ch, Clip *parent);
void clip_free(Clip *c);
Clip *clip_child_by_name(Clip *c, Str *name);
Clip *clip_child_at(Clip *c, int depth);
void clip_goto(Clip *c, int frame, bool play);
void clip_goto_first(Clip *c);
void clip_advance(Clip *c);
void clip_button_state(Clip *c, int state);
bool button_hit_bounds(Clip *c, const FlMatrix *m, float *x0, float *y0, float *x1, float *y1);
const FlRect *clip_shape_rect(Clip *c);
int clip_find_label(Clip *c, Str *label);   /* 0 = none */
bool clip_hittest(Clip *a, Clip *b);
void clip_global_matrix(Clip *c, FlMatrix *out);
bool clip_bounds(Clip *c, const FlMatrix *m, float *x0, float *y0, float *x1, float *y1);
void clip_get_prop(Clip *c, int prop, Value *out);
void clip_set_prop(Clip *c, int prop, Value v);
int clip_prop_index(Str *name);    /* -1 if not a property */
Str *clip_target_path(Clip *c);

void mat_mul(const FlMatrix *a, const FlMatrix *b, FlMatrix *out);   /* out = a then b */
void mat_apply(const FlMatrix *m, float x, float y, float *ox, float *oy);
void cx_mul(const FlCxform *a, const FlCxform *b, FlCxform *out);
extern const FlCxform CX_IDENT;
extern const FlMatrix M_IDENT;

/* ------------------------------------------------------------------ player */

typedef struct {
    Clip *root;
    Clip *pool[4096];
    uint16_t gens[4096];
    int pool_hint;
    uint32_t exec_counter;
    uint32_t frame_counter;
    bool keys[256];
    float mouse_x, mouse_y;      /* stage coordinates */
    bool mouse_down, mouse_shown;
    Obj *global_key, *global_mouse, *global_so, *global_math;
    Obj *shared[4];
    int nshared;
    unsigned rng;
} Player;

extern Player P;

void player_init(void);
void player_tick(void);
void player_queue_script(Clip *c, int script);
void player_run_queue(void);
void player_clip_made(Clip *c);   /* queues a new sprite's load event */
void player_state_reset(void);    /* forget input and queue state (a state was loaded) */

/* savestates (state.c), between ticks. extra0/1 carry the platform's own state
 * (the 3DS: which music plays). */
bool state_save(const char *name, int32_t extra0, int32_t extra1);
bool state_load(const char *name, int32_t *extra0, int32_t *extra1);
void player_mouse(float x, float y, bool down);
void player_stop_sounds(void);
Clip *player_pick(void);
Obj *so_get(Str *name);
void so_flush(Obj *so);

/* ------------------------------------------------------------------ VM */

struct Vm {
    Clip *self;         /* the clip whose script this is ("this") */
    Clip *target;       /* current target (tellTarget changes it) */
    Clip *orig;
    Value stack[64];
    int sp;
    Value regs[4];
};

void vm_run(int script, Clip *self);

void vm_push_num(Vm *vm, double n);
void vm_push_str(Vm *vm, int s);
void vm_push_bool(Vm *vm, bool b);
void vm_push_undef(Vm *vm);
void vm_push_null(Vm *vm);
void vm_push_reg(Vm *vm, int r);
void vm_store_reg(Vm *vm, int r);
bool vm_pop_bool(Vm *vm);

void vm_GetVariable(Vm *vm);
void vm_SetVariable(Vm *vm);
void vm_GetMember(Vm *vm);
void vm_SetMember(Vm *vm);
void vm_CallMethod(Vm *vm);
void vm_GetProperty(Vm *vm);
void vm_SetProperty(Vm *vm);
void vm_Pop(Vm *vm);
void vm_Trace(Vm *vm);
void vm_Not(Vm *vm);
void vm_Equals2(Vm *vm);
void vm_Less2(Vm *vm);
void vm_Greater(Vm *vm);
void vm_Add2(Vm *vm);
void vm_Subtract(Vm *vm);
void vm_Multiply(Vm *vm);
void vm_Divide(Vm *vm);
void vm_Modulo(Vm *vm);
void vm_Increment(Vm *vm);
void vm_Decrement(Vm *vm);
void vm_ToInteger(Vm *vm);
void vm_RandomNumber(Vm *vm);
void vm_StopSounds(Vm *vm);
void vm_Play(Vm *vm);
void vm_Stop(Vm *vm);
void vm_NextFrame(Vm *vm);
void vm_PrevFrame(Vm *vm);
void vm_GotoFrame(Vm *vm, int frame);
void vm_GoToLabel(Vm *vm, int label);
void vm_GotoFrame2(Vm *vm, bool play, int bias);
void vm_SetTarget(Vm *vm, int path);
void vm_unimpl(Vm *vm, const char *what);

/* ------------------------------------------------------------------ platform hooks */

void plat_log(const char *fmt, ...);
void plat_sound_start(int ch, const FlSoundStart *st);
void plat_sound_stop_all(void);
bool plat_save_read(const char *name, char *buf, size_t cap, size_t *len);
void plat_save_write(const char *name, const char *buf, size_t len);

#endif
