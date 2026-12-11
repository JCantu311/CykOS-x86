/* startde - starts the CykOS desktop.
 *
 *   startde            start a desktop session
 *   startde --boot     the same, if /etc/cykde/session.conf has
 *                      "start_at_boot = yes" (AUTOEXEC.SHE runs this)
 *
 * The session's settings are in /etc/cykde/session.conf:
 *   mode = 6                 display mode 4-9 (6 is 1024x768, 9 the display's
 *                            own size)
 *   wallpaper = VALUE        background pattern (pattern:NAME), the logo on
 *                            a pattern (logo:NAME), colour
 *                            (#RRGGBB) or image (default cykde)
 *   start_at_boot = no       whether "startde --boot" starts the desktop
 *   autostart = COMMAND      a program to start with the session (repeatable)
 *
 * startde runs the window server (cykws), which runs "startde --session" as
 * its session program: that starts the autostart programs and then becomes
 * the taskbar (cykpanel). Choosing "Log out" in the taskbar's menu ends the
 * panel, the server sees its session end and quits, and the programs still
 * open see the server go and exit. The text console comes back. */
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#define CONFIG "/etc/cykde/session.conf"
#define MAX_AUTOSTART 16

static char mode[8] = "6";
static char wallpaper[192] = "cykde";
static int start_at_boot;
static char autostart[MAX_AUTOSTART][192];
static int autostart_count;

static char* trim(char* s) {
    while (*s == ' ' || *s == '\t') s++;
    char* e = s + strlen(s);
    while (e > s && (e[-1] == ' ' || e[-1] == '\t' || e[-1] == '\n' || e[-1] == '\r')) *--e = 0;
    return s;
}

static int is_yes(const char* v) { return !strcmp(v, "yes") || !strcmp(v, "true") || !strcmp(v, "1") || !strcmp(v, "on"); }

static void load_config(void) {
    FILE* f = fopen(CONFIG, "r");
    if (!f) return;
    char line[256];
    while (fgets(line, sizeof(line), f)) {
        char* s = trim(line);
        char* eq = strchr(s, '=');
        if (!*s || *s == '#' || !eq) continue;
        *eq = 0;
        char *key = trim(s), *value = trim(eq + 1);
        if (!strcmp(key, "mode")) snprintf(mode, sizeof(mode), "%s", value);
        else if (!strcmp(key, "wallpaper")) snprintf(wallpaper, sizeof(wallpaper), "%s", value);
        else if (!strcmp(key, "start_at_boot")) start_at_boot = is_yes(value);
        else if (!strcmp(key, "autostart") && *value && autostart_count < MAX_AUTOSTART)
            snprintf(autostart[autostart_count++], sizeof(autostart[0]), "%s", value);
    }
    fclose(f);
}

static void launch(const char* command) {
    char buf[192];
    snprintf(buf, sizeof(buf), "%s", command);
    char* argv[16];
    int argc = 0;
    for (char* tok = strtok(buf, " \t"); tok && argc < 15; tok = strtok(0, " \t")) argv[argc++] = tok;
    argv[argc] = 0;
    if (!argc) return;
    if (fork() == 0) {
        setsid();
        execv(argv[0], argv);
        _exit(127);
    }
}

int main(int argc, char** argv) {
    int boot = argc > 1 && !strcmp(argv[1], "--boot");
    int session = argc > 1 && !strcmp(argv[1], "--session");
    if (argc > 1 && !boot && !session) {
        fprintf(stderr, "usage: startde [--boot]\n");
        return 2;
    }
    load_config();
    if (session) {
        for (int i = 0; i < autostart_count; i++) launch(autostart[i]);
        char* panel[] = { "/usr/bin/cykpanel.bin", 0 };
        execv(panel[0], panel);
        fprintf(stderr, "startde: cannot run %s: %s\n", panel[0], strerror(errno));
        return 1;
    }
    if (boot && !start_at_boot) return 0;
    if (getenv("CYKWS_SOCKET")) {
        fprintf(stderr, "startde: a desktop is already running\n");
        return 1;
    }
    printf("Starting the desktop (Log out from the Programs menu to return)...\n");
    fflush(stdout);
    pid_t pid = fork();
    if (pid == 0) {
        char* server[] = { "/usr/bin/cykws.bin", "-m", mode, "-w", wallpaper, "-e", "/usr/bin/startde.bin", "--session", 0 };
        execv(server[0], server);
        fprintf(stderr, "startde: cannot run the window server: %s\n", strerror(errno));
        _exit(127);
    }
    if (pid < 0) {
        fprintf(stderr, "startde: %s\n", strerror(errno));
        return 1;
    }
    int status = 0;
    while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
    if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
        fprintf(stderr, "startde: the window server stopped with status %d\n",
                WIFEXITED(status) ? WEXITSTATUS(status) : -1);
        return 1;
    }
    printf("The desktop session has ended.\n");
    return 0;
}
