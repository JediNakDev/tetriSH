/*
 * auth_prototype.c - THROWAWAY PROTOTYPE for issue #50. Do not ship.
 *
 * VERDICT: VARIANT A.
 *
 *   The mode choice is its own screen, then a two-field credential form, then
 *   the result. B and C survive below only as the alternatives A was chosen
 *   over - do not read them as live options.
 *
 *   What picking A settles beyond the layout:
 *     - masked input is SHAPE 1, a mask bitmask on tetrisui_form, because that
 *       is what A calls. See proto_form_masked: the addition is a flag, an
 *       error line AND a start_field, not just a flag.
 *     - both credential fields live on one screen, so a failed attempt keeps
 *       the username for free and can land the cursor on whichever field is
 *       actually wrong (fix_what).
 *     - tetrisui_input needs no prefill argument. That was only C's problem.
 *
 *   Left open deliberately: the 409 copy (g_guarded_register). It is a
 *   disclosure decision, not a layout one, and does not follow from A.
 *
 * THE QUESTION
 *   What do the three new tetrisu auth screens look like and how do they
 *   behave? Specifically: is the login/register/guest choice its own screen or
 *   a mode on the credential form; what shape should masked input take in
 *   libtetrisui (a flag on tetrisui_form vs a separate widget); where does a
 *   failure leave the user; and what does the 500 -> automatic guest downgrade
 *   look like on screen.
 *
 * BRANCH
 *   UI prototype (/prototype UI.md): three structurally different variants of
 *   the same flow, switchable from a bar at the bottom. The web mechanics
 *   (?variant=, floating div) do not exist here, so the switcher is a harness
 *   screen with Left/Right instead. Everything else is the same idea: flip
 *   between variants, steal the good bits, throw the rest away.
 *
 * WHAT IS REAL AND WHAT IS FAKE
 *   Real: libtetrisui, the modal blocking style of src/tetrisu/screens.c, the
 *   status codes and copy from #50, the ~2s worst-case latency, the 5-attempt
 *   cap.
 *   Fake: the server. proto_exchange() below is a scripted stand-in - no
 *   socket, no tetrissh, no libhtttp. That is deliberate: this prototype is
 *   about the screens, and it must build and run even when the rest of the
 *   tree does not (no OpenSSL, no tetrisd).
 *
 * MASKED INPUT: BOTH CANDIDATE SHAPES ARE IMPLEMENTED HERE
 *   proto_form_masked()  - shape 1, a mask bitmask on the existing form.
 *   proto_password()     - shape 2, a separate single-purpose widget.
 *   Variants A and B call shape 1, variant C calls shape 2, so the two call
 *   sites can be compared side by side rather than in the abstract. Neither is
 *   added to libtetrisui yet - that is the decision this prototype feeds.
 *
 * CORRECTION - READ THIS BEFORE TRUSTING THE 409 CODE BELOW
 *   Everything about STATUS_TAKEN and g_guarded_register was worked out
 *   against the failure table pasted into #50, which lists 401 / 400 / 500 and
 *   says one message must cover both credential failures. THAT TABLE IS STALE.
 *
 *   #47 decision 13 had already overturned it: no such user is 404, wrong
 *   password is 401, and the reason given is precisely that REGISTER must
 *   answer 409 on a duplicate username, so username existence leaks there
 *   anyway. So:
 *     - 409-on-duplicate was already settled. It is not a gap this prototype
 *       found; the ticket's own summary just did not carry it.
 *     - g_guarded_register is DEAD. The enumeration trade it toggles was
 *       argued explicitly in #47 and knowingly decided the other way, in
 *       favour of the better message. Guarded mode is kept below only because
 *       driving it is what showed how much of the disclosure lives in the
 *       cursor and the cleared field rather than the sentence - which is a
 *       real finding, and survives the decision going the other way.
 *     - the screens have FIVE client-visible statuses, not three:
 *       400 / 401 / 404 / 409 / 500. This prototype only ever draws four.
 *       Whatever implements A has to add the 404 arm and its copy.
 *
 * RUN:  make proto-auth
 */

#include <ncurses.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "libtetrisui/tetrisui.h"

/* --- the fake account service -------------------------------------------- */

/* Same default as auth_max_attempts in .tetrishrc (#50). */
#define AUTH_MAX_ATTEMPTS 5

typedef enum {
  SC_OK = 0,   /* 200, fast                                        */
  SC_SLOW,     /* 200, but only after the ~2s worst case            */
  SC_WRONG,    /* always 401 - drive this into the disconnect cap   */
  SC_TAKEN,    /* REGISTER hits an existing username; LOGIN works   */
  SC_DOWN,     /* 500 on LOGIN/REGISTER, GUEST still works         */
  SC_DOWN_ALL, /* 500 on everything, GUEST included                */
} Scenario;
#define NSCENARIOS 6

/*
 * SC_DOWN vs SC_DOWN_ALL is not padding.
 *
 * #50 models the 500 as "account service unreachable -> send GUEST yourself
 * and carry on", which quietly assumes GUEST is served by something that is
 * still up. SC_DOWN is that assumption, and it is the one that shows the
 * intended transition. SC_DOWN_ALL is the assumption failing, and it walks the
 * flow into a dead end the ticket does not cover. Both are worth looking at
 * before the copy is written.
 */
static const char *scenario_name[] = {
    "ok        (200, fast)",
    "slow      (200 after ~2s)",
    "wrong     (401 every time)",
    "taken     (409 on REGISTER)",
    "down      (500, but GUEST works)",
    "down-all  (500, GUEST fails too)",
};

/*
 * 409 IS NOT IN #50's STATUS TABLE. THAT IS THE POINT OF THIS SCENARIO.
 *
 * The table settled by #48 has 401, 400 and 500 and nothing else, so there is
 * no defined answer to "REGISTER, and that username already exists". 401's
 * copy - "Incorrect username or password" - is nonsense on a register: the
 * user is not guessing at anything, they are naming something new.
 *
 * 409 is the obvious fill (and matches REJECT_CONFLICT in adminmsg.h, which
 * already means "conflict" on the room endpoints), but it drags a decision
 * with it that is NOT the client's to make alone - see g_guarded_register.
 */
#define STATUS_TAKEN 409

/*
 * Whether the "already taken" message says so.
 *
 * #50 is explicit that 401 must not distinguish "no such user" from "wrong
 * password" - one message for both, deliberately, so nobody can ask the server
 * which usernames exist. A REGISTER that answers "that username is taken"
 * hands back exactly that fact through a different endpoint: try to register
 * "alice", get told it is taken, and you have learned alice exists without
 * ever touching /auth/login.
 *
 * So there is a real choice, and it is a product decision rather than a
 * layout one:
 *   true  - guarded. "Could not create that account." Keeps the property
 *           #50 paid for on login. Worse to be on the receiving end of: the
 *           user has no idea whether to pick a different name or a different
 *           password.
 *   false - specific. "That username is already taken." Obviously kinder,
 *           and quietly gives up the non-disclosure property.
 *
 * Toggled with 't' in the harness so both can be read on screen rather than
 * argued about. There is no third option that keeps both properties.
 */
static bool g_guarded_register = false;

typedef enum { M_LOGIN = 0, M_REGISTER, M_GUEST } Mode;
static const char *mode_verb[] = {"LOGIN", "REGISTER", "GUEST"};

static Scenario g_scenario = SC_OK;
static int g_failures = 0; /* consecutive, as the server counts them */

/* Status the fake server would have returned. 0 is not a status: it means the
 * socket just closed with no response at all, which is what the real server
 * does on the AUTH_MAX_ATTEMPTS'th failure. */
#define DROPPED 0

/*
 * The blocking round trip.
 *
 * Note what is NOT here: a spinner. The real call blocks in session_recv, so
 * nothing can animate while it is in flight without restructuring the screen
 * into a poll loop. The most an honest blocking screen can do is paint
 * "checking..." BEFORE it blocks, which is what checking_panel does. Whether
 * that is enough for a 2s wait is one of the things to judge here.
 */
static int proto_exchange(Mode mode, const char *user, const char *pass);

static WINDOW *pwin(const char *title, int h, int w) {
  int rows, cols;
  getmaxyx(stdscr, rows, cols);
  clear();
  refresh();
  if (w > cols - 2)
    w = cols - 2;
  WINDOW *win = newwin(h, w, (rows - h) / 2, (cols - w) / 2);
  if (!win)
    return NULL;
  box(win, 0, 0);
  if (title)
    mvwprintw(win, 0, 2, " %s ", title);
  return win;
}

static void checking_panel(Mode mode) {
  WINDOW *w = pwin("tetrisu - account", 5, 54);
  if (!w)
    return;
  mvwprintw(w, 2, 2, "Checking with the account service (%s)...",
            mode_verb[mode]);
  tetrisui_draw_status_bar("please wait");
  wrefresh(w);
  refresh();
  /* The screen is now frozen for as long as the server takes. That freeze is
   * the point - do not "fix" it here. */
  napms(g_scenario == SC_SLOW ? 2000 : 300);
  delwin(w);
}

static int proto_exchange(Mode mode, const char *user, const char *pass) {
  if (mode != M_GUEST) {
    /* 400 is decided locally as well as by the server: an empty field never
     * needs a round trip. Worth showing, because it is the one failure with
     * no latency at all. */
    if (user[0] == '\0' || pass[0] == '\0') {
      g_failures++;
      if (g_failures >= AUTH_MAX_ATTEMPTS)
        return DROPPED;
      return 400;
    }
  }

  checking_panel(mode);

  /* 500 does not count against the cap: nobody guessed anything wrong. */
  if (g_scenario == SC_DOWN_ALL)
    return 500;
  if (g_scenario == SC_DOWN && mode != M_GUEST)
    return 500;

  if (mode == M_GUEST)
    return 200;

  /*
   * A taken username does NOT count against the 5-attempt cap.
   *
   * The cap exists to stop someone grinding through passwords. Being told a
   * name is taken is not a guess at a secret - the user has to pick a new name
   * and try again, and disconnecting them for doing exactly that is a bad
   * trade. It does mean /auth/register is uncapped where /auth/login is not,
   * which is the enumeration hole in the comment above, and is the server's
   * problem to solve (rate limit) rather than the screen's.
   */
  if (g_scenario == SC_TAKEN && mode == M_REGISTER)
    return STATUS_TAKEN;

  if (g_scenario == SC_WRONG && mode == M_LOGIN) {
    g_failures++;
    if (g_failures >= AUTH_MAX_ATTEMPTS)
      return DROPPED;
    return 401;
  }

  g_failures = 0;
  return 200;
}

/*
 * Copy shared by every variant, so wording differences are not mistaken for
 * design differences.
 *
 * Mode-dependent, because a status does not mean the same thing on both
 * endpoints. 401 must not distinguish "no such user" from "wrong password"
 * (#50) - but that wording only makes sense on a LOGIN, where the user is
 * guessing at something that already exists. On a REGISTER there is nothing to
 * guess at, so 401 has no sensible reading at all and 409 is the status that
 * actually applies.
 */
static const char *status_copy(int status, Mode mode) {
  switch (status) {
  case 401:
    /* Should be unreachable on a register - if this ever shows up there, the
     * server sent a status that endpoint has no meaning for. */
    return mode == M_REGISTER ? "The server refused that registration."
                              : "Incorrect username or password.";
  case STATUS_TAKEN:
    return g_guarded_register ? "Could not create that account."
                              : "That username is already taken.";
  case 400:
    return "Username and password cannot be empty.";
  case 500:
    return "Could not reach the account service.";
  default:
    return "Unexpected response.";
  }
}

/*
 * Which field the user has to change to make progress.
 *
 * This is the reason a failure cannot just re-open the form and hope: 401 and
 * 409 leave the user in the same PLACE but with opposite work to do. After a
 * 401 the username is almost certainly right and the password is the thing to
 * retype. After a 409 the password is fine and the USERNAME is the thing that
 * has to change. Landing the cursor on the wrong one is a small thing that
 * happens on every single failure.
 */
typedef enum { FIX_PASSWORD = 0, FIX_USERNAME } FixWhat;

/*
 * Guarded mode costs more than the sentence.
 *
 * If the screen guards the wording but still jumps the cursor to the username
 * and leaves the password untouched, it has said "the username is the problem"
 * just as loudly - in a channel nobody proofreads. Guarding therefore has to
 * go all the way: same wording, same field, same cleared password as any other
 * refusal, and the user works out the rest for themselves.
 *
 * This is the kind of thing that is invisible in a mockup and obvious in
 * ten seconds of driving the real screen.
 */
static FixWhat fix_what(int status) {
  if (status == STATUS_TAKEN)
    return g_guarded_register ? FIX_PASSWORD : FIX_USERNAME;
  return FIX_PASSWORD;
}

/* What to do next. Guarded mode has nothing it can say: "pick a different one"
 * is the disclosure again, phrased as advice. */
static const char *fix_hint(int status) {
  if (status == STATUS_TAKEN && !g_guarded_register)
    return "  Pick a different one.";
  return "";
}

/* How many tries are left before the server hangs up, or 0 if that is not
 * something worth saying yet. The "warn before the last attempt" decision. */
static int attempts_left(void) { return AUTH_MAX_ATTEMPTS - g_failures; }

/* --- masked input, shape 1: a flag on the existing form ------------------ */

/*
 * tetrisui_form + two additions: a per-field mask bitmask, and an error line
 * under the fields.
 *
 * The mask is a bitmask rather than a bool because the flag belongs to the
 * FIELD, not the form, and the form takes parallel arrays - so the alternative
 * (a third parallel array of bools) is worse at every call site. Bit i masks
 * field i.
 *
 * The error line is dragged in by the same decision: if a failed attempt
 * re-opens the form rather than popping a modal, the form is the only thing on
 * screen and has to be able to say why. So is start_field - a re-opened form
 * has to put the cursor on whichever field the user now has to change, and
 * that differs by status (see fix_what).
 *
 * Worth noting when the shape is decided: "just a flag" is now a flag, an
 * error line and a starting field. Three additions to a shared library's
 * widget, all of them driven by this one screen.
 */
static int proto_form_masked(const char *title, const char *labels[],
                             char values[][TETRISUI_FIELD_LEN], int count,
                             unsigned mask, const char *err, int start_field) {
  int cols = getmaxx(stdscr);
  int width = cols - 6 > 60 ? cols - 6 : 60;
  int height = count * 2 + (err ? 6 : 4);
  WINDOW *win = pwin(title, height, width);
  if (!win)
    return -1;
  width = getmaxx(win);
  keypad(win, TRUE);

  int field = (start_field >= 0 && start_field < count) ? start_field : 0;
  int cancelled = 0;
  curs_set(1);
  for (;;) {
    for (int i = 0; i < count; i++) {
      int y = i * 2 + 2;
      bool masked = (mask >> i) & 1u;
      if (i == field)
        wattron(win, A_BOLD | A_UNDERLINE);
      mvwprintw(win, y, 2, "%s:", labels[i]);
      if (i == field)
        wattroff(win, A_BOLD | A_UNDERLINE);

      char shown[TETRISUI_FIELD_LEN];
      int len = (int)strlen(values[i]);
      if (masked) {
        for (int k = 0; k < len; k++)
          shown[k] = '*';
        shown[len] = '\0';
      } else {
        snprintf(shown, sizeof shown, "%s", values[i]);
      }
      if (i == field)
        wattron(win, A_REVERSE);
      mvwprintw(win, y + 1, 2, "%-*s", width - 4, shown);
      if (i == field)
        wattroff(win, A_REVERSE);
    }
    if (err) {
      mvwprintw(win, count * 2 + 3, 2, "%-*s", width - 4, "");
      wattron(win, A_BOLD);
      mvwprintw(win, count * 2 + 3, 2, "%.*s", width - 4, err);
      wattroff(win, A_BOLD);
    }
    tetrisui_draw_status_bar("Tab next field  Enter submit  Esc back");
    wmove(win, field * 2 + 3, 2 + (int)strlen(values[field]));
    wrefresh(win);
    refresh();

    int ch = wgetch(win);
    if (ch == 27) {
      cancelled = 1;
      break;
    }
    if (ch == '\n' || ch == KEY_ENTER || ch == '\r')
      break;
    if (ch == '\t' || ch == KEY_DOWN) {
      field = (field + 1) % count;
      continue;
    }
    if (ch == KEY_UP) {
      field = (field - 1 + count) % count;
      continue;
    }
    if (ch == KEY_BACKSPACE || ch == 127 || ch == 8) {
      int len = (int)strlen(values[field]);
      if (len > 0)
        values[field][len - 1] = '\0';
      continue;
    }
    if (ch >= 32 && ch < 127) {
      int len = (int)strlen(values[field]);
      if (len < TETRISUI_FIELD_LEN - 1) {
        values[field][len] = (char)ch;
        values[field][len + 1] = '\0';
      }
    }
  }
  curs_set(0);
  delwin(win);
  return cancelled ? -1 : 0;
}

/* --- masked input, shape 2: a separate widget ---------------------------- */

/*
 * tetrisui_input's twin. Same signature, stars instead of characters.
 *
 * The argument for this shape: a password field is not a text field with a
 * flag, it is its own thing, and a widget named tetrisui_password cannot be
 * called by accident with the mask off. The argument against is visible at the
 * call site in variant C - it forces the credentials onto two screens, because
 * there is no way to put a masked field next to an unmasked one.
 */
static int proto_password(const char *title, const char *prompt, char *out,
                          int out_len) {
  WINDOW *win = pwin(title, 6, 54);
  if (!win)
    return -1;
  int width = getmaxx(win);
  keypad(win, TRUE);
  mvwprintw(win, 2, 2, "%s", prompt);

  char buf[TETRISUI_FIELD_LEN];
  memset(buf, 0, sizeof buf);
  int max = out_len - 1 < (int)sizeof buf - 1 ? out_len - 1 : (int)sizeof buf - 1;
  int cancelled = 0;
  curs_set(1);
  for (;;) {
    char stars[TETRISUI_FIELD_LEN];
    int len = (int)strlen(buf);
    for (int k = 0; k < len; k++)
      stars[k] = '*';
    stars[len] = '\0';
    mvwprintw(win, 3, 2, "%-*s", width - 4, stars);
    tetrisui_draw_status_bar("Enter submit  Esc back");
    wmove(win, 3, 2 + len);
    wrefresh(win);

    int ch = wgetch(win);
    if (ch == 27) {
      cancelled = 1;
      break;
    }
    if (ch == '\n' || ch == KEY_ENTER || ch == '\r')
      break;
    if (ch == KEY_BACKSPACE || ch == 127 || ch == 8) {
      if (len > 0)
        buf[len - 1] = '\0';
      continue;
    }
    if (ch >= 32 && ch < 127 && len < max) {
      buf[len] = (char)ch;
      buf[len + 1] = '\0';
    }
  }
  curs_set(0);
  delwin(win);
  if (cancelled)
    return -1;
  snprintf(out, out_len, "%s", buf);
  return 0;
}

/* --- what a variant reports back ----------------------------------------- */

/*
 * The ScreenResult question from #50: the existing enum has no value meaning
 * "authenticated, carry on". Each variant ends by naming the value it would
 * have returned, so the harness can show whether three screens really need
 * three new enum values or whether one SCR_AUTH_OK covers it.
 */
typedef struct {
  const char *screen_result; /* the SCR_* this flow would return   */
  char identity[64];         /* who we ended up as, if anyone      */
  int last_status;           /* the last status seen               */
  bool downgraded;           /* 500 pushed us to guest             */
} Outcome;

static void outcome_ok(Outcome *o, Mode mode, const char *user) {
  o->screen_result = "SCR_AUTH_OK";
  o->last_status = 200;
  if (mode == M_GUEST)
    snprintf(o->identity, sizeof o->identity, "guest");
  else
    snprintf(o->identity, sizeof o->identity, "%s", user);
}

static void say(const char *title, const char *line) {
  const char *lines[] = {line};
  tetrisui_message(title, lines, 1);
}

/*
 * The 500 path, shared by all three variants because it is not a design
 * choice - #50 fixes it. It is the only place the UI moves the player
 * somewhere they did not ask to go, so it gets a modal the user has to
 * dismiss rather than an inline line they might miss.
 *
 * Returns true if the downgrade succeeded. It can fail: if the account service
 * is down, GUEST is going to 500 as well. That case is not covered by the
 * ticket and the prototype deliberately shows the dead end rather than
 * pretending guest always works.
 */
static bool downgrade_to_guest(Outcome *o) {
  say("Account service unavailable",
      "Could not reach the account service - continuing as a guest.");
  int st = proto_exchange(M_GUEST, "", "");
  o->last_status = st;
  if (st == 200) {
    o->downgraded = true;
    outcome_ok(o, M_GUEST, "");
    return true;
  }
  say("Cannot continue",
      "The guest fallback failed too - nothing left to try. (Open question.)");
  o->screen_result = "SCR_DISCONNECTED";
  return false;
}

static void report_dropped(Outcome *o, Mode mode) {
  o->screen_result = "SCR_DISCONNECTED";
  o->last_status = DROPPED;
  const char *lines[] = {
      status_copy(401, mode),
      "",
      "The server closed the connection after 5 failed attempts.",
  };
  tetrisui_message("Disconnected", lines, 3);
}

/* ========================================================================= *
 * VARIANT A - mode choice is its own screen
 *
 * Three screens exactly as the ticket sketches them: a mode menu, then a
 * two-field credential form, then the result. A failure re-opens the form with
 * the username still filled in and the password cleared, and Esc from the form
 * goes back up to the mode menu.
 *
 * The claim to test: the mode menu is a whole screen that exists to ask one
 * three-way question, and the user sees it every single time they start the
 * client.
 * ========================================================================= */
static Outcome variant_a(void) {
  Outcome o = {"SCR_QUIT", "", 0, false};

  for (;;) {
    const char *items[] = {
        "Log in",
        "Register a new account",
        "Continue as a guest",
        "Quit",
    };
    int sel = tetrisui_menu("tetrisu - account", items, 4,
                            "Up/Down move  Enter select  q quit");
    if (sel < 0 || sel == 3)
      return o;

    Mode mode = (Mode)sel;

    if (mode == M_GUEST) {
      int st = proto_exchange(M_GUEST, "", "");
      o.last_status = st;
      if (st == 500) {
        if (!downgrade_to_guest(&o))
          return o;
        return o;
      }
      outcome_ok(&o, M_GUEST, "");
      return o;
    }

    char values[2][TETRISUI_FIELD_LEN] = {"", ""};
    char err[128] = "";
    int focus = 0;

    for (;;) {
      const char *labels[] = {"Username", "Password"};
      const char *title =
          mode == M_LOGIN ? "tetrisu - log in" : "tetrisu - register";

      /* mask = 0b10: field 1 (Password) is masked, field 0 is not. */
      if (proto_form_masked(title, labels, values, 2, 0x2u,
                            err[0] ? err : NULL, focus) != 0)
        break; /* Esc: back up to the mode menu */

      int st = proto_exchange(mode, values[0], values[1]);
      o.last_status = st;

      if (st == 200) {
        outcome_ok(&o, mode, values[0]);
        return o;
      }
      if (st == DROPPED) {
        report_dropped(&o, mode);
        return o;
      }
      if (st == 500) {
        if (!downgrade_to_guest(&o))
          return o;
        return o;
      }

      /*
       * Clear only the field that is actually wrong, and land on it.
       *
       * After a 401 the password goes and the username stays: retyping a
       * password you may have got wrong is the point, retyping a username you
       * certainly got right is friction. After a 409 it is the other way
       * round - the password was never in question, the name was.
       */
      if (fix_what(st) == FIX_USERNAME) {
        focus = 0;
      } else {
        values[1][0] = '\0';
        focus = 1;
      }

      /* No attempt counter on a 409: it does not count against the cap, so
       * showing a countdown there would be a threat the server never makes. */
      if (st == STATUS_TAKEN) {
        snprintf(err, sizeof err, "%s%s", status_copy(st, mode),
                 fix_hint(st));
      } else {
        int left = attempts_left();
        if (left == 1)
          snprintf(err, sizeof err,
                   "%s  Last attempt before the server disconnects you.",
                   status_copy(st, mode));
        else
          snprintf(err, sizeof err, "%s  (%d attempts left)",
                   status_copy(st, mode), left);
      }
    }
  }
}

/* ========================================================================= *
 * VARIANT B - mode is a field on the credential screen
 *
 * One screen. The mode is a Left/Right selector at the top; picking Guest
 * greys out the two fields rather than hiding them, so the screen never
 * changes height under the cursor. Errors are an inline line, never a modal -
 * so a wrong password costs one keypress to fix, not two.
 *
 * The claim to test: one screen is fewer screens, but the mode selector is a
 * control the terminal has no idiom for, and "Guest" as a radio option reads
 * less like an action than a menu item does - even though it is one (it sends
 * a frame).
 * ========================================================================= */
static Outcome variant_b(void) {
  Outcome o = {"SCR_QUIT", "", 0, false};
  Mode mode = M_LOGIN;
  char user[TETRISUI_FIELD_LEN] = "";
  char pass[TETRISUI_FIELD_LEN] = "";
  char err[128] = "";
  int field = 0; /* 0 mode, 1 username, 2 password */

  for (;;) {
    WINDOW *win = pwin("tetrisu - sign in", 13, 64);
    if (!win)
      return o;
    int width = getmaxx(win);
    keypad(win, TRUE);
    curs_set(1);

    int submit = 0;
    for (;;) {
      /* mode row */
      if (field == 0)
        wattron(win, A_BOLD | A_UNDERLINE);
      mvwprintw(win, 2, 2, "Mode:");
      if (field == 0)
        wattroff(win, A_BOLD | A_UNDERLINE);
      const char *names[] = {"Log in", "Register", "Guest"};
      int x = 10;
      for (int i = 0; i < 3; i++) {
        bool on = (i == (int)mode);
        if (on)
          wattron(win, A_REVERSE);
        mvwprintw(win, 2, x, " %s ", names[i]);
        if (on)
          wattroff(win, A_REVERSE);
        x += (int)strlen(names[i]) + 3;
      }

      bool guest = (mode == M_GUEST);

      /* credential rows, dimmed and unreachable in guest mode */
      const char *labels[] = {"Username", "Password"};
      char *vals[] = {user, pass};
      for (int i = 0; i < 2; i++) {
        int y = 4 + i * 2;
        bool focus = (field == i + 1) && !guest;
        if (guest)
          wattron(win, A_DIM);
        if (focus)
          wattron(win, A_BOLD | A_UNDERLINE);
        mvwprintw(win, y, 2, "%s:", labels[i]);
        if (focus)
          wattroff(win, A_BOLD | A_UNDERLINE);

        char shown[TETRISUI_FIELD_LEN];
        int len = (int)strlen(vals[i]);
        if (i == 1) {
          for (int k = 0; k < len; k++)
            shown[k] = '*';
          shown[len] = '\0';
        } else {
          snprintf(shown, sizeof shown, "%s", vals[i]);
        }
        if (focus)
          wattron(win, A_REVERSE);
        mvwprintw(win, y, 12, "%-*s", width - 14, guest ? "(not needed)" : shown);
        if (focus)
          wattroff(win, A_REVERSE);
        if (guest)
          wattroff(win, A_DIM);
      }

      mvwprintw(win, 9, 2, "%-*s", width - 4, "");
      if (err[0]) {
        wattron(win, A_BOLD);
        mvwprintw(win, 9, 2, "%.*s", width - 4, err);
        wattroff(win, A_BOLD);
      }
      mvwprintw(win, 10, 2, "%-*s", width - 4,
                guest ? "Enter sends GUEST" : "Enter sends the request");

      tetrisui_draw_status_bar(
          "Left/Right mode  Tab field  Enter submit  Esc quit");
      if (!guest && field > 0)
        wmove(win, 4 + (field - 1) * 2, 12 + (int)strlen(vals[field - 1]));
      else
        wmove(win, 2, 10);
      wrefresh(win);
      refresh();

      int ch = wgetch(win);
      if (ch == 27) {
        submit = -1;
        break;
      }
      if (ch == '\n' || ch == KEY_ENTER || ch == '\r') {
        submit = 1;
        break;
      }
      if (ch == KEY_LEFT && field == 0) {
        mode = (Mode)(((int)mode + 2) % 3);
        continue;
      }
      if (ch == KEY_RIGHT && field == 0) {
        mode = (Mode)(((int)mode + 1) % 3);
        continue;
      }
      if (ch == '\t' || ch == KEY_DOWN) {
        field = guest ? 0 : (field + 1) % 3;
        continue;
      }
      if (ch == KEY_UP) {
        field = guest ? 0 : (field + 2) % 3;
        continue;
      }
      if (guest || field == 0)
        continue;
      char *v = vals[field - 1];
      int len = (int)strlen(v);
      if (ch == KEY_BACKSPACE || ch == 127 || ch == 8) {
        if (len > 0)
          v[len - 1] = '\0';
        continue;
      }
      if (ch >= 32 && ch < 127 && len < TETRISUI_FIELD_LEN - 1) {
        v[len] = (char)ch;
        v[len + 1] = '\0';
      }
    }
    curs_set(0);
    delwin(win);

    if (submit < 0)
      return o;

    int st = proto_exchange(mode, user, pass);
    o.last_status = st;

    if (st == 200) {
      outcome_ok(&o, mode, user);
      return o;
    }
    if (st == DROPPED) {
      report_dropped(&o, mode);
      return o;
    }
    if (st == 500) {
      downgrade_to_guest(&o);
      return o;
    }

    /* Land the cursor on the field they have to change - field 1 is Username,
     * field 2 is Password. See fix_what. */
    if (fix_what(st) == FIX_USERNAME) {
      field = 1;
    } else {
      pass[0] = '\0';
      field = 2;
    }

    if (st == STATUS_TAKEN) {
      snprintf(err, sizeof err, "%s%s", status_copy(st, mode), fix_hint(st));
    } else {
      int left = attempts_left();
      if (left == 1)
        snprintf(err, sizeof err, "%s  LAST ATTEMPT before disconnect.",
                 status_copy(st, mode));
      else
        snprintf(err, sizeof err, "%s  (%d attempts left)",
                 status_copy(st, mode), left);
    }
  }
}

/* ========================================================================= *
 * VARIANT C - one question per screen, wizard style
 *
 * Mode menu, then username alone, then password alone in the dedicated masked
 * widget, then a real progress panel instead of a bare "checking..." box. A
 * 401 drops back to the password step; a 409 has to go back a step further,
 * to the username.
 *
 * The claim to test: this is the only variant where the 2s wait has something
 * to look at, and the only one that uses the separate-widget shape - which is
 * exactly why it needs four screens where variant A needs two. If the progress
 * panel is what makes the latency tolerable, that idea can be lifted into A or
 * B without the extra screens.
 *
 * WHERE THIS SHAPE HURTS, visible when you drive scenario 4 into it:
 * tetrisui_input has no way to pre-fill its field - it starts empty and
 * ignores whatever is in `out`. So going back to the username step LOSES the
 * username, and the user retypes it from scratch. Variants A and B keep it for
 * free, because the form owns both fields at once and never left. Fixing it
 * here means a FOURTH addition to libtetrisui (prefill on tetrisui_input) on
 * top of the masked widget itself.
 * ========================================================================= */
static Outcome variant_c(void) {
  Outcome o = {"SCR_QUIT", "", 0, false};

  for (;;) {
    const char *items[] = {
        "Log in",
        "Register a new account",
        "Continue as a guest",
        "Quit",
    };
    int sel = tetrisui_menu("tetrisu - account", items, 4,
                            "Up/Down move  Enter select  q quit");
    if (sel < 0 || sel == 3)
      return o;
    Mode mode = (Mode)sel;

    if (mode == M_GUEST) {
      int st = proto_exchange(M_GUEST, "", "");
      o.last_status = st;
      if (st == 500) {
        downgrade_to_guest(&o);
        return o;
      }
      outcome_ok(&o, M_GUEST, "");
      return o;
    }

    /* Explicit step index rather than nested loops: a failure can send the
     * user back one step or two, and "which step am I on" has to be a value
     * the code can set, not a place it happens to be standing. */
    char user[64] = "";
    int step = 0; /* 0 = username, 1 = password */

    while (step >= 0) {
      if (step == 0) {
        /* Starts empty every time - see the note above. */
        user[0] = '\0';
        if (tetrisui_input(mode == M_LOGIN ? "Log in - step 1 of 2"
                                           : "Register - step 1 of 2",
                           "Username:", user, sizeof user) != 0)
          step = -1; /* Esc: back to the mode menu */
        else
          step = 1;
        continue;
      }

      char pass[64] = "";
      char prompt[96];
      snprintf(prompt, sizeof prompt, "Password for %s:", user);
      if (proto_password(mode == M_LOGIN ? "Log in - step 2 of 2"
                                         : "Register - step 2 of 2",
                         prompt, pass, sizeof pass) != 0) {
        step = 0; /* Esc: back one step, not out of the flow */
        continue;
      }

      /*
       * A real progress panel, driven the way screen_connect drives it.
       *
       * Step 1 completes instantly (the frame goes out). Step 2 is where the
       * whole wait lives, and unlike a plain message box the panel says WHICH
       * part is slow. It still cannot animate - the call blocks - but at least
       * the frozen frame is informative.
       */
      char sending[64];
      snprintf(sending, sizeof sending, "Sending %s", mode_verb[mode]);
      const char *steps[] = {sending, "Waiting for the account service"};
      tetrisui_progress_begin(mode == M_LOGIN ? "Logging in" : "Registering",
                              steps, 2);
      tetrisui_progress_step(0, 1);
      napms(g_scenario == SC_SLOW ? 2000 : 300);

      /* Latency already spent above, so ask the fake server without paying it
       * twice. */
      Scenario save = g_scenario;
      if (g_scenario == SC_SLOW)
        g_scenario = SC_OK;
      int st = proto_exchange(mode, user, pass);
      g_scenario = save;

      tetrisui_progress_step(1, st == 200);
      tetrisui_progress_end();
      o.last_status = st;

      if (st == 200) {
        outcome_ok(&o, mode, user);
        return o;
      }
      if (st == DROPPED) {
        report_dropped(&o, mode);
        return o;
      }
      if (st == 500) {
        downgrade_to_guest(&o);
        return o;
      }

      char msg[160];
      if (st == STATUS_TAKEN) {
        snprintf(msg, sizeof msg, "%s%s", status_copy(st, mode), fix_hint(st));
      } else {
        int left = attempts_left();
        if (left == 1)
          snprintf(msg, sizeof msg, "%s  Last attempt before disconnect.",
                   status_copy(st, mode));
        else
          snprintf(msg, sizeof msg, "%s  (%d attempts left)",
                   status_copy(st, mode), left);
      }
      say(mode == M_LOGIN ? "Login failed" : "Registration failed", msg);

      /* 409 sends the user back two screens and costs them the username they
       * already typed. A modal, then a re-typed username, then a re-typed
       * password - three screens of work for one wrong field. */
      step = (fix_what(st) == FIX_USERNAME) ? 0 : 1;
    }
  }
}

/* --- the harness: switcher bar + state dump ------------------------------ */

typedef Outcome (*VariantFn)(void);

static const struct {
  const char *key;
  const char *name;
  VariantFn fn;
} VARIANTS[] = {
    {"A", "mode choice is its own screen", variant_a},
    {"B", "mode is a field on one screen", variant_b},
    {"C", "wizard, one question per screen", variant_c},
};
#define NVARIANTS 3

static void harness_screen(int variant, const Outcome *last, bool have_last) {
  erase();
  int rows, cols;
  getmaxyx(stdscr, rows, cols);
  (void)cols;

  int y = 1;
  attron(A_BOLD);
  mvprintw(y++, 2, "tetrisu auth screens - PROTOTYPE (issue #50)");
  attroff(A_BOLD);
  y++;
  mvprintw(y++, 2, "Three variants of the same flow. Run one, then flip.");
  y++;

  attron(A_BOLD);
  mvprintw(y++, 2, "Server state");
  attroff(A_BOLD);
  mvprintw(y++, 4, "scenario            %s", scenario_name[g_scenario]);
  mvprintw(y++, 4, "consecutive fails   %d of %d before disconnect",
           g_failures, AUTH_MAX_ATTEMPTS);
  mvprintw(y++, 4, "409 copy            %s",
           g_guarded_register
               ? "guarded  (\"Could not create that account.\")"
               : "specific (\"That username is already taken.\")");
  y++;

  attron(A_BOLD);
  mvprintw(y++, 2, "Last run");
  attroff(A_BOLD);
  if (!have_last) {
    mvprintw(y++, 4, "(nothing yet)");
    y += 3;
  } else {
    mvprintw(y++, 4, "ScreenResult        %s", last->screen_result);
    mvprintw(y++, 4, "identity            %s",
             last->identity[0] ? last->identity : "(none)");
    if (last->last_status == DROPPED)
      mvprintw(y++, 4, "last status         connection closed, no response");
    else
      mvprintw(y++, 4, "last status         %d", last->last_status);
    mvprintw(y++, 4, "guest downgrade     %s", last->downgraded ? "yes" : "no");
  }
  y++;

  attron(A_BOLD);
  mvprintw(y++, 2, "Scenario");
  attroff(A_BOLD);
  for (int i = 0; i < NSCENARIOS; i++) {
    if (i == (int)g_scenario)
      attron(A_REVERSE);
    mvprintw(y++, 4, " %d  %-34s", i + 1, scenario_name[i]);
    if (i == (int)g_scenario)
      attroff(A_REVERSE);
  }
  y++;

  /* The switcher bar - the terminal's answer to UI.md's floating pill. */
  int bar = rows - 4;
  mvhline(bar - 1, 2, ACS_HLINE, 70);
  attron(A_REVERSE);
  mvprintw(bar, 2, "  <-   %s - %s   ->  ", VARIANTS[variant].key,
           VARIANTS[variant].name);
  attroff(A_REVERSE);
  mvprintw(bar + 1, 2, "Left/Right variant   1-%d scenario   Enter run",
           NSCENARIOS);
  mvprintw(bar + 2, 2,
           "t toggle 409 copy    r reset fails    q quit");

  tetrisui_draw_status_bar("prototype");
  refresh();
}

int main(void) {
  tetrisui_init();
  tetrisui_set_status("tetrisu", "(prototype)", "auth");

  int variant = 0;
  Outcome last = {"", "", 0, false};
  bool have_last = false;

  for (;;) {
    harness_screen(variant, &last, have_last);
    /* Re-armed every pass: the libtetrisui widgets each set keypad on their
     * own window and stdscr does not always come back with it. Without this
     * the arrow keys arrive as a bare ESC and the harness reads them as
     * "quit". */
    keypad(stdscr, TRUE);
    int ch = getch();
    if (ch == 'q' || ch == 27)
      break;
    if (ch == KEY_LEFT)
      variant = (variant + NVARIANTS - 1) % NVARIANTS;
    else if (ch == KEY_RIGHT)
      variant = (variant + 1) % NVARIANTS;
    else if (ch >= '1' && ch <= '0' + NSCENARIOS)
      g_scenario = (Scenario)(ch - '1');
    else if (ch == 'r')
      g_failures = 0;
    else if (ch == 't')
      g_guarded_register = !g_guarded_register;
    else if (ch == '\n' || ch == KEY_ENTER || ch == '\r') {
      last = VARIANTS[variant].fn();
      have_last = true;
    }
  }

  tetrisui_shutdown();
  printf("prototype: issue #50, variant %s, last result %s\n",
         VARIANTS[variant].key,
         have_last && last.screen_result ? last.screen_result : "(none)");
  return 0;
}
