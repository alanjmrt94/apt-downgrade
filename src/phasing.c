#include "phasing.h"

#include "apt_util.h"
#include "mode_msgs.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>

#ifndef APT_DOWNGRADE_VERSION
#define APT_DOWNGRADE_VERSION "1.5.3-beta"
#endif

typedef struct {
    char name[256];
    char current[256];
    char previous[256];
    int phased_pct;
} PhasedPkg;

typedef struct {
    char name[256];
    char candidate[256];
    int phased_pct;
} PendingPkg;

typedef struct {
    char **items;
    size_t count;
    size_t cap;
} NameFilter;

static int filter_add(NameFilter *f, const char *name) {
    if (f->count == f->cap) {
        f->cap = f->cap ? f->cap * 2 : 8;
        char **tmp = realloc(f->items, f->cap * sizeof(char *));
        if (!tmp) {
            return -1;
        }
        f->items = tmp;
    }
    f->items[f->count] = strdup(name);
    if (!f->items[f->count]) {
        return -1;
    }
    f->count++;
    return 0;
}

static void filter_free(NameFilter *f) {
    for (size_t i = 0; i < f->count; ++i) {
        free(f->items[i]);
    }
    free(f->items);
    f->items = NULL;
    f->count = f->cap = 0;
}

static int parse_policy_phased(const char *text, const char *pkg_name,
                               PhasedPkg *out) {
    const char *installed = strstr(text, "Installed:");
    if (!installed) {
        return 0;
    }
    installed += strlen("Installed:");
    while (*installed == ' ' || *installed == '\t') {
        installed++;
    }
    if (strncmp(installed, "(none)", 6) == 0) {
        return 0;
    }

    char inst_ver[256];
    size_t n = 0;
    while (installed[n] && installed[n] != '\n' && installed[n] != ' ' &&
           n + 1 < sizeof(inst_ver)) {
        inst_ver[n] = installed[n];
        n++;
    }
    inst_ver[n] = '\0';
    if (inst_ver[0] == '\0') {
        return 0;
    }

    const char *table = strstr(text, "Version table:");
    if (!table) {
        return 0;
    }

    const char *p = table;
    int found_inst = 0;
    int phased_pct = -1;
    char prev[256] = "";

    while ((p = strchr(p, '\n')) != NULL) {
        p++;
        while (*p == ' ' || *p == '*' || *p == '\t') {
            p++;
        }
        if (*p == '\0' || *p == '\n') {
            continue;
        }
        if (strncmp(p, "http://", 7) == 0 || strncmp(p, "https://", 8) == 0 ||
            *p == '/') {
            continue;
        }

        char ver[256];
        size_t vi = 0;
        const char *vp = p;
        while (*vp && *vp != ' ' && *vp != '\t' && *vp != '\n' &&
               vi + 1 < sizeof(ver)) {
            ver[vi++] = *vp++;
        }
        ver[vi] = '\0';
        if (ver[0] == '\0') {
            continue;
        }
        if (strchr(ver, '.') == NULL && strchr(ver, '-') == NULL &&
            strchr(ver, ':') == NULL) {
            continue;
        }

        int pct = -1;
        const char *nl = strchr(p, '\n');
        const char *ph = strstr(p, "(phased ");
        if (ph && (!nl || ph < nl)) {
            pct = atoi(ph + 8);
        }

        if (!found_inst) {
            if (strcmp(ver, inst_ver) == 0) {
                found_inst = 1;
                if (pct < 0) {
                    return 0;
                }
                phased_pct = pct;
            }
            continue;
        }

        if (strcmp(ver, inst_ver) != 0) {
            snprintf(prev, sizeof(prev), "%s", ver);
            break;
        }
    }

    if (!found_inst || phased_pct < 0 || prev[0] == '\0') {
        return 0;
    }

    snprintf(out->name, sizeof(out->name), "%s", pkg_name);
    snprintf(out->current, sizeof(out->current), "%s", inst_ver);
    snprintf(out->previous, sizeof(out->previous), "%s", prev);
    out->phased_pct = phased_pct;
    return 1;
}

/* Candidate phased while installed is different or none. */
static int parse_policy_pending(const char *text, const char *pkg_name,
                                PendingPkg *out) {
    const char *cand = strstr(text, "Candidate:");
    if (!cand) {
        return 0;
    }
    cand += strlen("Candidate:");
    while (*cand == ' ' || *cand == '\t') {
        cand++;
    }
    if (strncmp(cand, "(none)", 6) == 0) {
        return 0;
    }
    char cand_ver[256];
    size_t n = 0;
    while (cand[n] && cand[n] != '\n' && cand[n] != ' ' &&
           n + 1 < sizeof(cand_ver)) {
        cand_ver[n] = cand[n];
        n++;
    }
    cand_ver[n] = '\0';

    const char *installed = strstr(text, "Installed:");
    char inst_ver[256] = "";
    if (installed) {
        installed += strlen("Installed:");
        while (*installed == ' ' || *installed == '\t') {
            installed++;
        }
        if (strncmp(installed, "(none)", 6) != 0) {
            size_t i = 0;
            while (installed[i] && installed[i] != '\n' && installed[i] != ' ' &&
                   i + 1 < sizeof(inst_ver)) {
                inst_ver[i] = installed[i];
                i++;
            }
            inst_ver[i] = '\0';
        }
    }
    if (inst_ver[0] && strcmp(inst_ver, cand_ver) == 0) {
        return 0; /* already on candidate; installed phasing handled elsewhere */
    }

    const char *table = strstr(text, "Version table:");
    if (!table) {
        return 0;
    }
    const char *p = table;
    while ((p = strchr(p, '\n')) != NULL) {
        p++;
        while (*p == ' ' || *p == '*' || *p == '\t') {
            p++;
        }
        char ver[256];
        size_t vi = 0;
        const char *vp = p;
        while (*vp && *vp != ' ' && *vp != '\t' && *vp != '\n' &&
               vi + 1 < sizeof(ver)) {
            ver[vi++] = *vp++;
        }
        ver[vi] = '\0';
        if (strcmp(ver, cand_ver) != 0) {
            continue;
        }
        const char *nl = strchr(p, '\n');
        const char *ph = strstr(p, "(phased ");
        if (!ph || (nl && ph >= nl)) {
            return 0;
        }
        snprintf(out->name, sizeof(out->name), "%s", pkg_name);
        snprintf(out->candidate, sizeof(out->candidate), "%s", cand_ver);
        out->phased_pct = atoi(ph + 8);
        return 1;
    }
    return 0;
}

static char *build_phasing_command(const PhasedPkg *pkgs, size_t count) {
    size_t cap = 64;
    char *cmd = malloc(cap);
    if (!cmd) {
        return NULL;
    }
    strcpy(cmd, "apt install --allow-downgrades");
    size_t len = strlen(cmd);
    for (size_t i = 0; i < count; ++i) {
        if (!apt_util_pkg_name_ok(pkgs[i].name) ||
            !apt_util_pkg_ver_ok(pkgs[i].previous)) {
            free(cmd);
            return NULL;
        }
        size_t need = strlen(pkgs[i].name) + strlen(pkgs[i].previous) + 4;
        if (len + need + 1 >= cap) {
            cap = (len + need + 1) * 2;
            char *tmp = realloc(cmd, cap);
            if (!tmp) {
                free(cmd);
                return NULL;
            }
            cmd = tmp;
        }
        len += (size_t)snprintf(cmd + len, cap - len, " %s=%s", pkgs[i].name,
                                pkgs[i].previous);
    }
    return cmd;
}

static void print_json(const PhasedPkg *pkgs, size_t count,
                       const PendingPkg *pending, size_t n_pending,
                       const char *command) {
    printf("{\n");
    printf("  \"schema_version\": 1,\n");
    printf("  \"mode\": \"phasing\",\n");
    printf("  \"version\": \"%s\",\n", APT_DOWNGRADE_VERSION);
    printf("  \"packages\": [\n");
    for (size_t i = 0; i < count; ++i) {
        printf("    {\n");
        printf("      \"name\": ");
        apt_util_json_escape_print(stdout, pkgs[i].name);
        printf(",\n      \"current\": ");
        apt_util_json_escape_print(stdout, pkgs[i].current);
        printf(",\n      \"downgrade\": ");
        apt_util_json_escape_print(stdout, pkgs[i].previous);
        printf(",\n      \"phased_percent\": %d\n", pkgs[i].phased_pct);
        printf("    }%s\n", (i + 1 < count) ? "," : "");
    }
    printf("  ],\n  \"pending\": [\n");
    for (size_t i = 0; i < n_pending; ++i) {
        printf("    {\"name\": ");
        apt_util_json_escape_print(stdout, pending[i].name);
        printf(", \"candidate\": ");
        apt_util_json_escape_print(stdout, pending[i].candidate);
        printf(", \"phased_percent\": %d}%s\n", pending[i].phased_pct,
               (i + 1 < n_pending) ? "," : "");
    }
    printf("  ],\n  \"command\": ");
    if (command) {
        apt_util_json_escape_print(stdout, command);
    } else {
        fputs("null", stdout);
    }
    printf("\n}\n");
}

int cmd_phasing(int argc, char **argv, Lang lang, const Messages *msg) {
    const ModeMessages *mm = mode_msgs(lang);
    int dry_run = 0;
    int json_out = 0;
    int assume_yes = 0;
    int show_pending = 0;
    int do_hold = 0;
    int do_unhold = 0;
    NameFilter include = {0};
    NameFilter exclude = {0};

    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--help") == 0 || strcmp(argv[i], "-h") == 0) {
            printf("apt-downgrade %s — phasing\n", APT_DOWNGRADE_VERSION);
            printf("%s\n", mm->modes_phasing);
            printf("\n%s\n", msg->options_header);
            printf("%s\n", msg->opt_dry_run);
            printf("%s\n", msg->opt_json);
            printf("%s\n", msg->opt_yes);
            printf("%s\n", mm->opt_include);
            printf("%s\n", mm->opt_exclude);
            printf("%s\n", mm->opt_package);
            printf("%s\n", mm->opt_show_pending);
            printf("%s\n", mm->opt_hold_phased);
            printf("%s\n", mm->opt_unhold);
            printf("%s\n", msg->opt_help);
            filter_free(&include);
            filter_free(&exclude);
            return EXIT_SUCCESS;
        } else if (strcmp(argv[i], "--dry-run") == 0) {
            dry_run = 1;
        } else if (strcmp(argv[i], "--json") == 0) {
            json_out = 1;
            dry_run = 1;
        } else if (strcmp(argv[i], "--yes") == 0 || strcmp(argv[i], "-y") == 0) {
            assume_yes = 1;
        } else if (strcmp(argv[i], "--show-pending") == 0) {
            show_pending = 1;
        } else if (strcmp(argv[i], "--hold-phased") == 0) {
            do_hold = 1;
        } else if (strcmp(argv[i], "--unhold") == 0) {
            do_unhold = 1;
        } else if ((strcmp(argv[i], "--include") == 0 ||
                    strcmp(argv[i], "--package") == 0) &&
                   i + 1 < argc) {
            if (filter_add(&include, argv[++i]) != 0) {
                fprintf(stderr, "%s", msg->err_oom);
                filter_free(&include);
                filter_free(&exclude);
                return EXIT_FAILURE;
            }
        } else if (strcmp(argv[i], "--exclude") == 0 && i + 1 < argc) {
            if (filter_add(&exclude, argv[++i]) != 0) {
                fprintf(stderr, "%s", msg->err_oom);
                filter_free(&include);
                filter_free(&exclude);
                return EXIT_FAILURE;
            }
        } else {
            fprintf(stderr, msg->usage, "apt-downgrade phasing");
            filter_free(&include);
            filter_free(&exclude);
            return EXIT_FAILURE;
        }
    }

    const char *list_cmd = apt_util_env_hook("APT_DOWNGRADE_LIST_CMD");

    AptPackage *installed = NULL;
    size_t n_inst = 0;
    if (apt_util_load_installed(list_cmd, NULL, &installed, &n_inst) != 0) {
        fprintf(stderr, "%s", msg->err_list_open);
        filter_free(&include);
        filter_free(&exclude);
        return EXIT_FAILURE;
    }

    PhasedPkg *phased = NULL;
    size_t n_phased = 0;
    size_t cap = 0;
    PendingPkg *pending = NULL;
    size_t n_pending = 0;
    size_t cap_p = 0;

    for (size_t i = 0; i < n_inst; ++i) {
        apt_util_progress(i + 1, n_inst, mm->progress_label);
        if (!apt_util_name_allowed(include.items, include.count, exclude.items,
                                   exclude.count, installed[i].name)) {
            continue;
        }

        char *policy_out = NULL;
        int st;
        st = apt_util_capture_policy(installed[i].name, &policy_out);
        if (st < 0 || !policy_out) {
            free(policy_out);
            continue;
        }

        PhasedPkg item;
        if (parse_policy_phased(policy_out, installed[i].name, &item)) {
            if (n_phased == cap) {
                cap = cap ? cap * 2 : 8;
                PhasedPkg *tmp = realloc(phased, cap * sizeof(PhasedPkg));
                if (!tmp) {
                    free(policy_out);
                    free(phased);
                    free(pending);
                    free(installed);
                    filter_free(&include);
                    filter_free(&exclude);
                    fprintf(stderr, "%s", msg->err_oom);
                    return EXIT_FAILURE;
                }
                phased = tmp;
            }
            phased[n_phased++] = item;
        } else if (show_pending || json_out || do_hold || do_unhold) {
            PendingPkg pend;
            if (parse_policy_pending(policy_out, installed[i].name, &pend)) {
                if (n_pending == cap_p) {
                    cap_p = cap_p ? cap_p * 2 : 8;
                    PendingPkg *tmp = realloc(pending, cap_p * sizeof(PendingPkg));
                    if (!tmp) {
                        free(policy_out);
                        free(phased);
                        free(pending);
                        free(installed);
                        filter_free(&include);
                        filter_free(&exclude);
                        fprintf(stderr, "%s", msg->err_oom);
                        return EXIT_FAILURE;
                    }
                    pending = tmp;
                }
                pending[n_pending++] = pend;
            }
        }
        free(policy_out);
    }
    unsetenv("PACKAGE");
    free(installed);
    filter_free(&include);
    filter_free(&exclude);

    if (do_hold || do_unhold) {
        if (!dry_run && !apt_util_is_root()) {
            fprintf(stderr, "%s", msg->err_root);
            free(phased);
            free(pending);
            return EXIT_FAILURE;
        }
        for (size_t i = 0; i < n_phased; ++i) {
            char cmd[512];
            if (!apt_util_pkg_name_ok(phased[i].name)) {
                continue;
            }
            snprintf(cmd, sizeof(cmd), "apt-mark %s %s",
                     do_unhold ? "unhold" : "hold", phased[i].name);
            if (!dry_run) {
                char *argv[] = {"apt-mark", do_unhold ? "unhold" : "hold",
                                phased[i].name, NULL};
                if (apt_util_spawn(argv, 0, NULL) != 0) {
                    fprintf(stderr, msg->err_status, 1);
                }
                apt_util_log_apply(cmd);
            } else {
                printf("%s\n", cmd);
            }
        }
        for (size_t i = 0; i < n_pending; ++i) {
            char cmd[512];
            if (!apt_util_pkg_name_ok(pending[i].name)) {
                continue;
            }
            snprintf(cmd, sizeof(cmd), "apt-mark %s %s",
                     do_unhold ? "unhold" : "hold", pending[i].name);
            if (!dry_run) {
                char *argv[] = {"apt-mark", do_unhold ? "unhold" : "hold",
                                pending[i].name, NULL};
                if (apt_util_spawn(argv, 0, NULL) != 0) {
                    fprintf(stderr, msg->err_status, 1);
                }
                apt_util_log_apply(cmd);
            } else {
                printf("%s\n", cmd);
            }
        }
        if (!json_out) {
            printf("%s", mm->phasing_hold_done);
        }
        if (do_hold || do_unhold) {
            /* hold/unhold can be standalone */
            if (!show_pending && n_phased == 0 && !json_out) {
                free(phased);
                free(pending);
                return EXIT_SUCCESS;
            }
        }
    }

    if (n_phased == 0 && n_pending == 0) {
        if (json_out) {
            print_json(NULL, 0, NULL, 0, NULL);
        } else {
            printf("%s", mm->phasing_none);
        }
        free(phased);
        free(pending);
        return EXIT_SUCCESS;
    }

    char *command = NULL;
    if (n_phased > 0) {
        command = build_phasing_command(phased, n_phased);
        if (!command) {
            fprintf(stderr, "%s", msg->err_oom);
            free(phased);
            free(pending);
            return EXIT_FAILURE;
        }
    }

    if (json_out) {
        print_json(phased, n_phased, pending, n_pending, command);
        free(command);
        free(phased);
        free(pending);
        return EXIT_SUCCESS;
    }

    if (n_phased > 0) {
        printf(mm->phasing_header, n_phased);
        for (size_t i = 0; i < n_phased; ++i) {
            printf(mm->phasing_item, phased[i].name, phased[i].current,
                   phased[i].previous, phased[i].phased_pct);
        }
        if (command) {
            printf(msg->command_header, command);
        }
    }
    if (show_pending && n_pending > 0) {
        printf(mm->phasing_pending_header, n_pending);
        for (size_t i = 0; i < n_pending; ++i) {
            printf(mm->phasing_pending_item, pending[i].name,
                   pending[i].candidate, pending[i].phased_pct);
        }
    }

    if (dry_run || n_phased == 0) {
        if (dry_run) {
            printf("%s", msg->dry_run_done);
        }
        free(command);
        free(phased);
        free(pending);
        return EXIT_SUCCESS;
    }

    if (!apt_util_is_root()) {
        fprintf(stderr, "%s", msg->err_root);
        free(command);
        free(phased);
        free(pending);
        return EXIT_FAILURE;
    }

    if (!assume_yes) {
        printf("%s", msg->confirm_prompt);
        fflush(stdout);
        char response[64];
        if (!fgets(response, sizeof(response), stdin)) {
            fprintf(stderr, "%s", msg->err_read_answer);
            free(command);
            free(phased);
            free(pending);
            return EXIT_FAILURE;
        }
        if (!i18n_is_affirmative(lang, (unsigned char)response[0])) {
            printf("%s", msg->cancelled);
            free(command);
            free(phased);
            free(pending);
            return EXIT_SUCCESS;
        }
    }

    if (assume_yes && command) {
        size_t n = strlen(command);
        char *tmp = realloc(command, n + 4);
        if (!tmp) {
            fprintf(stderr, "%s", msg->err_oom);
            free(command);
            free(phased);
            free(pending);
            return EXIT_FAILURE;
        }
        memcpy(tmp + n, " -y", 4);
        command = tmp;
    }

    apt_util_log_apply(command);
    {
        char **specs = calloc(n_phased, sizeof(char *));
        size_t i;
        int status;
        if (!specs) {
            fprintf(stderr, "%s", msg->err_oom);
            free(command);
            free(phased);
            free(pending);
            return EXIT_FAILURE;
        }
        for (i = 0; i < n_phased; ++i) {
            size_t n = strlen(phased[i].name) + strlen(phased[i].previous) + 2;
            specs[i] = malloc(n);
            if (!specs[i]) {
                size_t j;
                fprintf(stderr, "%s", msg->err_oom);
                for (j = 0; j < i; ++j) {
                    free(specs[j]);
                }
                free(specs);
                free(command);
                free(phased);
                free(pending);
                return EXIT_FAILURE;
            }
            snprintf(specs[i], n, "%s=%s", phased[i].name, phased[i].previous);
        }
        status = apt_util_apt_install_specs(specs, n_phased, assume_yes);
        for (i = 0; i < n_phased; ++i) {
            free(specs[i]);
        }
        free(specs);
        free(command);
        free(phased);
        free(pending);
        if (status == -1) {
            fprintf(stderr, "%s", msg->err_exec);
            return EXIT_FAILURE;
        }
        if (WIFEXITED(status) && WEXITSTATUS(status) == 0) {
            printf("%s", msg->success);
            return EXIT_SUCCESS;
        }
        fprintf(stderr, msg->err_status,
                WIFEXITED(status) ? WEXITSTATUS(status) : 1);
        return EXIT_FAILURE;
    }
}
