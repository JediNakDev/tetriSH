#ifndef LIBTUI_TUI_H
#define LIBTUI_TUI_H

/*
 * libtui - modal ncurses widgets (menus, forms, message boxes).
 *
 * Vendored from the BallotBox project's ballottui and renamed. The two
 * codebases already share libtetrissh and libhtttp the same way - by copy, not
 * by submodule - so keep fixes flowing in both directions.
 *
 * SCOPE / WARNING: every widget here is MODAL. It owns the terminal and blocks
 * in wgetch() until the user answers, which is safe only while nothing else
 * needs servicing. tetrisu uses these for the pre-JOIN screens, where the
 * server is provably silent. The wait-for-start screen must NOT use them: a
 * pushed UPD_GAME would sit unread in the socket buffer. See TETRISU_PLAN.md.
 */

/* Bounds the widgets enforce. A caller passing more than this is a
 * programming error and is rejected, rather than the widget reading past the
 * end of the caller's own array. */
#define TUI_MAX_ITEMS 16
#define TUI_MAX_FIELDS 8
#define TUI_FIELD_LEN 128

void tui_init(void);
void tui_shutdown(void);

/* status bar shown at the bottom of every screen */
void tui_set_status(const char *app, const char *actor, const char *state);
void tui_draw_status_bar(const char *hint);

/* Arrow-key menu; returns the selected index, or -1 if the user pressed
 * 'q'/ESC. Also -1 when count <= 0 or count > TUI_MAX_ITEMS. */
int tui_menu(const char *title, const char *items[], int count,
             const char *hint);

/* single-line text input; returns 0 on ok, -1 if cancelled (ESC) */
int tui_input(const char *title, const char *prompt, char *out, int out_len);

/* multi-field form; labels[count], values[count] pre-filled/edited in place.
 * returns 0 if submitted, -1 if cancelled (ESC) */
int tui_form(const char *title, const char *labels[],
             char values[][TUI_FIELD_LEN], int count);

/* yes/no confirmation; returns 1 for yes, 0 for no (ESC and 'q' mean no) */
int tui_confirm(const char *title, const char *question);

/* simple message box, waits for a keypress */
void tui_message(const char *title, const char *lines[], int line_count);

/* scrollable read-only list view, waits for 'q'/ESC/ENTER */
void tui_list_view(const char *title, const char *lines[], int line_count);

/*
 * Scripted progress animation: every step is reported OK after a fixed delay,
 * so it says nothing about whether the work actually succeeded. Cosmetic only.
 */
void tui_progress(const char *title, const char *steps[], int step_count);

/*
 * Real progress - the caller drives it, so a step can genuinely fail.
 *
 * begin() opens the panel with every step pending; step(i, ok) marks step i
 * OK or FAILED; end() closes it. Needed because the tetrissh handshake really
 * does fail (SESSION_ERR_AUTH on a forged cert), and an animation that always
 * prints OK would lie about it.
 */
void tui_progress_begin(const char *title, const char *steps[], int step_count);
void tui_progress_step(int index, int ok);
void tui_progress_end(void);

#endif
