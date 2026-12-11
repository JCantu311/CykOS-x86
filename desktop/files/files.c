/* cykfiles - the CykOS file manager.
 *
 *   cykfiles [DIRECTORY]
 *
 * Lists a directory, folders first. Double-click (or Enter) opens: folders
 * are entered, images open in the image viewer, programs (.bin) run, and
 * other files open in the text editor. Backspace goes up. The toolbar has
 * Up, Home, New folder, Delete (press twice), and Terminal, which opens a
 * terminal in the folder shown; the path can be typed (Ctrl+L). The desktop
 * bar's File and Edit menus have the same commands. */
#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cykui.h>

CYKWIN_APP("Files", "Accessories", ""); /* for the Home menu (cykwin.h) */

#define FOLDER GFX_RGB(240, 204, 80)
#define IMAGE GFX_RGB(0, 128, 128)
#define PROGRAM GFX_RGB(0, 0, 128)
#define DOCUMENT GFX_RGB(255, 255, 255)

static cykwin_conn_t* conn;
static ui_window_t* win;
static ui_widget_t *up, *home, *newdir, *del, *term, *path_field, *list, *status;
static char cwd[512];
static int delete_armed = -1;

typedef struct {
    char name[256];
    int dir;
    long size;
} entry_t;

static entry_t* entries;
static int entry_count;

static const char* extension(const char* name) {
    const char* dot = strrchr(name, '.');
    return dot ? dot + 1 : "";
}

static int is_image(const char* name) {
    const char* e = extension(name);
    return !strcasecmp(e, "png") || !strcasecmp(e, "jpg") || !strcasecmp(e, "jpeg") || !strcasecmp(e, "webp") ||
           !strcasecmp(e, "bmp");
}

/* Video and sound files, which the FFmpeg port's player (cykplay) opens. */
static int is_media(const char* name) {
    static const char* const MEDIA[] = { "mp4", "m4v", "mkv", "webm", "mov", "avi", "mpg", "mpeg", "ogv", "ogg",
                                         "opus", "mp3", "flac", "wav", "m4a", "aac" };
    const char* e = extension(name);
    for (size_t i = 0; i < sizeof(MEDIA) / sizeof(MEDIA[0]); i++)
        if (!strcasecmp(e, MEDIA[i])) return 1;
    return 0;
}
#define PLAYER "/usr/bin/cykplay"

static int is_program(const char* name) { return !strcasecmp(extension(name), "bin"); }

static int by_kind(const void* a, const void* b) {
    const entry_t *x = (const entry_t*)a, *y = (const entry_t*)b;
    if (x->dir != y->dir) return y->dir - x->dir;
    return strcasecmp(x->name, y->name);
}

static void set_status(const char* text) { ui_set_text(status, text); }

static void show_selection(void) {
    int i = ui_list_selected(list);
    char text[320];
    if (i < 0 || i >= entry_count) {
        snprintf(text, sizeof(text), "%d items", entry_count);
    } else if (entries[i].dir) {
        snprintf(text, sizeof(text), "%s  (folder)", entries[i].name);
    } else {
        long s = entries[i].size;
        if (s >= 1024 * 1024) snprintf(text, sizeof(text), "%s  %ld.%ld MiB", entries[i].name, s >> 20, (s % (1 << 20)) * 10 >> 20);
        else if (s >= 1024) snprintf(text, sizeof(text), "%s  %ld KiB", entries[i].name, s >> 10);
        else snprintf(text, sizeof(text), "%s  %ld bytes", entries[i].name, s);
    }
    set_status(text);
}

static void join(char* out, size_t size, const char* dir, const char* name) {
    if (!strcmp(dir, "/")) snprintf(out, size, "/%s", name);
    else snprintf(out, size, "%s/%s", dir, name);
}

static void load(const char* dir, const char* select) {
    DIR* d = opendir(dir);
    if (!d) {
        char text[600];
        snprintf(text, sizeof(text), "Cannot open %s: %s", dir, strerror(errno));
        set_status(text);
        ui_set_text(path_field, cwd);
        return;
    }
    if (dir != cwd) snprintf(cwd, sizeof(cwd), "%s", dir);
    /* Tidy the path: no trailing slash except for the root. */
    size_t n = strlen(cwd);
    while (n > 1 && cwd[n - 1] == '/') cwd[--n] = 0;
    free(entries);
    entries = 0;
    entry_count = 0;
    int cap = 0;
    struct dirent* de;
    while ((de = readdir(d))) {
        if (!strcmp(de->d_name, ".") || !strcmp(de->d_name, "..")) continue;
        if (entry_count == cap) {
            cap = cap ? cap * 2 : 64;
            entry_t* grown = (entry_t*)realloc(entries, (size_t)cap * sizeof(entry_t));
            if (!grown) break;
            entries = grown;
        }
        entry_t* e = &entries[entry_count++];
        snprintf(e->name, sizeof(e->name), "%s", de->d_name);
        char full[800];
        join(full, sizeof(full), cwd, de->d_name);
        struct stat st;
        e->dir = stat(full, &st) == 0 && S_ISDIR(st.st_mode);
        e->size = e->dir ? 0 : (long)st.st_size;
    }
    closedir(d);
    if (entries) qsort(entries, (size_t)entry_count, sizeof(entry_t), by_kind);
    ui_list_clear(list);
    int pick = -1;
    for (int i = 0; i < entry_count; i++) {
        const entry_t* e = &entries[i];
        gfx_color_t icon = e->dir ? FOLDER : is_image(e->name) ? IMAGE : is_program(e->name) ? PROGRAM : DOCUMENT;
        ui_list_add(list, e->name, icon, i);
        if (select && !strcmp(select, e->name)) pick = i;
    }
    ui_list_select(list, pick >= 0 ? pick : entry_count ? 0 : -1);
    ui_set_text(path_field, cwd);
    char title[CYKWIN_TITLE_MAX];
    const char* base = strrchr(cwd, '/');
    snprintf(title, sizeof(title), "%s - Files", base && base[1] ? base + 1 : cwd);
    ui_window_set_title(win, title);
    delete_armed = -1;
    show_selection();
    ui_focus(list);
}

static void go_up(ui_widget_t* b, void* data) {
    (void)b, (void)data;
    if (!strcmp(cwd, "/")) return;
    char parent[512], name[256];
    snprintf(parent, sizeof(parent), "%s", cwd);
    char* slash = strrchr(parent, '/');
    snprintf(name, sizeof(name), "%s", slash ? slash + 1 : "");
    if (slash == parent) parent[1] = 0;
    else if (slash) *slash = 0;
    load(parent, name);
}

static void go_home(ui_widget_t* b, void* data) {
    (void)b, (void)data;
    const char* h = getenv("HOME");
    load(h && *h ? h : "/", 0);
}

static void path_entered(ui_widget_t* f, void* data) {
    (void)data;
    char dir[512];
    snprintf(dir, sizeof(dir), "%s", ui_text(f));
    load(dir, 0);
}

static void open_entry(ui_widget_t* l, void* data) {
    (void)data;
    int i = ui_list_selected(l);
    if (i < 0 || i >= entry_count) return;
    char full[800];
    join(full, sizeof(full), cwd, entries[i].name);
    if (entries[i].dir) {
        char dir[512];
        snprintf(dir, sizeof(dir), "%s", full);
        load(dir, 0);
        return;
    }
    char* argv[3] = { 0, full, 0 };
    if (is_image(entries[i].name)) argv[0] = "/usr/bin/cykview.bin";
    else if (is_media(entries[i].name) && access(PLAYER, X_OK) == 0) argv[0] = PLAYER;
    else if (is_program(entries[i].name)) argv[0] = full, argv[1] = 0;
    else argv[0] = "/usr/bin/cykedit.bin";
    if (chdir(cwd) < 0) { /* programs start in the folder shown */
        set_status("Cannot enter the folder");
        return;
    }
    if (ui_spawn(argv) < 0) set_status("Cannot start the program");
    else {
        char text[600];
        snprintf(text, sizeof(text), "Opened %s", entries[i].name);
        set_status(text);
    }
}

static void selected(ui_widget_t* l, void* data) {
    (void)l, (void)data;
    delete_armed = -1;
    ui_set_text(del, "Delete");
    show_selection();
}

static void make_folder(ui_widget_t* b, void* data) {
    (void)b, (void)data;
    char name[64], full[800];
    for (int n = 1; n < 100; n++) {
        if (n == 1) snprintf(name, sizeof(name), "New folder");
        else snprintf(name, sizeof(name), "New folder %d", n);
        join(full, sizeof(full), cwd, name);
        struct stat st;
        if (stat(full, &st) != 0) break;
    }
    if (mkdir(full, 0755) != 0) {
        char text[600];
        snprintf(text, sizeof(text), "Cannot make a folder: %s", strerror(errno));
        set_status(text);
        return;
    }
    char dir[512];
    snprintf(dir, sizeof(dir), "%s", cwd);
    load(dir, name);
}

static void delete_selected(ui_widget_t* b, void* data) {
    (void)data;
    int i = ui_list_selected(list);
    if (i < 0 || i >= entry_count) return;
    char text[600];
    if (delete_armed != i) {
        delete_armed = i;
        ui_set_text(b, "Really?");
        snprintf(text, sizeof(text), "Press Delete again to delete %s", entries[i].name);
        set_status(text);
        return;
    }
    char full[800];
    join(full, sizeof(full), cwd, entries[i].name);
    int r = entries[i].dir ? rmdir(full) : unlink(full);
    ui_set_text(b, "Delete");
    delete_armed = -1;
    if (r != 0) {
        snprintf(text, sizeof(text), "Cannot delete %s: %s", entries[i].name, strerror(errno));
        set_status(text);
        return;
    }
    const char* next = i + 1 < entry_count ? entries[i + 1].name : i > 0 ? entries[i - 1].name : 0;
    char keep[256] = "";
    if (next) snprintf(keep, sizeof(keep), "%s", next);
    char dir[512];
    snprintf(dir, sizeof(dir), "%s", cwd);
    load(dir, keep[0] ? keep : 0);
}

static void open_terminal(ui_widget_t* b, void* data) {
    (void)b, (void)data;
    char* argv[] = { "/usr/bin/cykterm.bin", "-d", cwd, 0 };
    if (ui_spawn(argv) < 0) set_status("Cannot start the terminal");
}

static int keys(ui_window_t* w, const cykwin_event_t* ev, void* data) {
    (void)w, (void)data;
    if (ev->key == CYK_KEY_BACKSPACE && ui_focused(win) == list) {
        go_up(0, 0);
        return 1;
    }
    if (ev->key == CYK_KEY_F5) {
        char dir[512];
        snprintf(dir, sizeof(dir), "%s", cwd);
        load(dir, ui_list_text(list, ui_list_selected(list)));
        return 1;
    }
    if (ev->key == CYK_KEY_DELETE && ui_focused(win) == list) {
        delete_selected(del, 0);
        return 1;
    }
    if (ev->key == CYK_KEY_L && (ev->modifiers & CYK_MOD_CTRL)) {
        ui_focus(path_field);
        ui_text_field_select_all(path_field);
        return 1;
    }
    return 0;
}

/* The bar's menus. */
enum { MENU_OPEN = 1, MENU_NEW_FOLDER, MENU_TERMINAL, MENU_REFRESH, MENU_UP, MENU_HOME, MENU_DELETE, MENU_LOCATION };

static const cykwin_menu_item_t MENU[] = {
    { "File", MENU_OPEN, "Open", "Enter", 0 },
    { "File", MENU_NEW_FOLDER, "New Folder", 0, 0 },
    { "File", MENU_TERMINAL, "Terminal Here", 0, 0 },
    { "File", 0, "", 0, CYKWIN_MENU_SEPARATOR },
    { "File", MENU_UP, "Up", "Backspace", 0 },
    { "File", MENU_HOME, "Home Folder", 0, 0 },
    { "File", MENU_REFRESH, "Refresh", "F5", 0 },
    { "Edit", MENU_DELETE, "Delete", "Delete", 0 },
    { "Edit", 0, "", 0, CYKWIN_MENU_SEPARATOR },
    { "Edit", MENU_LOCATION, "Type a Location", "Ctrl+L", 0 },
};

static void on_menu(ui_window_t* w, unsigned int id, void* data) {
    cykwin_event_t key;
    memset(&key, 0, sizeof key);
    key.type = CYKWIN_EVENT_KEY;
    key.value = 1;
    switch (id) {
    case MENU_OPEN: open_entry(list, 0); break;
    case MENU_NEW_FOLDER: make_folder(newdir, 0); break;
    case MENU_TERMINAL: open_terminal(term, 0); break;
    case MENU_UP: go_up(up, 0); break;
    case MENU_HOME: go_home(home, 0); break;
    case MENU_DELETE: delete_selected(del, 0); break;
    case MENU_REFRESH:
        key.key = CYK_KEY_F5;
        keys(w, &key, data);
        break;
    case MENU_LOCATION:
        key.key = CYK_KEY_L;
        key.modifiers = CYK_MOD_CTRL;
        keys(w, &key, data);
        break;
    }
}

static void layout(ui_window_t* w, int width, int height, void* data) {
    (void)w, (void)data;
    int x = 8, y = 8, h = 28;
    ui_set_rect(up, gfx_rect(x, y, 44, h));
    x += 50;
    ui_set_rect(home, gfx_rect(x, y, 56, h));
    x += 62;
    ui_set_rect(newdir, gfx_rect(x, y, 96, h));
    x += 102;
    ui_set_rect(del, gfx_rect(x, y, 72, h));
    x += 78;
    ui_set_rect(term, gfx_rect(x, y, 80, h));
    x += 88;
    ui_set_rect(path_field, gfx_rect(x, y, width - x - 8, h));
    ui_set_rect(list, gfx_rect(8, y + h + 8, width - 16, height - (y + h + 8) - 30));
    ui_set_rect(status, gfx_rect(10, height - 26, width - 20, 22));
}

int main(int argc, char** argv) {
    conn = cykwin_connect("cykfiles");
    if (!conn) {
        fprintf(stderr, "cykfiles: cannot connect to the window server: %s\n", strerror(errno));
        return 1;
    }
    const char* h = getenv("HOME");
    win = ui_window_create(conn, "Files", 680, 460, 0);
    if (!win) return 1;
    up = ui_button(win, "Up", go_up, 0);
    home = ui_button(win, "Home", go_home, 0);
    newdir = ui_button(win, "New folder", make_folder, 0);
    del = ui_button(win, "Delete", delete_selected, 0);
    term = ui_button(win, "Terminal", open_terminal, 0);
    path_field = ui_text_field(win, "", path_entered, 0, 0);
    list = ui_list(win, selected, open_entry, 0);
    status = ui_label(win, "");
    ui_label_style(status, UI_TEXT_DIM, 0);
    cykwin_window_set_size_limits(ui_window_cykwin(win), 520, 240, 0, 0);
    ui_window_set_layout(win, layout, 0);
    ui_window_set_keys(win, keys, 0);
    ui_window_set_menu(win, MENU, (int)(sizeof MENU / sizeof MENU[0]), on_menu, 0);
    char start[512];
    if (argc > 1) snprintf(start, sizeof(start), "%s", argv[1]);
    else if (h && *h) snprintf(start, sizeof(start), "%s", h);
    else if (!getcwd(start, sizeof(start))) strcpy(start, "/");
    load(start, 0);
    int r = ui_run(conn);
    cykwin_disconnect(conn);
    return r < 0 ? 1 : 0;
}
