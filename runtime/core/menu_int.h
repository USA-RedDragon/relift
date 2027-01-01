/**
 * @file menu_int.h
 * @brief Inside the menu (menu.h): the model (menu.c: the rows of the view that shows, built from the settings
 * registry, focus, dialogs, navigation and the settings it writes) and the presenter interface that draws it. The
 * default presenter (menu_draw.c) draws the approved mockups on the compile screen's canvas; another presenter draws
 * the same model in another look. A presenter is called with the model's lock held.
 */
#ifndef RELIFT_MENU_INT_H
#define RELIFT_MENU_INT_H

#include <relift/menu.h>
#include <relift/settings.h>

#include "menu_notices.h"
#include "warmup_int.h"

#include <pthread.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/** @brief Display name, including the active Auto resolution. */
void rl_menu_choice_title(const rl_setting_def *d, uint32_t i, char *out, size_t size);
/** @brief NULL when selectable; otherwise a reason (a literal or the supplied buffer). */
const char *rl_menu_choice_unavailable(const rl_setting_def *d, uint32_t i, char *why, size_t size);

#define ROWS_MAX 192
#define PAGES_MAX 16
#define CHOICES_MAX 48
#define PENDING_MAX 8
#define LINES_MAX 8
#define LINE_LEN 256
#define FILTERS_MAX 12

enum { COL_BEFORE_BINDINGS = -2 };

enum kind {
    K_ENUM,
    K_BOOL,
    K_SLIDER,
    K_STRCHOICE,
    K_PLAIN,
    K_EXTRA,
    K_SUBPAGE,
    K_PAGE,
    K_BIND,
    K_BINDHEAD,
    K_TABS,
    K_BUTTON,
    K_RADIO,
    K_ALLNAV,
    K_DEVICE_HINT,
    K_NOTE,
    K_LABEL,
    K_BANNER,
    K_HERO,
    K_GAME_PREVIEW,
    K_PICTURE
};

enum pillkind { PL_NEXT, PL_ALL, PL_USE, PL_DEFAULT, PL_PENDING, PL_DEVICE };

typedef struct rl_menu_row {
    int kind;
    const rl_setting_def *d;
    /** @brief An action or page id, or the value a radio saves ("" with null for "Same as all games"). */
    char id[128];
    bool null_value;
    /** @brief A radio of the all-games default saves with rl_settings_save_all. */
    bool to_all;
    char title[128], sub[LINE_LEN], sub2[LINE_LEN], value[96];
    int pills[3], npills;
    bool on, selected, stack_value;
    /** @brief A locked_when holds: the row takes no input and its value is the locked note. */
    bool locked;
    float frac;
    /** @brief The column on a two-column page (-1: flow). */
    int col;
    /** @brief K_PICTURE: the enum rl_pad_model of the picture. */
    int art;
    uint32_t preview_w, preview_h;
    float preview_max_h;
    bool preview_card;
    /** @brief Stays where it is when the page scrolls (the controls page's tabs and picture). */
    bool pin;
    /** @brief Layout in content units (before scrolling). */
    float x, y, w, h;
} rl_menu_row;

typedef struct rl_menu_pending {
    char key[96];
    char val[256];
    bool null;
    bool all;
} rl_menu_pending;

/** @brief What Enter does on a row (rl_menu_presenter.enter_does). */
enum {
    /** @brief The row's own action. */
    RL_MENU_ENTER_DEFAULT,
    /** @brief Starts an edit step on a number row (Left and Right change it while it lasts; Enter or Back ends it). */
    RL_MENU_ENTER_EDIT,
    /** @brief Turns a number row between 0 and 1. */
    RL_MENU_ENTER_TOGGLE,
    /** @brief Nothing: the row's value is not available now. */
    RL_MENU_ENTER_NONE
};

/** @brief The controls a presenter reports under a pointer (rl_menu_presenter.hit). */
enum { H_ROW, H_PAGE, H_TOP, H_PAUSE, H_DLG, H_TAB, H_BACKARROW, H_NOTICE, H_NOTICE_LINK };

/** @brief The dialog over the screen (rl_menu_model.dlg_kind). */
enum { DLG_RESTART = 1, DLG_CAPTURE = 2 };

/** @brief A button of the pause sheet. */
typedef struct rl_menu_pitem {
    const char *label, *key;
    int id;
    bool inserted, chevron;
    char text[16];
} rl_menu_pitem;

#define PITEMS_MAX 6
#define DISK_ROWS (PITEMS_MAX - 1)

enum { PI_RESUME, PI_SETTINGS, PI_CONSOLE, PI_FULL, PI_LEAVE, PI_DISKS, PI_BACK, PI_DISK = 100 };

typedef struct rl_menu_preview_image {
    uint8_t *rgb;
    uint32_t w, h;
} rl_menu_preview_image;

/** @brief The menu's state. */
struct rl_menu_model {
    pthread_mutex_t lock;
    pthread_cond_t cond;
    const rl_menu_host *host;
    const rl_menu_extra *extras;
    uint32_t nextras;
    uint32_t host_bit;
    /** @brief RL_CAP_* bits the host has (rl_menu_set_caps). */
    uint32_t caps;
    bool keyboard, dark;
    char name[256], line[256];
    uint8_t *icon;
    uint32_t iw, ih;
    const rl_menu_picture_preview *preview;
    rl_menu_preview_image picture[2];
    uint32_t w, h;
    float scale;
    int state;
    bool launcher, from_pause, changed_start;
    /* the settings screen's view */
    int page;
    bool home, sidebar;
    int focus;
    char sub[64];
    char choice_key[96];
    bool choice_all;
    /** @brief The default Graphics page uses one list of pickers. */
    bool graphics, leave_armed;
    char summary[LINE_LEN];
    char adapter[256];
    int choice_focus;
    float choice_scroll;
    int player;
    bool capture;
    char capture_key[96];
    float scroll;
    /* License list and reader have independent scroll and don't use settings row limits. */
    rl_notices notices;
    int notice_page;
    int notice_focus, notice_link;
    uint64_t notice_epoch; /* distinguishes repeats belonging to different reader visits */
    bool notice_reader, notice_follow, notice_drag, notice_dragged;
    float notice_list_y, notice_y, notice_max, notice_scale; /* layout units and pixels per unit */
    float notice_top, notice_bottom, notice_left, notice_right; /* pointer coordinates in pixels */
    float notice_down_y, notice_last_y;
    int pause_focus;
    bool disk_list;
    uint32_t disk_top, disk_total;
    float disk_drag_y;
    /** @brief The compact bar shows: the focused row alone over the game (a presenter without one draws the screen). */
    bool compact;
    /** @brief On a page the presenter filters (rl_menu_presenter.filters): its sections, and the one shown (0: all). */
    char filters[FILTERS_MAX][64];
    int nfilters, filter;
    /**
     * @brief On a page the presenter draws as cards (pages of them, grid_cols to a row and grid_per_page to a page:
     * written by the presenter as it draws, 0 elsewhere): Up and Down move by a row of cards, Left and Right by one.
     */
    int grid_cols, grid_per_page;
    /** @brief An edit step runs on the focused row (RL_MENU_ENTER_EDIT): Left and Right change its value. */
    bool editing;
    bool edit_has_value, edit_changed;
    char edit_key[96], edit_value[256];
    /** @brief The focus on the page an action row opened a page from, given back when that page is left. */
    int opener_focus;
    /* the message over the screen */
    bool dialog;
    char dlg_title[192], dlg_body[384];
    const char *armed_key;
    int dlg_focus, dlg_kind;
    /* the canvas the presenter draws on */
    rl_tp_canvas cv;
    uint8_t *old_px;
    bool dirty;
    int down_kind, down_index;
    bool down;
    rl_menu_pending todo[PENDING_MAX];
    int ntodo;
    /* the row list of the last drawing, for navigation */
    int nrows;
    char layout_title[192];
    int layout_count;
    struct { float x, y, w, h; } row_layout[ROWS_MAX];
    int focusable[ROWS_MAX];
    int nfocus;
};
typedef struct rl_menu_model rl_menu_model;

/** @brief The pause sheet's buttons (at most 6); returns their count. */
int rl_menu_pause_items(const rl_menu_model *m, rl_menu_pitem *it);
/** @brief The settings pages in order (registry names, at most max); returns their count. */
int rl_menu_pages(const char *names[], int max);
/** @brief A page's title, and the line under it in the list of pages. */
const char *rl_menu_page_title(const char *page);
const char *rl_menu_page_sub(const char *page);
/** @brief Whether a row takes the focus (and a pointer press). */
bool rl_menu_row_focusable(const rl_menu_row *r);
const char *rl_menu_pad_shortcut(void);
const char *rl_menu_extra_shortcut(const char **action);

/**
 * @brief What draws the model. Every member is called with the model's lock held and must not call back into
 * menu.h.
 */
typedef struct rl_menu_presenter {
    const char *name;
    /** @brief Whether the window shows the portrait form (a list of pages, then one page at a time). */
    bool (*portrait)(const rl_menu_model *m);
    /** @brief Draws the pause sheet on m->cv. */
    void (*draw_pause)(rl_menu_model *m);
    /**
     * @brief Draws the settings screen on m->cv: the view's rows (laid out in place: x, y, w, h), its title, and
     * two columns where two_ok allows them. It may move m->scroll to keep the focused row in sight.
     */
    void (*draw_settings)(rl_menu_model *m, rl_menu_row *rows, int n, const char *title, bool two_ok);
    /** @brief The control under window pixel (x, y) of the last drawing (H_*) and its index; -1 for none. */
    int (*hit)(const rl_menu_model *m, float x, float y, int *index);
    /** @brief Where window pixel x falls along slider row r of the last drawing: 0 at its left end, 1 at its right. */
    float (*slider_at)(const rl_menu_model *m, const rl_menu_row *r, float x);
    /** @brief Tests: the hint lines the last pause sheet drew under its card (0 with no keyboard). */
    int (*pause_hint_lines)(const rl_menu_model *m);
    /** @brief Forgets the last drawing. */
    void (*reset)(void);
    /**
     * @brief The choice setting Left and Right step in place on row r (a spinner: the row's own, or another an action
     * row shows; a switch's Left is off and Right on), NULL where they move the focus; and a choice row it spins no
     * longer opens its choices. NULL: none.
     */
    const rl_setting_def *(*spins)(const rl_menu_model *m, const rl_menu_row *r);
    /** @brief The page the next (dir 1) or previous (-1) tab shows (a look with tabs of its own), -1 for the page
     * order's; NULL: the page order's. */
    int (*next_page)(const rl_menu_model *m, int dir);
    /**
     * @brief Whether page shows one section at a time, chosen with the page keys (Q and E, the shoulders) from tabs
     * of its sections (rl_menu_model.filters); NULL: no page does.
     */
    bool (*filters)(const rl_menu_model *m, const char *page);
    /** @brief Whether it draws the compact bar (rl_menu_model.compact); RL_MENU_COMPACT does nothing otherwise. */
    bool compact_bar;
    /** @brief What Enter does on row r (RL_MENU_ENTER_*); NULL: the row's own action everywhere. */
    int (*enter_does)(const rl_menu_model *m, const rl_menu_row *r);
    /**
     * @brief Whether the Controls page leaves out its player tabs and the bindings' column head (a look that draws
     * neither): its bindings are then player 1's.
     */
    bool no_bind_head;
    /** @brief Tests: what the last drawing of the controls page laid out (zeroed when it drew none). NULL: nothing. */
    void (*test_controls)(const rl_menu_model *m, rl_menu_controls_info *info);
    bool (*live_backdrop)(void);
} rl_menu_presenter;

/** @brief Whether the Controls page has bindings for this player. */
bool rl_menu_has_player(int player);
/** @brief The approved mockups on the compile screen's canvas (menu_draw.c). */
extern const rl_menu_presenter rl_menu_default_presenter;
/** @brief The approved license page, even when a game skins the other settings pages. */
void rl_menu_draw_notices(rl_menu_model *m);
/** @brief Forget the reader's cached wrapping before replacing its file or resetting the menu. */
void rl_menu_notices_clear_layout(void);

/** @brief Draws the menu with p from the next drawing on (NULL: the default presenter). p must outlive the run. */
void rl_menu_set_presenter(const rl_menu_presenter *p);

#endif
