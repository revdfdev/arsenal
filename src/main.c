#define _POSIX_C_SOURCE 200809L

#include "checker.h"
#include "codegen.h"
#include "parser.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <libgen.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

static char *read_file(const char *path, size_t *out_len) {
    FILE *f = fopen(path, "rb");
    if (!f) {
        fprintf(stderr, "beru: cannot open '%s': %s\n", path, strerror(errno));
        return NULL;
    }
    if (fseek(f, 0, SEEK_END) != 0) {
        fclose(f);
        fprintf(stderr, "beru: failed to seek '%s'\n", path);
        return NULL;
    }
    long sz = ftell(f);
    if (sz < 0) {
        fclose(f);
        fprintf(stderr, "beru: failed to measure '%s'\n", path);
        return NULL;
    }
    rewind(f);
    char *buf = malloc((size_t)sz + 1);
    if (!buf) {
        fclose(f);
        fprintf(stderr, "beru: out of memory\n");
        return NULL;
    }
    size_t nread = fread(buf, 1, (size_t)sz, f);
    fclose(f);
    if (nread != (size_t)sz) {
        free(buf);
        fprintf(stderr, "beru: short read on '%s'\n", path);
        return NULL;
    }
    buf[sz] = '\0';
    *out_len = (size_t)sz;
    return buf;
}

/* The runtime is C code that goes into every program, so it is only taken from
 * next to the compiler itself, never from the current folder. */
static bool get_runtime_dir(const char *argv0, char *out, size_t cap) {
    char *path = realpath("/proc/self/exe", NULL);
    if (!path && strchr(argv0, '/')) path = realpath(argv0, NULL);
    if (!path) return false;
    int n = snprintf(out, cap, "%s/runtime", dirname(path));
    free(path);
    return n >= 0 && (size_t)n < cap && access(out, R_OK) == 0;
}

/* big_stack lets the C compiler use all the stack the system allows: clang
 * parses nested brackets recursively and crashes on long BeRu chains. */
static int run_cmd(char *const argv[], const char *name, bool big_stack) {
    pid_t pid = fork();
    if (pid < 0) {
        fprintf(stderr, "beru: fork failed: %s\n", strerror(errno));
        return 1;
    }
    if (pid == 0) {
        struct rlimit stack;
        if (big_stack && getrlimit(RLIMIT_STACK, &stack) == 0 && stack.rlim_cur != stack.rlim_max) {
            stack.rlim_cur = stack.rlim_max;
            setrlimit(RLIMIT_STACK, &stack);
        }
        execvp(argv[0], argv);
        fprintf(stderr, "beru: failed to execute '%s': %s\n", argv[0], strerror(errno));
        _exit(127);
    }
    int status = 0;
    pid_t ended;
    do {
        ended = waitpid(pid, &status, 0);
    } while (ended < 0 && errno == EINTR);
    if (ended < 0) {
        fprintf(stderr, "beru: waitpid failed: %s\n", strerror(errno));
        return 1;
    }
    if (WIFEXITED(status)) return WEXITSTATUS(status);
    if (WIFSIGNALED(status)) {
        fprintf(stderr, "beru: '%s' was stopped by signal %d (%s)\n", name, WTERMSIG(status),
                strsignal(WTERMSIG(status)));
    }
    return 1;
}

/* Asks the C compiler for its built-in macros: clang defines __clang__,
 * also when it is installed as cc. */
static bool compiler_is_clang(const char *cc) {
    int fds[2];
    if (pipe(fds) != 0) return false;
    pid_t pid = fork();
    if (pid < 0) {
        close(fds[0]);
        close(fds[1]);
        return false;
    }
    if (pid == 0) {
        dup2(fds[1], STDOUT_FILENO);
        int null_fd = open("/dev/null", O_WRONLY);
        if (null_fd >= 0) dup2(null_fd, STDERR_FILENO);
        close(fds[0]);
        close(fds[1]);
        execlp(cc, cc, "-dM", "-E", "-x", "c", "/dev/null", (char *)NULL);
        _exit(127);
    }
    close(fds[1]);
    static const char marker[] = "#define __clang__ ";
    char buffer[4096];
    size_t kept = 0;
    bool found = false;
    for (;;) {
        ssize_t got = read(fds[0], buffer + kept, sizeof(buffer) - 1 - kept);
        if (got < 0 && errno == EINTR) continue;
        if (got <= 0) break;
        size_t length = kept + (size_t)got;
        buffer[length] = '\0';
        if (!found && strstr(buffer, marker)) found = true;
        /* Keep the end, in case the marker is split between two reads. */
        kept = length < sizeof(marker) ? length : sizeof(marker) - 1;
        memmove(buffer, buffer + length - kept, kept);
    }
    close(fds[0]);
    int status = 0;
    while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
    return found && WIFEXITED(status) && WEXITSTATUS(status) == 0;
}

static void usage(FILE *out) {
    fputs(
        "usage:\n"
        "  beru check <file.beru>\n"
        "  beru emit  <file.beru>\n"
        "  beru build <file.beru> -o <output>\n"
        "  beru run   <file.beru>\n",
        out
    );
}

static bool has_ars_suffix(const char *name) {
    size_t n = strlen(name);
    return n > 5 && strcmp(name + n - 5, ".beru") == 0;
}

static int cmp_cstr(const void *a, const void *b) {
    const char *sa = *(const char *const *)a;
    const char *sb = *(const char *const *)b;
    return strcmp(sa, sb);
}

static bool is_directory(const char *path) {
    struct stat st;
    return stat(path, &st) == 0 && S_ISDIR(st.st_mode);
}

static Program *parse_one_file(const char *path) {
    size_t len = 0;
    char *src = read_file(path, &len);
    if (!src) return NULL;

    ParseError perr;
    Program *prog = parse_program(src, len, &perr);
    if (!prog) {
        fprintf(stderr, "%s:%d:%d: parse error: %s\n",
                path, perr.line, perr.col, perr.msg);
        free(src);
        return NULL;
    }
    /* Keep src alive while AST references slices into it. */
    return prog;
}

static Program *load_dir_program(const char *dir_path) {
    DIR *d = opendir(dir_path);
    if (!d) {
        fprintf(stderr, "beru: cannot open directory '%s': %s\n",
                dir_path, strerror(errno));
        return NULL;
    }
    char **files = NULL;
    size_t count = 0;
    size_t cap = 0;
    struct dirent *ent;
    while ((ent = readdir(d)) != NULL) {
        if (ent->d_name[0] == '.' || !has_ars_suffix(ent->d_name)) continue;
        size_t full_len = strlen(dir_path) + 1 + strlen(ent->d_name) + 1;
        char *full = malloc(full_len);
        if (!full) {
            fprintf(stderr, "beru: out of memory\n");
            goto fail;
        }
        snprintf(full, full_len, "%s/%s", dir_path, ent->d_name);
        struct stat st;
        if (lstat(full, &st) != 0 || !S_ISREG(st.st_mode)) {
            free(full);
            continue;
        }
        if (count == cap) {
            cap = cap ? cap * 2 : 8;
            char **nf = realloc(files, cap * sizeof(char *));
            if (!nf) {
                free(full);
                fprintf(stderr, "beru: out of memory\n");
                goto fail;
            }
            files = nf;
        }
        files[count++] = full;
    }
    closedir(d);
    d = NULL;

    if (count == 0) {
        fprintf(stderr, "beru: no .beru files found in '%s'\n", dir_path);
        free(files);
        return NULL;
    }
    qsort(files, count, sizeof(char *), cmp_cstr);

    Program *merged = calloc(1, sizeof(Program));
    if (!merged) {
        fprintf(stderr, "beru: out of memory\n");
        goto fail;
    }
    size_t scap = 0;
    size_t fcap = 0;
    for (size_t i = 0; i < count; i++) {
        Program *part = parse_one_file(files[i]);
        if (!part) {
            free_program(merged);
            goto fail;
        }
        if (part->struct_count > 0) {
            size_t need = merged->struct_count + part->struct_count;
            if (need > scap) {
                scap = need * 2;
                StructDecl **ns = realloc(merged->structs, scap * sizeof(StructDecl *));
                if (!ns) {
                    free_program(part);
                    free_program(merged);
                    fprintf(stderr, "beru: out of memory\n");
                    goto fail;
                }
                merged->structs = ns;
            }
            memcpy(merged->structs + merged->struct_count, part->structs,
                   part->struct_count * sizeof(StructDecl *));
            merged->struct_count = need;
        }
        if (part->fn_count > 0) {
            size_t need = merged->fn_count + part->fn_count;
            if (need > fcap) {
                fcap = need * 2;
                FnDecl **nf = realloc(merged->fns, fcap * sizeof(FnDecl *));
                if (!nf) {
                    free_program(part);
                    free_program(merged);
                    fprintf(stderr, "beru: out of memory\n");
                    goto fail;
                }
                merged->fns = nf;
            }
            memcpy(merged->fns + merged->fn_count, part->fns,
                   part->fn_count * sizeof(FnDecl *));
            merged->fn_count = need;
        }
        for (size_t k = merged->struct_count - part->struct_count; k < merged->struct_count; k++) {
            merged->structs[k]->file = files[i];
        }
        for (size_t k = merged->fn_count - part->fn_count; k < merged->fn_count; k++) {
            merged->fns[k]->file = files[i];
        }
        free(part->structs);
        free(part->fns);
        free(part);
    }
    /* The declarations point at these names, so the program keeps them. */
    merged->files = files;
    merged->file_count = count;
    return merged;

fail:
    if (d) closedir(d);
    for (size_t i = 0; i < count; i++) free(files[i]);
    free(files);
    return NULL;
}

static Program *load_and_check(const char *path) {
    Program *prog = is_directory(path) ? load_dir_program(path) : parse_one_file(path);
    if (!prog) return NULL;

    CheckError cerr;
    if (!check_program(prog, &cerr)) {
        fprintf(stderr, "%s:%d:%d: error: %s\n",
                cerr.file ? cerr.file : path, cerr.line, cerr.col, cerr.msg);
        free_program(prog);
        return NULL;
    }

    return prog;
}

/* Only a program that will run needs 'main'. Other code can still be checked
 * and turned into C. */
static bool can_start(const Program *prog, const char *path) {
    for (size_t i = 0; i < prog->fn_count; i++) {
        const FnDecl *fn = prog->fns[i];
        if (fn->name_len != 4 || memcmp(fn->name, "main", 4) != 0) continue;
        if (fn->param_count == 0) return true;
        fprintf(stderr, "%s:%d:%d: error: 'main' cannot take inputs\n", fn->file ? fn->file : path, fn->line, fn->col);
        return false;
    }
    fprintf(stderr, "%s: error: a program needs a 'main' function\n", path);
    return false;
}

static bool same_file(const struct stat *output, const char *path) {
    struct stat st;
    return lstat(path, &st) == 0 && S_ISREG(st.st_mode) &&
           st.st_dev == output->st_dev && st.st_ino == output->st_ino;
}

/* The output path names one of the files being compiled, under any name:
 * building would replace the source with the program. */
static bool output_is_source(const char *path, const char *out_path) {
    struct stat output;
    if (stat(out_path, &output) != 0) return false;
    if (!is_directory(path)) {
        struct stat source;
        if (stat(path, &source) != 0) return false;
        return source.st_dev == output.st_dev && source.st_ino == output.st_ino;
    }
    DIR *d = opendir(path);
    if (!d) return false;
    bool found = false;
    struct dirent *ent;
    while (!found && (ent = readdir(d)) != NULL) {
        if (ent->d_name[0] == '.' || !has_ars_suffix(ent->d_name)) continue;
        size_t full_len = strlen(path) + 1 + strlen(ent->d_name) + 1;
        char *full = malloc(full_len);
        if (!full) {
            fprintf(stderr, "beru: out of memory\n");
            exit(1);
        }
        snprintf(full, full_len, "%s/%s", path, ent->d_name);
        found = same_file(&output, full);
        free(full);
    }
    closedir(d);
    return found;
}

/* Makes a new folder only this user can open, in TMPDIR when it is set and /tmp otherwise.
 * The folder gets `prefix` and six random letters, such as /tmp/beru_gen_a1B2c3. */
static bool make_temp_folder(const char *prefix, char *folder, size_t size) {
    const char *parent = getenv("TMPDIR");
    if (!parent || !*parent) parent = "/tmp";
    int written = snprintf(folder, size, "%s/%sXXXXXX", parent, prefix);
    if (written < 0 || (size_t)written >= size) {
        fprintf(stderr, "beru: TMPDIR is too long to hold a temp folder\n");
        return false;
    }
    if (!mkdtemp(folder)) {
        fprintf(stderr, "beru: cannot create temp folder in %s: %s\n", parent, strerror(errno));
        return false;
    }
    return true;
}

static int build_binary(const char *argv0, const Program *prog, const char *out_path) {
    char rt_dir[512];
    if (!get_runtime_dir(argv0, rt_dir, sizeof(rt_dir))) {
        fprintf(stderr, "beru: cannot find the runtime folder next to the compiler\n");
        return 1;
    }

    char rt_c[560];
    int rn = snprintf(rt_c, sizeof(rt_c), "%s/beru_rt.c", rt_dir);
    if (rn < 0 || (size_t)rn >= sizeof(rt_c)) {
        fprintf(stderr, "beru: runtime path too long\n");
        return 1;
    }

    /* The generated C goes in a folder only this user can open. A quoted
     * #include is looked up next to the file first, so in a shared folder
     * anyone could put their own beru_rt.h there. */
    char tmp_dir[4096];
    if (!make_temp_folder("beru_gen_", tmp_dir, sizeof(tmp_dir))) return 1;
    char tmp_c[sizeof(tmp_dir) + sizeof("/program.c")];
    snprintf(tmp_c, sizeof(tmp_c), "%s/program.c", tmp_dir);
    int fd = open(tmp_c, O_WRONLY | O_CREAT | O_EXCL, 0600);
    if (fd < 0) {
        fprintf(stderr, "beru: cannot create temp file: %s\n", strerror(errno));
        rmdir(tmp_dir);
        return 1;
    }
    FILE *f = fdopen(fd, "wb");
    if (!f) {
        close(fd);
        unlink(tmp_c);
        rmdir(tmp_dir);
        return 1;
    }
    bool ok = emit_c11(prog, f);
    if (fclose(f) != 0 || !ok) {
        unlink(tmp_c);
        rmdir(tmp_dir);
        fprintf(stderr, "beru: failed writing generated C11\n");
        return 1;
    }

    char inc_flag[560];
    int in = snprintf(inc_flag, sizeof(inc_flag), "-I%s", rt_dir);
    if (in < 0 || (size_t)in >= sizeof(inc_flag)) {
        unlink(tmp_c);
        rmdir(tmp_dir);
        fprintf(stderr, "beru: runtime include path too long\n");
        return 1;
    }

    const char *cc = getenv("CC");
    if (!cc || !*cc) cc = "cc";

    /* clang stops at 256 nested brackets; BeRu allows longer chains (parser.c caps).
     * The generated C compares with an extra pair of brackets, which clang warns about,
     * and clang warns about its stack although run_cmd raised the limit. */
    bool clang = compiler_is_clang(cc);
    char *cc_argv[32];
    size_t count = 0;
    cc_argv[count++] = (char *)cc;
    if (clang) {
        cc_argv[count++] = "-fbracket-depth=65536";
        cc_argv[count++] = "-Wno-parentheses-equality";
        cc_argv[count++] = "-Wno-stack-exhausted"; /* run_cmd gives it the stack it needs */
    }
    static char *const flags[] = {
        "-std=c11",
        "-O3",
        "-flto=auto", /* lets the program inline small runtime functions */
        "-pthread",
        "-fstack-protector-strong",
        "-fstack-clash-protection", /* a big frame cannot jump over the guard page */
        "-D_FORTIFY_SOURCE=2",
        "-fPIE",
        "-fwrapv",
        "-Werror=incompatible-pointer-types", /* a wrong type is a compiler bug: never run it */
        "-Werror=int-conversion",
        "-pie",
        "-Wl,-z,relro,-z,now",
        "-Wl,-z,noexecstack",
    };
    for (size_t i = 0; i < sizeof(flags) / sizeof(flags[0]); i++) cc_argv[count++] = flags[i];
    cc_argv[count++] = inc_flag;
    cc_argv[count++] = "-x";
    cc_argv[count++] = "c";
    cc_argv[count++] = tmp_c;
    cc_argv[count++] = "-x";
    cc_argv[count++] = "none";
    cc_argv[count++] = rt_c;
    cc_argv[count++] = "-o";
    cc_argv[count++] = (char *)out_path;
    cc_argv[count] = NULL;
    int rc = run_cmd(cc_argv, cc, true);
    unlink(tmp_c);
    rmdir(tmp_dir);
    return rc;
}

int main(int argc, char **argv) {
    if (argc < 3) {
        usage(stderr);
        return 1;
    }

    const char *cmd = argv[1];
    const char *path = argv[2];
    int expected = strcmp(cmd, "build") == 0 ? 5 : 3;
    if (argc > expected) {
        fprintf(stderr, "beru: unexpected argument '%s'\n", argv[expected]);
        usage(stderr);
        return 1;
    }

    Program *prog = load_and_check(path);
    if (!prog) return 1;

    if (strcmp(cmd, "check") == 0) {
        free_program(prog);
        return 0;
    }

    if (strcmp(cmd, "emit") == 0) {
        bool ok = emit_c11(prog, stdout);
        free_program(prog);
        return ok ? 0 : 1;
    }

    if (strcmp(cmd, "build") == 0) {
        if (argc < 5 || strcmp(argv[3], "-o") != 0) {
            usage(stderr);
            free_program(prog);
            return 1;
        }
        if (output_is_source(path, argv[4])) {
            fprintf(stderr, "beru: output '%s' would overwrite the source file\n", argv[4]);
            free_program(prog);
            return 1;
        }
        int rc = can_start(prog, path) ? build_binary(argv[0], prog, argv[4]) : 1;
        free_program(prog);
        return rc;
    }

    if (strcmp(cmd, "run") == 0) {
        if (!can_start(prog, path)) {
            free_program(prog);
            return 1;
        }
        char tmp_dir[4096];
        if (!make_temp_folder("beru_run_", tmp_dir, sizeof(tmp_dir))) {
            free_program(prog);
            return 1;
        }
        char tmp_bin[sizeof(tmp_dir) + sizeof("/app")];
        snprintf(tmp_bin, sizeof(tmp_bin), "%s/app", tmp_dir);
        int rc = build_binary(argv[0], prog, tmp_bin);
        free_program(prog);
        if (rc != 0) {
            unlink(tmp_bin);
            rmdir(tmp_dir);
            return rc;
        }
        char *const run_argv[] = {tmp_bin, NULL};
        rc = run_cmd(run_argv, path, false);
        unlink(tmp_bin);
        rmdir(tmp_dir);
        return rc;
    }

    usage(stderr);
    free_program(prog);
    return 1;
}
