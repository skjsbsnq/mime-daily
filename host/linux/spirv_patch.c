/*
 * SPIR-V the host reads and rewrites for what GLSL cannot say: the execution modes of geometry and tessellation shaders
 * as OpenGL reports them, and the transform feedback decorations OpenGL puts on varyings by name.
 */
#include "spirv_patch.h"

#include <SPIRV-Cross/spirv.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum {
    OpEntryPoint = 15,
    OpExecutionMode = 16,
    OpCapability = 17,
    OpName = 5,
    OpMemberName = 6,
    OpTypeBool = 20,
    OpTypeInt = 21,
    OpTypeFloat = 22,
    OpTypeVector = 23,
    OpTypeMatrix = 24,
    OpTypeArray = 28,
    OpTypeStruct = 30,
    OpTypePointer = 32,
    OpConstant = 43,
    OpEmitVertex = 218,
    OpEmitStreamVertex = 220,
    OpVariable = 59,
    OpDecorate = 71,
    OpMemberDecorate = 72,
    OpExecutionModeId = 331,
};

enum { CapClipDistance = 32 };

enum { DecBlock = 2, DecBuiltIn = 11, DecOffset = 35, DecXfbBuffer = 36, DecXfbStride = 37 };

typedef struct Module {
    const uint32_t *w;
    size_t n;
    uint32_t bound;
    const uint32_t **inst; /* the instruction defining each id, null when none. */
    const char **name;     /* borrows NUL-validated strings directly from w. */
} Module;

static const char *literal(const uint32_t *w) { return (const char *)w; }

static const uint32_t *inst_of(const Module *m, uint32_t id)
{
    return id <= m->bound ? m->inst[id] : nullptr;
}

static void module_close(Module *m)
{
    free(m->name);
    free(m->inst);
    memset(m, 0, sizeof(*m));
}

static bool module_open(Module *m, const uint32_t *w, size_t n)
{
    memset(m, 0, sizeof(*m));
    if (n < 5 || w[0] != 0x07230203)
        return false;
    uint32_t bound = w[3];
    if (bound > (1u << 24))
        return false;
    m->w = w;
    m->n = n;
    m->bound = bound;
    m->inst = calloc((size_t)m->bound + 1, sizeof(*m->inst));
    m->name = calloc((size_t)m->bound + 1, sizeof(*m->name));
    if (!m->inst || !m->name) {
        module_close(m);
        return false;
    }
    for (size_t i = 5; i < n;) {
        uint32_t count = w[i] >> 16, op = w[i] & 0xFFFF;
        if (!count || i + count > n) {
            module_close(m);
            return false;
        }
        const uint32_t *x = w + i;
        switch (op) {
        case OpName:
            if (count >= 3 && x[1] <= m->bound && memchr(x + 2, 0, (size_t)(count - 2) * sizeof(uint32_t)))
                m->name[x[1]] = literal(x + 2);
            break;
        case OpTypeBool:
        case OpTypeStruct:
            if (count >= 2 && x[1] <= m->bound)
                m->inst[x[1]] = x;
            break;
        case OpTypeFloat:
            if (count >= 3 && x[1] <= m->bound)
                m->inst[x[1]] = x;
            break;
        case OpTypeInt:
        case OpTypeVector:
        case OpTypeMatrix:
        case OpTypeArray:
        case OpTypePointer:
            if (count >= 4 && x[1] <= m->bound)
                m->inst[x[1]] = x;
            break;
        case OpConstant:
        case OpVariable:
            if (count >= 4 && x[2] <= m->bound)
                m->inst[x[2]] = x;
            break;
        default:
            break;
        }
        i += count;
    }
    return true;
}

static const char *member_name(const Module *m, uint32_t type, uint32_t index)
{
    for (size_t i = 5; i < m->n;) {
        uint32_t count = m->w[i] >> 16, op = m->w[i] & 0xFFFF;
        if (op == OpMemberName && m->w[i + 1] == type && m->w[i + 2] == index)
            return literal(m->w + i + 3);
        i += count;
    }
    return "";
}

static bool member_builtin(const Module *m, uint32_t type, uint32_t index)
{
    for (size_t i = 5; i < m->n;) {
        uint32_t count = m->w[i] >> 16, op = m->w[i] & 0xFFFF;
        if (op == OpMemberDecorate && m->w[i + 1] == type && m->w[i + 2] == index && m->w[i + 3] == DecBuiltIn)
            return true;
        i += count;
    }
    return false;
}

/* components of 4 bytes, the GL type of the element and the array size of a type. */
static bool measure(const Module *m, uint32_t id, uint32_t *bytes, uint32_t *gl_type, uint32_t *elements, uint32_t *align)
{
    const uint32_t *t = id <= m->bound ? m->inst[id] : nullptr;
    if (!t)
        return false;
    *elements = 1;
    *align = 4;
    switch (t[0] & 0xFFFF) {
    case OpTypeBool:
        *bytes = 4;
        *gl_type = 0x8B56;
        return true;
    case OpTypeInt:
        *bytes = t[2] / 8;
        *gl_type = t[3] ? 0x1404 : 0x1405;
        return true;
    case OpTypeFloat:
        *bytes = t[2] / 8;
        *gl_type = t[2] == 64 ? 0x140A : 0x1406;
        *align = t[2] == 64 ? 8 : 4;
        return true;
    case OpTypeVector: {
        uint32_t b, g, e, a;
        if (!measure(m, t[2], &b, &g, &e, &a))
            return false;
        *bytes = b * t[3];
        *align = a;
        switch (g) {
        case 0x1406:
            *gl_type = 0x8B50 + t[3] - 2;
            break;
        case 0x1404:
            *gl_type = 0x8B53 + t[3] - 2;
            break;
        case 0x1405:
            *gl_type = 0x8DC6 + t[3] - 2;
            break;
        case 0x140A:
            *gl_type = 0x8FFC + t[3] - 2;
            break;
        default:
            *gl_type = 0x8B57 + t[3] - 2;
            break;
        }
        return true;
    }
    case OpTypeMatrix: {
        const uint32_t *col = inst_of(m, t[2]);
        uint32_t b, g, e, a;
        if (!col || !measure(m, t[2], &b, &g, &e, &a))
            return false;
        static const uint32_t mats[3][3] = {{0x8B5A, 0x8B65, 0x8B66}, {0x8B67, 0x8B5B, 0x8B68}, {0x8B69, 0x8B6A, 0x8B5C}};
        uint32_t rows = col[3];
        *bytes = b * t[3];
        *align = a;
        *gl_type = t[3] >= 2 && t[3] <= 4 && rows >= 2 && rows <= 4 ? mats[t[3] - 2][rows - 2] : 0x1406;
        return true;
    }
    case OpTypeArray: {
        uint32_t b, g, e, a;
        const uint32_t *len = inst_of(m, t[3]);
        if (!len || !measure(m, t[2], &b, &g, &e, &a))
            return false;
        *bytes = b * len[3];
        *gl_type = g;
        *elements = len[3];
        *align = a;
        return true;
    }
    default:
        return false;
    }
}

void spirv_modes(const uint32_t *w, size_t n, MimeGpuStageInfo *info)
{
    for (size_t i = 5; i < n;) {
        uint32_t count = w[i] >> 16, op = w[i] & 0xFFFF;
        if (!count || i + count > n)
            break;
        if (op == OpExecutionMode) {
            uint32_t mode = w[i + 2], v = count > 3 ? w[i + 3] : 0;
            switch (mode) {
            case 0:
                info->geometry_invocations = v;
                break;
            case 1:
                info->evaluation_spacing = 0x0202;
                break;
            case 2:
                info->evaluation_spacing = 0x8E7C;
                break;
            case 3:
                info->evaluation_spacing = 0x8E7B;
                break;
            case 5:
                info->evaluation_ccw = 1;
                break;
            case 10:
                info->evaluation_point_mode = 1;
                break;
            case 19:
                info->geometry_input = 0x0000;
                break;
            case 20:
                info->geometry_input = 0x0001;
                break;
            case 21:
                info->geometry_input = 0x000A;
                break;
            case 22:
                info->geometry_input = 0x0004;
                info->evaluation_mode = 0x0004;
                break;
            case 23:
                info->geometry_input = 0x000C;
                break;
            case 24:
                info->evaluation_mode = 0x0007;
                break;
            case 25:
                info->evaluation_mode = 0x8E7A;
                break;
            case 26:
                info->geometry_vertices = info->control_vertices = v;
                break;
            case 27:
                info->geometry_output = 0x0000;
                break;
            case 28:
                info->geometry_output = 0x0003;
                break;
            case 29:
                info->geometry_output = 0x0005;
                break;
            default:
                break;
            }
        }
        i += count;
    }
}

/* names of the form "name", "name[0]" and "block.name". */
static bool name_matches(const char *want, const char *have)
{
    size_t n = strlen(have);
    if (!strncmp(want, have, n) && (!want[n] || !strcmp(want + n, "[0]")))
        return true;
    return false;
}

typedef struct Target {
    uint32_t id, member; /* the variable, or the block type and the member index. */
    bool is_member;
    uint32_t gl_type, elements, bytes, align;
} Target;

static uint32_t g_measure_failed;

static bool find_target(const Module *m, const char *want, Target *out)
{
    for (uint32_t id = 1; id <= m->bound; id++) {
        const uint32_t *v = m->inst[id];
        if (!v || (v[0] & 0xFFFF) != OpVariable || v[3] != 3)
            continue;
        const uint32_t *ptr = inst_of(m, v[1]);
        if (!ptr || (ptr[0] & 0xFFFF) != OpTypePointer)
            continue;
        uint32_t type = ptr[3];
        const uint32_t *t = inst_of(m, type);
        if (t && (t[0] & 0xFFFF) == OpTypeArray) {
            /* the per vertex arrays of a block belong to the stages before this one. */
            const uint32_t *e = inst_of(m, t[2]);
            if (e && (e[0] & 0xFFFF) == OpTypeStruct)
                continue;
        }
        if (t && (t[0] & 0xFFFF) == OpTypeStruct) {
            uint32_t members = (t[0] >> 16) - 2;
            for (uint32_t k = 0; k < members; k++) {
                char full[160];
                const char *mn = member_name(m, type, k);
                if (member_builtin(m, type, k))
                    snprintf(full, sizeof(full), "%s", mn);
                else
                    snprintf(full, sizeof(full), "%s.%s", m->name[type] ? m->name[type] : "", mn);
                if (!name_matches(want, full))
                    continue;
                out->id = type;
                out->member = k;
                out->is_member = true;
                return measure(m, t[2 + k], &out->bytes, &out->gl_type, &out->elements, &out->align);
            }
            continue;
        }
        if (m->name[id] && name_matches(want, m->name[id])) {
            out->id = id;
            out->is_member = false;
            bool ok = measure(m, type, &out->bytes, &out->gl_type, &out->elements, &out->align);
            if (!ok)
                g_measure_failed = t ? (t[0] & 0xFFFF) : 1;
            return ok;
        }
    }
    return false;
}

typedef struct Out {
    uint32_t *w;
    size_t n, cap;
} Out;

static void out_add(Out *o, const uint32_t *words, size_t count)
{
    if (o->n + count > o->cap) {
        o->cap = (o->n + count) * 2;
        o->w = realloc(o->w, o->cap * 4);
    }
    memcpy(o->w + o->n, words, count * 4);
    o->n += count;
}

/* An OpenGL attribute holds up to four doubles. A Vulkan input location
 * holds four 32-bit words. Keep the extra locations private to the host. */
typedef struct Fetch {
  const Module *m;
  SpirvVertexFetch *map;
  uint32_t next, word, pair, quad, ptr;
  uint32_t boolean, dbl, dzero, done, comps[3];
  Out vars, inputs, decorations, setup;
} Fetch;

static uint32_t double_width(const Module *m, uint32_t id, uint32_t *slots)
{
  uint32_t width = 1;
  *slots = 1;
  while (id < m->bound && m->inst[id]) {
    const uint32_t *t = m->inst[id];
    switch (t[0] & 0xffff) {
    case OpTypeArray: {
      const uint32_t *length = inst_of(m, t[3]);
      if (!length || (length[0] & 0xffff) != OpConstant ||
          !length[3] || length[3] > MIME_GPU_MAX_ATTRIBS / *slots) {
        *slots = 0;
        return 0;
      }
      *slots *= length[3];
      break;
    }
    case OpTypeMatrix:
      if (!t[3] || t[3] > MIME_GPU_MAX_ATTRIBS / *slots) {
        *slots = 0;
        return 0;
      }
      *slots *= t[3];
      break;
    case OpTypeVector:
      width = t[3];
      break;
    case OpTypeFloat:
      return t[2] == 64 ? width : 0;
    default:
      return 0;
    }
    id = t[2];
  }
  return 0;
}

static uint32_t double_input(const Module *m, uint32_t id)
{
  const uint32_t *v = inst_of(m, id);
  if (!v || (v[0] & 0xffff) != OpVariable || v[3] != SpvStorageClassInput)
    return 0;
  const uint32_t *ptr = inst_of(m, v[1]);
  if (!ptr || (ptr[0] & 0xffff) != OpTypePointer)
    return 0;
  uint32_t type = ptr[3], slots;
  return double_width(m, type, &slots) ? type : 0;
}

#define EMIT(out, op, ...) do { \
  uint32_t inst[] = {SpvOp##op, __VA_ARGS__}; \
  size_t size = sizeof(inst) / sizeof(*inst); \
  inst[0] |= (uint32_t)size << 16; \
  out_add(&(out), inst, size); \
} while (0)

static void fetch_types(Fetch *f)
{
  const Module *m = f->m;
  for (uint32_t i = 1; i < m->bound; i++) {
    const uint32_t *t = m->inst[i];
    if (!t)
      continue;
    uint32_t op = t[0] & 0xffff;
    if (op == OpTypeInt && t[2] == 32 && !t[3])
      f->word = i;
    else if (op == OpTypeBool)
      f->boolean = i;
    else if (op == OpTypeFloat && t[2] == 64)
      f->dbl = i;
  }
  if (!f->word) {
    f->word = f->next++;
    EMIT(f->vars, TypeInt, f->word, 32, 0);
  }
  if (!f->boolean) {
    f->boolean = f->next++;
    EMIT(f->vars, TypeBool, f->boolean);
  }
  if (!f->dbl) {
    f->dbl = f->next++;
    EMIT(f->vars, TypeFloat, f->dbl, 64);
  }
  for (uint32_t i = 1; i < m->bound; i++) {
    const uint32_t *t = m->inst[i];
    if (!t || (t[0] & 0xffff) != OpTypeVector || t[2] != f->word)
      continue;
    if (t[3] == 2)
      f->pair = i;
    if (t[3] == 4)
      f->quad = i;
  }
  if (!f->pair) {
    f->pair = f->next++;
    EMIT(f->vars, TypeVector, f->pair, f->word, 2);
  }
  if (!f->quad) {
    f->quad = f->next++;
    EMIT(f->vars, TypeVector, f->quad, f->word, 4);
  }
  f->ptr = f->next++;
  EMIT(f->vars, TypePointer, f->ptr, SpvStorageClassInput, f->quad);
  for (uint32_t i = 0; i < 3; i++) {
    f->comps[i] = f->next++;
    EMIT(f->vars, Constant, f->word, f->comps[i], i + 1);
  }
  f->dzero = f->next++;
  EMIT(f->vars, Constant, f->dbl, f->dzero, 0u, 0u);
  f->done = f->next++;
  EMIT(f->vars, Constant, f->dbl, f->done, 0u, 0x3ff00000u);
}

static uint32_t fetch_value(Fetch *f, uint32_t type, uint32_t *slot)
{
  const uint32_t *t = f->m->inst[type];
  uint32_t op = t[0] & 0xffff;
  uint32_t values[MIME_GPU_MAX_ATTRIBS], count;
  if (op == OpTypeArray || op == OpTypeMatrix) {
    count = op == OpTypeMatrix ? t[3] : f->m->inst[t[3]][3];
    for (uint32_t i = 0; i < count; i++)
      values[i] = fetch_value(f, t[2], slot);
  }
  else {
    uint32_t loc = (*slot)++, words = 0, spec = 0;
    count = op == OpTypeVector ? t[3] : 1;
    if (count > 1) {
      spec = f->next++;
      f->map->narrow |= 1u << loc;
      EMIT(f->decorations, Decorate, spec, SpvDecorationSpecId,
           f->map->spec_base + loc);
      EMIT(f->vars, SpecConstant, f->word, spec, count);
    }
    for (uint32_t i = 0; i < count; i++) {
      if (!(i & 1)) {
        uint32_t input = f->next++;
        uint32_t at = i ? f->map->high[loc] - 1u : loc;
        out_add(&f->inputs, &input, 1);
        EMIT(f->decorations, Decorate, input, SpvDecorationLocation, at);
        EMIT(f->vars, Variable, f->ptr, input, SpvStorageClassInput);
        words = f->next++;
        EMIT(f->setup, Load, f->quad, words, input);
      }
      uint32_t pair = f->next++, low = (i & 1) * 2;
      EMIT(f->setup, VectorShuffle, f->pair, pair, words, words, low, low + 1);
      uint32_t raw = f->next++;
      EMIT(f->setup, Bitcast, count == 1 ? type : t[2], raw, pair);
      if (i > 0) {
        uint32_t has = f->next++;
        EMIT(f->setup, UGreaterThan, f->boolean, has, spec, f->comps[i - 1]);
        values[i] = f->next++;
        EMIT(f->setup, Select, f->dbl, values[i], has, raw,
             i == 3 ? f->done : f->dzero);
      }
      else {
        values[i] = raw;
      }
    }
    if (count == 1)
      return values[0];
  }
  uint32_t result = f->next++;
  uint32_t header[] = {
    ((count + 3) << 16) | SpvOpCompositeConstruct, type, result
  };
  out_add(&f->setup, header, 3);
  out_add(&f->setup, values, count);
  return result;
}

static bool fetch_inputs(Fetch *f, bool native, uint32_t limit)
{
  const Module *m = f->m;
  uint32_t used = 0, wide = 0, inputs[MIME_GPU_MAX_ATTRIBS] = {};
  for (size_t i = 5; i < m->n; i += m->w[i] >> 16) {
    const uint32_t *x = m->w + i;
    uint32_t count = x[0] >> 16;
    if ((x[0] & 0xffff) != OpDecorate || count < 4)
      continue;
    if (x[2] == SpvDecorationSpecId &&
        x[3] >= f->map->spec_base) {
      f->map->spec_base = x[3] + 1;
      continue;
    }
    if (x[2] != SpvDecorationLocation)
      continue;
    const uint32_t *v = inst_of(m, x[1]);
    if (!v || (v[0] & 0xffff) != OpVariable || v[3] != SpvStorageClassInput)
      continue;
    const uint32_t *pt = inst_of(m, v[1]);
    if (!pt || (pt[0] & 0xffff) != OpTypePointer)
      continue;
    uint32_t loc = x[3], slots;
    uint32_t width = double_width(m, pt[3], &slots);
    if (loc >= MIME_GPU_MAX_ATTRIBS || !slots ||
        slots > MIME_GPU_MAX_ATTRIBS - loc)
      return false;
    uint32_t mask = ((1u << slots) - 1) << loc;
    if ((width && (used & mask)) || (f->map->packed & mask))
      return false;
    used |= mask;
    if (width) {
      inputs[loc] = x[1];
      f->map->packed |= mask;
      if (width > 2)
        wide |= mask;
    }
  }
  if (!f->map->packed || (native && !wide)) {
    f->map->packed = 0;
    f->map->narrow = 0;
    f->map->spec_base = 0;
    return true;
  }
  uint32_t free_slots = ~used & (limit >= 32 ? UINT32_MAX : (1u << limit) - 1);
  while (wide) {
    if (!free_slots)
      return false;
    uint32_t high = (uint32_t)__builtin_ctz(free_slots);
    f->map->high[__builtin_ctz(wide)] = (uint8_t)(high + 1);
    free_slots &= free_slots - 1;
    wide &= wide - 1;
  }
  fetch_types(f);
  for (uint32_t i = 0; i < MIME_GPU_MAX_ATTRIBS; i++) {
    if (!inputs[i])
      continue;
    uint32_t slot = i, type = double_input(m, inputs[i]);
    uint32_t value = fetch_value(f, type, &slot);
    EMIT(f->setup, Store, inputs[i], value);
  }
  return true;
}

#undef EMIT

bool spirv_vertex_fetch(uint32_t **code, size_t *words, bool native,
                        uint32_t limit, SpirvVertexFetch *fetch)
{
  const uint32_t *w = *code;
  size_t n = *words, at = 5;
  while (at < n && (w[at] & 0xffff) == OpCapability &&
         w[at + 1] != SpvCapabilityFloat64)
    at += w[at] >> 16;
  if (at >= n || (w[at] & 0xffff) != OpCapability)
    return true;

  Module m;
  if (!module_open(&m, w, n))
    return false;
  uint32_t entry_count = 0;
  for (size_t i = 5; i < n; i += w[i] >> 16) {
    const uint32_t *x = w + i;
    uint32_t op = x[0] & 0xffff, count = x[0] >> 16;
    if (op == OpEntryPoint) {
      if (count < 4 || !memchr(x + 3, 0, (size_t)(count - 3) * sizeof(uint32_t))) {
        module_close(&m);
        return false;
      }
      entry_count++;
    }
  }
  if (entry_count != 1) {
    module_close(&m);
    return true;
  }
  Fetch f = {.m = &m, .map = fetch, .next = m.bound};
  bool ok = fetch_inputs(&f, native, limit);
  if (!ok || !fetch->packed) {
    module_close(&m);
    return ok;
  }

  /* Keep the original inputs as private variables, including all pointers
   * into matrix columns and array elements. Initialize them once in main. */
  Out r = {};
  out_add(&r, w, 5);
  r.w[3] = f.next;
  uint32_t entry = 0;
  bool main = false, setup = false;
  for (size_t i = 5; i < n; i += w[i] >> 16) {
    const uint32_t *x = w + i;
    uint32_t op = x[0] & 0xffff, count = x[0] >> 16;
    if (op == OpEntryPoint) {
      entry = x[2];
      size_t start = r.n, first = 4 + strlen(literal(x + 3)) / 4;
      out_add(&r, x, first);
      for (size_t k = first; k < count; k++)
        if (!double_input(&m, x[k]))
          out_add(&r, x + k, 1);
      out_add(&r, f.inputs.w, f.inputs.n);
      r.w[start] = ((uint32_t)(r.n - start) << 16) | op;
      continue;
    }
    if (op == OpDecorate && x[2] == SpvDecorationLocation &&
        double_input(&m, x[1]))
      continue;
    if (f.decorations.n && op >= SpvOpTypeVoid && op <= OpTypePointer) {
      out_add(&r, f.decorations.w, f.decorations.n);
      f.decorations.n = 0;
    }
    if (op == SpvOpFunction) {
      main = x[2] == entry;
      if (f.vars.n) {
        out_add(&r, f.vars.w, f.vars.n);
        f.vars.n = 0;
      }
    }
    if (setup && op != OpVariable && op != SpvOpLine && op != SpvOpNoLine) {
      out_add(&r, f.setup.w, f.setup.n);
      setup = false;
    }
    if (main && op == SpvOpLabel) {
      main = false;
      setup = true;
    }
    size_t pos = r.n;
    out_add(&r, x, count);
    uint32_t slots;
    if (op == OpTypePointer && x[2] == SpvStorageClassInput &&
        double_width(&m, x[3], &slots))
      r.w[pos + 2] = SpvStorageClassPrivate;
    if (op == OpVariable && double_input(&m, x[2]))
      r.w[pos + 3] = SpvStorageClassPrivate;
  }
  free(f.setup.w);
  free(f.vars.w);
  free(f.inputs.w);
  free(f.decorations.w);
  module_close(&m);
  free(*code);
  *code = r.w;
  *words = r.n;
  return true;
}

bool spirv_feedback(const uint32_t *w, size_t n, const char *names, size_t names_len, bool separate, uint32_t **out_w,
                    size_t *out_n, SpirvFeedback *fb, char *error, size_t error_size)
{
    Module m;
    memset(fb, 0, sizeof(*fb));
    if (!module_open(&m, w, n)) {
        module_close(&m);
        snprintf(error, error_size, "transform feedback: bad module");
        return false;
    }
    Out decorations = {};
    uint32_t buffer = 0, offset = 0;
    bool ok = true;
    struct {
        Target t;
        uint32_t buffer, offset;
    } placed[SPIRV_MAX_FEEDBACK];
    uint32_t placed_count = 0;
    const char *p = names, *end = names + names_len;
    while (p < end && ok) {
        const char *name = p;
        p += strlen(p) + 1;
        MimeGpuFeedbackInfo *info = &fb->info[fb->count];
        if (fb->count == SPIRV_MAX_FEEDBACK) {
            snprintf(error, error_size, "too many transform feedback varyings");
            ok = false;
            break;
        }
        snprintf(fb->names[fb->count], sizeof(fb->names[0]), "%s", name);
        if (!strcmp(name, "gl_NextBuffer")) {
            if (!separate) {
                buffer++;
                offset = 0;
            }
            info->buffer = buffer;
            fb->count++;
            continue;
        }
        if (!strncmp(name, "gl_SkipComponents", 17) && name[17] >= '1' && name[17] <= '4') {
            uint32_t c = (uint32_t)(name[17] - '0');
            info->size = c;
            if (separate)
                buffer++;
            info->buffer = buffer;
            if (!separate) {
                offset += c * 4;
                fb->stride[buffer] = offset;
            }
            fb->count++;
            continue;
        }
        Target t;
        if (!find_target(&m, name, &t)) {
            char have[100] = "";
            for (uint32_t id = 1; id <= m.bound; id++) {
                const uint32_t *v = m.inst[id];
                if (v && (v[0] & 0xFFFF) == OpVariable && v[3] == 3 && m.name[id] && strlen(have) + strlen(m.name[id]) < 90)
                    snprintf(have + strlen(have), sizeof(have) - strlen(have), " %s", m.name[id]);
            }
            snprintf(error, error_size, "transform feedback varying %s is not an output of the last stage (%u), which has:%s", name,
                     g_measure_failed, have);
            ok = false;
            break;
        }
        if (separate)
            offset = 0;
        offset = (offset + t.align - 1) & ~(t.align - 1);
        if (buffer >= MIME_GPU_MAX_XFB_BUFFERS) {
            snprintf(error, error_size, "transform feedback needs more than %d buffers", MIME_GPU_MAX_XFB_BUFFERS);
            ok = false;
            break;
        }
        info->gl_type = t.gl_type;
        info->size = t.elements;
        info->buffer = buffer;
        placed[placed_count].t = t;
        placed[placed_count].buffer = buffer;
        placed[placed_count].offset = offset;
        placed_count++;
        offset += t.bytes;
        fb->stride[buffer] = offset;
        if (separate)
            buffer++;
        fb->count++;
    }
    fb->buffers = separate ? buffer : buffer + 1;
    if (ok) {
        for (uint32_t i = 0; i < placed_count; i++) {
            const Target *t = &placed[i].t;
            uint32_t d[3][5];
            uint32_t values[3] = {placed[i].buffer, fb->stride[placed[i].buffer], placed[i].offset};
            static const uint32_t kinds[3] = {DecXfbBuffer, DecXfbStride, DecOffset};
            for (int k = 0; k < 3; k++) {
                if (t->is_member) {
                    d[k][0] = (5u << 16) | OpMemberDecorate;
                    d[k][1] = t->id;
                    d[k][2] = t->member;
                    d[k][3] = kinds[k];
                    d[k][4] = values[k];
                    out_add(&decorations, d[k], 5);
                } else {
                    d[k][0] = (4u << 16) | OpDecorate;
                    d[k][1] = t->id;
                    d[k][2] = kinds[k];
                    d[k][3] = values[k];
                    out_add(&decorations, d[k], 4);
                }
            }
        }
        /* where the new instructions go. */
        size_t cap_at = 5, mode_at = 5, deco_at = n;
        uint32_t entry = 0;
        bool past_types = false;
        for (size_t i = 5; i < n;) {
            uint32_t count = w[i] >> 16, op = w[i] & 0xFFFF;
            if (op == OpCapability)
                cap_at = i + count;
            if (op == OpEntryPoint) {
                if (!entry)
                    entry = w[i + 2];
                mode_at = i + count;
            }
            if (op == OpExecutionMode || op == OpExecutionModeId)
                mode_at = i + count;
            if (!past_types && ((op >= 19 && op <= 39) || (op >= 41 && op <= 52) || op == 54 || op == 59)) {
                deco_at = i;
                past_types = true;
            }
            i += count;
        }
        Out r = {};
        uint32_t cap[2] = {(2u << 16) | OpCapability, 53};
        uint32_t mode[3] = {(3u << 16) | OpExecutionMode, entry, 11};
        out_add(&r, w, cap_at);
        out_add(&r, cap, 2);
        out_add(&r, w + cap_at, mode_at - cap_at);
        out_add(&r, mode, 3);
        out_add(&r, w + mode_at, deco_at - mode_at);
        out_add(&r, decorations.w, decorations.n);
        out_add(&r, w + deco_at, n - deco_at);
        *out_w = r.w;
        *out_n = r.n;
    }
    free(decorations.w);
    module_close(&m);
    return ok;
}

enum { DecLocation = 30, DecIndex = 32 };

/* the locations and indices glBindFragDataLocationIndexed gave to the outputs named in table ("name\0location\0index\0"). */
bool spirv_bind_outputs(const uint32_t *w, size_t n, const char *table, size_t table_len, uint32_t **out_w, size_t *out_n)
{
    Module m;
    if (!module_open(&m, w, n)) {
        module_close(&m);
        return false;
    }
    uint32_t *copy = nullptr;
    Out decorations = {};
    const char *p = table, *end = table + table_len;
    while (p < end) {
        const char *name = p;
        p += strlen(p) + 1;
        if (p >= end)
            break;
        uint32_t location = (uint32_t)atoi(p);
        p += strlen(p) + 1;
        if (p >= end)
            break;
        uint32_t index = (uint32_t)atoi(p);
        p += strlen(p) + 1;
        uint32_t id = 0;
        for (uint32_t v = 1; v <= m.bound && !id; v++) {
            const uint32_t *x = m.inst[v];
            if (x && (x[0] & 0xFFFF) == OpVariable && x[3] == 3 && m.name[v] && !strcmp(m.name[v], name))
                id = v;
        }
        if (!id)
            continue;
        if (!copy) {
            copy = malloc(n * 4);
            if (!copy) {
                free(decorations.w);
                module_close(&m);
                return false;
            }
            memcpy(copy, w, n * 4);
        }
        bool has_location = false, has_index = false;
        for (size_t i = 5; i < n;) {
            uint32_t count = w[i] >> 16, op = w[i] & 0xFFFF;
            if (op == OpDecorate && w[i + 1] == id) {
                if (w[i + 2] == DecLocation) {
                    copy[i + 3] = location;
                    has_location = true;
                } else if (w[i + 2] == DecIndex) {
                    copy[i + 3] = index;
                    has_index = true;
                }
            }
            i += count;
        }
        uint32_t d[4] = {(4u << 16) | OpDecorate, id, 0, 0};
        if (!has_location) {
            d[2] = DecLocation;
            d[3] = location;
            out_add(&decorations, d, 4);
        }
        if (!has_index && index) {
            d[2] = DecIndex;
            d[3] = index;
            out_add(&decorations, d, 4);
        }
    }
    if (!copy) {
        free(decorations.w);
        module_close(&m);
        return false;
    }
    if (!decorations.n) {
        free(decorations.w);
        module_close(&m);
        *out_w = copy;
        *out_n = n;
        return true;
    }
    size_t deco_at = n;
    for (size_t i = 5; i < n;) {
        uint32_t count = w[i] >> 16, op = w[i] & 0xFFFF;
        if ((op >= 19 && op <= 39) || (op >= 41 && op <= 52) || op == 54 || op == 59) {
            deco_at = i;
            break;
        }
        i += count;
    }
    Out r = {};
    r.cap = n + decorations.n;
    r.w = malloc(r.cap * 4);
    if (!r.w) {
        free(copy);
        free(decorations.w);
        module_close(&m);
        return false;
    }
    memcpy(r.w, copy, deco_at * 4);
    memcpy(r.w + deco_at, decorations.w, decorations.n * 4);
    memcpy(r.w + deco_at + decorations.n, copy + deco_at, (n - deco_at) * 4);
    r.n = n + decorations.n;
    free(copy);
    free(decorations.w);
    module_close(&m);
    *out_w = r.w;
    *out_n = r.n;
    return true;
}

static bool has_var_builtin(const uint32_t *w, size_t n, uint32_t id, uint32_t builtin)
{
    for (size_t i = 5; i < n;) {
        uint32_t count = w[i] >> 16, op = w[i] & 0xFFFF;
        if (op == OpDecorate && count >= 4 && w[i + 1] == id && w[i + 2] == DecBuiltIn && w[i + 3] == builtin)
            return true;
        i += count;
    }
    return false;
}

static bool find_member_builtin(const uint32_t *w, size_t n, uint32_t type, uint32_t builtin, uint32_t *member)
{
    for (size_t i = 5; i < n;) {
        uint32_t count = w[i] >> 16, op = w[i] & 0xFFFF;
        if (op == OpMemberDecorate && count >= 5 && w[i + 1] == type && w[i + 3] == DecBuiltIn && w[i + 4] == builtin) {
            *member = w[i + 2];
            return true;
        }
        i += count;
    }
    return false;
}

bool spirv_clip_mask(const uint32_t *w, size_t n, uint32_t **out_w, size_t *out_n)
{
    /* glslang can declare ClipDistance in gl_PerVertex without using it. */
    bool clips = false;
    for (size_t i = 5; i + 1 < n && (w[i] & 0xFFFF) == OpCapability && w[i] >> 16 == 2; i += 2)
        clips |= w[i + 1] == CapClipDistance;
    if (!clips)
        return false;

    Module m;
    if (!module_open(&m, w, n)) {
        module_close(&m);
        return false;
    }
    uint32_t exec_model = 0, entry_id = 0;
    size_t deco_at = 0, func_at = 0;
    uint32_t t_bool = 0, t_u32 = 0;
    for (size_t i = 5; i < n;) {
        uint32_t count = w[i] >> 16, op = w[i] & 0xFFFF;
        if (op == OpEntryPoint && !entry_id) {
            exec_model = w[i + 1];
            entry_id = w[i + 2];
        }
        if (!deco_at && ((op >= 19 && op <= 39) || (op >= 41 && op <= 52) || op == 54 || op == 59))
            deco_at = i;
        if (!func_at && op == 54)
            func_at = i;
        if (op == OpTypeBool)
            t_bool = w[i + 1];
        else if (op == OpTypeInt && count >= 4 && w[i + 2] == 32 && w[i + 3] == 0)
            t_u32 = w[i + 1];
        i += count;
    }
    uint32_t clip_var = 0, clip_member = 0, t_f32 = 0, clip_len = 0;
    bool is_member = false;
    for (uint32_t id = 1; id <= m.bound && !clip_var; id++) {
        const uint32_t *v = m.inst[id];
        if (!v || (v[0] & 0xFFFF) != OpVariable || v[3] != 3)
            continue;
        const uint32_t *ptr = m.inst[v[1]];
        if (!ptr || (ptr[0] & 0xFFFF) != OpTypePointer || ptr[2] != 3)
            continue;
        uint32_t pt_id = ptr[3];
        const uint32_t *pt = m.inst[pt_id];
        if (!pt)
            continue;
        const uint32_t *arr = nullptr;
        if ((pt[0] & 0xFFFF) == OpTypeArray && has_var_builtin(w, n, id, 3)) {
            arr = pt;
            is_member = false;
        } else if ((pt[0] & 0xFFFF) == OpTypeStruct && find_member_builtin(w, n, pt_id, 3, &clip_member)) {
            uint32_t members = (pt[0] >> 16) - 2;
            if (clip_member < members) {
                arr = m.inst[pt[2 + clip_member]];
                is_member = true;
            }
        }
        if (!arr || (arr[0] & 0xFFFF) != OpTypeArray)
            continue;
        const uint32_t *elem = m.inst[arr[2]];
        const uint32_t *len_c = m.inst[arr[3]];
        if (!elem || (elem[0] & 0xFFFF) != OpTypeFloat || elem[2] != 32)
            continue;
        if (!len_c || (len_c[0] & 0xFFFF) != OpConstant || !len_c[3])
            continue;
        clip_var = id;
        t_f32 = arr[2];
        clip_len = len_c[3] > 8 ? 8 : len_c[3];
    }
    if (!clip_var || !entry_id || !deco_at || !func_at) {
        module_close(&m);
        return false;
    }

    uint32_t t_ptr_out_f32 = 0, t_ptr_pc_u32 = 0;
    for (size_t i = 5; i < func_at;) {
        uint32_t count = w[i] >> 16, op = w[i] & 0xFFFF;
        if (op == OpTypePointer && count >= 4) {
            if (w[i + 2] == 3 && w[i + 3] == t_f32)
                t_ptr_out_f32 = w[i + 1];
            else if (t_u32 && w[i + 2] == 9 && w[i + 3] == t_u32)
                t_ptr_pc_u32 = w[i + 1];
        }
        i += count;
    }

    uint32_t next_id = m.bound;
    Out decos = {}, globals = {};
    if (!t_bool) {
        t_bool = next_id++;
        uint32_t inst[2] = {(2u << 16) | OpTypeBool, t_bool};
        out_add(&globals, inst, 2);
    }
    if (!t_u32) {
        t_u32 = next_id++;
        uint32_t inst[4] = {(4u << 16) | OpTypeInt, t_u32, 32, 0};
        out_add(&globals, inst, 4);
    }
    if (!t_ptr_out_f32) {
        t_ptr_out_f32 = next_id++;
        uint32_t inst[4] = {(4u << 16) | OpTypePointer, t_ptr_out_f32, 3, t_f32};
        out_add(&globals, inst, 4);
    }
    if (!t_ptr_pc_u32) {
        t_ptr_pc_u32 = next_id++;
        uint32_t inst[4] = {(4u << 16) | OpTypePointer, t_ptr_pc_u32, 9, t_u32};
        out_add(&globals, inst, 4);
    }
    uint32_t t_pc_struct = next_id++;
    uint32_t t_ptr_pc_struct = next_id++;
    uint32_t v_pc = next_id++;
    {
        uint32_t d_block[3] = {(3u << 16) | OpDecorate, t_pc_struct, DecBlock};
        uint32_t d_off[5] = {(5u << 16) | OpMemberDecorate, t_pc_struct, 0, DecOffset, 0};
        out_add(&decos, d_block, 3);
        out_add(&decos, d_off, 5);
        uint32_t s_inst[3] = {(3u << 16) | OpTypeStruct, t_pc_struct, t_u32};
        uint32_t p_inst[4] = {(4u << 16) | OpTypePointer, t_ptr_pc_struct, 9, t_pc_struct};
        out_add(&globals, s_inst, 3);
        out_add(&globals, p_inst, 4);
    }
    uint32_t c_u0 = next_id++;
    {
        uint32_t c0[4] = {(4u << 16) | OpConstant, t_u32, c_u0, 0};
        out_add(&globals, c0, 4);
    }
    uint32_t c_idx[8], c_bit[8];
    for (uint32_t k = 0; k < clip_len; k++) {
        if (k == 0) {
            c_idx[0] = c_u0;
        } else {
            c_idx[k] = next_id++;
            uint32_t ci[4] = {(4u << 16) | OpConstant, t_u32, c_idx[k], k};
            out_add(&globals, ci, 4);
        }
        c_bit[k] = next_id++;
        uint32_t cb[4] = {(4u << 16) | OpConstant, t_u32, c_bit[k], 1u << k};
        out_add(&globals, cb, 4);
    }
    uint32_t c_member = c_u0;
    if (is_member && clip_member != 0) {
        c_member = next_id++;
        uint32_t cm[4] = {(4u << 16) | OpConstant, t_u32, c_member, clip_member};
        out_add(&globals, cm, 4);
    }
    uint32_t c_f1 = next_id++;
    {
        uint32_t cf[4] = {(4u << 16) | OpConstant, t_f32, c_f1, 0x3F800000u};
        uint32_t vp[4] = {(4u << 16) | OpVariable, t_ptr_pc_struct, v_pc, 9};
        out_add(&globals, cf, 4);
        out_add(&globals, vp, 4);
    }

    Out r = {};
    out_add(&r, w, deco_at);
    out_add(&r, decos.w, decos.n);
    out_add(&r, w + deco_at, func_at - deco_at);
    out_add(&r, globals.w, globals.n);

    bool in_entry = false, injected = false;
    for (size_t i = func_at; i < n;) {
        uint32_t count = w[i] >> 16, op = w[i] & 0xFFFF;
        if (op == 54 && count >= 3)
            in_entry = (w[i + 2] == entry_id);
        else if (op == 56)
            in_entry = false;

        bool gate = exec_model == 3 ? (op == OpEmitVertex || op == OpEmitStreamVertex) : (in_entry && op == 253);
        if (gate) {
            uint32_t p_mask = next_id++, mask = next_id++;
            uint32_t ac_m[5] = {(5u << 16) | 65, t_ptr_pc_u32, p_mask, v_pc, c_u0};
            uint32_t ld_m[4] = {(4u << 16) | 61, t_u32, mask, p_mask};
            out_add(&r, ac_m, 5);
            out_add(&r, ld_m, 4);
            for (uint32_t k = 0; k < clip_len; k++) {
                uint32_t p_clip = next_id++, old_v = next_id++, and_v = next_id++, off_v = next_id++, sel_v = next_id++;
                if (is_member) {
                    uint32_t ac[6] = {(6u << 16) | 65, t_ptr_out_f32, p_clip, clip_var, c_member, c_idx[k]};
                    out_add(&r, ac, 6);
                } else {
                    uint32_t ac[5] = {(5u << 16) | 65, t_ptr_out_f32, p_clip, clip_var, c_idx[k]};
                    out_add(&r, ac, 5);
                }
                uint32_t ld[4] = {(4u << 16) | 61, t_f32, old_v, p_clip};
                uint32_t ba[5] = {(5u << 16) | 199, t_u32, and_v, mask, c_bit[k]};
                uint32_t eq[5] = {(5u << 16) | 170, t_bool, off_v, and_v, c_u0};
                uint32_t sl[6] = {(6u << 16) | 169, t_f32, sel_v, off_v, c_f1, old_v};
                uint32_t st[3] = {(3u << 16) | 62, p_clip, sel_v};
                out_add(&r, ld, 4);
                out_add(&r, ba, 5);
                out_add(&r, eq, 5);
                out_add(&r, sl, 6);
                out_add(&r, st, 3);
            }
            injected = true;
        }
        out_add(&r, w + i, count);
        i += count;
    }

    free(decos.w);
    free(globals.w);
    module_close(&m);
    if (!injected) {
        free(r.w);
        return false;
    }
    r.w[3] = next_id;
    *out_w = r.w;
    *out_n = r.n;
    return true;
}
