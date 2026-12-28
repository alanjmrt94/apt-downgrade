#include "proposed.h"

#include "apt_util.h"
#include "mode_msgs.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>

#ifndef APT_DOWNGRADE_VERSION
#define APT_DOWNGRADE_VERSION "1.5.1"
#endif

typedef struct {
    char name[256];
    char current[256];
    char target[256];
    char origin[128];
} ProposedPkg;

/* Copia una línea de policy (hasta \n) para no buscar en el resto del buffer. */
static void copy_policy_line(const char *line, char *out, size_t out_len) {
    size_t n = 0;
    if (!out || out_len == 0) {
        return;
    }
    out[0] = '\0';
    if (!line) {
        return;
    }
    while (line[n] && line[n] != '\n' && n + 1 < out_len) {
        out[n] = line[n];
        n++;
    }
    out[n] = '\0';
}

static int line_is_origin(const char *line) {
    char buf[512];
    copy_policy_line(line, buf, sizeof(buf));
    if (strstr(buf, "http://") || strstr(buf, "https://")) {
        return 1;
    }
    if (strstr(buf, "/var/lib/dpkg/status")) {
        return 1;
    }
    return 0;
}

static int origin_is_proposed_or_nightly(const char *line) {
    char buf[512];
    copy_policy_line(line, buf, sizeof(buf));
    if (strstr(buf, "-proposed") != NULL) {
        return 1;
    }
    if (strstr(buf, "proposed") != NULL) {
        return 1;
    }
    /* nightly / daily PPAs u orígenes de desarrollo */
    if (strstr(buf, "nightly") != NULL || strstr(buf, "daily") != NULL) {
        return 1;
    }
    return 0;
}

static int origin_is_stable_ubuntu(const char *line, const char *codename) {
    char buf[512];
    char pocket_updates[80];
    char pocket_security[80];
    char pocket_backports[80];

    if (!line || !codename) {
        return 0;
    }
    copy_policy_line(line, buf, sizeof(buf));
    if (origin_is_proposed_or_nightly(buf)) {
        return 0;
    }
    if (strstr(buf, "/var/lib/dpkg/status") != NULL) {
        return 0;
    }
    snprintf(pocket_updates, sizeof(pocket_updates), "%s-updates", codename);
    snprintf(pocket_security, sizeof(pocket_security), "%s-security", codename);
    snprintf(pocket_backports, sizeof(pocket_backports), "%s-backports",
             codename);
    if (strstr(buf, pocket_updates) || strstr(buf, pocket_security) ||
        strstr(buf, pocket_backports)) {
        return 1;
    }
    {
        char base[80];
        snprintf(base, sizeof(base), "%s/", codename);
        if (strstr(buf, base) != NULL) {
            return 1;
        }
    }
    return 0;
}

static int parse_installed_version(const char *text, char *out, size_t out_len) {
    const char *installed = strstr(text, "Installed:");
    size_t n = 0;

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
    while (installed[n] && installed[n] != '\n' && installed[n] != ' ' &&
           n + 1 < out_len) {
        out[n] = installed[n];
        n++;
    }
    out[n] = '\0';
    return n > 0;
}

/* Recorre la version table: ¿la instalada viene de proposed/nightly?
 * Si sí, elige la mejor versión estable Ubuntu de la serie. */
static int parse_policy_proposed(const char *text, const char *pkg_name,
                                 const char *codename, ProposedPkg *out) {
    char inst_ver[256];
    const char *table;
    const char *p;
    int in_installed = 0;
    int installed_is_proposed = 0;
    char best_stable[256] = "";
    char origin_hit[128] = "";

    if (!parse_installed_version(text, inst_ver, sizeof(inst_ver))) {
        return 0;
    }
    table = strstr(text, "Version table:");
    if (!table) {
        return 0;
    }

    p = table;
    while ((p = strchr(p, '\n')) != NULL) {
        const char *line = p + 1;
        const char *vp;
        char ver[256];
        size_t vi = 0;

        p++;
        while (*line == ' ' || *line == '\t') {
            line++;
        }
        if (*line == '\0' || *line == '\n') {
            continue;
        }

        if (*line == '*') {
            line++;
            while (*line == ' ' || *line == '*') {
                line++;
            }
            in_installed = 1;
        } else if (!line_is_origin(line)) {
            /* nueva versión en la tabla */
            in_installed = 0;
        }

        if (line_is_origin(line)) {
            if (in_installed && origin_is_proposed_or_nightly(line)) {
                installed_is_proposed = 1;
                snprintf(origin_hit, sizeof(origin_hit), "%s",
                         strstr(line, "proposed")
                             ? "proposed"
                             : (strstr(line, "nightly") ? "nightly" : "daily"));
            }
            if (!in_installed && origin_is_stable_ubuntu(line, codename)) {
                /* ver queda de la línea de versión anterior: no disponible aquí */
            }
            continue;
        }

        vp = line;
        while (*vp && *vp != ' ' && *vp != '\t' && *vp != '\n' &&
               vi + 1 < sizeof(ver)) {
            ver[vi++] = *vp++;
        }
        ver[vi] = '\0';
        if (ver[0] == '\0') {
            continue;
        }
        if (strcmp(ver, inst_ver) == 0) {
            in_installed = 1;
            continue;
        }

        /* Candidata estable: se confirma en las líneas de origen siguientes.
         * Guardamos la primera distinta; el origen se valida abajo con un
         * segundo pase más simple. */
        if (best_stable[0] == '\0') {
            snprintf(best_stable, sizeof(best_stable), "%s", ver);
        }
        in_installed = 0;
        (void)best_stable;
    }

    if (!installed_is_proposed) {
        return 0;
    }

    /* Segundo pase: mejor versión con origen estable Ubuntu. */
    best_stable[0] = '\0';
    p = table;
    {
        char current_ver[256] = "";
        int current_stable = 0;
        int current_proposed = 0;
        while ((p = strchr(p, '\n')) != NULL) {
            const char *line = p + 1;
            char ver[256];
            size_t vi = 0;
            const char *vp;

            p++;
            while (*line == ' ' || *line == '\t' || *line == '*') {
                line++;
            }
            if (*line == '\0') {
                continue;
            }
            if (line_is_origin(line)) {
                if (current_ver[0] && origin_is_stable_ubuntu(line, codename)) {
                    current_stable = 1;
                }
                if (current_ver[0] && origin_is_proposed_or_nightly(line)) {
                    current_proposed = 1;
                }
                continue;
            }
            /* cerrar versión anterior */
            if (current_ver[0] && current_stable && !current_proposed &&
                strcmp(current_ver, inst_ver) != 0) {
                if (best_stable[0] == '\0' ||
                    apt_util_version_compare(current_ver, "gt", best_stable) ==
                        1) {
                    snprintf(best_stable, sizeof(best_stable), "%s",
                             current_ver);
                }
            }
            vp = line;
            vi = 0;
            while (*vp && *vp != ' ' && *vp != '\t' && *vp != '\n' &&
                   vi + 1 < sizeof(ver)) {
                ver[vi++] = *vp++;
            }
            ver[vi] = '\0';
            snprintf(current_ver, sizeof(current_ver), "%s", ver);
            current_stable = 0;
            current_proposed = 0;
        }
        if (current_ver[0] && current_stable && !current_proposed &&
            strcmp(current_ver, inst_ver) != 0) {
            if (best_stable[0] == '\0' ||
                apt_util_version_compare(current_ver, "gt", best_stable) == 1) {
                snprintf(best_stable, sizeof(best_stable), "%s", current_ver);
            }
        }
    }

    if (best_stable[0] == '\0') {
        return 0;
    }
    if (apt_util_version_compare(best_stable, "lt", inst_ver) != 1) {
        return 0;
    }

    snprintf(out->name, sizeof(out->name), "%s", pkg_name);
    snprintf(out->current, sizeof(out->current), "%s", inst_ver);
    snprintf(out->target, sizeof(out->target), "%s", best_stable);
    snprintf(out->origin, sizeof(out->origin), "%s",
             origin_hit[0] ? origin_hit : "proposed");
    return 1;
}

static char *build_command(const ProposedPkg *pkgs, size_t count) {
    size_t cap = 64;
    char *cmd = malloc(cap);
    size_t len;

    if (!cmd) {
        return NULL;
    }
    strcpy(cmd, "apt install --allow-downgrades");
    len = strlen(cmd);
    for (size_t i = 0; i < count; ++i) {
        size_t need = strlen(pkgs[i].name) + strlen(pkgs[i].target) + 4;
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
                                pkgs[i].target);
    }
    return cmd;
}

int cmd_proposed(int argc, char **argv, Lang lang, const Messages *msg) {
    const ModeMessages *mm = mode_msgs(lang);
    int dry_run = 0;
    int json_out = 0;
    int assume_yes = 0;
    char **include = NULL;
    char **exclude = NULL;
    size_t n_inc = 0, n_exc = 0, cap_inc = 0, cap_exc = 0;
    char current[64];
    const char *list_cmd;
    AptPackage *installed = NULL;
    size_t n_inst = 0;
    ProposedPkg *items = NULL;
    size_t n_items = 0, cap_items = 0;

    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--help") == 0 || strcmp(argv[i], "-h") == 0) {
            printf("apt-downgrade %s — proposed\n", APT_DOWNGRADE_VERSION);
            printf("%s\n", mm->modes_proposed);
            printf("%s\n", msg->options_header);
            printf("%s\n", msg->opt_dry_run);
            printf("%s\n", msg->opt_json);
            printf("%s\n", msg->opt_yes);
            printf("%s\n", mm->opt_include);
            printf("%s\n", mm->opt_exclude);
            printf("%s\n", msg->opt_help);
            free(include);
            free(exclude);
            return EXIT_SUCCESS;
        } else if (strcmp(argv[i], "--dry-run") == 0) {
            dry_run = 1;
        } else if (strcmp(argv[i], "--json") == 0) {
            json_out = 1;
            dry_run = 1;
        } else if (strcmp(argv[i], "--yes") == 0 || strcmp(argv[i], "-y") == 0) {
            assume_yes = 1;
        } else if ((strcmp(argv[i], "--include") == 0 ||
                    strcmp(argv[i], "--package") == 0) &&
                   i + 1 < argc) {
            if (n_inc == cap_inc) {
                cap_inc = cap_inc ? cap_inc * 2 : 8;
                include = realloc(include, cap_inc * sizeof(char *));
            }
            include[n_inc++] = argv[++i];
        } else if (strcmp(argv[i], "--exclude") == 0 && i + 1 < argc) {
            if (n_exc == cap_exc) {
                cap_exc = cap_exc ? cap_exc * 2 : 8;
                exclude = realloc(exclude, cap_exc * sizeof(char *));
            }
            exclude[n_exc++] = argv[++i];
        } else {
            fprintf(stderr, "%s", mm->err_unknown_cmd);
            free(include);
            free(exclude);
            return EXIT_FAILURE;
        }
    }

    if (apt_util_read_os_codename(current, sizeof(current)) != 0) {
        fprintf(stderr, "%s", mm->err_os_release);
        free(include);
        free(exclude);
        return EXIT_FAILURE;
    }

    list_cmd = getenv("APT_DOWNGRADE_LIST_CMD");
    if (!list_cmd || list_cmd[0] == '\0') {
        list_cmd = "apt list --installed 2>/dev/null";
    }
    if (apt_util_load_installed(list_cmd, NULL, &installed, &n_inst) != 0) {
        fprintf(stderr, "%s", msg->err_list_open);
        free(include);
        free(exclude);
        return EXIT_FAILURE;
    }

    for (size_t i = 0; i < n_inst; ++i) {
        const char *policy_fmt = getenv("APT_DOWNGRADE_POLICY_CMD");
        char cmd[512];
        char *policy_out = NULL;
        int st;
        ProposedPkg item;

        apt_util_progress(i + 1, n_inst, mm->progress_label);
        if (!apt_util_name_allowed(include, n_inc, exclude, n_exc,
                                   installed[i].name)) {
            continue;
        }
        if (policy_fmt && policy_fmt[0] != '\0') {
            setenv("PACKAGE", installed[i].name, 1);
            st = apt_util_run_capture_timeout(policy_fmt, &policy_out);
        } else {
            snprintf(cmd, sizeof(cmd), "apt-cache policy %s 2>/dev/null",
                     installed[i].name);
            st = apt_util_run_capture_timeout(cmd, &policy_out);
        }
        if (st < 0 || !policy_out) {
            free(policy_out);
            continue;
        }
        if (parse_policy_proposed(policy_out, installed[i].name, current,
                                  &item)) {
            if (n_items == cap_items) {
                cap_items = cap_items ? cap_items * 2 : 8;
                ProposedPkg *tmp = realloc(items, cap_items * sizeof(ProposedPkg));
                if (!tmp) {
                    free(policy_out);
                    free(items);
                    free(installed);
                    free(include);
                    free(exclude);
                    fprintf(stderr, "%s", msg->err_oom);
                    return EXIT_FAILURE;
                }
                items = tmp;
            }
            items[n_items++] = item;
        }
        free(policy_out);
    }

    if (json_out) {
        printf("{\n  \"schema_version\": 1,\n  \"mode\": \"proposed\",\n");
        printf("  \"version\": \"%s\",\n", APT_DOWNGRADE_VERSION);
        printf("  \"series\": ");
        apt_util_json_escape_print(stdout, current);
        printf(",\n  \"packages\": [\n");
        for (size_t i = 0; i < n_items; ++i) {
            printf("    {\"name\": ");
            apt_util_json_escape_print(stdout, items[i].name);
            printf(", \"current\": ");
            apt_util_json_escape_print(stdout, items[i].current);
            printf(", \"downgrade\": ");
            apt_util_json_escape_print(stdout, items[i].target);
            printf(", \"origin\": ");
            apt_util_json_escape_print(stdout, items[i].origin);
            printf("}%s\n", (i + 1 < n_items) ? "," : "");
        }
        printf("  ]\n}\n");
        free(items);
        free(installed);
        free(include);
        free(exclude);
        return EXIT_SUCCESS;
    }

    if (n_items == 0) {
        printf("%s", mm->proposed_none);
        free(items);
        free(installed);
        free(include);
        free(exclude);
        return EXIT_SUCCESS;
    }

    printf(mm->proposed_header, n_items);
    for (size_t i = 0; i < n_items; ++i) {
        printf(mm->proposed_item, items[i].name, items[i].current,
               items[i].target, items[i].origin);
    }

    {
        char *command = build_command(items, n_items);
        if (!command) {
            fprintf(stderr, "%s", msg->err_oom);
            free(items);
            free(installed);
            free(include);
            free(exclude);
            return EXIT_FAILURE;
        }
        printf(msg->command_header, command);

        if (dry_run) {
            printf("%s", msg->dry_run_done);
            free(command);
            free(items);
            free(installed);
            free(include);
            free(exclude);
            return EXIT_SUCCESS;
        }

        if (!assume_yes) {
            char response[8];
            printf("%s", msg->confirm_prompt);
            fflush(stdout);
            if (!fgets(response, sizeof(response), stdin)) {
                fprintf(stderr, "%s", msg->err_read_answer);
                free(command);
                free(items);
                free(installed);
                free(include);
                free(exclude);
                return EXIT_FAILURE;
            }
            if (!i18n_is_affirmative(lang, (unsigned char)response[0])) {
                printf("%s", msg->cancelled);
                free(command);
                free(items);
                free(installed);
                free(include);
                free(exclude);
                return EXIT_SUCCESS;
            }
        }

        if (!apt_util_is_root()) {
            fprintf(stderr, "%s", msg->err_root);
            free(command);
            free(items);
            free(installed);
            free(include);
            free(exclude);
            return EXIT_FAILURE;
        }

        {
            int status = system(command);
            free(command);
            free(items);
            free(installed);
            free(include);
            free(exclude);
            if (status == -1) {
                fprintf(stderr, "%s", msg->err_exec);
                return EXIT_FAILURE;
            }
            if (WIFEXITED(status) && WEXITSTATUS(status) == 0) {
                printf("%s", msg->success);
                return EXIT_SUCCESS;
            }
            fprintf(stderr, msg->err_status, WEXITSTATUS(status));
            return EXIT_FAILURE;
        }
    }
}
