/* drax Lang - 2026
 * Jean Carlos (jeantux)
 *
 * Regex module
 * Small in-repo regex engine (Thompson/Pike NFA VM).
 * Linear-time matching: no catastrophic backtracking on pathological
 * patterns like (a+)+$.
 *
 * Syntax (v1): literals, ., [abc] [^abc] [a-z], \d\w\s\D\W\S,
 * anchors ^ $, groups (...), alternation |, quantifiers * + ? {n,m} (greedy).
 */

#include <stdlib.h>
#include <string.h>
#include <ctype.h>

#include "d_mod_regex.h"
#include "../dstructs.h"
#include "../dstring.h"

#define DRE_MAX_PATTERN 4096
#define DRE_MAX_INPUT   (1024 * 1024)
#define DRE_MAX_CAPS    32
#define DRE_INF         (-1)

typedef enum { R_END, R_LIT, R_ANY, R_CLASS, R_ANCHOR_START, R_ANCHOR_END, R_JUMP, R_SPLIT, R_SAVE } r_op;

typedef struct {
  r_op op;
  unsigned char ch;
  unsigned char cls[32];
  int a;
  int b;
} r_inst;

typedef struct {
  r_inst* code;
  int n, cap, nsave, error_pos;
  char error_msg[64];
} r_prog;

typedef struct { const char* p; int len; int pos; r_prog* prog; int cap_count; } r_parser;

static void prog_init(r_prog* p) {
  p->code = NULL; p->n = 0; p->cap = 0; p->nsave = 2; p->error_pos = 0; p->error_msg[0] = '\0';
}
static void prog_fail(r_prog* p, int pos, const char* msg) {
  if (p->error_msg[0]) return;
  p->error_pos = pos;
  strncpy(p->error_msg, msg, sizeof(p->error_msg) - 1);
  p->error_msg[sizeof(p->error_msg) - 1] = '\0';
}
static int emit(r_prog* p, r_inst in) {
  if (p->n >= p->cap) {
    int nc = p->cap == 0 ? 32 : p->cap * 2;
    r_inst* nn = (r_inst*) realloc(p->code, sizeof(r_inst) * (size_t)nc);
    if (!nn) { prog_fail(p, p->error_pos, "out of memory"); return -1; }
    p->code = nn; p->cap = nc;
  }
  p->code[p->n] = in;
  return p->n++;
}
static void cls_set(unsigned char* bm, unsigned char c) { bm[c >> 3] = (unsigned char)(bm[c >> 3] | (1u << (c & 7))); }
static int  cls_has(const unsigned char* bm, unsigned char c) { return (bm[c >> 3] & (unsigned char)(1u << (c & 7))) != 0; }
static void cls_fill(unsigned char* bm, int (*pred)(int), int neg) {
  int i; memset(bm, 0, 32);
  for (i = 0; i < 256; i++) if (pred(i)) cls_set(bm, (unsigned char)i);
  if (neg) for (i = 0; i < 32; i++) bm[i] = (unsigned char)~bm[i];
}
static int pred_digit(int c){ return c >= '0' && c <= '9'; }
static int pred_word(int c){ return (c>='a'&&c<='z')||(c>='A'&&c<='Z')||(c>='0'&&c<='9')||c=='_'; }
static int pred_space(int c){ return c==' '||c=='\t'||c=='\n'||c=='\r'||c=='\f'||c=='\v'; }

static int p_peek(r_parser* ps){ return ps->pos < ps->len ? (unsigned char)ps->p[ps->pos] : -1; }
static int p_get(r_parser* ps){ return ps->pos < ps->len ? (unsigned char)ps->p[ps->pos++] : -1; }
static int p_at(r_parser* ps, int i){ return i < ps->len ? (unsigned char)ps->p[i] : -1; }
static int is_quant(int c){ return c=='*'||c=='+'||c=='?'||c=='{'; }

static int parse_alt(r_parser* ps);

static int emit_class(r_prog* p, unsigned char* bm) {
  r_inst in; memset(&in,0,sizeof(in)); in.op = R_CLASS; memcpy(in.cls,bm,32); return emit(p,in);
}

static int parse_escape_class(r_parser* ps, unsigned char* bm, int* ok) {
  int c = p_get(ps);
  *ok = 1;
  if (c=='d'){ cls_fill(bm,pred_digit,0); return 1; }
  if (c=='D'){ cls_fill(bm,pred_digit,1); return 1; }
  if (c=='w'){ cls_fill(bm,pred_word,0); return 1; }
  if (c=='W'){ cls_fill(bm,pred_word,1); return 1; }
  if (c=='s'){ cls_fill(bm,pred_space,0); return 1; }
  if (c=='S'){ cls_fill(bm,pred_space,1); return 1; }
  *ok = 0;
  return c;
}

static int parse_atom(r_parser* ps) {
  int c = p_peek(ps);
  if (c < 0) { prog_fail(ps->prog, ps->pos, "unexpected end of pattern"); return -1; }

  if (c == '^') { p_get(ps); { r_inst in; memset(&in,0,sizeof(in)); in.op=R_ANCHOR_START; return emit(ps->prog,in);} }
  if (c == '$') { p_get(ps); { r_inst in; memset(&in,0,sizeof(in)); in.op=R_ANCHOR_END; return emit(ps->prog,in);} }
  if (c == '.') { p_get(ps); { r_inst in; memset(&in,0,sizeof(in)); in.op=R_ANY; return emit(ps->prog,in);} }

  if (c == '(') {
    p_get(ps);
    if (ps->cap_count >= DRE_MAX_CAPS - 1) { prog_fail(ps->prog, ps->pos-1, "too many capture groups"); return -1; }
    {
      int cap_index = ps->cap_count++;
      int slot = cap_index * 2;
      int start_pc;
      if (ps->prog->nsave < (cap_index + 1) * 2) ps->prog->nsave = (cap_index + 1) * 2;
      { r_inst s1; memset(&s1,0,sizeof(s1)); s1.op=R_SAVE; s1.a=slot; start_pc = emit(ps->prog,s1); }
      if (parse_alt(ps) < 0) return -1;
      if (p_peek(ps) != ')') { prog_fail(ps->prog, ps->pos, "unclosed group"); return -1; }
      p_get(ps);
      { r_inst s2; memset(&s2,0,sizeof(s2)); s2.op=R_SAVE; s2.a=slot+1; emit(ps->prog,s2); }
      return start_pc;
    }
  }

  if (c == ')' || c == '|' ) { prog_fail(ps->prog, ps->pos, "unexpected character"); return -1; }

  if (c == '[') {
    int pos0 = ps->pos;
    int neg = 0, first = 1, closed = 0;
    unsigned char bm[32]; memset(bm,0,32);
    p_get(ps);
    if (p_peek(ps) == '^') { neg = 1; p_get(ps); }
    while (ps->pos < ps->len) {
      int ch = p_peek(ps);
      if (ch == ']' && !first) { p_get(ps); closed = 1; break; }
      first = 0;
      if (ch == '\\') {
        int ok = 0; unsigned char tbm[32]; memset(tbm,0,32);
        p_get(ps);
        int esc = parse_escape_class(ps, tbm, &ok);
        if (ok) {
          int i; for (i=0;i<32;i++) bm[i] = (unsigned char)(bm[i] | tbm[i]);
          continue;
        }
        if (esc < 0) { prog_fail(ps->prog, ps->pos, "bad escape in class"); return -1; }
        ch = esc;
      } else {
        p_get(ps);
      }
      if (p_peek(ps) == '-' && p_at(ps, ps->pos+1) != ']' && p_at(ps, ps->pos+1) >= 0) {
        p_get(ps); /* - */
        int endc = p_peek(ps);
        if (endc == '\\') {
          int ok2=0; unsigned char tbm2[32]; memset(tbm2,0,32);
          p_get(ps);
          endc = parse_escape_class(ps, tbm2, &ok2);
          if (ok2) { prog_fail(ps->prog, ps->pos, "bad character range"); return -1; }
        } else {
          p_get(ps);
        }
        if (endc < ch) { prog_fail(ps->prog, ps->pos, "bad character range"); return -1; }
        while (ch <= endc) { cls_set(bm, (unsigned char)ch); ch++; }
      } else {
        cls_set(bm, (unsigned char)ch);
      }
    }
    if (!closed) { prog_fail(ps->prog, pos0, "unclosed character class"); return -1; }
    if (neg) { int i; for (i=0;i<32;i++) bm[i] = (unsigned char)~bm[i]; }
    return emit_class(ps->prog, bm);
  }

  if (c == ']') { prog_fail(ps->prog, ps->pos, "unexpected ']'"); return -1; }
  if (c == '{' || c == '*' || c == '+' || c == '?') { prog_fail(ps->prog, ps->pos, "unexpected quantifier"); return -1; }

  if (c == '\\') {
    p_get(ps);
    int ec = p_get(ps);
    if (ec < 0) { prog_fail(ps->prog, ps->pos, "trailing escape"); return -1; }
    {
      unsigned char bm[32]; memset(bm,0,32);
      if (ec=='d'){cls_fill(bm,pred_digit,0); return emit_class(ps->prog,bm);} 
      if (ec=='D'){cls_fill(bm,pred_digit,1); return emit_class(ps->prog,bm);} 
      if (ec=='w'){cls_fill(bm,pred_word,0); return emit_class(ps->prog,bm);} 
      if (ec=='W'){cls_fill(bm,pred_word,1); return emit_class(ps->prog,bm);} 
      if (ec=='s'){cls_fill(bm,pred_space,0); return emit_class(ps->prog,bm);} 
      if (ec=='S'){cls_fill(bm,pred_space,1); return emit_class(ps->prog,bm);} 
      c = ec;
    }
  } else {
    p_get(ps);
  }

  { r_inst in; memset(&in,0,sizeof(in)); in.op=R_LIT; in.ch=(unsigned char)c; return emit(ps->prog,in); }
}

/* Shift absolute targets in [from, prog->n) by delta when they point >= from */
static void shift_targets(r_prog* p, int from, int delta, int except) {
  int i;
  for (i = 0; i < p->n; i++) {
    r_inst* in = &p->code[i];
    if (i == except) continue;
    if ((in->op == R_JUMP) && in->a >= from) in->a += delta;
    if (in->op == R_SPLIT) { if (in->a >= from) in->a += delta; if (in->b >= from) in->b += delta; }
  }
}

static int insert_at(r_prog* p, int at, r_inst in) {
  int idx;
  if (emit(p, in) < 0) return -1;
  memmove(&p->code[at+1], &p->code[at], sizeof(r_inst) * (size_t)(p->n - 1 - at));
  p->code[at] = in;
  idx = at;
  shift_targets(p, at, 1, idx);
  return at;
}

static void clone_block(r_prog* p, int start, int len) {
  int j;
  int dst = p->n;
  for (j = 0; j < len; j++) {
    r_inst in = p->code[start + j];
    if ((in.op == R_JUMP) && in.a >= start && in.a < start + len) in.a = in.a - start + dst;
    if (in.op == R_SPLIT) {
      if (in.a >= start && in.a < start + len) in.a = in.a - start + dst;
      if (in.b >= start && in.b < start + len) in.b = in.b - start + dst;
    }
    emit(p, in);
  }
}

static int parse_repeat(r_parser* ps) {
  int atom_start = parse_atom(ps);
  int q;
  if (atom_start < 0) return -1;
  q = p_peek(ps);
  if (!is_quant(q)) return atom_start;

  if (q == '*' || q == '+' || q == '?') {
    p_get(ps);
    if (p_peek(ps) == '?') { prog_fail(ps->prog, ps->pos, "lazy quantifier not supported"); return -1; }
    if (q == '?') {
      r_inst sp; memset(&sp,0,sizeof(sp)); sp.op=R_SPLIT; sp.a=atom_start+1; sp.b=-1;
      insert_at(ps->prog, atom_start, sp);
      ps->prog->code[atom_start].b = ps->prog->n;
      return atom_start;
    }
    if (q == '*') {
      r_inst sp; memset(&sp,0,sizeof(sp)); sp.op=R_SPLIT; sp.a=atom_start+1; sp.b=-1;
      insert_at(ps->prog, atom_start, sp);
      { r_inst j; memset(&j,0,sizeof(j)); j.op=R_JUMP; j.a=atom_start; emit(ps->prog,j); }
      ps->prog->code[atom_start].b = ps->prog->n;
      return atom_start;
    }
    /* + */
    { r_inst sp; memset(&sp,0,sizeof(sp)); sp.op=R_SPLIT; sp.a=atom_start; sp.b=ps->prog->n+1; emit(ps->prog,sp); }
    return atom_start;
  }

  /* {n,m} */
  {
    int pos0 = ps->pos, minv=0, maxv=0, has_min=0, has_max=0, saw_comma=0;
    int atom_len;
    p_get(ps);
    while (isdigit(p_peek(ps))) { has_min=1; minv = minv*10 + (p_get(ps)-'0'); if (minv > 10000) { prog_fail(ps->prog,pos0,"quantifier too large"); return -1; } }
    if (p_peek(ps) == ',') { saw_comma=1; p_get(ps); while (isdigit(p_peek(ps))) { has_max=1; maxv = maxv*10 + (p_get(ps)-'0'); if (maxv > 10000) { prog_fail(ps->prog,pos0,"quantifier too large"); return -1; } } }
    else { maxv=minv; has_max=has_min; }
    if (p_peek(ps) != '}') { prog_fail(ps->prog,pos0,"bad quantifier"); return -1; }
    p_get(ps);
    if (!has_min) { prog_fail(ps->prog,pos0,"bad quantifier"); return -1; }
    if (saw_comma && !has_max) maxv = DRE_INF;
    if (maxv != DRE_INF && maxv < minv) { prog_fail(ps->prog,pos0,"bad quantifier range"); return -1; }
    if (p_peek(ps) == '?') { prog_fail(ps->prog, ps->pos, "lazy quantifier not supported"); return -1; }

    atom_len = ps->prog->n - atom_start;
    if (atom_len <= 0) return atom_start;

    /* {0} / {0,0} / {0,n}: atom is optional or skipped entirely. */
    if (minv == 0) {
      if (maxv == 0) {
        /* remove atom */
        memmove(&ps->prog->code[atom_start], &ps->prog->code[atom_start + atom_len],
                sizeof(r_inst) * (size_t)(ps->prog->n - atom_start - atom_len));
        ps->prog->n -= atom_len;
        /* fix targets after removal */
        {
          int i;
          for (i = 0; i < ps->prog->n; i++) {
            r_inst* in = &ps->prog->code[i];
            if (in->op == R_JUMP && in->a > atom_start) in->a -= atom_len;
            if (in->op == R_SPLIT) {
              if (in->a > atom_start) in->a -= atom_len;
              if (in->b > atom_start) in->b -= atom_len;
            }
          }
        }
        return atom_start;
      }
      /* minv == 0, maxv > 0 or INF: make first atom optional */
      {
        r_inst sp; memset(&sp,0,sizeof(sp)); sp.op=R_SPLIT; sp.a=atom_start+1; sp.b=-1;
        insert_at(ps->prog, atom_start, sp);
        /* atom moved to atom_start+1, split is at atom_start */
        if (maxv == DRE_INF) {
          /* same as * : split already in place, add jump back and set exit */
          r_inst j; memset(&j,0,sizeof(j)); j.op=R_JUMP; j.a = atom_start;
          emit(ps->prog, j);
          ps->prog->code[atom_start].b = ps->prog->n;
        } else {
          int k;
          /* first optional already emitted (covers 0 or 1). add optional copies for 2..maxv */
          for (k = 1; k < maxv; k++) {
            int split_at = ps->prog->n;
            r_inst sp2; memset(&sp2,0,sizeof(sp2)); sp2.op=R_SPLIT; sp2.a=split_at+1; sp2.b=-1; emit(ps->prog, sp2);
            clone_block(ps->prog, atom_start + 1, atom_len);
            ps->prog->code[split_at].b = ps->prog->n;
          }
          ps->prog->code[atom_start].b = ps->prog->n;
        }
        return atom_start;
      }
    }

    /* min copies */
    {
      int i; for (i=1;i<minv;i++) clone_block(ps->prog, atom_start, atom_len);
    }
    if (maxv == DRE_INF) {
      int cur_start = ps->prog->n;
      clone_block(ps->prog, atom_start, atom_len);
      {
        r_inst sp; memset(&sp,0,sizeof(sp)); sp.op=R_SPLIT; sp.a=cur_start+1; sp.b=-1;
        insert_at(ps->prog, cur_start, sp);
      }
      { r_inst j; memset(&j,0,sizeof(j)); j.op=R_JUMP; j.a=cur_start; emit(ps->prog,j); }
      ps->prog->code[cur_start].b = ps->prog->n;
    } else {
      int k;
      for (k=minv; k<maxv; k++) {
        int split_at = ps->prog->n;
        r_inst sp; memset(&sp,0,sizeof(sp)); sp.op=R_SPLIT; sp.a=split_at+1; sp.b=-1; emit(ps->prog,sp);
        clone_block(ps->prog, atom_start, atom_len);
        ps->prog->code[split_at].b = ps->prog->n;
      }
    }
    return atom_start;
  }
}

static int parse_seq(r_parser* ps) {
  int start = -1;
  while (1) {
    int c = p_peek(ps);
    int before;
    if (c < 0 || c == ')' || c == '|') break;
    before = ps->prog->n;
    if (parse_repeat(ps) < 0) return -1;
    if (start < 0) start = before;
  }
  return (start < 0) ? ps->prog->n : start;
}

static int parse_alt(r_parser* ps) {
  int left = parse_seq(ps);
  if (left < 0) return -1;
  while (p_peek(ps) == '|') {
    int split_at, jmp_at;
    p_get(ps);
    split_at = left;
    { r_inst sp; memset(&sp,0,sizeof(sp)); sp.op=R_SPLIT; sp.a=split_at+1; sp.b=-1; insert_at(ps->prog, split_at, sp); }
    jmp_at = emit(ps->prog, (r_inst){0});
    ps->prog->code[jmp_at].op = R_JUMP; ps->prog->code[jmp_at].a = -1; ps->prog->code[jmp_at].b = 0;
    ps->prog->code[split_at].b = ps->prog->n;
    if (parse_seq(ps) < 0) return -1;
    ps->prog->code[jmp_at].a = ps->prog->n;
    left = split_at;
  }
  return left;
}

static int compile_regex(r_prog* prog, const char* pat, int plen) {
  prog_init(prog);
  if (plen > DRE_MAX_PATTERN) { prog_fail(prog, 0, "pattern too long"); return 0; }
  {
    r_parser ps; ps.p=pat; ps.len=plen; ps.pos=0; ps.prog=prog; ps.cap_count=1;
    r_inst s0; memset(&s0,0,sizeof(s0)); s0.op=R_SAVE; s0.a=0;
    if (emit(prog, s0) < 0) return 0;
    if (parse_alt(&ps) < 0 || prog->error_msg[0]) return 0;
    if (ps.pos != ps.len) { prog_fail(prog, ps.pos, "unexpected character"); return 0; }
    { r_inst s1; memset(&s1,0,sizeof(s1)); s1.op=R_SAVE; s1.a=1; if (emit(prog, s1) < 0) return 0; }
    { r_inst end; memset(&end,0,sizeof(end)); end.op=R_END; if (emit(prog, end) < 0) return 0; }
  }
  return 1;
}

/* Thompson/Pike VM (linear-time). PC de-duplication at each input position
 * prevents catastrophic backtracking. Leftmost start wins; greedy quantifiers
 * keep the longest match end for the same start. */
typedef struct { int pc; int* caps; } r_thread;
typedef struct { r_thread* t; int n, cap; } r_tlist;

static void tlist_init(r_tlist* l) { l->t = NULL; l->n = 0; l->cap = 0; }
static void tlist_clear(r_tlist* l) { int i; for (i = 0; i < l->n; i++) { free(l->t[i].caps); l->t[i].caps = NULL; } l->n = 0; }
static void tlist_free(r_tlist* l) { tlist_clear(l); free(l->t); l->t = NULL; l->n = 0; l->cap = 0; }

static int* caps_clone(const int* src, int ncap) {
  int* c = (int*) malloc(sizeof(int) * (size_t)ncap);
  if (!c) return NULL;
  memcpy(c, src, sizeof(int) * (size_t)ncap);
  return c;
}

static void add_thread(r_tlist* l, int pc, const int* caps, int ncap,
                       char* seen, r_inst* code, int ncode,
                       int slen, int sp, int* matched, int* match_caps) {
  typedef struct { int pc; int* caps; } node;
  node* st = (node*) malloc(sizeof(node) * 16);
  int stn = 0, stcap = 16;
  if (!st) return;
  st[0].pc = pc;
  st[0].caps = caps_clone(caps, ncap);
  if (!st[0].caps) { free(st); return; }
  stn = 1;

  while (stn > 0) {
    int curpc; int* curcaps; r_inst* in;
    stn--; curpc = st[stn].pc; curcaps = st[stn].caps;
    for (;;) {
      if (curpc < 0 || curpc >= ncode) { free(curcaps); break; }
      if (seen[curpc]) { free(curcaps); break; }
      in = &code[curpc];
      switch (in->op) {
        case R_JUMP: curpc = in->a; continue;
        case R_SPLIT:
          if (!seen[in->b]) {
            if (stn >= stcap) {
              int nc = stcap * 2;
              node* ns = (node*) realloc(st, sizeof(node) * (size_t)nc);
              if (!ns) { free(curcaps); goto cleanup_st; }
              st = ns; stcap = nc;
            }
            st[stn].pc = in->b;
            st[stn].caps = caps_clone(curcaps, ncap);
            if (st[stn].caps) stn++;
          }
          curpc = in->a; continue;
        case R_SAVE:
          if (in->a >= 0 && in->a < ncap) curcaps[in->a] = sp;
          curpc++; continue;
        case R_ANCHOR_START:
          if (sp != 0) { free(curcaps); goto next; }
          curpc++; continue;
        case R_ANCHOR_END:
          if (sp != slen) { free(curcaps); goto next; }
          curpc++; continue;
        case R_END:
          if (!*matched || curcaps[1] > match_caps[1]) {
            *matched = 1;
            memcpy(match_caps, curcaps, sizeof(int) * (size_t)ncap);
          }
          free(curcaps);
          goto next;
        default:
          if (!seen[curpc]) {
            seen[curpc] = 1;
            if (l->n >= l->cap) {
              int nc = l->cap == 0 ? 16 : l->cap * 2;
              r_thread* nt = (r_thread*) realloc(l->t, sizeof(r_thread) * (size_t)nc);
              if (!nt) { free(curcaps); goto cleanup_st; }
              l->t = nt; l->cap = nc;
            }
            l->t[l->n].pc = curpc;
            l->t[l->n].caps = curcaps;
            l->n++;
            curcaps = NULL;
          } else {
            free(curcaps);
          }
          goto next;
      }
    }
  next: ;
  }
cleanup_st:
  while (stn > 0) { stn--; free(st[stn].caps); }
  free(st);
}

static int pike_match(r_prog* prog, const char* s, int slen, int sp0,
                      int* caps, int ncap, int* out_end) {
  r_tlist clist, nlist, tmp;
  char* seen = (char*) malloc((size_t)prog->n);
  int* match_caps = (int*) malloc(sizeof(int) * (size_t)ncap);
  int* start_caps = (int*) malloc(sizeof(int) * (size_t)ncap);
  int matched = 0;
  int sp, i;

  tlist_init(&clist); tlist_init(&nlist);
  if (!seen || !match_caps || !start_caps) {
    free(seen); free(match_caps); free(start_caps);
    tlist_free(&clist); tlist_free(&nlist);
    return 0;
  }
  for (i = 0; i < ncap; i++) { caps[i] = -1; match_caps[i] = -1; start_caps[i] = -1; }

  memset(seen, 0, (size_t)prog->n);
  add_thread(&clist, 0, start_caps, ncap, seen, prog->code, prog->n, slen, sp0, &matched, match_caps);
  if (matched) { memcpy(caps, match_caps, sizeof(int) * (size_t)ncap); *out_end = caps[1] >= 0 ? caps[1] : sp0; }

  for (sp = sp0; sp < slen && clist.n > 0; sp++) {
    unsigned char ch = (unsigned char)s[sp];
    tlist_clear(&nlist);
    memset(seen, 0, (size_t)prog->n);
    for (i = 0; i < clist.n; i++) {
      r_inst* in = &prog->code[clist.t[i].pc];
      int ok = 0;
      if (in->op == R_LIT) ok = (ch == in->ch);
      else if (in->op == R_ANY) ok = (ch != '\n');
      else if (in->op == R_CLASS) ok = cls_has(in->cls, ch);
      if (ok) {
        add_thread(&nlist, clist.t[i].pc + 1, clist.t[i].caps, ncap,
                   seen, prog->code, prog->n, slen, sp + 1, &matched, match_caps);
      }
    }
    tmp = clist; clist = nlist; nlist = tmp;
    if (matched) { memcpy(caps, match_caps, sizeof(int) * (size_t)ncap); *out_end = caps[1] >= 0 ? caps[1] : (sp + 1); }
  }

  free(start_caps); free(match_caps); free(seen);
  tlist_free(&clist); tlist_free(&nlist);
  return matched;
}

static int anchored_start(r_prog* prog) {
  int i = 0;
  while (i < prog->n && prog->code[i].op == R_SAVE) i++;
  return (i < prog->n && prog->code[i].op == R_ANCHOR_START);
}

static int find_match(r_prog* prog, const char* s, int slen, int start, int* caps, int ncap, int* mstart, int* mend) {
  int anchored = anchored_start(prog);
  int sp;
  for (sp = start; sp <= slen; sp++) {
    int endp = sp;
    if (pike_match(prog, s, slen, sp, caps, ncap, &endp)) {
      *mstart = caps[0] >= 0 ? caps[0] : sp;
      *mend = caps[1] >= 0 ? caps[1] : endp;
      return 1;
    }
    if (anchored) break;
  }
  return 0;
}

static drax_value regex_error(d_vm* vm, const char* msg, int pos) {
  drax_frame* f = new_dframe(vm, 4);
  put_value_dframe(f, (char*) "msg", DS_VAL(copy_dstring(vm, (char*)msg, strlen(msg))));
  put_value_dframe(f, (char*) "pos", AS_VALUE((double)pos));
  return DS_VAL(new_derror_value(vm, DS_VAL(f)));
}
static drax_value regex_runtime_error(d_vm* vm, const char* msg) {
  return DS_VAL(new_derror(vm, (char*)msg));
}

static int ensure_args(drax_value a, drax_value b, drax_string** pat, drax_string** text) {
  if (!IS_STRING(a) || !IS_STRING(b)) return 0;
  *pat = CAST_STRING(a);
  *text = CAST_STRING(b);
  return 1;
}

drax_value dregex_test(d_vm* vm, int* stat) {
  drax_value b = pop(vm), a = pop(vm);
  drax_string *pat, *text; r_prog prog; int* caps; int ms=0, me=0, found;
  if (!ensure_args(a, b, &pat, &text)) { DX_ERROR_FN(stat); return DS_VAL(new_derror(vm, (char*)"Regex.test: expected (pattern, text) strings")); }
  if (pat->length > DRE_MAX_PATTERN) { DX_SUCESS_FN(stat); return regex_error(vm, "pattern too long", 0); }
  if (text->length > DRE_MAX_INPUT) { DX_SUCESS_FN(stat); return regex_error(vm, "input too long", 0); }
  if (!compile_regex(&prog, pat->chars, pat->length)) { drax_value err = regex_error(vm, prog.error_msg[0]?prog.error_msg:"invalid pattern", prog.error_pos); free(prog.code); DX_SUCESS_FN(stat); return err; }
  caps = (int*) malloc(sizeof(int) * (size_t)prog.nsave);
  if (!caps) { free(prog.code); DX_SUCESS_FN(stat); return regex_runtime_error(vm, "Regex.test: out of memory"); }
  found = find_match(&prog, text->chars, text->length, 0, caps, prog.nsave, &ms, &me);
  free(caps); free(prog.code);
  DX_SUCESS_FN(stat);
  return found ? DRAX_TRUE_VAL : DRAX_FALSE_VAL;
}

drax_value dregex_match(d_vm* vm, int* stat) {
  drax_value b = pop(vm), a = pop(vm);
  drax_string *pat, *text; r_prog prog; int* caps; int ms=0, me=0, found;
  if (!ensure_args(a, b, &pat, &text)) { DX_ERROR_FN(stat); return DS_VAL(new_derror(vm, (char*)"Regex.match: expected (pattern, text) strings")); }
  if (pat->length > DRE_MAX_PATTERN) { DX_SUCESS_FN(stat); return regex_error(vm, "pattern too long", 0); }
  if (text->length > DRE_MAX_INPUT) { DX_SUCESS_FN(stat); return regex_error(vm, "input too long", 0); }
  if (!compile_regex(&prog, pat->chars, pat->length)) { drax_value err = regex_error(vm, prog.error_msg[0]?prog.error_msg:"invalid pattern", prog.error_pos); free(prog.code); DX_SUCESS_FN(stat); return err; }
  caps = (int*) malloc(sizeof(int) * (size_t)prog.nsave);
  if (!caps) { free(prog.code); DX_SUCESS_FN(stat); return regex_runtime_error(vm, "Regex.match: out of memory"); }
  found = find_match(&prog, text->chars, text->length, 0, caps, prog.nsave, &ms, &me);
  if (!found) { free(caps); free(prog.code); DX_SUCESS_FN(stat); return DRAX_NIL_VAL; }
  {
    int groups = prog.nsave / 2;
    drax_list* out = new_dlist(vm, (drax_value)groups);
    int i;
    for (i=0;i<groups;i++) {
      int s = caps[i*2], e = caps[i*2+1];
      if (s < 0 || e < 0 || s > text->length || e < s || e > text->length) put_value_dlist(out, DRAX_NIL_VAL);
      else {
        int n = e - s;
        char* buf = (char*) malloc((size_t)n + 1);
        if (!buf) { free(caps); free(prog.code); DX_ERROR_FN(stat); return DS_VAL(new_derror(vm, (char*)"Regex.match: out of memory")); }
        if (n > 0) memcpy(buf, text->chars + s, (size_t)n);
        buf[n] = '\0';
        put_value_dlist(out, DS_VAL(new_dstring(vm, buf, n)));
      }
    }
    free(caps); free(prog.code); DX_SUCESS_FN(stat); return DS_VAL(out);
  }
}

drax_value dregex_find_all(d_vm* vm, int* stat) {
  drax_value b = pop(vm), a = pop(vm);
  drax_string *pat, *text; r_prog prog; int* caps; drax_list* out; int pos = 0, guard = 0;
  if (!ensure_args(a, b, &pat, &text)) { DX_ERROR_FN(stat); return DS_VAL(new_derror(vm, (char*)"Regex.find_all: expected (pattern, text) strings")); }
  if (pat->length > DRE_MAX_PATTERN) { DX_SUCESS_FN(stat); return regex_error(vm, "pattern too long", 0); }
  if (text->length > DRE_MAX_INPUT) { DX_SUCESS_FN(stat); return regex_error(vm, "input too long", 0); }
  if (!compile_regex(&prog, pat->chars, pat->length)) { drax_value err = regex_error(vm, prog.error_msg[0]?prog.error_msg:"invalid pattern", prog.error_pos); free(prog.code); DX_SUCESS_FN(stat); return err; }
  caps = (int*) malloc(sizeof(int) * (size_t)prog.nsave);
  if (!caps) { free(prog.code); DX_SUCESS_FN(stat); return regex_runtime_error(vm, "Regex.find_all: out of memory"); }
  out = new_dlist(vm, 8);
  while (pos <= text->length) {
    int ms=0, me=0, found, n;
    char* buf;
    if (++guard > text->length + 5) break;
    found = find_match(&prog, text->chars, text->length, pos, caps, prog.nsave, &ms, &me);
    if (!found) break;
    n = me - ms;
    buf = (char*) malloc((size_t)n + 1);
    if (!buf) { free(caps); free(prog.code); DX_ERROR_FN(stat); return DS_VAL(new_derror(vm, (char*)"Regex.find_all: out of memory")); }
    if (n > 0) memcpy(buf, text->chars + ms, (size_t)n);
    buf[n] = '\0';
    put_value_dlist(out, DS_VAL(new_dstring(vm, buf, n)));
    pos = (me == pos) ? pos + 1 : me;
  }
  free(caps); free(prog.code); DX_SUCESS_FN(stat); return DS_VAL(out);
}

static int append_buf(char** out, int* olen, int* ocap, const char* s, int n) {
  if (n <= 0) return 1;
  if (*olen + n + 1 > *ocap) {
    int nc = (*ocap == 0 ? 64 : *ocap * 2);
    char* nb;
    while (nc < *olen + n + 1) nc *= 2;
    nb = (char*) realloc(*out, (size_t)nc);
    if (!nb) return 0;
    *out = nb; *ocap = nc;
  }
  memcpy(*out + *olen, s, (size_t)n);
  *olen += n;
  (*out)[*olen] = '\0';
  return 1;
}

static int append_replacement(char** out, int* olen, int* ocap, drax_string* repl, const char* text, int tlen, int* caps, int ncap) {
  int i = 0;
  while (i < repl->length) {
    if (repl->chars[i] == '$' && i + 1 < repl->length) {
      char c = repl->chars[i+1];
      if (c >= '0' && c <= '9') {
        int g = c - '0';
        if (g * 2 + 1 < ncap) {
          int s = caps[g*2], e = caps[g*2+1];
          if (s >= 0 && e >= s && e <= tlen) {
            if (!append_buf(out, olen, ocap, text + s, e - s)) return 0;
          }
        }
        i += 2; continue;
      }
      if (c == '$') { if (!append_buf(out, olen, ocap, "$", 1)) return 0; i += 2; continue; }
    }
    if (!append_buf(out, olen, ocap, &repl->chars[i], 1)) return 0;
    i++;
  }
  return 1;
}

drax_value dregex_replace(d_vm* vm, int* stat) {
  drax_value c = pop(vm), b = pop(vm), a = pop(vm);
  drax_string *pat, *text, *repl; r_prog prog; int* caps; char* out=NULL; int olen=0, ocap=0, pos=0, guard=0;
  if (!IS_STRING(a) || !IS_STRING(b) || !IS_STRING(c)) { DX_ERROR_FN(stat); return DS_VAL(new_derror(vm, (char*)"Regex.replace: expected (pattern, text, replacement) strings")); }
  pat = CAST_STRING(a); text = CAST_STRING(b); repl = CAST_STRING(c);
  if (pat->length > DRE_MAX_PATTERN) { DX_SUCESS_FN(stat); return regex_error(vm, "pattern too long", 0); }
  if (text->length > DRE_MAX_INPUT) { DX_SUCESS_FN(stat); return regex_error(vm, "input too long", 0); }
  if (!compile_regex(&prog, pat->chars, pat->length)) { drax_value err = regex_error(vm, prog.error_msg[0]?prog.error_msg:"invalid pattern", prog.error_pos); free(prog.code); DX_SUCESS_FN(stat); return err; }
  caps = (int*) malloc(sizeof(int) * (size_t)prog.nsave);
  if (!caps) { free(prog.code); DX_SUCESS_FN(stat); return regex_runtime_error(vm, "Regex.replace: out of memory"); }
  while (pos <= text->length) {
    int ms=0, me=0, found;
    if (++guard > text->length + 5) break;
    found = find_match(&prog, text->chars, text->length, pos, caps, prog.nsave, &ms, &me);
    if (!found) {
      if (!append_buf(&out, &olen, &ocap, text->chars + pos, text->length - pos)) {
        free(caps); free(prog.code); free(out); DX_ERROR_FN(stat);
        return DS_VAL(new_derror(vm, (char*)"Regex.replace: out of memory"));
      }
      break;
    }
    if (ms > pos) {
      if (!append_buf(&out, &olen, &ocap, text->chars + pos, ms - pos)) {
        free(caps); free(prog.code); free(out); DX_ERROR_FN(stat);
        return DS_VAL(new_derror(vm, (char*)"Regex.replace: out of memory"));
      }
    }
    if (!append_replacement(&out, &olen, &ocap, repl, text->chars, text->length, caps, prog.nsave)) {
      free(caps); free(prog.code); free(out); DX_ERROR_FN(stat);
      return DS_VAL(new_derror(vm, (char*)"Regex.replace: out of memory"));
    }
    if (me == pos) {
      if (pos < text->length) {
        if (!append_buf(&out, &olen, &ocap, text->chars + pos, 1)) {
          free(caps); free(prog.code); free(out); DX_ERROR_FN(stat);
          return DS_VAL(new_derror(vm, (char*)"Regex.replace: out of memory"));
        }
      }
      pos++;
    } else {
      pos = me;
    }
  }
  free(caps); free(prog.code);
  if (!out) { out = (char*) malloc(1); if (!out) { DX_ERROR_FN(stat); return DS_VAL(new_derror(vm, (char*)"Regex.replace: out of memory")); } out[0] = '\0'; olen = 0; }
  DX_SUCESS_FN(stat);
  return DS_VAL(new_dstring(vm, out, olen));
}

drax_value dregex_split(d_vm* vm, int* stat) {
  drax_value b = pop(vm), a = pop(vm);
  drax_string *pat, *text; r_prog prog; int* caps; drax_list* out; int pos=0, start=0, guard=0;
  if (!IS_STRING(a) || !IS_STRING(b)) { DX_ERROR_FN(stat); return DS_VAL(new_derror(vm, (char*)"Regex.split: expected (pattern, text) strings")); }
  pat = CAST_STRING(a); text = CAST_STRING(b);
  if (pat->length > DRE_MAX_PATTERN) { DX_SUCESS_FN(stat); return regex_error(vm, "pattern too long", 0); }
  if (text->length > DRE_MAX_INPUT) { DX_SUCESS_FN(stat); return regex_error(vm, "input too long", 0); }
  if (pat->length == 0) {
    /* empty pattern: split into bytes (same spirit as String.split("")) */
    int i;
    out = new_dlist(vm, text->length);
    for (i = 0; i < text->length; i++) {
      char* cbuf = (char*) malloc(2);
      if (!cbuf) { DX_ERROR_FN(stat); return DS_VAL(new_derror(vm, (char*)"Regex.split: out of memory")); }
      cbuf[0] = text->chars[i]; cbuf[1] = '\0';
      put_value_dlist(out, DS_VAL(new_dstring(vm, cbuf, 1)));
    }
    DX_SUCESS_FN(stat);
    return DS_VAL(out);
  }
  if (!compile_regex(&prog, pat->chars, pat->length)) { drax_value err = regex_error(vm, prog.error_msg[0]?prog.error_msg:"invalid pattern", prog.error_pos); free(prog.code); DX_SUCESS_FN(stat); return err; }
  caps = (int*) malloc(sizeof(int) * (size_t)prog.nsave);
  if (!caps) { free(prog.code); DX_SUCESS_FN(stat); return regex_runtime_error(vm, "Regex.split: out of memory"); }
  out = new_dlist(vm, 8);
  while (pos <= text->length) {
    int ms=0, me=0, found, n; char* buf;
    if (++guard > text->length + 5) break;
    found = find_match(&prog, text->chars, text->length, pos, caps, prog.nsave, &ms, &me);
    if (!found) {
      n = text->length - start;
      buf = (char*) malloc((size_t)n + 1); if (!buf) { free(caps); free(prog.code); DX_ERROR_FN(stat); return DS_VAL(new_derror(vm, (char*)"Regex.split: out of memory")); }
      if (n > 0) memcpy(buf, text->chars + start, (size_t)n);
      buf[n] = '\0';
      put_value_dlist(out, DS_VAL(new_dstring(vm, buf, n)));
      break;
    }
    if (me == pos) {
      /* zero-width match: avoid infinite loop without creating empty splits */
      if (pos < text->length) { pos++; continue; }
      n = text->length - start;
      buf = (char*) malloc((size_t)n + 1); if (!buf) { free(caps); free(prog.code); DX_ERROR_FN(stat); return DS_VAL(new_derror(vm, (char*)"Regex.split: out of memory")); }
      if (n > 0) memcpy(buf, text->chars + start, (size_t)n);
      buf[n] = '\0';
      put_value_dlist(out, DS_VAL(new_dstring(vm, buf, n)));
      break;
    }
    n = ms - start;
    buf = (char*) malloc((size_t)n + 1); if (!buf) { free(caps); free(prog.code); DX_ERROR_FN(stat); return DS_VAL(new_derror(vm, (char*)"Regex.split: out of memory")); }
    if (n > 0) memcpy(buf, text->chars + start, (size_t)n);
    buf[n] = '\0';
    put_value_dlist(out, DS_VAL(new_dstring(vm, buf, n)));
    pos = me;
    start = pos;
    if (pos == text->length) {
      char* ebuf = (char*) malloc(1); if (!ebuf) { free(caps); free(prog.code); DX_ERROR_FN(stat); return DS_VAL(new_derror(vm, (char*)"Regex.split: out of memory")); }
      ebuf[0]='\0';
      put_value_dlist(out, DS_VAL(new_dstring(vm, ebuf, 0)));
      break;
    }
  }
  free(caps); free(prog.code); DX_SUCESS_FN(stat); return DS_VAL(out);
}
