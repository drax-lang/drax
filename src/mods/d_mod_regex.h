/* drax Lang - 2026
 * Jean Carlos (jeantux)
 */

#ifndef __D_MOD_REGEX
#define __D_MOD_REGEX

#include "../dvm.h"

drax_value dregex_test(d_vm* vm, int* stat);
drax_value dregex_match(d_vm* vm, int* stat);
drax_value dregex_find_all(d_vm* vm, int* stat);
drax_value dregex_replace(d_vm* vm, int* stat);
drax_value dregex_split(d_vm* vm, int* stat);

#endif
