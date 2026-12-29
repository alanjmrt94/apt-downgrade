#include "apt_util.h"
#include "i18n.h"
#include "mode_msgs.h"
#include "phasing.h"
#include "proposed.h"
#include "release.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>

#ifndef APT_DOWNGRADE_VERSION
#define APT_DOWNGRADE_VERSION "1.5.3-beta"
#endif

typedef struct {
    char current[256];
    char downgrade[256];
} VersionPair;

typedef struct {
    char name[256];
    char distribution[256];
    char target[256];
} PlannedPkg;

static Lang g_lang = LANG_EN;
static const Messages *g_msg = NULL;
static const ModeMessages *g_mm = NULL;

static void init_lang(void) {
    g_lang = i18n_detect_lang();
    g_msg = i18n_messages(g_lang);
    g_mm = mode_msgs(g_lang);
}

static void print_usage(FILE *out, const char *program) {
    fprintf(out, "apt-downgrade %s\n", APT_DOWNGRADE_VERSION);
    fprintf(out, "%s\n\n", g_msg->blurb);
    fprintf(out, g_msg->usage, program);
    fprintf(out, "\n%s\n", g_mm->modes_header);
    fprintf(out, "%s\n", g_mm->modes_package);
    fprintf(out, "%s\n", g_mm->modes_phasing);
    fprintf(out, "%s\n", g_mm->modes_release);
    fprintf(out, "%s\n", g_mm->modes_proposed);
    fprintf(out, "\n%s\n", g_msg->options_header);
    fprintf(out, "%s\n", g_msg->opt_current);
    fprintf(out, "%s\n", g_msg->opt_downgrade);
    fprintf(out, "%s\n", g_mm->opt_map);
    fprintf(out, "%s\n", g_msg->opt_dry_run);
    fprintf(out, "%s\n", g_msg->opt_json);
    fprintf(out, "%s\n", g_msg->opt_yes);
    fprintf(out, "%s\n", g_mm->opt_include);
    fprintf(out, "%s\n", g_mm->opt_exclude);
    fprintf(out, "%s\n", g_msg->opt_help);
    fprintf(out, "\n%s\n", g_msg->examples_header);
    fprintf(out, "  %s --current 1.2.3-1 --downgrade 1.0.0-1 --dry-run\n", program);
    fprintf(out, "  %s --map 1.2.3-1=1.0.0-1 --map 9.0=8.0 --dry-run\n", program);
    fprintf(out, "  %s phasing --dry-run\n", program);
    fprintf(out, "  %s proposed --dry-run\n", program);
    fprintf(out, "  %s release --to noble --dry-run\n", program);
    fprintf(out, "  sudo %s --current 1.2.3-1 --downgrade 1.0.0-1\n", program);
    fprintf(out, "\n%s\n", g_msg->notes_header);
    fprintf(out, "%s\n", g_msg->note_list);
    fprintf(out, "%s\n", g_msg->note_root);
    fprintf(out, "\n%s\n", g_msg->more_info);
}

static int pair_add(VersionPair **pairs, size_t *count, size_t *cap,
                    const char *current, const char *downgrade) {
    if (*count == *cap) {
        *cap = *cap ? *cap * 2 : 4;
        VersionPair *tmp = realloc(*pairs, *cap * sizeof(VersionPair));
        if (!tmp) {
            return -1;
        }
        *pairs = tmp;
    }
    if (!apt_util_pkg_ver_ok(current) || !apt_util_pkg_ver_ok(downgrade) ||
        strlen(current) >= sizeof((*pairs)[*count].current) ||
        strlen(downgrade) >= sizeof((*pairs)[*count].downgrade)) {
        return -2;
    }
    snprintf((*pairs)[*count].current, sizeof((*pairs)[*count].current), "%s",
             current);
    snprintf((*pairs)[*count].downgrade, sizeof((*pairs)[*count].downgrade),
             "%s", downgrade);
    (*count)++;
    return 0;
}

static int filter_grow(char ***list, size_t *cap) {
    size_t next = *cap ? *cap * 2 : 8;
    char **tmp = realloc(*list, next * sizeof(char *));
    if (!tmp) {
        return -1;
    }
    *list = tmp;
    *cap = next;
    return 0;
}

static int command_append_yes(char **command) {
    size_t n;
    char *tmp;
    if (!command || !*command) {
        return -1;
    }
    n = strlen(*command);
    tmp = realloc(*command, n + 4);
    if (!tmp) {
        return -1;
    }
    memcpy(tmp + n, " -y", 4);
    *command = tmp;
    return 0;
}

static int parse_map(const char *spec, char *cur, size_t cur_len, char *tgt,
                     size_t tgt_len) {
    const char *eq = strchr(spec, '=');
    if (!eq || eq == spec || eq[1] == '\0') {
        return -1;
    }
    size_t n = (size_t)(eq - spec);
    if (n >= cur_len || strlen(eq + 1) >= tgt_len) {
        return -1;
    }
    memcpy(cur, spec, n);
    cur[n] = '\0';
    snprintf(tgt, tgt_len, "%s", eq + 1);
    return 0;
}

static char *build_command(const PlannedPkg *packages, size_t count) {
    size_t buffer_size = 64;
    char *command = malloc(buffer_size);
    if (!command) {
        fprintf(stderr, "%s", g_msg->err_oom);
        exit(EXIT_FAILURE);
    }
    strcpy(command, "apt install --allow-downgrades");
    size_t current_len = strlen(command);

    for (size_t i = 0; i < count; ++i) {
        size_t addition =
            strlen(packages[i].name) + strlen(packages[i].target) + 4;
        if (current_len + addition + 1 >= buffer_size) {
            buffer_size = (current_len + addition + 1) * 2;
            char *tmp = realloc(command, buffer_size);
            if (!tmp) {
                free(command);
                fprintf(stderr, "%s", g_msg->err_oom);
                exit(EXIT_FAILURE);
            }
            command = tmp;
        }
        if (!apt_util_pkg_name_ok(packages[i].name) ||
            !apt_util_pkg_ver_ok(packages[i].target)) {
            fprintf(stderr, "apt-downgrade: invalid package token\n");
            free(command);
            exit(EXIT_FAILURE);
        }
        current_len +=
            (size_t)snprintf(command + current_len, buffer_size - current_len,
                             " %s=%s", packages[i].name, packages[i].target);
    }

    return command;
}

static void print_json_plan(const PlannedPkg *packages, size_t count,
                            const VersionPair *pairs, size_t n_pairs,
                            const char *command) {
    printf("{\n");
    printf("  \"schema_version\": 1,\n");
    printf("  \"mode\": \"package\",\n");
    printf("  \"version\": \"%s\",\n", APT_DOWNGRADE_VERSION);
    if (n_pairs == 1) {
        printf("  \"current\": ");
        apt_util_json_escape_print(stdout, pairs[0].current);
        printf(",\n  \"downgrade\": ");
        apt_util_json_escape_print(stdout, pairs[0].downgrade);
        printf(",\n");
    }
    printf("  \"maps\": [\n");
    for (size_t i = 0; i < n_pairs; ++i) {
        printf("    {\"current\": ");
        apt_util_json_escape_print(stdout, pairs[i].current);
        printf(", \"downgrade\": ");
        apt_util_json_escape_print(stdout, pairs[i].downgrade);
        printf("}%s\n", (i + 1 < n_pairs) ? "," : "");
    }
    printf("  ],\n");
    printf("  \"packages\": [\n");
    for (size_t i = 0; i < count; ++i) {
        printf("    {\n");
        printf("      \"name\": ");
        apt_util_json_escape_print(stdout, packages[i].name);
        printf(",\n");
        printf("      \"distribution\": ");
        apt_util_json_escape_print(stdout, packages[i].distribution);
        printf(",\n");
        printf("      \"downgrade\": ");
        apt_util_json_escape_print(stdout, packages[i].target);
        printf("\n    }%s\n", (i + 1 < count) ? "," : "");
    }
    printf("  ],\n");
    printf("  \"command\": ");
    if (command != NULL) {
        apt_util_json_escape_print(stdout, command);
    } else {
        fputs("null", stdout);
    }
    printf("\n}\n");
}

static int confirm_install(int assume_yes) {
    if (assume_yes) {
        return 1;
    }

    printf("%s", g_msg->confirm_prompt);
    fflush(stdout);

    char response[64];
    if (!fgets(response, sizeof(response), stdin)) {
        fprintf(stderr, "%s", g_msg->err_read_answer);
        return -1;
    }

    return i18n_is_affirmative(g_lang, (unsigned char)response[0]) ? 1 : 0;
}

static int cmd_package(int argc, char **argv) {
    VersionPair *pairs = NULL;
    size_t n_pairs = 0;
    size_t cap_pairs = 0;
    int dry_run = 0;
    int json_out = 0;
    int assume_yes = 0;
    char **include = NULL;
    char **exclude = NULL;
    size_t n_inc = 0, n_exc = 0, cap_inc = 0, cap_exc = 0;
    const char *pending_current = NULL;

    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--help") == 0 || strcmp(argv[i], "-h") == 0) {
            print_usage(stdout, argv[0]);
            free(pairs);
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
        } else if (strcmp(argv[i], "--current") == 0 && i + 1 < argc) {
            if (pending_current) {
                print_usage(stderr, argv[0]);
                free(pairs);
                free(include);
                free(exclude);
                return EXIT_FAILURE;
            }
            pending_current = argv[++i];
        } else if (strcmp(argv[i], "--downgrade") == 0 && i + 1 < argc) {
            int add_rc;
            if (!pending_current) {
                print_usage(stderr, argv[0]);
                free(pairs);
                free(include);
                free(exclude);
                return EXIT_FAILURE;
            }
            add_rc = pair_add(&pairs, &n_pairs, &cap_pairs, pending_current,
                              argv[++i]);
            if (add_rc != 0) {
                fprintf(stderr, "%s",
                        add_rc == -2 ? "apt-downgrade: invalid version token\n"
                                     : g_msg->err_oom);
                free(pairs);
                free(include);
                free(exclude);
                return EXIT_FAILURE;
            }
            pending_current = NULL;
        } else if (strcmp(argv[i], "--map") == 0 && i + 1 < argc) {
            char cur[256], tgt[256];
            int add_rc;
            if (parse_map(argv[++i], cur, sizeof(cur), tgt, sizeof(tgt)) != 0) {
                print_usage(stderr, argv[0]);
                free(pairs);
                free(include);
                free(exclude);
                return EXIT_FAILURE;
            }
            add_rc = pair_add(&pairs, &n_pairs, &cap_pairs, cur, tgt);
            if (add_rc != 0) {
                fprintf(stderr, "%s",
                        add_rc == -2 ? "apt-downgrade: invalid version token\n"
                                     : g_msg->err_oom);
                free(pairs);
                free(include);
                free(exclude);
                return EXIT_FAILURE;
            }
        } else if ((strcmp(argv[i], "--include") == 0 ||
                    strcmp(argv[i], "--package") == 0) &&
                   i + 1 < argc) {
            if (n_inc == cap_inc && filter_grow(&include, &cap_inc) != 0) {
                fprintf(stderr, "%s", g_msg->err_oom);
                free(pairs);
                free(include);
                free(exclude);
                return EXIT_FAILURE;
            }
            include[n_inc++] = argv[++i];
        } else if (strcmp(argv[i], "--exclude") == 0 && i + 1 < argc) {
            if (n_exc == cap_exc && filter_grow(&exclude, &cap_exc) != 0) {
                fprintf(stderr, "%s", g_msg->err_oom);
                free(pairs);
                free(include);
                free(exclude);
                return EXIT_FAILURE;
            }
            exclude[n_exc++] = argv[++i];
        } else {
            print_usage(stderr, argv[0]);
            free(pairs);
            free(include);
            free(exclude);
            return EXIT_FAILURE;
        }
    }

    if (pending_current || n_pairs == 0) {
        print_usage(stderr, argv[0]);
        free(pairs);
        free(include);
        free(exclude);
        return EXIT_FAILURE;
    }

    const char *list_cmd = apt_util_env_hook("APT_DOWNGRADE_LIST_CMD");

    AptPackage *installed = NULL;
    size_t n_inst = 0;
    if (apt_util_load_installed(list_cmd, NULL, &installed, &n_inst) != 0) {
        fprintf(stderr, "%s", g_msg->err_list_open);
        free(pairs);
        free(include);
        free(exclude);
        return EXIT_FAILURE;
    }

    PlannedPkg *planned = NULL;
    size_t n_planned = 0;
    size_t cap_planned = 0;

    for (size_t p = 0; p < n_pairs; ++p) {
        for (size_t i = 0; i < n_inst; ++i) {
            if (strcmp(installed[i].version, pairs[p].current) != 0) {
                continue;
            }
            if (!apt_util_name_allowed(include, n_inc, exclude, n_exc,
                                       installed[i].name)) {
                continue;
            }
            if (n_planned == cap_planned) {
                cap_planned = cap_planned ? cap_planned * 2 : 16;
                PlannedPkg *tmp =
                    realloc(planned, cap_planned * sizeof(PlannedPkg));
                if (!tmp) {
                    fprintf(stderr, "%s", g_msg->err_oom);
                    free(planned);
                    free(installed);
                    free(pairs);
                    free(include);
                    free(exclude);
                    return EXIT_FAILURE;
                }
                planned = tmp;
            }
            strncpy(planned[n_planned].name, installed[i].name,
                    sizeof(planned[n_planned].name) - 1);
            planned[n_planned].name[sizeof(planned[n_planned].name) - 1] = '\0';
            strncpy(planned[n_planned].distribution, installed[i].distribution,
                    sizeof(planned[n_planned].distribution) - 1);
            planned[n_planned]
                .distribution[sizeof(planned[n_planned].distribution) - 1] =
                '\0';
            strncpy(planned[n_planned].target, pairs[p].downgrade,
                    sizeof(planned[n_planned].target) - 1);
            planned[n_planned].target[sizeof(planned[n_planned].target) - 1] =
                '\0';
            n_planned++;
        }
    }

    free(installed);
    free(include);
    free(exclude);

    if (n_planned == 0) {
        if (json_out) {
            print_json_plan(NULL, 0, pairs, n_pairs, NULL);
        } else {
            printf(g_msg->no_packages, pairs[0].current);
        }
        free(planned);
        free(pairs);
        return EXIT_SUCCESS;
    }

    char *command = build_command(planned, n_planned);
    if (assume_yes && command_append_yes(&command) != 0) {
        fprintf(stderr, "%s", g_msg->err_oom);
        free(command);
        free(planned);
        free(pairs);
        return EXIT_FAILURE;
    }

    if (json_out) {
        print_json_plan(planned, n_planned, pairs, n_pairs, command);
        free(command);
        free(planned);
        free(pairs);
        return EXIT_SUCCESS;
    }

    if (n_pairs == 1) {
        printf(g_msg->packages_header, pairs[0].current, n_planned);
    } else {
        printf(g_mm->packages_map_header, n_planned);
    }
    for (size_t i = 0; i < n_planned; ++i) {
        printf("  - %s (%s) -> %s\n", planned[i].name, planned[i].distribution,
               planned[i].target);
    }
    if (n_pairs == 1) {
        printf(g_msg->target_version, pairs[0].downgrade);
    }
    printf(g_msg->command_header, command);

    if (dry_run) {
        printf("%s", g_msg->dry_run_done);
        free(command);
        free(planned);
        free(pairs);
        return EXIT_SUCCESS;
    }

    if (!apt_util_is_root()) {
        fprintf(stderr, "%s", g_msg->err_root);
        free(command);
        free(planned);
        free(pairs);
        return EXIT_FAILURE;
    }

    int confirmed = confirm_install(assume_yes);
    if (confirmed < 0) {
        free(command);
        free(planned);
        free(pairs);
        return EXIT_FAILURE;
    }
    if (confirmed == 0) {
        printf("%s", g_msg->cancelled);
        free(command);
        free(planned);
        free(pairs);
        return EXIT_SUCCESS;
    }

    {
        char **specs = calloc(n_planned, sizeof(char *));
        size_t i;
        int status;
        if (!specs) {
            fprintf(stderr, "%s", g_msg->err_oom);
            free(command);
            free(planned);
            free(pairs);
            return EXIT_FAILURE;
        }
        for (i = 0; i < n_planned; ++i) {
            size_t n = strlen(planned[i].name) + strlen(planned[i].target) + 2;
            specs[i] = malloc(n);
            if (!specs[i]) {
                size_t j;
                fprintf(stderr, "%s", g_msg->err_oom);
                for (j = 0; j < i; ++j) {
                    free(specs[j]);
                }
                free(specs);
                free(command);
                free(planned);
                free(pairs);
                return EXIT_FAILURE;
            }
            snprintf(specs[i], n, "%s=%s", planned[i].name, planned[i].target);
        }
        status = apt_util_apt_install_specs(specs, n_planned, assume_yes);
        for (i = 0; i < n_planned; ++i) {
            free(specs[i]);
        }
        free(specs);
        free(command);
        free(planned);
        free(pairs);
        if (status == -1) {
            fprintf(stderr, "%s", g_msg->err_exec);
            return EXIT_FAILURE;
        }
        if (WIFEXITED(status) && WEXITSTATUS(status) == 0) {
            printf("%s", g_msg->success);
            return EXIT_SUCCESS;
        }
        fprintf(stderr, g_msg->err_status,
                WIFEXITED(status) ? WEXITSTATUS(status) : 1);
        return EXIT_FAILURE;
    }
}

int main(int argc, char *argv[]) {
    init_lang();

    if (argc >= 2 && argv[1][0] != '-') {
        if (strcmp(argv[1], "phasing") == 0) {
            return cmd_phasing(argc - 1, argv + 1, g_lang, g_msg);
        }
        if (strcmp(argv[1], "release") == 0) {
            return cmd_release(argc - 1, argv + 1, g_lang, g_msg);
        }
        if (strcmp(argv[1], "proposed") == 0) {
            return cmd_proposed(argc - 1, argv + 1, g_lang, g_msg);
        }
        if (strcmp(argv[1], "package") == 0) {
            /* shift so argv[0] remains program name for usage */
            argv[1] = argv[0];
            return cmd_package(argc - 1, argv + 1);
        }
        fprintf(stderr, g_mm->err_unknown_cmd, argv[1]);
        return EXIT_FAILURE;
    }

    return cmd_package(argc, argv);
}
