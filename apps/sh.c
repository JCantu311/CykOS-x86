/* sh: a small POSIX-style command interpreter for system(), popen() and
 * scripts. CykShell remains the interactive shell; this one runs
 *   sh -c 'command' [name [args...]]    sh script [args...]    sh  (reads stdin)
 *
 * Supported: quoting ('...', "...", \), parameter expansion ($VAR, ${VAR},
 * $?, $$, $#, $0-$9, $@), * and ? globbing in the last path component,
 * pipelines (|), lists (; && || & and newlines), redirections (< > >> 2> 2>>
 * 2>&1 >&2), VAR=value assignments (alone, or as a command prefix), # comments
 * and the builtins cd, pwd, echo, export, unset, exit, true, false and ":". */
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#define MAX_WORDS 128
#define MAX_TEXT  8192

static int g_status;
static int g_argc;
static char** g_argv;

/* ---- words ---------------------------------------------------------------- */

typedef enum { T_WORD, T_PIPE, T_AND, T_OR, T_SEMI, T_AMP, T_REDIR, T_END } tok_kind;

typedef struct {
    tok_kind kind;
    char* text;          /* T_WORD: expanded text; T_REDIR: operator */
    int globbable;       /* T_WORD: contained unquoted * or ? */
} token_t;

static char g_text[MAX_TEXT];
static int g_text_len;

static char* text_save(const char* s, int len) {
    if (g_text_len + len + 1 > MAX_TEXT) return NULL;
    char* out = g_text + g_text_len;
    memcpy(out, s, (size_t)len);
    out[len] = '\0';
    g_text_len += len + 1;
    return out;
}

typedef struct {
    char buf[1024];
    int len;
} strbuf_t;

static void sb_add(strbuf_t* b, const char* s, int n) {
    if (n < 0) n = (int)strlen(s);
    if (b->len + n >= (int)sizeof(b->buf)) n = (int)sizeof(b->buf) - 1 - b->len;
    memcpy(b->buf + b->len, s, (size_t)n);
    b->len += n;
}

/* Expands $... at *pp into b; advances *pp. */
static void expand_param(const char** pp, strbuf_t* b) {
    const char* p = *pp + 1;   /* after '$' */
    char name[64];
    int n = 0;
    char num[16];
    if (*p == '{') {
        p++;
        while (*p && *p != '}' && n < 63) name[n++] = *p++;
        if (*p == '}') p++;
    } else if (*p == '?' || *p == '$' || *p == '#' || *p == '@' || *p == '*' || (*p >= '0' && *p <= '9')) {
        name[n++] = *p++;
    } else {
        while ((*p == '_' || (*p >= 'A' && *p <= 'Z') || (*p >= 'a' && *p <= 'z') ||
                (*p >= '0' && *p <= '9')) && n < 63) name[n++] = *p++;
    }
    name[n] = '\0';
    *pp = p;
    if (n == 0) { sb_add(b, "$", 1); return; }
    if (!strcmp(name, "?")) { snprintf(num, sizeof(num), "%d", g_status); sb_add(b, num, -1); }
    else if (!strcmp(name, "$")) { snprintf(num, sizeof(num), "%d", (int)getpid()); sb_add(b, num, -1); }
    else if (!strcmp(name, "#")) { snprintf(num, sizeof(num), "%d", g_argc > 0 ? g_argc - 1 : 0); sb_add(b, num, -1); }
    else if (!strcmp(name, "@") || !strcmp(name, "*")) {
        for (int i = 1; i < g_argc; i++) {
            if (i > 1) sb_add(b, " ", 1);
            sb_add(b, g_argv[i], -1);
        }
    } else if (name[0] >= '0' && name[0] <= '9' && !name[1]) {
        int i = name[0] - '0';
        if (i < g_argc) sb_add(b, g_argv[i], -1);
    } else {
        const char* v = getenv(name);
        if (v) sb_add(b, v, -1);
    }
}

/* Splits a line into tokens. Returns the count, or -1 on a syntax error. */
static int tokenize(const char* p, token_t* toks, int max) {
    int count = 0;
    while (*p && count < max - 1) {
        while (*p == ' ' || *p == '\t' || *p == '\r') p++;
        if (!*p) break;
        token_t* t = &toks[count];
        t->globbable = 0;
        t->text = NULL;
        if (*p == '#') break;
        if (*p == '\n' || *p == ';') { t->kind = T_SEMI; p++; count++; continue; }
        if (*p == '|') { t->kind = p[1] == '|' ? T_OR : T_PIPE; p += p[1] == '|' ? 2 : 1; count++; continue; }
        if (*p == '&') {
            if (p[1] == '&') { t->kind = T_AND; p += 2; }
            else { t->kind = T_AMP; p++; }
            count++;
            continue;
        }
        if (*p == '<' || *p == '>' || ((*p == '1' || *p == '2') && (p[1] == '>' || p[1] == '<'))) {
            char op[8];
            int n = 0;
            if (*p == '1' || *p == '2') op[n++] = *p++;
            op[n++] = *p;
            if (*p == '>' && p[1] == '>') { op[n++] = '>'; p++; }
            p++;
            if (*p == '&' && (p[1] == '1' || p[1] == '2')) { op[n++] = '&'; op[n++] = p[1]; p += 2; }
            t->kind = T_REDIR;
            t->text = text_save(op, n);
            count++;
            continue;
        }
        strbuf_t b;
        b.len = 0;
        while (*p && !strchr(" \t\r\n;|&<>", *p)) {
            if (*p == '\'') {
                const char* end = strchr(p + 1, '\'');
                if (!end) return -1;
                sb_add(&b, p + 1, (int)(end - p - 1));
                p = end + 1;
            } else if (*p == '"') {
                p++;
                while (*p && *p != '"') {
                    if (*p == '\\' && p[1] && strchr("\"\\$`", p[1])) { sb_add(&b, p + 1, 1); p += 2; }
                    else if (*p == '$') expand_param(&p, &b);
                    else sb_add(&b, p++, 1);
                }
                if (*p != '"') return -1;
                p++;
            } else if (*p == '\\' && p[1]) {
                sb_add(&b, p + 1, 1);
                p += 2;
            } else if (*p == '$') {
                expand_param(&p, &b);
            } else {
                if (*p == '*' || *p == '?') t->globbable = 1;
                sb_add(&b, p++, 1);
            }
        }
        t->kind = T_WORD;
        t->text = text_save(b.buf, b.len);
        if (!t->text) return -1;
        count++;
    }
    toks[count].kind = T_END;
    return count;
}

/* ---- globbing -------------------------------------------------------------- */

static int glob_match(const char* pat, const char* s) {
    for (; *pat; pat++, s++) {
        if (*pat == '*') {
            while (pat[1] == '*') pat++;
            if (!pat[1]) return 1;
            for (; *s; s++) if (glob_match(pat + 1, s)) return 1;
            return 0;
        }
        if (!*s) return 0;
        char a = *pat, c = *s;
        if (a >= 'a' && a <= 'z') a = (char)(a - 32);   /* the filesystem ignores case */
        if (c >= 'a' && c <= 'z') c = (char)(c - 32);
        if (*pat != '?' && a != c) return 0;
    }
    return !*s;
}

static int cmp_str(const void* a, const void* b) { return strcmp(*(char* const*)a, *(char* const*)b); }

/* Appends the matches of pattern (or the pattern itself if none) to argv. */
static int glob_into(const char* pattern, char** argv, int argc, int max) {
    const char* slash = strrchr(pattern, '/');
    char dir[256];
    const char* leaf = slash ? slash + 1 : pattern;
    if (slash) {
        int n = (int)(slash - pattern);
        if (n == 0) n = 1;
        if (n >= (int)sizeof(dir)) n = (int)sizeof(dir) - 1;
        memcpy(dir, pattern, (size_t)n);
        dir[n] = '\0';
    } else {
        strcpy(dir, ".");
    }
    int start = argc;
    DIR* d = opendir(dir);
    if (d) {
        struct dirent* e;
        while ((e = readdir(d)) && argc < max) {
            if (e->d_name[0] == '.' && leaf[0] != '.') continue;
            if (!glob_match(leaf, e->d_name)) continue;
            char full[512];
            if (slash) snprintf(full, sizeof(full), "%.*s/%s",
                                (int)(slash - pattern), pattern, e->d_name);
            else snprintf(full, sizeof(full), "%s", e->d_name);
            char* saved = text_save(full, (int)strlen(full));
            if (!saved) break;
            argv[argc++] = saved;
        }
        closedir(d);
    }
    if (argc == start) argv[argc++] = (char*)pattern;
    else qsort(argv + start, (size_t)(argc - start), sizeof(char*), cmp_str);
    return argc;
}

/* ---- commands -------------------------------------------------------------- */

typedef struct {
    char* argv[MAX_WORDS];
    int argc;
    char* assign[16];        /* NAME=value prefixes */
    int nassign;
    const char* in;          /* < file */
    const char* out;         /* > or >> file */
    int out_append;
    const char* err;         /* 2> or 2>> file */
    int err_append;
    int err_to_out;          /* 2>&1 */
    int out_to_err;          /* >&2 */
} command_t;

static int is_assignment(const char* w) {
    if (!(*w == '_' || (*w >= 'A' && *w <= 'Z') || (*w >= 'a' && *w <= 'z'))) return 0;
    for (; *w && *w != '='; w++) {
        if (!(*w == '_' || (*w >= 'A' && *w <= 'Z') || (*w >= 'a' && *w <= 'z') || (*w >= '0' && *w <= '9'))) return 0;
    }
    return *w == '=';
}

/* Parses one simple command from toks[*i]; stops at a list/pipe operator. */
static int parse_command(token_t* toks, int* i, command_t* c) {
    memset(c, 0, sizeof(*c));
    while (toks[*i].kind == T_WORD || toks[*i].kind == T_REDIR) {
        token_t* t = &toks[(*i)++];
        if (t->kind == T_REDIR) {
            const char* op = t->text;
            if (!strcmp(op, "2>&1")) { c->err_to_out = 1; continue; }
            if (!strcmp(op, ">&2") || !strcmp(op, "1>&2")) { c->out_to_err = 1; continue; }
            if (toks[*i].kind != T_WORD) {
                fprintf(stderr, "sh: missing file name after %s\n", op);
                return -1;
            }
            const char* file = toks[(*i)++].text;
            int fd2 = op[0] == '2';
            int append = strstr(op, ">>") != NULL;
            if (strchr(op, '<')) c->in = file;
            else if (fd2) { c->err = file; c->err_append = append; }
            else { c->out = file; c->out_append = append; }
            continue;
        }
        if (c->argc == 0 && c->nassign < 16 && is_assignment(t->text)) {
            c->assign[c->nassign++] = t->text;
            continue;
        }
        if (t->globbable) c->argc = glob_into(t->text, c->argv, c->argc, MAX_WORDS - 1);
        else if (c->argc < MAX_WORDS - 1) c->argv[c->argc++] = t->text;
    }
    c->argv[c->argc] = NULL;
    return 0;
}

static int redirect(const char* path, int flags, int target) {
    int fd = open(path, flags, 0666);
    if (fd < 0) {
        fprintf(stderr, "sh: %s: %s\n", path, strerror(errno));
        return -1;
    }
    if (fd != target) {
        dup2(fd, target);
        close(fd);
    }
    return 0;
}

static int apply_redirections(const command_t* c) {
    if (c->in && redirect(c->in, O_RDONLY, 0) != 0) return -1;
    if (c->out && redirect(c->out, O_WRONLY | O_CREAT | (c->out_append ? O_APPEND : O_TRUNC), 1) != 0) return -1;
    if (c->err && redirect(c->err, O_WRONLY | O_CREAT | (c->err_append ? O_APPEND : O_TRUNC), 2) != 0) return -1;
    if (c->err_to_out) dup2(1, 2);
    if (c->out_to_err) dup2(2, 1);
    return 0;
}

static void set_assignment(const char* a) {
    const char* eq = strchr(a, '=');
    char name[64];
    int n = (int)(eq - a);
    if (n > 63) n = 63;
    memcpy(name, a, (size_t)n);
    name[n] = '\0';
    setenv(name, eq + 1, 1);
}

/* Builtins run in the shell itself; returns -1 if argv[0] is not one. */
static int run_builtin(command_t* c) {
    char** argv = c->argv;
    const char* name = argv[0];
    if (!strcmp(name, ":") || !strcmp(name, "true")) return 0;
    if (!strcmp(name, "false")) return 1;
    if (!strcmp(name, "exit")) {
        fflush(NULL);
        exit(argv[1] ? atoi(argv[1]) : g_status);
    }
    if (!strcmp(name, "cd")) {
        const char* dir = argv[1] ? argv[1] : getenv("HOME");
        if (!dir) dir = "/";
        if (chdir(dir) != 0) {
            fprintf(stderr, "sh: cd: %s: %s\n", dir, strerror(errno));
            return 1;
        }
        char cwd[256];
        if (getcwd(cwd, sizeof(cwd))) setenv("PWD", cwd, 1);
        return 0;
    }
    if (!strcmp(name, "pwd")) {
        char cwd[256];
        if (!getcwd(cwd, sizeof(cwd))) return 1;
        printf("%s\n", cwd);
        return 0;
    }
    if (!strcmp(name, "echo")) {
        int i = 1, newline = 1;
        if (argv[1] && !strcmp(argv[1], "-n")) { newline = 0; i++; }
        for (int first = 1; argv[i]; i++, first = 0) printf(first ? "%s" : " %s", argv[i]);
        if (newline) putchar('\n');
        fflush(stdout);
        return 0;
    }
    if (!strcmp(name, "export")) {
        for (int i = 1; argv[i]; i++) {
            if (strchr(argv[i], '=')) set_assignment(argv[i]);
        }
        return 0;
    }
    if (!strcmp(name, "unset")) {
        for (int i = 1; argv[i]; i++) unsetenv(argv[i]);
        return 0;
    }
    return -1;
}

static int is_builtin(const char* name) {
    static const char* names[] = { ":", "true", "false", "exit", "cd", "pwd", "echo", "export", "unset", 0 };
    for (int i = 0; names[i]; i++) if (!strcmp(names[i], name)) return 1;
    return 0;
}

static void exec_command(command_t* c) {
    for (int i = 0; i < c->nassign; i++) set_assignment(c->assign[i]);
    if (apply_redirections(c) != 0) _exit(1);
    int builtin = run_builtin(c);
    if (builtin >= 0) {
        fflush(NULL);
        _exit(builtin);
    }
    execvp(c->argv[0], c->argv);
    int code = errno == ENOENT ? 127 : 126;
    fprintf(stderr, "sh: %s: %s\n", c->argv[0], code == 127 ? "not found" : strerror(errno));
    _exit(code);
}

static int wait_status(pid_t pid) {
    int status = 0;
    if (waitpid(pid, &status, 0) < 0) return 127;
    if (WIFEXITED(status)) return WEXITSTATUS(status);
    return 128 + (status & 0x7F);
}

/* Runs a pipeline of n commands; returns the last command's status. */
static int run_pipeline(command_t* cmds, int n, int background) {
    if (n == 1 && cmds[0].argc == 0) {
        for (int i = 0; i < cmds[0].nassign; i++) set_assignment(cmds[0].assign[i]);
        return 0;
    }
    if (n == 1 && !background && cmds[0].argc && is_builtin(cmds[0].argv[0]) &&
        !cmds[0].in && !cmds[0].out && !cmds[0].err && !cmds[0].err_to_out && !cmds[0].out_to_err) {
        return run_builtin(&cmds[0]);   /* cd/export/exit must affect this shell */
    }
    fflush(NULL);
    pid_t pids[16];
    int prev_read = -1;
    for (int i = 0; i < n; i++) {
        int fds[2] = { -1, -1 };
        if (i + 1 < n && pipe(fds) != 0) {
            perror("sh: pipe");
            return 1;
        }
        pid_t pid = fork();
        if (pid < 0) {
            perror("sh: fork");
            return 1;
        }
        if (pid == 0) {
            if (prev_read >= 0) { dup2(prev_read, 0); close(prev_read); }
            if (fds[1] >= 0) { dup2(fds[1], 1); close(fds[1]); close(fds[0]); }
            exec_command(&cmds[i]);
        }
        pids[i] = pid;
        if (prev_read >= 0) close(prev_read);
        if (fds[1] >= 0) close(fds[1]);
        prev_read = fds[0];
    }
    if (background) return 0;
    int status = 0;
    for (int i = 0; i < n; i++) status = wait_status(pids[i]);
    return status;
}

/* Runs one line: and-or lists separated by ; & or newlines. */
static int run_line(const char* line) {
    static token_t toks[MAX_WORDS * 2];
    g_text_len = 0;
    int count = tokenize(line, toks, MAX_WORDS * 2);
    if (count < 0) {
        fprintf(stderr, "sh: syntax error: unterminated quote\n");
        return g_status = 2;
    }
    int i = 0;
    int skip = 0;   /* set when && / || short-circuits the next pipeline */
    while (toks[i].kind != T_END) {
        command_t cmds[16];
        int n = 0;
        for (;;) {
            if (n == 16 || parse_command(toks, &i, &cmds[n]) != 0) return g_status = 2;
            n++;
            if (toks[i].kind != T_PIPE) break;
            i++;
        }
        tok_kind sep = toks[i].kind;
        if (sep != T_END) i++;
        if (!skip) g_status = run_pipeline(cmds, n, sep == T_AMP);
        if (sep == T_AND) skip = g_status != 0;
        else if (sep == T_OR) skip = g_status == 0;
        else skip = 0;
    }
    return g_status;
}

static int run_stream(FILE* in, int interactive) {
    char* line = NULL;
    size_t cap = 0;
    for (;;) {
        if (interactive) {
            /* $PS1 if set; otherwise the directory, in colour. */
            const char* ps1 = getenv("PS1");
            char cwd[256];
            if (ps1) fputs(ps1, stdout);
            else printf("\033[1;34m%s\033[0m %s ", getcwd(cwd, sizeof(cwd)) ? cwd : "?", getuid() == 0 ? "#" : "$");
            fflush(stdout);
        }
        if (getline(&line, &cap, in) < 0) break;
        run_line(line);
    }
    free(line);
    return g_status;
}

int main(int argc, char** argv) {
    if (argc >= 3 && !strcmp(argv[1], "-c")) {
        /* sh -c cmd [name [args...]]: $0 = name, $1... = args. */
        if (argc > 3) { g_argc = argc - 3; g_argv = argv + 3; }
        else { g_argc = 1; g_argv = argv; }
        run_line(argv[2]);
        fflush(NULL);
        return g_status;
    }
    if (argc >= 2) {
        FILE* script = fopen(argv[1], "r");
        if (!script) {
            fprintf(stderr, "sh: %s: %s\n", argv[1], strerror(errno));
            return 127;
        }
        g_argc = argc - 1;
        g_argv = argv + 1;
        int status = run_stream(script, 0);
        fclose(script);
        return status;
    }
    g_argc = 1;
    g_argv = argv;
    return run_stream(stdin, isatty(0));
}
