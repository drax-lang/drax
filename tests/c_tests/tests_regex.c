#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

/**
 * is defined on drax.h
 */
int is_teractive_mode = 0;

#include "../../src/dtypes.h"
#include "../../src/dstructs.h"
#include "../../src/dparser.h"
#include "../../src/dvm.h"

static int total = 0;
static int failed = 0;

#define CHECK(cond, name) \
  do { \
    total++; \
    if (cond) { printf("%-64s -> [PASS]\n", name); } \
    else { printf("%-64s -> [FAIL] (%s:%d)\n", name, __FILE__, __LINE__); failed++; } \
  } while (0)

static d_vm* new_vm(void) { return createMainVM(); }
static void free_vm(d_vm* vm) { __destroy__(vm); }

static int run_src(d_vm* vm, const char* src) {
  char tmpl[] = "/tmp/drax_regex_test_XXXXXX";
  int fd = mkstemp(tmpl);
  int saved_out = dup(STDOUT_FILENO);
  int saved_err = dup(STDERR_FILENO);
  int rc;

  fflush(stdout);
  fflush(stderr);
  dup2(fd, STDOUT_FILENO);
  dup2(fd, STDERR_FILENO);

  if (__build__(vm, (char*) src, NULL)) {
    rc = __run__(vm, 0);
  } else {
    rc = -1;
  }

  fflush(stdout);
  fflush(stderr);
  dup2(saved_out, STDOUT_FILENO);
  dup2(saved_err, STDERR_FILENO);
  close(saved_out);
  close(saved_err);
  close(fd);
  unlink(tmpl);
  return rc;
}

static int global(d_vm* vm, const char* name, drax_value* v) {
  return get_var_table(vm->envs->global, (char*) name, v);
}

static drax_value eval(d_vm* vm, const char* src) {
  drax_value r = DRAX_NIL_VAL;
  if (run_src(vm, src) != 0) return DRAX_NIL_VAL;
  if (!global(vm, "r", &r)) return DRAX_NIL_VAL;
  return r;
}

static int bool_is(const char* src, int expected) {
  d_vm* vm = new_vm();
  drax_value r = eval(vm, src);
  int ok = IS_BOOL(r) && (CAST_BOOL(r) != 0) == expected;
  free_vm(vm);
  return ok;
}

static int nil_is(const char* src) {
  d_vm* vm = new_vm();
  drax_value r = eval(vm, src);
  int ok = IS_NIL(r);
  free_vm(vm);
  return ok;
}

static int error_is(const char* src) {
  d_vm* vm = new_vm();
  drax_value r = eval(vm, src);
  int ok = IS_ERROR(r);
  free_vm(vm);
  return ok;
}

static int list_len_is(const char* src, int len) {
  d_vm* vm = new_vm();
  drax_value r = eval(vm, src);
  int ok = IS_LIST(r) && CAST_LIST(r)->length == len;
  free_vm(vm);
  return ok;
}

static int str_is(const char* src, const char* expected) {
  d_vm* vm = new_vm();
  drax_value r = eval(vm, src);
  int ok = IS_STRING(r) && strcmp(CAST_STRING(r)->chars, expected) == 0;
  free_vm(vm);
  return ok;
}

static int match_item_is(const char* src, int idx, const char* expected) {
  d_vm* vm = new_vm();
  drax_value r = eval(vm, src);
  int ok = 0;
  if (IS_LIST(r) && CAST_LIST(r)->length > idx) {
    drax_value it = CAST_LIST(r)->elems[idx];
    if (expected == NULL) ok = IS_NIL(it);
    else ok = IS_STRING(it) && strcmp(CAST_STRING(it)->chars, expected) == 0;
  }
  free_vm(vm);
  return ok;
}

static void test_test_api(void) {
  CHECK(bool_is("r = Regex.test(\"^[a-z]+$\", \"drax\")\n", 1), "test: full match");
  CHECK(bool_is("r = Regex.test(\"^[a-z]+$\", \"Drax\")\n", 0), "test: case mismatch");
  CHECK(bool_is("r = Regex.test(\"a.c\", \"abc\")\n", 1), "test: dot");
  CHECK(bool_is("r = Regex.test(\"a.c\", \"ac\")\n", 0), "test: dot needs char");
  CHECK(bool_is("r = Regex.test(\"^foo|bar$\", \"foo\")\n", 1), "test: alternation");
  CHECK(bool_is("r = Regex.test(\"^(foo|bar)$\", \"foobar\")\n", 0), "test: grouped alternation");
  CHECK(bool_is("r = Regex.test(\"ab{2,3}c\", \"abbc\")\n", 1), "test: quantifier {n,m}");
  CHECK(bool_is("r = Regex.test(\"ab{2,3}c\", \"abbbbc\")\n", 0), "test: quantifier too many");
  CHECK(bool_is("r = Regex.test(\"^a*$\", \"\")\n", 1), "test: star empty");
  CHECK(bool_is("r = Regex.test(\"^a+$\", \"\")\n", 0), "test: plus needs one");
}

static void test_match_api(void) {
  CHECK(list_len_is("r = Regex.match(\"(\\\\d+)-(\\\\d+)\", \"tel 12-34 x\")\n", 3), "match: returns list");
  CHECK(match_item_is("r = Regex.match(\"(\\\\d+)-(\\\\d+)\", \"tel 12-34 x\")\n", 0, "12-34"), "match: full");
  CHECK(match_item_is("r = Regex.match(\"(\\\\d+)-(\\\\d+)\", \"tel 12-34 x\")\n", 1, "12"), "match: group 1");
  CHECK(match_item_is("r = Regex.match(\"(\\\\d+)-(\\\\d+)\", \"tel 12-34 x\")\n", 2, "34"), "match: group 2");
  CHECK(nil_is("r = Regex.match(\"(\\\\d+)\", \"nope\")\n"), "match: no match nil");
  CHECK(match_item_is("r = Regex.match(\"([a-z]+)(\\\\d+)?\", \"abc\")\n", 2, NULL), "match: missing optional group nil");
}

static void test_find_all_api(void) {
  CHECK(list_len_is("r = Regex.find_all(\"\\\\d+\", \"a1 b22 c333\")\n", 3), "find_all: length");
  CHECK(match_item_is("r = Regex.find_all(\"\\\\d+\", \"a1 b22 c333\")\n", 0, "1"), "find_all: 0");
  CHECK(match_item_is("r = Regex.find_all(\"\\\\d+\", \"a1 b22 c333\")\n", 1, "22"), "find_all: 1");
  CHECK(match_item_is("r = Regex.find_all(\"\\\\d+\", \"a1 b22 c333\")\n", 2, "333"), "find_all: 2");
  CHECK(list_len_is("r = Regex.find_all(\"\\\\d+\", \"abc\")\n", 0), "find_all: no matches");
}

static void test_replace_api(void) {
  CHECK(str_is("r = Regex.replace(\"\\\\s+\", \"a   b  c\", \" \")\n", "a b c"), "replace: whitespace");
  CHECK(str_is("r = Regex.replace(\"(\\\\w+)\", \"hi there\", \"[$1]\")\n", "[hi] [there]"), "replace: group ref");
  CHECK(str_is("r = Regex.replace(\"x\", \"abc\", \"X\")\n", "abc"), "replace: no match unchanged");
  CHECK(str_is("r = Regex.replace(\"(\\\\w+)\", \"hi\", \"[$1]$$\")\n", "[hi]$"), "replace: $$ escape");
  CHECK(str_is("r = Regex.replace(\"(\\\\d+)\", \"a12b\", \"($0)\")\n", "a(12)b"), "replace: $0 whole match");
}

static void test_split_api(void) {
  CHECK(list_len_is("r = Regex.split(\"\\\\s*,\\\\s*\", \"a , b,c\")\n", 3), "split: length");
  CHECK(match_item_is("r = Regex.split(\"\\\\s*,\\\\s*\", \"a , b,c\")\n", 0, "a"), "split: 0");
  CHECK(match_item_is("r = Regex.split(\"\\\\s*,\\\\s*\", \"a , b,c\")\n", 1, "b"), "split: 1");
  CHECK(match_item_is("r = Regex.split(\"\\\\s*,\\\\s*\", \"a , b,c\")\n", 2, "c"), "split: 2");
  CHECK(list_len_is("r = Regex.split(\"\", \"ab\")\n", 2), "split: empty pattern splits bytes");
  CHECK(match_item_is("r = Regex.split(\"\", \"ab\")\n", 0, "a"), "split: empty pattern 0");
  CHECK(match_item_is("r = Regex.split(\"\", \"ab\")\n", 1, "b"), "split: empty pattern 1");
}

static void test_errors_and_edges(void) {
  CHECK(error_is("r = Regex.test(\"(\", \"x\")\n"), "error: unclosed group");
  CHECK(error_is("r = Regex.test(\"[abc\", \"x\")\n"), "error: unclosed class");
  CHECK(error_is("r = Regex.test(\"*\", \"x\")\n"), "error: bad quantifier");
  CHECK(error_is("r = Regex.match(\"(\", \"x\")\n"), "error: invalid match");
  CHECK(error_is("r = Regex.find_all(\"(\", \"x\")\n"), "error: invalid find_all");
  CHECK(error_is("r = Regex.replace(\"(\", \"x\", \"y\")\n"), "error: invalid replace");
  CHECK(error_is("r = Regex.split(\"(\", \"x\")\n"), "error: invalid split");
  CHECK(bool_is("r = Regex.test(\"\", \"abc\")\n", 1), "edge: empty pattern matches");
  CHECK(match_item_is("r = Regex.match(\"\", \"abc\")\n", 0, ""), "edge: empty pattern match is empty");
  CHECK(bool_is("r = Regex.test(\"^a{0,}$\", \"\")\n", 1), "edge: {0,} empty");
  CHECK(bool_is("r = Regex.test(\"^a{0,}$\", \"aaa\")\n", 1), "edge: {0,} many");
  CHECK(bool_is("r = Regex.test(\"ab{0}c\", \"ac\")\n", 1), "edge: {0} exact");
  CHECK(bool_is("r = Regex.test(\"ab{0}c\", \"abc\")\n", 0), "edge: {0} exact no match");
  CHECK(bool_is("r = Regex.test(\"ab{0,1}c\", \"ac\")\n", 1), "edge: {0,1} zero");
  CHECK(bool_is("r = Regex.test(\"ab{0,1}c\", \"abc\")\n", 1), "edge: {0,1} one");
}

static void test_catastrophic_safe(void) {
  /* build long input in C and verify it returns quickly (no hang) with result false */
  d_vm* vm = new_vm();
  const char* prefix = "long_s = \"";
  const char* suffix = "b\"\nr = Regex.test(\"(a+)+$\", long_s)\n";
  size_t n = 10000;
  size_t src_len = strlen(prefix) + n + strlen(suffix) + 1;
  char* src = (char*) malloc(src_len);
  char* p = src;
  drax_value r = DRAX_NIL_VAL;
  memcpy(p, prefix, strlen(prefix)); p += strlen(prefix);
  memset(p, 'a', n); p += n;
  memcpy(p, suffix, strlen(suffix) + 1);

  if (run_src(vm, src) == 0) get_var_table(vm->envs->global, (char*) "r", &r);
  CHECK(IS_BOOL(r) && CAST_BOOL(r) == 0, "catastrophic pattern returns false quickly");
  free(src);
  free_vm(vm);
}

int main(void) {
  printf("\n=== regex c tests ===\n");
  test_test_api();
  test_match_api();
  test_find_all_api();
  test_replace_api();
  test_split_api();
  test_errors_and_edges();
  test_catastrophic_safe();

  if (failed > 0) {
    printf("\n%d of %d regex tests failed!\n", failed, total);
    return 1;
  }

  printf("\nAll regex tests passed! (%d checks)\n", total);
  return 0;
}
