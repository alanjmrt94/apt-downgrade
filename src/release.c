#include "release.h"

#include "apt_util.h"
#include "mode_msgs.h"

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#ifndef APT_DOWNGRADE_VERSION
#define APT_DOWNGRADE_VERSION "dev"
#endif

typedef struct {
    char path[PATH_MAX];
    int is_ubuntu;
    int commented;
} SourceFile;

typedef struct {
    char name[256];
    char action[32]; /* pin | remove | blocked */
    char detail[256];
} PlanItem;

static const char *sources_root(void) {
    const char *p = apt_util_env_hook("APT_DOWNGRADE_SOURCES_DIR");
    if (p && p[0] != '\0') {
        return p;
    }
    return "/etc/apt";
}

static const char *os_release_path(void) {
    const char *p = apt_util_env_hook("APT_DOWNGRADE_OS_RELEASE");
    if (p && p[0] != '\0') {
        return p;
    }
    return "/etc/os-release";
}

static int ends_with(const char *s, const char *suf) {
    size_t ls = strlen(s);
    size_t lf = strlen(suf);
    return ls >= lf && strcmp(s + ls - lf, suf) == 0;
}

/* Une dir/nombre; 0 si entra, -1 si se truncaría. */
static int join_path(char *out, size_t out_len, const char *dir,
                     const char *name) {
    int n;

    if (!out || out_len == 0 || !dir || !name) {
        return -1;
    }
    n = snprintf(out, out_len, "%s/%s", dir, name);
    if (n < 0 || (size_t)n >= out_len) {
        out[0] = '\0';
        return -1;
    }
    return 0;
}

static char g_probe_root[PATH_MAX];
static int g_probe_active = 0;

static int copy_file(const char *src, const char *dst) {
    FILE *in = fopen(src, "r");
    FILE *out;
    char buf[4096];
    size_t n;
    if (!in) {
        return -1;
    }
    out = fopen(dst, "w");
    if (!out) {
        fclose(in);
        return -1;
    }
    while ((n = fread(buf, 1, sizeof(buf), in)) > 0) {
        if (fwrite(buf, 1, n, out) != n) {
            fclose(in);
            fclose(out);
            return -1;
        }
    }
    fclose(in);
    fclose(out);
    return 0;
}

/* Si os-release es symlink, escribe/restaura el destino y deja el enlace. */
static int os_release_write_path(const char *os_path, char *out, size_t out_len) {
    struct stat st;
    if (lstat(os_path, &st) == 0 && S_ISLNK(st.st_mode)) {
        char resolved[PATH_MAX];
        if (!realpath(os_path, resolved)) {
            return -1;
        }
        if (strlen(resolved) >= out_len) {
            return -1;
        }
        snprintf(out, out_len, "%s", resolved);
        return 0;
    }
    if (strlen(os_path) >= out_len) {
        return -1;
    }
    snprintf(out, out_len, "%s", os_path);
    return 0;
}

static int remove_tree(const char *path) {
    struct stat st;
    DIR *dir;
    struct dirent *ent;
    if (lstat(path, &st) != 0) {
        return 0;
    }
    if (!S_ISDIR(st.st_mode)) {
        return unlink(path);
    }
    dir = opendir(path);
    if (!dir) {
        return -1;
    }
    while ((ent = readdir(dir)) != NULL) {
        char child[PATH_MAX];
        if (strcmp(ent->d_name, ".") == 0 || strcmp(ent->d_name, "..") == 0) {
            continue;
        }
        if (snprintf(child, sizeof(child), "%s/%s", path, ent->d_name) >=
            (int)sizeof(child)) {
            closedir(dir);
            return -1;
        }
        if (remove_tree(child) != 0) {
            closedir(dir);
            return -1;
        }
    }
    closedir(dir);
    return rmdir(path);
}

static void cleanup_target_probe(void) {
    if (!g_probe_active) {
        return;
    }
    if (strstr(g_probe_root, "apt-downgrade-probe-") != NULL) {
        remove_tree(g_probe_root);
    }
    g_probe_root[0] = '\0';
    g_probe_active = 0;
}

static int pkg_name_safe(const char *name) {
    return apt_util_pkg_name_ok(name);
}

static int repo_has_suite(const char *repo, const char *codename) {
    size_t n = strlen(codename);
    const char *p = repo;
    while ((p = strstr(p, codename)) != NULL) {
        char before = (p == repo) ? ' ' : p[-1];
        char after = p[n];
        int before_ok = (before == ' ' || before == '/' || before == ':' ||
                         before == '\t');
        int after_ok = (after == '/' || after == '-' || after == ' ' ||
                        after == '\0' || after == '\n');
        if (before_ok && after_ok) {
            return 1;
        }
        p += n;
    }
    return 0;
}

/* Lists apt aisladas de la serie destino; las claves del host se conservan. */
static int prepare_target_probe(const char *codename) {
    const char *tmp = getenv("TMPDIR");
    char tmpl[PATH_MAX];
    FILE *fp;
    char path[PATH_MAX + 64];
    int n;

    if (!tmp || tmp[0] == '\0') {
        tmp = "/tmp";
    }
    if (strchr(tmp, '\'') || strchr(tmp, ' ')) {
        return -1;
    }
    if (snprintf(tmpl, sizeof(tmpl), "%s/apt-downgrade-probe-XXXXXX", tmp) >=
        (int)sizeof(tmpl)) {
        return -1;
    }
    if (!mkdtemp(tmpl)) {
        return -1;
    }
    if (strlen(tmpl) + 32 >= PATH_MAX) {
        rmdir(tmpl);
        return -1;
    }
    snprintf(g_probe_root, sizeof(g_probe_root), "%s", tmpl);
    g_probe_active = 1;

    n = snprintf(path, sizeof(path), "%s/lists", g_probe_root);
    if (n < 0 || n >= (int)sizeof(path) || mkdir(path, 0755) != 0) {
        cleanup_target_probe();
        return -1;
    }
    n = snprintf(path, sizeof(path), "%s/lists/partial", g_probe_root);
    if (n < 0 || n >= (int)sizeof(path) || mkdir(path, 0755) != 0) {
        cleanup_target_probe();
        return -1;
    }
    n = snprintf(path, sizeof(path), "%s/sourceparts", g_probe_root);
    if (n < 0 || n >= (int)sizeof(path) || mkdir(path, 0755) != 0) {
        cleanup_target_probe();
        return -1;
    }
    n = snprintf(path, sizeof(path), "%s/cache", g_probe_root);
    if (n < 0 || n >= (int)sizeof(path) || mkdir(path, 0755) != 0) {
        cleanup_target_probe();
        return -1;
    }
    n = snprintf(path, sizeof(path), "%s/cache/archives", g_probe_root);
    if (n > 0 && n < (int)sizeof(path)) {
        mkdir(path, 0755);
    }
    n = snprintf(path, sizeof(path), "%s/cache/archives/partial", g_probe_root);
    if (n > 0 && n < (int)sizeof(path)) {
        mkdir(path, 0755);
    }

    n = snprintf(path, sizeof(path), "%s/sources.list", g_probe_root);
    if (n < 0 || n >= (int)sizeof(path)) {
        cleanup_target_probe();
        return -1;
    }
    fp = fopen(path, "w");
    if (!fp) {
        cleanup_target_probe();
        return -1;
    }
    {
        const char *host = apt_util_ubuntu_archive_host();
        const char *sec =
            (strcmp(host, "ports.ubuntu.com") == 0) ? "ports.ubuntu.com"
                                                    : "security.ubuntu.com";
        fprintf(fp,
                "deb https://%s/ubuntu %s main restricted universe "
                "multiverse\n"
                "deb https://%s/ubuntu %s-updates main restricted "
                "universe multiverse\n"
                "deb https://%s/ubuntu %s-security main restricted "
                "universe multiverse\n",
                host, codename, host, codename, sec, codename);
    }
    fclose(fp);

    {
        char opt_list[PATH_MAX + 48];
        char opt_parts[PATH_MAX + 48];
        char opt_state[PATH_MAX + 48];
        char opt_cache[PATH_MAX + 32];
        char *argv[] = {"apt-get",
                        "-o",
                        opt_list,
                        "-o",
                        opt_parts,
                        "-o",
                        opt_state,
                        "-o",
                        opt_cache,
                        "update",
                        NULL};
        snprintf(opt_list, sizeof(opt_list), "Dir::Etc::sourcelist=%s/sources.list",
                 g_probe_root);
        snprintf(opt_parts, sizeof(opt_parts),
                 "Dir::Etc::sourceparts=%s/sourceparts", g_probe_root);
        snprintf(opt_state, sizeof(opt_state), "Dir::State::lists=%s/lists",
                 g_probe_root);
        snprintf(opt_cache, sizeof(opt_cache), "Dir::Cache=%s/cache",
                 g_probe_root);
        if (apt_util_spawn(argv, APT_UTIL_SPAWN_NULL_STDOUT |
                                     APT_UTIL_SPAWN_NULL_STDERR,
                           NULL) != 0) {
            cleanup_target_probe();
            return -1;
        }
    }
    return 0;
}

static int classify_source_file(const char *path, int *is_ubuntu_out) {
    FILE *fp = fopen(path, "r");
    if (!fp) {
        return 0;
    }
    int is_ubuntu = 0;
    int any_active = 0;
    char line[1024];
    while (fgets(line, sizeof(line), fp)) {
        char *p = line;
        while (*p == ' ' || *p == '\t') {
            p++;
        }
        if (*p == '#' || *p == '\0' || *p == '\n') {
            continue;
        }
        if (strncmp(p, "Enabled:", 8) == 0) {
            char *v = p + 8;
            while (*v == ' ') {
                v++;
            }
            if (strncasecmp(v, "no", 2) == 0) {
                continue;
            }
        }
        any_active = 1;
        if (apt_util_source_is_ubuntu(p) || strstr(p, "ubuntu.com")) {
            is_ubuntu = 1;
        }
    }
    fclose(fp);
    *is_ubuntu_out = is_ubuntu;
    return any_active;
}

static int collect_sources(SourceFile **out, size_t *count) {
    *out = NULL;
    *count = 0;
    char base[512];
    snprintf(base, sizeof(base), "%s", sources_root());

    char list_path[576];
    snprintf(list_path, sizeof(list_path), "%s/sources.list", base);

    size_t cap = 0;
    SourceFile *files = NULL;

    int is_ubuntu = 0;
    if (classify_source_file(list_path, &is_ubuntu)) {
        files = realloc(files, sizeof(SourceFile));
        if (!files) {
            return -1;
        }
        snprintf(files[0].path, sizeof(files[0].path), "%s", list_path);
        files[0].is_ubuntu = is_ubuntu;
        files[0].commented = 0;
        *count = 1;
        cap = 1;
    }

    char parts[576];
    snprintf(parts, sizeof(parts), "%s/sources.list.d", base);
    DIR *dir = opendir(parts);
    if (dir) {
        struct dirent *ent;
        while ((ent = readdir(dir)) != NULL) {
            if (ent->d_name[0] == '.') {
                continue;
            }
            if (!(ends_with(ent->d_name, ".list") ||
                  ends_with(ent->d_name, ".sources"))) {
                continue;
            }
            char path[PATH_MAX];
            if (join_path(path, sizeof(path), parts, ent->d_name) != 0) {
                continue;
            }
            int file_ubuntu = 0;
            if (!classify_source_file(path, &file_ubuntu)) {
                continue;
            }
            if (*count == cap) {
                cap = cap ? cap * 2 : 8;
                SourceFile *tmp = realloc(files, cap * sizeof(SourceFile));
                if (!tmp) {
                    free(files);
                    closedir(dir);
                    return -1;
                }
                files = tmp;
            }
            snprintf(files[*count].path, sizeof(files[*count].path), "%s", path);
            files[*count].is_ubuntu = file_ubuntu;
            files[*count].commented = 0;
            (*count)++;
        }
        closedir(dir);
    }

    *out = files;
    return 0;
}

static int comment_source_file(const char *path) {
    char bak[PATH_MAX + 32];
    char tmp[PATH_MAX + 32];
    FILE *in;
    FILE *out;
    char line[1024];
    snprintf(bak, sizeof(bak), "%s.apt-downgrade.bak", path);
    snprintf(tmp, sizeof(tmp), "%s.apt-downgrade.tmp", path);
    if (copy_file(path, bak) != 0) {
        return -1;
    }
    in = fopen(path, "r");
    out = fopen(tmp, "w");
    if (!in || !out) {
        if (in) {
            fclose(in);
        }
        if (out) {
            fclose(out);
        }
        unlink(tmp);
        return -1;
    }
    while (fgets(line, sizeof(line), in)) {
        if (ends_with(path, ".sources")) {
            if (strncmp(line, "Enabled:", 8) == 0) {
                fputs("Enabled: no\n", out);
                continue;
            }
        }
        if (line[0] != '#') {
            fputc('#', out);
        }
        fputs(line, out);
    }
    fclose(in);
    if (fclose(out) != 0 || rename(tmp, path) != 0) {
        unlink(tmp);
        return -1;
    }
    return 0;
}

static int restore_sources(const ModeMessages *mm) {
    char base[512];
    snprintf(base, sizeof(base), "%s", sources_root());
    int restored = 0;

    /* Walk sources.list.d and base for *.apt-downgrade.bak */
    const char *dirs[] = {base, NULL, NULL};
    char parts[576];
    snprintf(parts, sizeof(parts), "%s/sources.list.d", base);
    dirs[1] = parts;

    for (int d = 0; d < 2; ++d) {
        DIR *dir = opendir(dirs[d]);
        if (!dir) {
            continue;
        }
        struct dirent *ent;
        while ((ent = readdir(dir)) != NULL) {
            if (!ends_with(ent->d_name, ".apt-downgrade.bak")) {
                continue;
            }
            char bak[PATH_MAX];
            char orig[PATH_MAX];
            if (join_path(bak, sizeof(bak), dirs[d], ent->d_name) != 0) {
                continue;
            }
            size_t bl = strlen(bak);
            size_t suf = strlen(".apt-downgrade.bak");
            if (bl <= suf) {
                continue;
            }
            memcpy(orig, bak, bl - suf);
            orig[bl - suf] = '\0';
            /* rename pisa el original; no hacer unlink antes */
            if (rename(bak, orig) == 0) {
                restored++;
            }
        }
        closedir(dir);
    }

    /* Also bak next to sources.list */
    char list_bak[600];
    snprintf(list_bak, sizeof(list_bak), "%s/sources.list.apt-downgrade.bak", base);
    char list_orig[576];
    snprintf(list_orig, sizeof(list_orig), "%s/sources.list", base);
    if (access(list_bak, F_OK) == 0) {
        if (rename(list_bak, list_orig) == 0) {
            restored++;
        }
    }

    /* Restaurar identidad si el apply la reescribió.
     * Si /etc/os-release es symlink, se restaura el destino y se deja el enlace. */
    {
        const char *os_path = os_release_path();
        char bak[640];
        char target[PATH_MAX];
        snprintf(bak, sizeof(bak), "%s.apt-downgrade.bak", os_path);
        if (access(bak, F_OK) == 0) {
            if (os_release_write_path(os_path, target, sizeof(target)) == 0 &&
                copy_file(bak, target) == 0) {
                unlink(bak);
                restored++;
            }
        }
    }

    /* Remove temporary apt-downgrade-* sources and pins */
    DIR *d = opendir(parts);
    if (d) {
        struct dirent *ent;
        while ((ent = readdir(d)) != NULL) {
            if (strncmp(ent->d_name, "apt-downgrade-", 14) == 0) {
                char path[PATH_MAX];
                if (join_path(path, sizeof(path), parts, ent->d_name) != 0) {
                    continue;
                }
                if (unlink(path) == 0) {
                    restored++;
                }
            }
        }
        closedir(d);
    }
    char pref[576];
    snprintf(pref, sizeof(pref), "%s/preferences.d", base);
    d = opendir(pref);
    if (d) {
        struct dirent *ent;
        while ((ent = readdir(d)) != NULL) {
            if (strncmp(ent->d_name, "apt-downgrade-", 14) == 0) {
                char path[PATH_MAX];
                if (join_path(path, sizeof(path), pref, ent->d_name) != 0) {
                    continue;
                }
                if (unlink(path) == 0) {
                    restored++;
                }
            }
        }
        closedir(d);
    }

    if (restored > 0) {
        printf("%s", mm->release_restored);
        return EXIT_SUCCESS;
    }
    fprintf(stderr, "%s", mm->release_partial_state);
    return EXIT_FAILURE;
}

static int write_target_source(const char *codename, char *out_path,
                               size_t out_len) {
    const char *root = sources_root();
    snprintf(out_path, out_len, "%s/sources.list.d/apt-downgrade-%s.list", root,
             codename);
    FILE *fp = fopen(out_path, "w");
    const char *host = apt_util_ubuntu_archive_host();
    const char *sec =
        (strcmp(host, "ports.ubuntu.com") == 0) ? "ports.ubuntu.com"
                                                : "security.ubuntu.com";
    if (!fp) {
        /* dry-run may not be writable; return path anyway for plan text */
        return -1;
    }
    fprintf(fp,
            "deb https://%s/ubuntu %s main restricted universe "
            "multiverse\n"
            "deb https://%s/ubuntu %s-updates main restricted "
            "universe multiverse\n"
            "deb https://%s/ubuntu %s-security main restricted "
            "universe multiverse\n",
            host, codename, host, codename, sec, codename);
    fclose(fp);
    return 0;
}

static int write_pin(const char *codename, char *out_path, size_t out_len) {
    const char *root = sources_root();
    char pref[576];
    snprintf(pref, sizeof(pref), "%s/preferences.d", root);
    mkdir(pref, 0755);
    snprintf(out_path, out_len, "%s/apt-downgrade-%s", pref, codename);
    FILE *fp = fopen(out_path, "w");
    if (!fp) {
        return -1;
    }
    fprintf(fp,
            "Package: *\n"
            "Pin: release n=%s*\n"
            "Pin-Priority: 1001\n",
            codename);
    fclose(fp);
    return 0;
}

/* Probe target suite via isolated madison lists; fixture via env. */
static int target_has_package(const char *name, const char *codename,
                              char *ver_out, size_t ver_len) {
    const char *probe = apt_util_env_hook("APT_DOWNGRADE_RELEASE_PROBE_CMD");
    char *out = NULL;
    int st;
    if (!pkg_name_safe(name)) {
        return 0;
    }
    if (probe && probe[0] != '\0') {
        setenv("PACKAGE", name, 1);
        setenv("TARGET_SUITE", codename, 1);
        st = apt_util_run_capture_timeout(probe, &out);
    } else {
        char opt_list[PATH_MAX + 48];
        char opt_parts[PATH_MAX + 48];
        char opt_state[PATH_MAX + 48];
        char opt_cache[PATH_MAX + 32];
        char *argv[] = {"apt-cache",
                        "-o",
                        opt_list,
                        "-o",
                        opt_parts,
                        "-o",
                        opt_state,
                        "-o",
                        opt_cache,
                        "madison",
                        (char *)name,
                        NULL};
        if (!g_probe_active) {
            return 0;
        }
        snprintf(opt_list, sizeof(opt_list), "Dir::Etc::sourcelist=%s/sources.list",
                 g_probe_root);
        snprintf(opt_parts, sizeof(opt_parts),
                 "Dir::Etc::sourceparts=%s/sourceparts", g_probe_root);
        snprintf(opt_state, sizeof(opt_state), "Dir::State::lists=%s/lists",
                 g_probe_root);
        snprintf(opt_cache, sizeof(opt_cache), "Dir::Cache=%s/cache",
                 g_probe_root);
        st = apt_util_spawn_timeout(
            argv, APT_UTIL_SPAWN_CAPTURE | APT_UTIL_SPAWN_NULL_STDERR, &out);
        if (st != -1 && WIFEXITED(st)) {
            st = WEXITSTATUS(st);
        } else {
            st = -1;
        }
    }
    if (st < 0 || !out) {
        free(out);
        return 0;
    }

    /* Lines: pkg | version | repo — suite token in repo field */
    char *line = out;
    int found = 0;
    while (line && *line) {
        char *nl = strchr(line, '\n');
        if (nl) {
            *nl = '\0';
        }
        if (repo_has_suite(line, codename)) {
            /* version between first and second | */
            char *p1 = strchr(line, '|');
            if (p1) {
                p1++;
                while (*p1 == ' ') {
                    p1++;
                }
                char *p2 = strchr(p1, '|');
                if (p2) {
                    while (p2 > p1 && p2[-1] == ' ') {
                        p2--;
                    }
                    size_t n = (size_t)(p2 - p1);
                    if (n >= ver_len) {
                        n = ver_len - 1;
                    }
                    memcpy(ver_out, p1, n);
                    ver_out[n] = '\0';
                    found = 1;
                    break;
                }
            }
        }
        if (!nl) {
            break;
        }
        line = nl + 1;
    }
    free(out);
    return found;
}

static int write_plan_path_ok(const char *path) {
    char cwd[PATH_MAX];
    size_t n;
    if (!path || path[0] == '\0' || strstr(path, "..") != NULL) {
        return 0;
    }
    if (geteuid() == 0 && path[0] == '/') {
        if (!getcwd(cwd, sizeof(cwd))) {
            return 0;
        }
        n = strlen(cwd);
        if (strncmp(path, cwd, n) != 0 || (path[n] != '/' && path[n] != '\0')) {
            return 0;
        }
    }
    return 1;
}

static int write_plan_file(const char *path, const char *from, const char *to,
                           SourceFile *sources, size_t n_src, PlanItem *items,
                           size_t n_items) {
    FILE *fp = fopen(path, "w");
    if (!fp) {
        return -1;
    }
    fprintf(fp, "#!/bin/sh\n# apt-downgrade release plan %s -> %s\nset -e\n",
            from, to);
    fprintf(fp, "# Comment current Ubuntu and third-party sources:\n");
    for (size_t i = 0; i < n_src; ++i) {
        fprintf(fp, "#   %s\n", sources[i].path);
    }
    fprintf(fp, "# Keep target suite sources/pin; rewrite os-release after dist-upgrade.\n");
    fprintf(fp, "apt-get -y dist-upgrade --allow-downgrades\n");
    fprintf(fp, "# Pins / removes:\n");
    for (size_t i = 0; i < n_items; ++i) {
        if (strcmp(items[i].action, "pin") == 0) {
            if (!apt_util_pkg_name_ok(items[i].name) ||
                !apt_util_pkg_ver_ok(items[i].detail)) {
                continue;
            }
            fprintf(fp, "apt-get install --allow-downgrades -y %s=%s\n",
                    items[i].name, items[i].detail);
        } else if (strcmp(items[i].action, "remove") == 0) {
            if (!apt_util_pkg_name_ok(items[i].name)) {
                continue;
            }
            fprintf(fp, "apt-get remove -y %s\n", items[i].name);
        } else {
            fprintf(fp, "# blocked essential: %s\n", items[i].name);
        }
    }
    fclose(fp);
    return 0;
}

int cmd_release(int argc, char **argv, Lang lang, const Messages *msg) {
    const ModeMessages *mm = mode_msgs(lang);
    int dry_run = 1; /* default */
    int json_out = 0;
    int assume_yes = 0;
    int understand = 0;
    int allow_essential = 0;
    int list_targets = 0;
    int restore = 0;
    int apply_requested = 0;
    int dry_run_flag = 0;
    const char *to = NULL;
    const char *write_plan = NULL;
    char **include = NULL;
    char **exclude = NULL;
    size_t n_inc = 0, n_exc = 0, cap_inc = 0, cap_exc = 0;

    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--help") == 0 || strcmp(argv[i], "-h") == 0) {
            printf("apt-downgrade %s — release (EXPERIMENTAL)\n",
                   APT_DOWNGRADE_VERSION);
            printf("%s\n", mm->modes_release);
            printf("%s", mm->release_warn);
            printf("%s\n", msg->options_header);
            printf("%s\n", mm->opt_to);
            printf("%s\n", mm->opt_list_targets);
            printf("%s\n", msg->opt_dry_run);
            printf("%s\n", msg->opt_json);
            printf("%s\n", msg->opt_yes);
            printf("  %s\n", mm->opt_understand);
            printf("%s\n", mm->opt_allow_essential);
            printf("%s\n", mm->opt_restore_sources);
            printf("%s\n", mm->opt_write_plan);
            printf("%s\n", mm->opt_include);
            printf("%s\n", mm->opt_exclude);
            printf("%s\n", msg->opt_help);
            free(include);
            free(exclude);
            return EXIT_SUCCESS;
        } else if (strcmp(argv[i], "--dry-run") == 0) {
            dry_run_flag = 1;
            dry_run = 1;
        } else if (strcmp(argv[i], "--apply") == 0) {
            apply_requested = 1;
        } else if (strcmp(argv[i], "--json") == 0) {
            json_out = 1;
            dry_run_flag = 1;
            dry_run = 1;
        } else if (strcmp(argv[i], "--yes") == 0 || strcmp(argv[i], "-y") == 0) {
            assume_yes = 1;
        } else if (strcmp(argv[i], "--i-understand-this-can-break-ubuntu") == 0) {
            understand = 1;
        } else if (strcmp(argv[i], "--allow-essential-changes") == 0) {
            allow_essential = 1;
        } else if (strcmp(argv[i], "--list-targets") == 0) {
            list_targets = 1;
        } else if (strcmp(argv[i], "--restore-sources") == 0) {
            restore = 1;
        } else if (strcmp(argv[i], "--to") == 0 && i + 1 < argc) {
            to = argv[++i];
        } else if (strcmp(argv[i], "--write-plan") == 0 && i + 1 < argc) {
            write_plan = argv[++i];
        } else if ((strcmp(argv[i], "--include") == 0 ||
                    strcmp(argv[i], "--package") == 0) &&
                   i + 1 < argc) {
            if (n_inc == cap_inc) {
                char **tmp;
                cap_inc = cap_inc ? cap_inc * 2 : 8;
                tmp = realloc(include, cap_inc * sizeof(char *));
                if (!tmp) {
                    fprintf(stderr, "%s", msg->err_oom);
                    free(include);
                    free(exclude);
                    return EXIT_FAILURE;
                }
                include = tmp;
            }
            include[n_inc++] = argv[++i];
        } else if (strcmp(argv[i], "--exclude") == 0 && i + 1 < argc) {
            if (n_exc == cap_exc) {
                char **tmp;
                cap_exc = cap_exc ? cap_exc * 2 : 8;
                tmp = realloc(exclude, cap_exc * sizeof(char *));
                if (!tmp) {
                    fprintf(stderr, "%s", msg->err_oom);
                    free(include);
                    free(exclude);
                    return EXIT_FAILURE;
                }
                exclude = tmp;
            }
            exclude[n_exc++] = argv[++i];
        } else {
            fprintf(stderr, "%s", mm->err_unknown_cmd);
            free(include);
            free(exclude);
            return EXIT_FAILURE;
        }
    }

    if (restore) {
        const char *fixture_sources = apt_util_env_hook("APT_DOWNGRADE_SOURCES_DIR");
        int rc;
        if (!understand) {
            fprintf(stderr, "%s", mm->release_need_flag);
            free(include);
            free(exclude);
            return EXIT_FAILURE;
        }
        if (!apt_util_is_root() &&
            !(fixture_sources && fixture_sources[0] != '\0')) {
            fprintf(stderr, "%s", msg->err_root);
            free(include);
            free(exclude);
            return EXIT_FAILURE;
        }
        if (!assume_yes) {
            printf("%s", msg->confirm_prompt);
            fflush(stdout);
            char response[64];
            if (!fgets(response, sizeof(response), stdin)) {
                fprintf(stderr, "%s", msg->err_read_answer);
                free(include);
                free(exclude);
                return EXIT_FAILURE;
            }
            if (!i18n_is_affirmative(lang, (unsigned char)response[0])) {
                printf("%s", msg->cancelled);
                free(include);
                free(exclude);
                return EXIT_SUCCESS;
            }
        }
        rc = restore_sources(mm);
        free(include);
        free(exclude);
        return rc;
    }

    /* --dry-run gana siempre, aunque --apply aparezca después. */
    if (apply_requested && !dry_run_flag) {
        dry_run = 0;
    } else {
        dry_run = 1;
        apply_requested = 0;
    }

    char current[64];
    if (apt_util_read_os_codename(current, sizeof(current)) != 0) {
        fprintf(stderr, "%s", mm->err_os_release);
        free(include);
        free(exclude);
        return EXIT_FAILURE;
    }

    int cur_idx = apt_util_series_index(current);
    if (cur_idx < 0) {
        fprintf(stderr, mm->err_codename, current);
        free(include);
        free(exclude);
        return EXIT_FAILURE;
    }

    if (list_targets) {
        printf(mm->release_targets, current);
        for (int i = 0; i < cur_idx; ++i) {
            printf("  - %s\n", apt_util_series_name(i));
        }
        free(include);
        free(exclude);
        return EXIT_SUCCESS;
    }

    if (!to) {
        fprintf(stderr, "%s\n", mm->opt_to);
        free(include);
        free(exclude);
        return EXIT_FAILURE;
    }

    int to_idx = apt_util_series_index(to);
    if (to_idx < 0) {
        fprintf(stderr, mm->err_codename, to);
        free(include);
        free(exclude);
        return EXIT_FAILURE;
    }
    if (to_idx >= cur_idx) {
        fprintf(stderr, mm->err_not_older, to, current);
        free(include);
        free(exclude);
        return EXIT_FAILURE;
    }

    if (!json_out) {
        printf("%s", mm->release_warn);
        printf(mm->release_header, current, to);
    }

    SourceFile *sources = NULL;
    size_t n_src = 0;
    if (collect_sources(&sources, &n_src) != 0) {
        fprintf(stderr, "%s", msg->err_oom);
        free(include);
        free(exclude);
        return EXIT_FAILURE;
    }

    const char *list_cmd = apt_util_env_hook("APT_DOWNGRADE_LIST_CMD");

    AptPackage *installed = NULL;
    size_t n_inst = 0;
    if (apt_util_load_installed(list_cmd, NULL, &installed, &n_inst) != 0) {
        fprintf(stderr, "%s", msg->err_list_open);
        free(sources);
        free(include);
        free(exclude);
        return EXIT_FAILURE;
    }

    {
        const char *probe = apt_util_env_hook("APT_DOWNGRADE_RELEASE_PROBE_CMD");
        if (!probe || probe[0] == '\0') {
            if (prepare_target_probe(to) != 0) {
                fprintf(stderr, "%s", mm->release_probe_empty);
                free(installed);
                free(sources);
                free(include);
                free(exclude);
                return EXIT_FAILURE;
            }
        }
    }

    PlanItem *items = NULL;
    size_t n_items = 0;
    size_t cap_items = 0;

    for (size_t i = 0; i < n_inst; ++i) {
        apt_util_progress(i + 1, n_inst, mm->progress_label);
        if (!apt_util_name_allowed(include, n_inc, exclude, n_exc,
                                   installed[i].name)) {
            continue;
        }
        char ver[256];
        int has = target_has_package(installed[i].name, to, ver, sizeof(ver));
        if (n_items == cap_items) {
            cap_items = cap_items ? cap_items * 2 : 32;
            PlanItem *tmp = realloc(items, cap_items * sizeof(PlanItem));
            if (!tmp) {
                fprintf(stderr, "%s", msg->err_oom);
                cleanup_target_probe();
                free(items);
                free(installed);
                free(sources);
                free(include);
                free(exclude);
                return EXIT_FAILURE;
            }
            items = tmp;
        }
        strncpy(items[n_items].name, installed[i].name,
                sizeof(items[n_items].name) - 1);
        items[n_items].name[sizeof(items[n_items].name) - 1] = '\0';
        if (has) {
            strncpy(items[n_items].action, "pin",
                    sizeof(items[n_items].action) - 1);
            strncpy(items[n_items].detail, ver,
                    sizeof(items[n_items].detail) - 1);
            items[n_items].detail[sizeof(items[n_items].detail) - 1] = '\0';
        } else if (apt_util_is_essential_name(installed[i].name) &&
                   !allow_essential) {
            strncpy(items[n_items].action, "blocked",
                    sizeof(items[n_items].action) - 1);
            items[n_items].detail[0] = '\0';
        } else {
            strncpy(items[n_items].action, "remove",
                    sizeof(items[n_items].action) - 1);
            items[n_items].detail[0] = '\0';
        }
        n_items++;
    }
    cleanup_target_probe();

    if (json_out) {
        printf("{\n  \"schema_version\": 1,\n  \"mode\": \"release\",\n");
        printf("  \"version\": \"%s\",\n", APT_DOWNGRADE_VERSION);
        printf("  \"from\": ");
        apt_util_json_escape_print(stdout, current);
        printf(",\n  \"to\": ");
        apt_util_json_escape_print(stdout, to);
        printf(",\n  \"third_party_sources\": [\n");
        int first = 1;
        for (size_t i = 0; i < n_src; ++i) {
            if (sources[i].is_ubuntu) {
                continue;
            }
            if (!first) {
                printf(",\n");
            }
            first = 0;
            printf("    ");
            apt_util_json_escape_print(stdout, sources[i].path);
        }
        printf("\n  ],\n  \"packages\": [\n");
        for (size_t i = 0; i < n_items; ++i) {
            printf("    {\"name\": ");
            apt_util_json_escape_print(stdout, items[i].name);
            printf(", \"action\": ");
            apt_util_json_escape_print(stdout, items[i].action);
            if (items[i].detail[0]) {
                printf(", \"version\": ");
                apt_util_json_escape_print(stdout, items[i].detail);
            }
            printf("}%s\n", (i + 1 < n_items) ? "," : "");
        }
        printf("  ]\n}\n");
        free(items);
        free(installed);
        free(sources);
        free(include);
        free(exclude);
        return EXIT_SUCCESS;
    }

    printf("%s", mm->release_comment);
    int any_tp = 0;
    for (size_t i = 0; i < n_src; ++i) {
        if (!sources[i].is_ubuntu) {
            printf("  - %s\n", sources[i].path);
            any_tp = 1;
        }
    }
    if (!any_tp) {
        printf("  (none)\n");
    }

    printf("%s", mm->release_pin);
    int any_pin = 0;
    for (size_t i = 0; i < n_items; ++i) {
        if (strcmp(items[i].action, "pin") == 0) {
            printf("  - %s=%s\n", items[i].name, items[i].detail);
            any_pin = 1;
        }
    }
    if (!any_pin) {
        printf("%s", mm->release_probe_empty);
        if (!dry_run || apply_requested) {
            fprintf(stderr, "%s", mm->release_probe_empty);
            free(items);
            free(installed);
            free(sources);
            free(include);
            free(exclude);
            return EXIT_FAILURE;
        }
    }

    printf("%s", mm->release_remove);
    for (size_t i = 0; i < n_items; ++i) {
        if (strcmp(items[i].action, "remove") == 0) {
            printf("  - %s\n", items[i].name);
        } else if (strcmp(items[i].action, "blocked") == 0) {
            printf(mm->release_blocked, items[i].name);
        }
    }

    printf(mm->release_identity, to,
           apt_util_series_version_id(to) ? apt_util_series_version_id(to) : to);

    if (write_plan) {
        if (!write_plan_path_ok(write_plan) ||
            write_plan_file(write_plan, current, to, sources, n_src, items,
                            n_items) != 0) {
            fprintf(stderr, "%s", mm->err_write_plan);
            if (!dry_run || apply_requested) {
                free(items);
                free(installed);
                free(sources);
                free(include);
                free(exclude);
                return EXIT_FAILURE;
            }
        } else {
            printf(mm->plan_written, write_plan);
        }
    }

    if (dry_run) {
        printf("%s", msg->dry_run_done);
        free(items);
        free(installed);
        free(sources);
        free(include);
        free(exclude);
        return EXIT_SUCCESS;
    }

    if (!understand) {
        fprintf(stderr, "%s", mm->release_need_flag);
        free(items);
        free(installed);
        free(sources);
        free(include);
        free(exclude);
        return EXIT_FAILURE;
    }

    if (!apt_util_is_root()) {
        fprintf(stderr, "%s", msg->err_root);
        free(items);
        free(installed);
        free(sources);
        free(include);
        free(exclude);
        return EXIT_FAILURE;
    }

    if (!apt_util_mirror_ok(to)) {
        fprintf(stderr, mm->release_mirror_fail, to);
        free(items);
        free(installed);
        free(sources);
        free(include);
        free(exclude);
        return EXIT_FAILURE;
    }

    if (!assume_yes) {
        printf("%s", msg->confirm_prompt);
        fflush(stdout);
        char response[64];
        if (!fgets(response, sizeof(response), stdin)) {
            fprintf(stderr, "%s", msg->err_read_answer);
            free(items);
            free(installed);
            free(sources);
            free(include);
            free(exclude);
            return EXIT_FAILURE;
        }
        if (!i18n_is_affirmative(lang, (unsigned char)response[0])) {
            printf("%s", msg->cancelled);
            free(items);
            free(installed);
            free(sources);
            free(include);
            free(exclude);
            return EXIT_SUCCESS;
        }
    }

    int apply_failed = 0;

    /* Apply: comentar sources actuales (Ubuntu + terceros), sources/pin
     * persistentes de la serie destino, dist-upgrade e identidad. */
    for (size_t i = 0; i < n_src; ++i) {
        if (comment_source_file(sources[i].path) != 0) {
            fprintf(stderr, mm->err_comment_source, sources[i].path);
            printf("%s", mm->release_partial_state);
            free(items);
            free(installed);
            free(sources);
            free(include);
            free(exclude);
            return EXIT_FAILURE;
        }
        apt_util_log_apply(sources[i].path);
    }

    char src_path[PATH_MAX];
    char pin_path[PATH_MAX];
    if (write_target_source(to, src_path, sizeof(src_path)) != 0 ||
        write_pin(to, pin_path, sizeof(pin_path)) != 0) {
        fprintf(stderr, "%s", msg->err_exec);
        restore_sources(mm);
        printf("%s", mm->release_partial_state);
        free(items);
        free(installed);
        free(sources);
        free(include);
        free(exclude);
        return EXIT_FAILURE;
    }

    {
        char *argv[] = {"apt-get", "update", NULL};
        if (apt_util_spawn(argv, 0, NULL) != 0) {
            fprintf(stderr, "%s", msg->err_exec);
            restore_sources(mm);
            apply_failed = 1;
        }
    }

    /* Simulate real pin/remove plan before mutating packages */
    if (!apply_failed) {
    printf("%s", mm->simulate_header);
    for (size_t i = 0; i < n_items; ++i) {
        if (strcmp(items[i].action, "pin") == 0) {
            if (!apt_util_pkg_name_ok(items[i].name) ||
                !apt_util_pkg_ver_ok(items[i].detail)) {
                fprintf(stderr, "%s", mm->release_simulate_fail);
                restore_sources(mm);
                printf("%s", mm->release_partial_state);
                free(items);
                free(installed);
                free(sources);
                free(include);
                free(exclude);
                return EXIT_FAILURE;
            }
            {
                char spec[512];
                char *argv[] = {"apt-get", "-s", "install", "--allow-downgrades",
                                spec, NULL};
                snprintf(spec, sizeof(spec), "%s=%s", items[i].name,
                         items[i].detail);
                if (apt_util_spawn(argv, APT_UTIL_SPAWN_NULL_STDOUT, NULL) !=
                    0) {
                    fprintf(stderr, "%s", mm->release_simulate_fail);
                    restore_sources(mm);
                    printf("%s", mm->release_partial_state);
                    free(items);
                    free(installed);
                    free(sources);
                    free(include);
                    free(exclude);
                    return EXIT_FAILURE;
                }
            }
        } else if (strcmp(items[i].action, "remove") == 0) {
            if (!apt_util_pkg_name_ok(items[i].name)) {
                fprintf(stderr, "%s", mm->release_simulate_fail);
                restore_sources(mm);
                printf("%s", mm->release_partial_state);
                free(items);
                free(installed);
                free(sources);
                free(include);
                free(exclude);
                return EXIT_FAILURE;
            }
            {
                char *argv[] = {"apt-get", "-s", "remove", items[i].name, NULL};
                if (apt_util_spawn(argv, APT_UTIL_SPAWN_NULL_STDOUT, NULL) !=
                    0) {
                    fprintf(stderr, "%s", mm->release_simulate_fail);
                    restore_sources(mm);
                    printf("%s", mm->release_partial_state);
                    free(items);
                    free(installed);
                    free(sources);
                    free(include);
                    free(exclude);
                    return EXIT_FAILURE;
                }
            }
        }
    }

    for (size_t i = 0; i < n_items; ++i) {
        char cmd[768];
        if (strcmp(items[i].action, "pin") == 0) {
            snprintf(cmd, sizeof(cmd),
                     "apt-get install --allow-downgrades -y %s=%s",
                     items[i].name, items[i].detail);
            apt_util_log_apply(cmd);
            {
                char spec[512];
                char *argv[] = {"apt-get", "install", "--allow-downgrades", "-y",
                                spec, NULL};
                snprintf(spec, sizeof(spec), "%s=%s", items[i].name,
                         items[i].detail);
                if (apt_util_spawn(argv, 0, NULL) != 0) {
                    fprintf(stderr, msg->err_status, 1);
                    apply_failed = 1;
                }
            }
        } else if (strcmp(items[i].action, "remove") == 0) {
            snprintf(cmd, sizeof(cmd), "apt-get remove -y %s", items[i].name);
            apt_util_log_apply(cmd);
            {
                char *argv[] = {"apt-get", "remove", "-y", items[i].name, NULL};
                if (apt_util_spawn(argv, 0, NULL) != 0) {
                    fprintf(stderr, msg->err_status, 1);
                    apply_failed = 1;
                }
            }
        }
    }

    if (!apply_failed) {
        char *argv[] = {"apt-get", "-y", "dist-upgrade", "--allow-downgrades",
                        NULL};
        if (apt_util_spawn(argv, 0, NULL) != 0) {
            fprintf(stderr, msg->err_status, 1);
            apply_failed = 1;
        }
    }
    } /* !apply_failed after apt-get update */

    /* Identidad solo si el apply no falló. Escribe el destino real del symlink. */
    if (!apply_failed) {
        const char *os_path = os_release_path();
        const char *ver = apt_util_series_version_id(to);
        const char *pretty = apt_util_series_pretty(to);
        char bak[640];
        char target[PATH_MAX];
        FILE *in;
        FILE *outf;
        snprintf(bak, sizeof(bak), "%s.apt-downgrade.bak", os_path);
        in = fopen(os_path, "r");
        if (in) {
            outf = fopen(bak, "w");
            if (outf) {
                char line[512];
                while (fgets(line, sizeof(line), in)) {
                    fputs(line, outf);
                }
                fclose(outf);
            }
            fclose(in);
        }
        if (os_release_write_path(os_path, target, sizeof(target)) != 0) {
            apply_failed = 1;
        } else {
            outf = fopen(target, "w");
            if (outf && ver && pretty) {
                int lts = (strcmp(to, "focal") == 0 || strcmp(to, "jammy") == 0 ||
                           strcmp(to, "noble") == 0 ||
                           strcmp(to, "resolute") == 0);
                fprintf(outf,
                        "PRETTY_NAME=\"Ubuntu %s%s\"\n"
                        "NAME=\"Ubuntu\"\n"
                        "VERSION_ID=\"%s\"\n"
                        "VERSION=\"%s%s (%s)\"\n"
                        "VERSION_CODENAME=%s\n"
                        "ID=ubuntu\n"
                        "ID_LIKE=debian\n"
                        "HOME_URL=\"https://www.ubuntu.com/\"\n"
                        "SUPPORT_URL=\"https://help.ubuntu.com/\"\n"
                        "UBUNTU_CODENAME=%s\n",
                        ver, lts ? " LTS" : "", ver, ver, lts ? " LTS" : "",
                        pretty, to, to);
                fclose(outf);
                apt_util_log_apply("rewrite os-release");
            } else if (outf) {
                fclose(outf);
                apply_failed = 1;
            } else {
                apply_failed = 1;
            }
        }
    }

    if (apply_failed) {
        printf("%s", mm->release_partial_state);
        free(items);
        free(installed);
        free(sources);
        free(include);
        free(exclude);
        return EXIT_FAILURE;
    }

    printf("%s", msg->success);
    printf(mm->release_sources_kept, src_path, pin_path);

    free(items);
    free(installed);
    free(sources);
    free(include);
    free(exclude);
    return EXIT_SUCCESS;
}
