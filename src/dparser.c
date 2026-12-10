#define _GNU_SOURCE

#include <stdio.h>
#include <stdlib.h>
#include <stdbool.h>
#include <string.h>
#include <stdlib.h>
#include <unistd.h>
#include <libgen.h>

#include "dtypes.h"
#include "dparser.h"
#include "dlex.h"
#include "deval.h"

#include "dbuiltin.h"


#define LOCAL_SIZE_FACTOR 10

#define DISABLE_REFR_PROCESS() parser.is_refr = 0
#define ENABLE_REFR_PROCESS()  parser.is_refr = 1

extern int is_teractive_mode;
parser_state parser;
parser_builder* current = NULL;

/**
 * Module List
 * 
 * used in the parser to determine 
 * whether functions have external references,
 * ignoring modules for optimization.
 */
const char *str_module_list[] = {
 "Math",
 "TCPServer",
 "Http",
 "List",
 "Frame",
 "Number",
 "Core",
 "Os",
 "Error",
 NULL,
};

static void push_state(parser_state* psr, parser_mode new_mode) {
  if (psr->machine.top < MAX_STATE_STACK - 1) {
    psr->machine.stack[++psr->machine.top] = new_mode;
  }
}

static parser_mode pop_state(parser_state* psr) {
  if (psr->machine.top > 0) {
    return psr->machine.stack[psr->machine.top--];
  }
  return PS_DEFAULT;
}

static bool is_in_state(parser_mode mode) {
  int i;
  for (i = parser.machine.top; i >= 0; i--) {
    if (parser.machine.stack[i] == mode) {
      return true;
    }
  }
  return false;
}

static bool is_pipe_active() {
  int i;
  for (i = parser.machine.top; i >= 0; i--) {
    parser_mode m = parser.machine.stack[i];
    if (m == PS_IN_PIPE) return true;
    if (m == PS_IN_ARGS || m == PS_ASSIGNMENT) return false;
  }
  return false;
}

static d_local_registers* create_local_registers() {
  d_local_registers* l = (d_local_registers*) malloc(sizeof(d_local_registers));
  l->length = 0;
  l->capacity = LOCAL_SIZE_FACTOR;
  l->vars = (char**) malloc(sizeof(char*) * l->capacity);
  return l;
}

static void init_locals(parser_state* psr) {
  psr->locals_length = 1;
  psr->locals_capacity = 10;
  psr->locals = (d_local_registers**) malloc(sizeof(d_local_registers*) * psr->locals_capacity);

  psr->locals[0] = create_local_registers();
}

/**
 * when a new function is created
 * we need the locals to manager definitions
 */
static void new_locals_register(parser_state* psr) {
  if (psr->locals_length >= psr->locals_capacity) {
    psr->locals_capacity += 4;
    psr->locals = (d_local_registers**) realloc(psr->locals, sizeof(d_local_registers*) * psr->locals_capacity);
  }

  psr->locals[psr->locals_length++] = create_local_registers();
}

static void put_local(parser_state* psr, char* name) {
  d_local_registers* lc = psr->locals[psr->locals_length -1];
  
  if (lc->length >= lc->capacity) {
    lc->capacity += LOCAL_SIZE_FACTOR;
    lc->vars = (char**) realloc(lc->vars, sizeof(char*) * lc->capacity);
  }

  size_t size = strlen(name);
  char* new_name = (char*) malloc(sizeof(char) * size + 1);
  strcpy(new_name, name);
  new_name[size] = '\0';

  lc->vars[lc->length++] = new_name;
}

static int get_local(parser_state* psr, char* name) {
  int i;
  d_local_registers* lc = psr->locals[psr->locals_length -1];
  for (i = lc->length - 1; i >= 0; i--) {
    if (strcmp(lc->vars[i], name) == 0) {
      return i;
    }
  }

  return -1;
}

/**
 * The slot of a local variable is its position in the register of the
 * function: the same name is always the same slot, an assignment to an
 * existing variable writes its slot. The VM reads and writes a local by
 * slot, the names are only kept for the cases that need them.
 */
static int define_local(d_vm* vm, char* name) {
  d_instructions* instr = vm->active_instr;
  int slot = get_local(&parser, name);

  if (slot >= 0) return slot;

  put_local(&parser, name);
  slot = parser.locals[parser.locals_length - 1]->length - 1;

  if (slot >= instr->local_names_cap) {
    instr->local_names_cap = instr->local_names_cap == 0 ? 8 : instr->local_names_cap * 2;
    instr->local_names = (char**) realloc(instr->local_names, sizeof(char*) * instr->local_names_cap);
    vm->gc_meta->bytes += sizeof(char*) * (size_t) (instr->local_names_cap / 2 > 0 ? instr->local_names_cap / 2 : instr->local_names_cap);
  }

  instr->local_names[slot] = name;
  instr->local_range = slot + 1;
  return slot;
}

/* "name/2" is a call of "name" */
static int get_local_without_arity(parser_state* psr, char* name) {
  char* slash = strrchr(name, '/');
  if (slash == NULL) return get_local(psr, name);

  *slash = '\0';
  int r = get_local(psr, name);
  *slash = '/';
  return r;
}

static void remove_locals_registers(parser_state* psr) {
  int i;
  d_local_registers* lc = psr->locals[psr->locals_length -1];
  for (i = 0; i < lc->length; i++) {
    free(lc->vars[i]);
  }

  free(lc->vars);
  free(lc);
  psr->locals_length--;

  if (psr->locals_length == 0) {
    psr->locals_length++;
    psr->locals[0] = create_local_registers();
  }

  DISABLE_REFR_PROCESS();
}

/* releases the locals of every scope (end of a build) */
static void free_all_locals(parser_state* psr) {
  int i, j;
  for (i = 0; i < psr->locals_length; i++) {
    d_local_registers* lc = psr->locals[i];
    for (j = 0; j < lc->length; j++) {
      free(lc->vars[j]);
    }
    free(lc->vars);
    free(lc);
  }

  free(psr->locals);
  psr->locals = NULL;
  psr->locals_length = 0;
  psr->locals_capacity = 0;
}

static operation_line op_lines[] = {
  make_op_line(DTK_PAR_OPEN,  process_grouping,    process_call,   iCALL),
  make_op_line(DTK_PAR_CLOSE, NULL,                NULL,           iNONE),
  make_op_line(DTK_BKT_OPEN,  process_list,        NULL,           iCALL),
  make_op_line(DTK_BKT_CLOSE, NULL,                NULL,           iNONE),
  make_op_line(DTK_CBR_OPEN,  process_frame,       NULL,           iNONE),
  make_op_line(DTK_CBR_CLOSE, NULL,                NULL,           iNONE),
  make_op_line(DTK_DO,        process_do,          NULL,           iNONE),
  make_op_line(DTK_END,       NULL,                NULL,           iNONE),
  make_op_line(DTK_COMMA,     NULL,                NULL,           iNONE),
  make_op_line(DTK_DOT,       NULL,                process_dot,    iCALL),
  make_op_line(DTK_SUB,       process_unary,       process_binary, iTERM),
  make_op_line(DTK_ADD,       NULL,                process_binary, iTERM),
  make_op_line(DTK_DIV,       NULL,                process_binary, iFACTOR),
  make_op_line(DTK_MUL,       NULL,                process_binary, iFACTOR),
  make_op_line(DTK_BNG,       process_unary,       NULL,           iNONE),
  make_op_line(DTK_BNG_EQ,    NULL,                process_binary, iEQUALITY),
  make_op_line(DTK_EQ,        NULL,                NULL,           iNONE),
  make_op_line(DTK_DEQ,       NULL,                process_binary, iEQUALITY),
  make_op_line(DTK_BG,        NULL,                process_binary, iDIFF),
  make_op_line(DTK_BE,        NULL,                process_binary, iDIFF),
  make_op_line(DTK_LS,        NULL,                process_binary, iDIFF),
  make_op_line(DTK_LE,        NULL,                process_binary, iDIFF),
  make_op_line(DTK_GG,        NULL,                NULL,           iNONE),
  make_op_line(DTK_PIPE,      NULL,                process_pipe,   iTERM),
  make_op_line(DTK_PIPE_SAFE, NULL,                process_pipe_safe, iTERM),
  make_op_line(DTK_QMARK,     NULL,                process_protected, iCALL),
  make_op_line(DTK_AMP,       process_amper,       NULL,           iNONE),
  make_op_line(DTK_STRING,    process_string,      NULL,           iNONE),
  make_op_line(DTK_DSTRING,   process_dstring,     NULL,           iNONE),
  make_op_line(DTK_MSTRING,   process_mstring,     NULL,           iNONE),
  make_op_line(DTK_NUMBER,    process_number,      NULL,           iNONE),
  make_op_line(DTK_AND,       NULL,                process_and,    iAND),
  make_op_line(DTK_ELSE,      NULL,                NULL,           iNONE),
  make_op_line(DTK_FALSE,     literal_translation, NULL,           iNONE),
  make_op_line(DTK_NIL,       literal_translation, NULL,           iNONE),
  make_op_line(DTK_TRUE,      literal_translation, NULL,           iNONE),
  make_op_line(DTK_FUN,       process_function,    NULL,           iNONE),
  make_op_line(DTK_IF,        process_if,          NULL,           iNONE),
  make_op_line(DTK_OR,        NULL,                process_or,     iOR),
  make_op_line(DTK_ERROR,     NULL,                NULL,           iNONE),
  make_op_line(DTK_EOF,       NULL,                NULL,           iNONE),
  make_op_line(DTK_CONCAT,    NULL,                process_binary, iTERM),
  make_op_line(DTK_ID,        process_variable,    NULL,           iNONE),
  make_op_line(DTK_RETURN,    process_return,      NULL,           iNONE),
  make_op_line(DTK_IMPORT,    process_import,      NULL,           iNONE),
  make_op_line(DTK_EXPORT,    process_export,      NULL,           iNONE),
  make_op_line(DTK_LB,        process_line_break,  NULL,           iNONE),
};

#define GET_PRIORITY(v) (&op_lines[v])

#define GET_CURRENT_BYTE() (&current->block->function->d_byte)

#define FATAL(v) dfatal(&parser.prev, v)

#define FATAL_CURR(v) dfatal(&parser.current, v)

#define IS_GLOBAL_SCOPE() (parser.scope_depth <= 0)

/**
 * VM Helpers
*/

#define GET_INSTRUCTION(vm) vm->active_instr

static void put_instruction(d_vm* vm, drax_value o) {
  vm->active_instr->instr_count++;

  if (vm->active_instr->instr_count >= vm->active_instr->instr_size) {
    int new_size = vm->active_instr->instr_size + MAX_INSTRUCTIONS;
    drax_value* new_val = (drax_value*) realloc(vm->active_instr->values, sizeof(drax_value) * new_size);
    int* new_lines = (int*) realloc(vm->active_instr->lines, sizeof(int) * new_size);

    if (NULL == new_val || NULL == new_lines) {
      FATAL_CURR("Failed to expand instruction block");
      return;
    }

    /* external references are positions, they are not affected */
    vm->active_instr->values = new_val;
    vm->active_instr->lines = new_lines;
    vm->active_instr->instr_size = new_size;
  }

  vm->active_instr->lines[vm->active_instr->instr_count -1] = parser.prev.line;
  vm->active_instr->values[vm->active_instr->instr_count -1] = o;
}

static void process_external_ref(d_vm* vm) {  
  if (vm->active_instr->extrn_ref_count >= vm->active_instr->extrn_ref_capacity) {
    vm->active_instr->extrn_ref_capacity += 4;
    vm->active_instr->extrn_ref = (d_extrn_ref*) realloc(vm->active_instr->extrn_ref, sizeof(d_extrn_ref) * vm->active_instr->extrn_ref_capacity);
  }

  /**
   * records references to variables outside of lambda, but which 
   * are not global, to be resolved at factory time
   */
  d_extrn_ref* r = &vm->active_instr->extrn_ref[vm->active_instr->extrn_ref_count++];
  r->instr = vm->active_instr;
  r->pos = vm->active_instr->instr_count - 2;
}

static void put_pair(d_vm* vm, d_op_code o, drax_value v) {
  put_instruction(vm, (drax_value) o);
  put_instruction(vm, v);
}

/**
 * Tail calls
 *
 * A call is a tail call when, after it, the function has nothing
 * left to do but return its result. Like in Erlang, this is a
 * property of the position of the call, not of the syntax used:
 *
 *   f(x)                       -> tail
 *   if (c) do f(x) else g(x) end -> both are tail
 *   return f(x)                -> tail
 *   c and f(x) / c or f(x)     -> f(x) is tail
 *   n + f(x), -f(x), [f(x)]    -> not tail (there is work after the call)
 *   y = f(x)                   -> not tail
 *
 * Every call emitted inside a function is recorded. When the function
 * is complete, each call whose next instruction (following the
 * unconditional jumps) is OP_RETURN becomes a tail call.
 */
static void put_call(d_vm* vm, d_op_code o, drax_value arg_count) {
  d_call_sites* cs = parser.call_sites;

  if (cs != NULL) {
    if (cs->count >= cs->capacity) {
      cs->capacity = cs->capacity == 0 ? 16 : cs->capacity * 2;
      cs->pos = (int*) realloc(cs->pos, sizeof(int) * cs->capacity);
    }
    cs->pos[cs->count++] = GET_INSTRUCTION(vm)->instr_count;
  }

  put_pair(vm, o, arg_count);
}

/**
 * Functions are identified by name and arity, like in Erlang:
 * "sum/1" and "sum/2" are different functions.
 */
static char* name_with_arity(d_vm* vm, const char* name, drax_value arity) {
  size_t sz = strlen(name) + 16;
  char* n = (char*) malloc(sizeof(char) * sz);
  snprintf(n, sz, "%s/%d", name, (int) arity);
  char* r = dpool_strndup(vm, n, strlen(n));
  free(n);
  return r;
}

static bool leads_to_return(d_instructions* instr, int ip) {
  while (ip < instr->instr_count) {
    drax_value op = instr->values[ip];

    if (op == OP_RETURN) return true;
    if (op != OP_JMP) return false;

    /* jumps are always forward, so this loop always ends */
    uint16_t offset = (uint16_t)((instr->values[ip + 1] << 8) | instr->values[ip + 2]);
    ip = ip + 3 + offset;
  }

  return false;
}

static void optimize_tail_calls(d_instructions* instr, d_call_sites* cs) {
  int i;
  for (i = 0; i < cs->count; i++) {
    int p = cs->pos[i];
    if (!leads_to_return(instr, p + 2)) continue;

    if (instr->values[p] == OP_D_CALL) {
      instr->values[p] = OP_D_CALL_T;
    } else if (instr->values[p] == OP_D_CALL_P) {
      instr->values[p] = OP_D_CALL_P_T;
    }
  }
}

/* Lexer Helpers */

static void get_next_token() {
  parser.prev = parser.current;

  while(true) {
    parser.current = next_token();
    if (parser.current.type != DTK_ERROR) break;

    FATAL_CURR(parser.current.first);
  }
}

static void process_token(dlex_types type, const char* message) {
  if (parser.current.type == type) {
    get_next_token();
    return;
  }

  FATAL_CURR(message);
}

static dlex_types get_current_token() {
  return parser.current.type;
}

static bool eq_and_next(dlex_types type) {
  if (parser.current.type == type) {
    get_next_token();
    return true;
  };

  return false;
}

/* Compiler */

static int put_jmp(d_vm* vm, drax_value instruction) {
  put_instruction(vm, instruction);
  put_instruction(vm, 0xff);
  put_instruction(vm, 0xff);
  return GET_INSTRUCTION(vm)->instr_count - 2;
}


static void put_const(d_vm* vm, drax_value value) {
  put_pair(vm, OP_CONST, value);
}

static void patch_jump(d_vm* vm, int offset) {
  int jump = GET_INSTRUCTION(vm)->instr_count - offset - 2;

  if ((unsigned int) jump > UINT16_MAX) {
    FATAL("Too much code to jump over.");
  }

  GET_INSTRUCTION(vm)->values[offset] = (jump >> 8) & 0xff;
  GET_INSTRUCTION(vm)->values[offset + 1] = jump & 0xff;
}

/**
 * Create a new scope
 * 
 */

static void expression(d_vm* vm);

static void parse_priorities(d_vm* vm, priorities priorities);

static drax_value identifier_constant(d_vm* vm, d_token* name) {
  return DS_VAL(copy_dstring(vm, name->first, name->length));
}

static drax_value parse_variable(d_vm* vm, const char* e) {
  process_token(DTK_ID, e);
  return identifier_constant(vm, &parser.prev);
}

void process_and(d_vm* vm, bool v) {
  UNUSED(v);
  int end = put_jmp(vm, OP_JMF);

  put_instruction(vm, OP_POP);
  parse_priorities(vm, iAND);

  patch_jump(vm, end);
}

void process_binary(d_vm* vm, bool v) {
  UNUSED(v);
  dlex_types opt = parser.prev.type;
  operation_line* rule = GET_PRIORITY(opt);
  parse_priorities(vm, (priorities)(rule->priorities + 1));

  switch (opt) {
    case DTK_BNG_EQ: put_pair(vm, OP_EQUAL, OP_NOT); break;
    case DTK_DEQ:    put_instruction(vm, OP_EQUAL); break;
    case DTK_BG:     put_instruction(vm, OP_GREATER); break;
    case DTK_BE:     put_instruction(vm, OP_GREATER_EQUAL); break;
    case DTK_LS:     put_instruction(vm, OP_LESS); break;
    case DTK_LE:     put_instruction(vm, OP_LESS_EQUAL); break;
    case DTK_ADD:    put_instruction(vm, OP_ADD); break;
    case DTK_SUB:    put_instruction(vm, OP_SUB); break;
    case DTK_MUL:    put_instruction(vm, OP_MUL); break;
    case DTK_DIV:    put_instruction(vm, OP_DIV); break;
    case DTK_CONCAT: put_instruction(vm, OP_CONCAT); break;
    default: return;
  }
}

void process_pipe(d_vm* vm, bool v) {
  UNUSED(v);
  push_state(&parser, PS_IN_PIPE);
  dlex_types opt = parser.prev.type;
  operation_line* rule = GET_PRIORITY(opt);
  parse_priorities(vm, (priorities)(rule->priorities + 1));
  pop_state(&parser);
}

/**
 * a |?> f(): a pipe that stops at the first Error. When the value on the
 * left is an Error the function and its arguments are skipped (they are
 * not even evaluated) and the Error is the result of the pipe.
 */
void process_pipe_safe(d_vm* vm, bool v) {
  UNUSED(v);
  int skip = put_jmp(vm, OP_JMP_ERR);

  process_pipe(vm, v);
  patch_jump(vm, skip);
}

void process_amper(d_vm* vm, bool v) {
  UNUSED(v);
  if (eq_and_next(DTK_PAR_OPEN)) {
    bool _ispipe = is_in_state(PS_IN_PIPE);

    if (parser.active_fun == NULL || parser.active_fun->name == NULL) {
      FATAL("'&' can only be used inside a named function.");
      return;
    }

    /* the arguments can define lambdas, which change active_fun */
    const char* fn_name = parser.active_fun->name;

    int name_pos = GET_INSTRUCTION(vm)->instr_count;
    put_pair(vm, OP_GET_G_ID, (drax_value) NULL);

    push_state(&parser, PS_IN_ARGS);
    drax_value arg_count = process_arguments(vm) + (_ispipe ? 1 : 0);
    pop_state(&parser);

    GET_INSTRUCTION(vm)->values[name_pos + 1] =
      (drax_value) name_with_arity(vm, fn_name, arg_count);
    put_call(vm, _ispipe ? OP_D_CALL_P : OP_D_CALL, arg_count);
    return;
  }

  FATAL("Expect '(' after &.");
}

void literal_translation(d_vm* vm, bool v) {
  UNUSED(v);
  switch (parser.prev.type) {
    case DTK_NIL:   put_instruction(vm, OP_NIL);   break;
    case DTK_FALSE: put_instruction(vm, OP_FALSE); break;
    case DTK_TRUE:  put_instruction(vm, OP_TRUE);  break;
    default: return;
  }
}

void process_grouping(d_vm* vm, bool v) {
  UNUSED(v);
  expression(vm);
  process_token(DTK_PAR_CLOSE, "Expect ')' after expression.");
}

void process_list(d_vm* vm, bool v) {
  UNUSED(v);

  if (eq_and_next(DTK_BKT_CLOSE)) {
    put_const(vm, NUMBER_VAL(0));
    put_instruction(vm, OP_LIST);
    return;
  }

  double lc = 0;
  do {
    expression(vm);
    lc++;
  } while (eq_and_next(DTK_COMMA));

  process_token(DTK_BKT_CLOSE, "Expect ']' after elements.");
  put_const(vm, NUMBER_VAL(lc));
  put_instruction(vm, OP_LIST);
}

void process_frame(d_vm* vm, bool v) {
  UNUSED(v);

  if (eq_and_next(DTK_CBR_CLOSE)) {
    put_const(vm, NUMBER_VAL(0));
    put_instruction(vm, OP_FRAME);
    return;
  }

  double lc = 0;
  do {
    char* name;
    if(eq_and_next(DTK_ID)) {
      name = dpool_strndup(vm, parser.prev.first, parser.prev.length);
    } else {

      if(
        eq_and_next(DTK_STRING) ||
        eq_and_next(DTK_DSTRING)
      ) {
        name = dpool_strndup(vm, parser.prev.first + 1, parser.prev.length - 2);
      } else {
        FATAL_CURR("Expect 'identifier' as an key.");
        return;
      }
    }
    
    put_pair(vm, OP_PUSH, (drax_value) name);
    process_token(DTK_COLON, "Expect ':' after elements.");
    expression(vm);
    lc += 2;
  } while (eq_and_next(DTK_COMMA) && parser.current.type != DTK_CBR_CLOSE);

  process_token(DTK_CBR_CLOSE, "Expect '}' after elements.");
  put_const(vm, NUMBER_VAL(lc));
  put_instruction(vm, OP_FRAME);
}

void process_number(d_vm* vm, bool v) {
  UNUSED(v);
  double value;
  long int lv;
  char* endptr = (char*) parser.prev.first + parser.prev.length;

  switch (parser.prev.num_type) {
    case DNT_DECIMAL:
      value = strtod(parser.prev.first, &endptr);
      break;

    case DNT_BIN:
      lv = strtol(parser.prev.first + 2, &endptr, 2);
      value = (double) lv;
      break;

    case DNT_OCT:
      lv = strtol(parser.prev.first + 2, &endptr, 8);
      value = (double) lv;
      break;
    
    case DNT_HEX:
      lv = strtol(parser.prev.first + 2, &endptr, 16);
      value = (double) lv;
      break;

    default:
      FATAL("Invalid number format.");
      break;
  }    

  put_pair(vm, OP_PUSH, num_to_draxvalue(value));
}

void process_or(d_vm* vm, bool v) {
  UNUSED(v);
  int elsj = put_jmp(vm, OP_JMF);
  int endj = put_jmp(vm, OP_JMP);

  patch_jump(vm, elsj);
  put_instruction(vm, OP_POP);

  parse_priorities(vm, iOR);
  patch_jump(vm, endj);
}

void process_unary(d_vm* vm, bool v) {
  UNUSED(v);
  dlex_types operatorType = parser.prev.type;

  parse_priorities(vm, iUNARY);

  switch (operatorType) {
    case DTK_BNG: put_instruction(vm, OP_NOT); break;
    case DTK_SUB: put_instruction(vm, OP_NEG); break;
    default: return;
  }
}

void process_string(d_vm* vm, bool v) {
  UNUSED(v);
  put_const(vm, DS_VAL(copy_dstring(vm, parser.prev.first + 1, parser.prev.length - 2)));
}

void process_dstring(d_vm* vm, bool v) {
  UNUSED(v);
  put_pair(vm, OP_DSTR, DS_VAL(copy_dstring(vm, parser.prev.first + 1, parser.prev.length - 2)));
}

void process_mstring(d_vm* vm, bool v) {
  UNUSED(v);
  put_pair(vm, OP_DSTR, DS_VAL(copy_dstring(vm, parser.prev.first + 3, parser.prev.length - 6)));
}

void process_variable(d_vm* vm, bool v) {
  UNUSED(v);
  d_token ctk = parser.prev;
  int is_global = IS_GLOBAL_SCOPE();

  char* name = dpool_strndup(vm, ctk.first, ctk.length);

  if (parser.is_refr == 1 && get_current_token() == DTK_DIV) {
    /** disabled */
    DISABLE_REFR_PROCESS();
    return;
  }

  if (eq_and_next(DTK_EQ)) {
    push_state(&parser, PS_ASSIGNMENT);
    expression(vm);
    pop_state(&parser);
    int slot = is_global ? -1 : define_local(vm, name);
    put_pair(vm, is_global ? OP_SET_G_ID : OP_SET_L_ID, is_global ? (drax_value) name : (drax_value) slot);

    /**
     * an assignment is an expression and evaluates to the assigned
     * value (like a match in Erlang), so it can be used anywhere an
     * expression is expected, including as the last expression of a
     * function or of an if branch.
     */
    if (is_global) {
      char* get_name = dpool_strndup(vm, name, ctk.length);
      put_pair(vm, OP_GET_G_ID, (drax_value) get_name);
    } else {
      put_pair(vm, OP_GET_L_ID, (drax_value) slot);
    }
    return;
  }

  int local_slot = is_global ? -1 : get_local(&parser, name);

  if (local_slot == -1) {
    parser.last_global_load = GET_INSTRUCTION(vm)->instr_count;
    parser.last_global_instr = GET_INSTRUCTION(vm);
    put_pair(vm, OP_GET_G_ID, (drax_value) name);

    bool is_module = false;
    int i;
    for (i = 0; str_module_list[i] != NULL; i++) {
      if (strcmp(str_module_list[i], name) == 0) {
        is_module = true;
        break;
      }
    }

    if (!is_module) {
      process_external_ref(vm);
    }
    return;
  }

  put_pair(vm, OP_GET_L_ID, (drax_value) local_slot);
}

void process_import(d_vm* vm, bool v) {
  UNUSED(v);
  process_token(DTK_PAR_OPEN, "Expect '(' after import.");
  expression(vm);
  process_token(DTK_PAR_CLOSE, "Expect ')' before expression on import.");
  put_instruction(vm, OP_IMPORT);
}

void process_return(d_vm* vm, bool v) {
  UNUSED(v);
  expression(vm);
  put_instruction(vm, (drax_value) OP_RETURN);
}

void process_export(d_vm* vm, bool v) {
  UNUSED(v);
  process_token(DTK_PAR_OPEN, "Expect '(' after export.");
  create_function(vm, true, true);
  process_token(DTK_PAR_CLOSE, "Expect ')' before expression on export.");
  put_pair(vm, OP_D_CALL, 0);
  put_instruction(vm, (drax_value) OP_EXPORT);
}

void process_line_break(d_vm* vm, bool v) {
  UNUSED(v);
  UNUSED(vm);
  get_next_token();
}

/* end of processors functions */

static void parse_priorities_inner(d_vm* vm, priorities p) {
  get_next_token();
  
  parser_callback p_call = GET_PRIORITY(parser.prev.type)->prefix;
  if (p_call == NULL) {
    FATAL("Expect expression.");
    return;
  }

  bool v = p <= iASSIGNMENT;
  p_call(vm, v);

  while (p <= GET_PRIORITY(parser.current.type)->priorities) {
    get_next_token();
    parser_callback infix_rule = GET_PRIORITY(parser.prev.type)->infix;

    if (infix_rule == NULL) {
      FATAL("Expect expression.");
      return;
    }

    infix_rule(vm, v);
  }

  if (v && eq_and_next(DTK_EQ)) {
    FATAL("Invalid assignment target.");
  }
}

/**
 * The parser is recursive: a source file with thousands of nested
 * parentheses, lists or blocks would overflow the C stack. The depth is
 * limited and the error is reported like any other syntax error.
 */
static void parse_priorities(d_vm* vm, priorities p) {
  if (parser.depth >= MAX_PARSE_DEPTH) {
    /* consume a token, so the callers always make progress */
    get_next_token();
    FATAL("Too many nested expressions.");
    return;
  }

  parser.depth++;
  parse_priorities_inner(vm, p);
  parser.depth--;
}

static void expression(d_vm* vm) {
  parse_priorities(vm, iASSIGNMENT);
}

static void expression_with_lb(d_vm* vm) {
  int cl = parser.current.line;
    
  expression(vm);
  
  if (
    cl == parser.current.line &&
    get_current_token() != DTK_EOF
  ) {
    FATAL("unspected expression.");
  }
}

static void block(d_vm* vm) {
  while ((get_current_token() != DTK_END) && (get_current_token() != DTK_EOF)) {
    int cl = parser.current.line;

    expression(vm);
    /*put_instruction(vm, OP_POP);*/
    
    if (
      cl == parser.current.line &&
      get_current_token() != DTK_EOF &&
      get_current_token() != DTK_END
    ) {
      FATAL("unspected expression.");
    }
  }

  process_token(DTK_END, "Expect 'end' after block.");
}

drax_function* create_function(d_vm* vm, bool is_internal, bool is_single_line) {
  int is_global = IS_GLOBAL_SCOPE();
  const int max_arity = 255;
  int i;

  d_instructions* gi = vm->active_instr;
  drax_function* f = new_function(vm);
  drax_function* outer_fun = parser.active_fun;
  parser.active_fun = f;
  f->instructions->file = vm->active_instr->file;
  vm->active_instr = f->instructions;
  new_locals_register(&parser);

  bool is_anonymous = (parser.current.type == DTK_PAR_OPEN) || is_internal;

  if (!is_anonymous) {
    get_next_token();
    d_token ctk = parser.prev;
    f->name = dpool_strndup(vm, ctk.first, ctk.length);

    if (parser.current.type == DTK_QMARK) {
      FATAL_CURR("'?' is not allowed in names, it marks a protected call: f?(...).");
    }

    if (is_in_state(PS_ASSIGNMENT)) {
      FATAL_CURR("syntax error: cannot assign a named function to a variable.");
      printf(
        "\n  Named functions are declarations and do not return a value for assignment.\n\n"
        "  You can proceed by changing this:\n"
        "    variable = fun %s(...) do ... end\n\n"
        "  To an anonymous function assignment:\n"
        "    variable = fun(...) do ... end\n\n"
        "  Or simply declare it:\n"
        "    fun %s(...) do ... end\n\n",
        f->name, f->name
      );
    }
  }

  if (!is_anonymous && !is_global) {
    FATAL_CURR("syntax error");
    printf(
    "\n  named functions are only accepted in the global scope.\n\n"
    "  you can proceed by changing this:\n"
    "    fun %s(...) do ... end\n"
    "  to:\n    %s = fun(...) do ... end\n\n",
    f->name, f->name);
  }

  if (!is_internal) {
    process_token(DTK_PAR_OPEN, "Expect '(' after function name.");

    char** stack_args = (char**) calloc((size_t) max_arity, sizeof(char*));

    if (get_current_token() != DTK_PAR_CLOSE) {
      do {
        f->arity++;
        if (f->arity > max_arity) {
          /* stack_args holds max_arity entries: report, consume the
           * parameter and never store it (the program is not run) */
          FATAL_CURR("Can't have more than 255 parameters.");
          parse_variable(vm, "Expect parameter name.");
          continue;
        }

        drax_value constant = parse_variable(vm, "Expect parameter name.");
        drax_string* s = CAST_STRING(constant);

        for(i = 0; i < f->arity -1; i++) {
          if(strcmp(s->chars, stack_args[i]) == 0) {
            FATAL("duplicate argument in function definition");
          }
        }

        char* ts = (char*) malloc(sizeof(char) * s->length + 1);
        strcpy(ts, s->chars);
        stack_args[f->arity -1] = ts;
      } while (eq_and_next(DTK_COMMA));
    }

    if (f->arity > max_arity) f->arity = max_arity;

    for (i = f->arity; i > 0 ; i--) {
      size_t sz = strlen(stack_args[i - 1]);
      char* s = dpool_strndup(vm, stack_args[i - 1], sz);
      put_pair(vm, OP_SET_L_ID, (drax_value) define_local(vm, s));
    }
    vm->active_instr->local_range = f->arity;

    for (i = 0; i < f->arity ; i++) {
      if (NULL != stack_args[i]) {
        free(stack_args[i]);
      }
    }

    free(stack_args);

    process_token(DTK_PAR_CLOSE, "Expect ')' after parameters.");

    if (!is_anonymous) {
      process_token(DTK_DO, "Expect 'do' before function body.");
    }
  }
  parser.scope_depth++;

  d_call_sites* outer_call_sites = parser.call_sites;
  d_call_sites call_sites = { NULL, 0, 0 };
  parser.call_sites = &call_sites;

  if (is_single_line) {
    expression(vm);
  } else {
    block(vm);
  }
  put_instruction(vm, OP_RETURN);

  optimize_tail_calls(vm->active_instr, &call_sites);
  free(call_sites.pos);
  parser.call_sites = outer_call_sites;
  vm->active_instr = gi;
  remove_locals_registers(&parser);

  /**
   * Copy the external references
   */
  if (f->instructions->extrn_ref_count > 0) {
    int new_cap = f->instructions->extrn_ref_count + vm->active_instr->extrn_ref_capacity;
    if (new_cap > vm->active_instr->extrn_ref_capacity) {
      vm->active_instr->extrn_ref = (d_extrn_ref*) realloc(
        vm->active_instr->extrn_ref,
        sizeof(d_extrn_ref) * (new_cap)
      );

      vm->active_instr->extrn_ref_capacity = new_cap;
    }

    /**
     * If the variable is not present in the
     * local definitions, it means it is an 
     * external reference.
     */
    for (i = 0; i < f->instructions->extrn_ref_count; i++) {
      d_extrn_ref r = f->instructions->extrn_ref[i];
      char* k = (char*) r.instr->values[r.pos + 1];

      if (get_local_without_arity(&parser, k) == -1) {
        vm->active_instr->extrn_ref[vm->active_instr->extrn_ref_count++] = r;
      }
    }
  }
  put_pair(vm, OP_FUN, DS_VAL(f));
  
  /**
   * used to identify if the lambda factory 
   * has external references.
   */
  put_instruction(vm, f->instructions->extrn_ref_count > 0 ? DRAX_TRUE_VAL : DRAX_FALSE_VAL);
  /* nested functions: the enclosing one is active again */
  parser.active_fun = outer_fun;
  parser.scope_depth--;
  return f;
}

void process_function(d_vm* vm, bool v) {
  UNUSED(v);
  drax_function* f = create_function(vm, false, false);

  if (f->name != NULL) {
    /**
     * If is not anonymous
     *
     * stored as "name/arity" (used by calls) and as "name"
     * (used when the function is referenced as a value).
     */
    /* named functions are only accepted in the global scope */
    put_pair(vm, OP_SET_G_ID, (drax_value) name_with_arity(vm, f->name, f->arity));
    put_pair(vm, OP_GET_G_ID, (drax_value) name_with_arity(vm, f->name, f->arity));

    put_pair(vm, OP_SET_G_ID, (drax_value) f->name);
  }
}

drax_value process_arguments(d_vm* vm) {
  drax_value arg_count = 0;
  if (get_current_token() != DTK_PAR_CLOSE) {
    do {
      expression(vm);
      if (arg_count == 255) {
        FATAL("Can't have more than 255 arguments.");
      }
      arg_count++;
    } while (eq_and_next(DTK_COMMA));
  }
  process_token(DTK_PAR_CLOSE, "Expect ')' after arguments.");
  return arg_count;
}

/**
 * When the called value is a plain global name (f(x), not
 * a.f(x) or f()(x)), the call looks for the definition with
 * the same arity first ("f/1"), see lookup_name on dvm.c.
 */
static int get_plain_callee(d_vm* vm) {
  d_instructions* instr = GET_INSTRUCTION(vm);
  int pos = instr->instr_count - 2;

  if (
    pos >= 0 &&
    parser.last_global_instr == instr &&
    parser.last_global_load == pos &&
    instr->values[pos] == OP_GET_G_ID
  ) {
    return pos;
  }

  return -1;
}

/**
 * f(...) and f?(...)
 *
 * A protected call is never a tail call: it is not recorded as a call
 * site, so optimize_tail_calls does not see it.
 */
static void emit_call(d_vm* vm, bool protect) {
  bool _ispipe = is_pipe_active();
  int callee = get_plain_callee(vm);

  /**
   * the arguments are not part of the pipe
   */
  push_state(&parser, PS_IN_ARGS);
  drax_value arg_count = process_arguments(vm) + (_ispipe ? 1 : 0);
  pop_state(&parser);

  if (callee >= 0) {
    drax_value* operand = &GET_INSTRUCTION(vm)->values[callee + 1];
    char* old_name = (char*) *operand;
    /* the old name stays in the string pool of the VM */
    *operand = (drax_value) name_with_arity(vm, old_name, arg_count);
  }

  if (protect) {
    put_pair(vm, _ispipe ? OP_D_CALL_P_S : OP_D_CALL_S, arg_count);
    return;
  }

  /* may become a tail call, see optimize_tail_calls */
  put_call(vm, _ispipe ? OP_D_CALL_P : OP_D_CALL, arg_count);
}

void process_call(d_vm* vm, bool v) {
  UNUSED(v);
  emit_call(vm, false);
}

void process_protected(d_vm* vm, bool v) {
  UNUSED(v);
  process_token(DTK_PAR_OPEN, "Expect '(' after '?'.");
  emit_call(vm, true);
}

void process_dot(d_vm* vm, bool v) {
  UNUSED(v);
  process_token(DTK_ID, "Expect 'identifier' after '.'.");

  char* k = dpool_strndup(vm, parser.prev.first, parser.prev.length);

  if (eq_and_next(DTK_EQ)) {
    push_state(&parser, PS_ASSIGNMENT);
    expression(vm);
    pop_state(&parser);
    put_pair(vm, OP_PUSH, (drax_value) k);
    put_instruction(vm, OP_SET_I_ID);
  } else {
    put_pair(vm, OP_PUSH, (drax_value) k);
    put_instruction(vm, OP_GET_I_ID);
  }
}

void process_do(d_vm* vm, bool v) {
  UNUSED(v);
  while ((get_current_token() != DTK_END) && (get_current_token() != DTK_EOF)) {
    int cl = parser.current.line;
    
    expression(vm);
    
    if (
      cl == parser.current.line &&
      get_current_token() != DTK_EOF &&
      get_current_token() != DTK_END
    ) {
      FATAL("unspected expression.");
    }
  }
}

void process_if(d_vm* vm, bool v) {
  UNUSED(v);
  process_token(DTK_PAR_OPEN, "Expect '(' after 'if'.");
  expression(vm);
  process_token(DTK_PAR_CLOSE, "Expect ')' after condition.");
  process_token(DTK_DO, "Expect 'do' after condition.");

  int then_jump = put_jmp(vm, OP_JMF);
  put_instruction(vm, OP_POP);

  int remove_u = 0;
  while (
    (get_current_token() != DTK_EOF) &&
    (get_current_token() != DTK_END) &&
    (get_current_token() != DTK_ELSE)) 
  {
    if (remove_u) put_instruction(vm, OP_POP);
    expression(vm);
    remove_u = 1;
  }

  /* an empty branch evaluates to nil */
  if (!remove_u) put_instruction(vm, OP_NIL);

  int else_jump = put_jmp(vm, OP_JMP);

  patch_jump(vm, then_jump);
  put_instruction(vm, OP_POP);
  
  remove_u = 0;
  if (eq_and_next(DTK_ELSE)) {
    /* "else if" on the same line: the nested if closes both with its 'end' */
    if (get_current_token() == DTK_IF && parser.current.line == parser.prev.line) {
      eq_and_next(DTK_IF);
      process_if(vm, v);
      patch_jump(vm, else_jump);
      return;
    }

    while (
      (get_current_token() != DTK_EOF) &&
      (get_current_token() != DTK_END))
    {
      if (remove_u) put_instruction(vm, OP_POP);
      expression(vm);
      remove_u = 1;
    }
  }

  /* without else (or with an empty else) the if evaluates to nil */
  if (!remove_u) put_instruction(vm, OP_NIL);

  patch_jump(vm, else_jump);

  process_token(DTK_END, "Expect 'end' after if definition.");
}

int get_realpath(const char* path, char* resolved_path) {
  #ifdef _WIN32
      if (GetFullPathName(path, _PC_PATH_MAX, resolved_path, NULL) == 0) {
        return 0;
    }
    return 1;
  #else
    if (realpath(path, resolved_path) == NULL) {
      return 0;
    }
    return 1;
  #endif
}

static long get_path_max(const char* path) {
  #ifdef _WIN32
      return _PC_PATH_MAX;
  #else
      return pathconf(path, _PC_PATH_MAX);
  #endif
}

int __ibuild__(d_vm* vm, const char* input, char* path) {
  init_lexan(input);
  init_locals(&parser);
  parser.last_global_instr = NULL;
  parser.last_global_load = -1;

  if (path != NULL) {
    long path_max = get_path_max(path);
    parser.file = dpool_add(vm, (char*) malloc(sizeof(char) * path_max));
    if (get_realpath(path, parser.file) == 0) {
      fprintf(stderr, "fail to make full path: '%s'.\n", path);
    }
    vm->active_instr->file = parser.file;
  }

  parser.has_error = false;
  parser.panic_mode = false;
  parser.depth = 0;
  parser.active_fun = NULL;

  get_next_token();

  while (get_current_token() != DTK_EOF) {
    expression_with_lb(vm);
    if (!is_teractive_mode) {
      put_instruction(vm, OP_POP);
    }
  }

  free_all_locals(&parser);

  if (parser.has_error) {
    return 0;
  }

  put_pair(vm, OP_EXIT, 0xff);
  return 1;
}

int __build__(d_vm* vm, const char* input, char* path) {
  init_lexan(input);
  init_locals(&parser);
  parser.last_global_instr = NULL;
  parser.last_global_load = -1;

  if (path != NULL) {
    long path_max = get_path_max(path);
    parser.file = dpool_add(vm, (char*) malloc(sizeof(char) * path_max));
    if (get_realpath(path, parser.file) == 0) {
      fprintf(stderr, "fail to make full path: '%s'.\n", path);
    }
    vm->active_instr->file = parser.file;
  }

  parser.has_error = false;
  parser.panic_mode = false;
  parser.depth = 0;
  parser.active_fun = NULL;

  get_next_token();

  while (get_current_token() != DTK_EOF) {
    if (get_current_token() == DTK_LB) {
      get_next_token();
      continue;
    }
    expression_with_lb(vm);
    if (!is_teractive_mode) {
      put_instruction(vm, OP_POP);
    }
  }

  free_all_locals(&parser);

  if (parser.has_error) {
    return 0;
  }

  put_pair(vm, OP_EXIT, 0xff);
  return 1;
}

void dfatal(d_token* token, const char* message) {
  if (parser.panic_mode) return;
  parser.panic_mode = true;
  if (NULL != parser.file) {
    fprintf(stderr, D_COLOR_RED"Error, '%s:%d'\n"D_COLOR_RESET, parser.file, token->line);
  } else {
    fprintf(stderr, D_COLOR_RED"Error, line: %d\n"D_COLOR_RESET, token->line);
  }

  if (token->type == DTK_EOF) {
    fprintf(stderr, "  end of file");
  }

  fprintf(stderr, " '%s'\n", message);
  parser.has_error = true;
}
