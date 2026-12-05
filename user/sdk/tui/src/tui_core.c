/* Small shared lifecycle/key state. The cell arrays stay in tui_state.c,
 * so programs using only the VT100 decoder allocate no screen model. */
#include "tui_internal.h"
/**
 * Library-owned singleton native private layout shared with tui_text/tui_scroll assembly
 * offsets. Lifecycle owns initialized/geometry/generation; model calls own window/cursor/style;
 * flush owns physical tracking/render_support. Four rectangle-only saved windows and saturating
 * transaction depth do not snapshot style/cursor. Shared buffers/state prohibit reentrant/event-
 * handler mutation.
 */
struct tui_state tui_state;
/**
 * Borrowed pointer to immutable optional mouse operations table, installed after enable succeeds
 * and cleared before disable cleanup. poll may update cached event; get copies without
 * consuming. Shared foreground use is nonreentrant; do not mutate callbacks or retain released
 * handles.
 */
const struct tui_mouse_hook *tui_mouse_hook;
