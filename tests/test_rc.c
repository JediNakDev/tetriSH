/* Tests for the .tetrishrc surface. STUB - no cases yet.
 *
 * Phase 4 (#60, recorded in docs/adr/0003-resolving-the-project-root.md).
 *
 * Two directions, asserted against the three exported key tables
 * (tdb_rc_keys[], tauth_rc_keys[], logd_rc_keys[]):
 *
 *   - every key in a table appears in sample.tetrishrc exactly once, with a
 *     value its own validator accepts;
 *   - every owned-prefix key in sample.tetrishrc appears in some table.
 *
 * Drift fails make test rather than being noticed later, which matters because
 * sample.tetrishrc is the documented surface and make installs it as
 * .tetrishrc on a fresh clone.
 *
 * Also this file's territory, since it is the only test that reads the rc
 * layer directly: root resolution rejecting a $TETRISD_ROOT that does not
 * contain sample.tetrishrc (a hard error, never a fall-through to the next
 * step), and rc_load() returning -1 for a missing file rather than 0.
 *
 * Run from the repo root: make test */
#include <stdio.h>

int main(void)
{
    printf("test_rc\n");
    printf("  (STUB: no cases yet - see #60)\n");
    printf("0 test(s), 0 failed\n");
    return 0;
}
