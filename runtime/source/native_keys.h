#ifndef BREAD_NATIVE_KEYS_H
#define BREAD_NATIVE_KEYS_H
#include <stddef.h>
#ifdef __cplusplus
extern "C" {
#endif

/* Resolve using the application's native, already initialized keymaps.
 * native_combination points to a live native KeyCombinationEvent (24 bytes).
 * Context names are native names; "Baker" also aliases native "baker".
 * Returns 1 for a complete command, 0 for native N/A, -1 on unsupported ABI,
 * missing symbols, invalid arguments, or insufficient output capacity.
 * A valid output buffer is cleared on every non-success. Calls must run on
 * the app's UI thread; maps must already be initialized and providers loaded.
 */
int bread_native_command(void *app, const void *native_combination,
                         const char *context, char *out, size_t cap);

#ifdef BREAD_NATIVE_KEYS_TESTING
/* Compile-time test seam only; never present in the production module. */
int bread_native_keys_test_bind(const char *base, const char *bread,
                                const char *input, void *get_command,
                                void *destroy_combination);
void bread_native_keys_test_reset(void);
#endif
#ifdef __cplusplus
}
#endif
#endif
