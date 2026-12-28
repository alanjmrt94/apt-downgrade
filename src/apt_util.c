#include "apt_util.h"

#include <ctype.h>
#include <fnmatch.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

static const char *SERIES[] = {
    "focal", "jammy", "noble", "plucky", "questing", "resolute", "stonking",
};

static const char *ESSENTIAL_NAMES[] = {
    "libc6",           "libc-bin",      "libgcc-s1",   "base-files",
    "base-passwd",     "bash",          "coreutils",   "dash",
    "debianutils",     "diffutils",     "dpkg",        "findutils",
    "grep",            "gzip",          "hostname",    "init-system-helpers",
    "ncurses-base",    "ncurses-bin",   "perl-base",   "sed",
    "tar",             "util-linux",    "apt",         "apt-utils",
    "ubuntu-minimal",  "ubuntu-standard", "linux-base",
};

int apt_util_is_root(void) {
    const char *force = getenv("APT_DOWNGRADE_FORCE_NONROOT");
    if (force != NULL && force[0] != '\0' && strcmp(force, "0") != 0) {
        return 0;
    }
    return geteuid() == 0;
}

int apt_util_run_capture(const char *cmd, char **out) {
    *out = NULL;
    FILE *fp = popen(cmd, "r");
    if (!fp) {
        return -1;
    }

    size_t cap = 4096;
    size_t len = 0;
    char *buf = malloc(cap);
    if (!buf) {
        pclose(fp);
        return -1;
    }

    char tmp[1024];
    while (fgets(tmp, sizeof(tmp), fp)) {
        size_t n = strlen(tmp);
        if (len + n + 1 >= cap) {
            cap = (len + n + 1) * 2;
            char *nb = realloc(buf, cap);
            if (!nb) {
                free(buf);
                pclose(fp);
                return -1;
            }
            buf = nb;
        }
        memcpy(buf + len, tmp, n);
        len += n;
        buf[len] = '\0';
    }

    int st = pclose(fp);
    *out = buf;
    if (st == -1) {
        return -1;
    }
    if (WIFEXITED(st)) {
        return WEXITSTATUS(st);
    }
    return -1;
}

int apt_util_version_compare(const char *a, const char *op, const char *b) {
    char cmd[1024];
    snprintf(cmd, sizeof(cmd), "dpkg --compare-versions %s %s %s", a, op, b);
    int st = system(cmd);
    if (st == -1) {
        return -1;
    }
    if (WIFEXITED(st) && WEXITSTATUS(st) == 0) {
        return 1;
    }
    return 0;
}

int apt_util_parse_list_line(const char *line, const char *target_version,
                             AptPackage *out) {
    const char *slash = strchr(line, '/');
    if (!slash) {
        return 0;
    }

    const char *now_marker = strstr(slash, ",now ");
    if (!now_marker) {
        return 0;
    }

    const char *version_start = now_marker + 5;
    const char *space_after_version = strchr(version_start, ' ');
    if (!space_after_version) {
        return 0;
    }

    size_t version_len = (size_t)(space_after_version - version_start);
    if (version_len == 0 || version_len >= sizeof(out->version)) {
        return 0;
    }

    char version[256];
    memcpy(version, version_start, version_len);
    version[version_len] = '\0';

    if (target_version != NULL && strcmp(version, target_version) != 0) {
        return 0;
    }

    size_t name_len = (size_t)(slash - line);
    size_t distro_len = (size_t)(now_marker - (slash + 1));
    if (name_len == 0 || distro_len == 0 || name_len >= sizeof(out->name) ||
        distro_len >= sizeof(out->distribution)) {
        return 0;
    }

    memcpy(out->name, line, name_len);
    out->name[name_len] = '\0';
    memcpy(out->distribution, slash + 1, distro_len);
    out->distribution[distro_len] = '\0';
    memcpy(out->version, version, version_len + 1);
    return 1;
}

int apt_util_load_installed(const char *list_cmd, const char *target_version,
                            AptPackage **packages, size_t *count) {
    *packages = NULL;
    *count = 0;

    FILE *fp = popen(list_cmd, "r");
    if (!fp) {
        return -1;
    }

    size_t capacity = 0;
    char line[2048];
    while (fgets(line, sizeof(line), fp)) {
        if (strncmp(line, "Listing", 7) == 0 || line[0] == '\n' ||
            line[0] == '\0') {
            continue;
        }
        size_t len = strlen(line);
        if (len > 0 && line[len - 1] == '\n') {
            line[len - 1] = '\0';
        }

        AptPackage pkg;
        if (!apt_util_parse_list_line(line, target_version, &pkg)) {
            continue;
        }

        if (*count == capacity) {
            capacity = capacity ? capacity * 2 : 32;
            AptPackage *tmp = realloc(*packages, capacity * sizeof(AptPackage));
            if (!tmp) {
                free(*packages);
                *packages = NULL;
                pclose(fp);
                return -1;
            }
            *packages = tmp;
        }
        (*packages)[(*count)++] = pkg;
    }

    int st = pclose(fp);
    if (st == -1) {
        free(*packages);
        *packages = NULL;
        *count = 0;
        return -1;
    }
    return 0;
}

void apt_util_json_escape_print(FILE *out, const char *s) {
    fputc('"', out);
    for (; *s; ++s) {
        unsigned char c = (unsigned char)*s;
        if (c == '"' || c == '\\') {
            fputc('\\', out);
            fputc((char)c, out);
        } else if (c == '\n') {
            fputs("\\n", out);
        } else if (c == '\r') {
            fputs("\\r", out);
        } else if (c == '\t') {
            fputs("\\t", out);
        } else if (c < 0x20) {
            fprintf(out, "\\u%04x", c);
        } else {
            fputc((char)c, out);
        }
    }
    fputc('"', out);
}

int apt_util_series_count(void) {
    return (int)(sizeof(SERIES) / sizeof(SERIES[0]));
}

const char *apt_util_series_name(int index) {
    if (index < 0 || index >= apt_util_series_count()) {
        return NULL;
    }
    return SERIES[index];
}

const char *apt_util_series_version_id(const char *codename) {
    if (!codename) {
        return NULL;
    }
    if (strcmp(codename, "focal") == 0) {
        return "20.04";
    }
    if (strcmp(codename, "jammy") == 0) {
        return "22.04";
    }
    if (strcmp(codename, "noble") == 0) {
        return "24.04";
    }
    if (strcmp(codename, "plucky") == 0) {
        return "25.04";
    }
    if (strcmp(codename, "questing") == 0) {
        return "25.10";
    }
    if (strcmp(codename, "resolute") == 0) {
        return "26.04";
    }
    if (strcmp(codename, "stonking") == 0) {
        return "26.10";
    }
    return NULL;
}

const char *apt_util_series_pretty(const char *codename) {
    if (!codename) {
        return NULL;
    }
    if (strcmp(codename, "focal") == 0) {
        return "Focal Fossa";
    }
    if (strcmp(codename, "jammy") == 0) {
        return "Jammy Jellyfish";
    }
    if (strcmp(codename, "noble") == 0) {
        return "Noble Numbat";
    }
    if (strcmp(codename, "plucky") == 0) {
        return "Plucky Puffin";
    }
    if (strcmp(codename, "questing") == 0) {
        return "Questing Quokka";
    }
    if (strcmp(codename, "resolute") == 0) {
        return "Resolute Raccoon";
    }
    if (strcmp(codename, "stonking") == 0) {
        return "Stonking Stingray";
    }
    return NULL;
}

int apt_util_series_index(const char *codename) {
    if (!codename) {
        return -1;
    }
    for (int i = 0; i < apt_util_series_count(); ++i) {
        if (strcmp(SERIES[i], codename) == 0) {
            return i;
        }
    }
    return -1;
}

int apt_util_read_os_codename(char *buf, size_t buflen) {
    const char *path = getenv("APT_DOWNGRADE_OS_RELEASE");
    if (!path || path[0] == '\0') {
        path = "/etc/os-release";
    }
    FILE *fp = fopen(path, "r");
    if (!fp) {
        return -1;
    }
    char line[512];
    int found = 0;
    while (fgets(line, sizeof(line), fp)) {
        if (strncmp(line, "VERSION_CODENAME=", 17) == 0) {
            const char *v = line + 17;
            while (*v == '"' || *v == '\'') {
                v++;
            }
            size_t n = strcspn(v, "\"'\n\r");
            if (n >= buflen) {
                n = buflen - 1;
            }
            memcpy(buf, v, n);
            buf[n] = '\0';
            found = 1;
            break;
        }
    }
    fclose(fp);
    return found ? 0 : -1;
}

int apt_util_is_essential_name(const char *name) {
    if (!name) {
        return 0;
    }
    for (size_t i = 0; i < sizeof(ESSENTIAL_NAMES) / sizeof(ESSENTIAL_NAMES[0]);
         ++i) {
        if (strcmp(ESSENTIAL_NAMES[i], name) == 0) {
            return 1;
        }
    }
    if (strncmp(name, "linux-image-", 12) == 0 ||
        strncmp(name, "linux-headers-", 14) == 0 ||
        strncmp(name, "linux-modules-", 14) == 0) {
        return 1;
    }
    return 0;
}

int apt_util_source_is_ubuntu(const char *line) {
    if (!line) {
        return 0;
    }
    while (*line && isspace((unsigned char)*line)) {
        line++;
    }
    if (*line == '#' || *line == '\0') {
        return 0;
    }
    if (strstr(line, "archive.ubuntu.com") || strstr(line, "security.ubuntu.com") ||
        strstr(line, "ports.ubuntu.com") || strstr(line, "azure.archive.ubuntu.com") ||
        strstr(line, "mirror.ubuntu.com") || strstr(line, "ubuntu.com/ubuntu")) {
        return 1;
    }
    return 0;
}

int apt_util_name_match(const char *pattern, const char *name) {
    if (!pattern || !name) {
        return 0;
    }
    if (strcmp(pattern, name) == 0) {
        return 1;
    }
    return fnmatch(pattern, name, 0) == 0;
}

int apt_util_name_allowed(char **include, size_t n_inc, char **exclude,
                          size_t n_exc, const char *name) {
    for (size_t i = 0; i < n_exc; ++i) {
        if (apt_util_name_match(exclude[i], name)) {
            return 0;
        }
    }
    if (n_inc == 0) {
        return 1;
    }
    for (size_t i = 0; i < n_inc; ++i) {
        if (apt_util_name_match(include[i], name)) {
            return 1;
        }
    }
    return 0;
}

int apt_util_run_capture_timeout(const char *cmd, char **out) {
    const char *to = getenv("APT_DOWNGRADE_CMD_TIMEOUT");
    if (!to || to[0] == '\0' || strcmp(to, "0") == 0) {
        return apt_util_run_capture(cmd, out);
    }
    /* timeout N sh -c 'cmd' */
    size_t need = strlen(cmd) * 4 + 64;
    char *quoted = malloc(need);
    if (!quoted) {
        return -1;
    }
    size_t j = 0;
    quoted[j++] = '\'';
    for (const char *p = cmd; *p && j + 4 < need; ++p) {
        if (*p == '\'') {
            quoted[j++] = '\'';
            quoted[j++] = '\\';
            quoted[j++] = '\'';
            quoted[j++] = '\'';
        } else {
            quoted[j++] = *p;
        }
    }
    quoted[j++] = '\'';
    quoted[j] = '\0';
    char *wrapped = malloc(strlen(to) + strlen(quoted) + 32);
    if (!wrapped) {
        free(quoted);
        return -1;
    }
    sprintf(wrapped, "timeout %s sh -c %s", to, quoted);
    free(quoted);
    int st = apt_util_run_capture(wrapped, out);
    free(wrapped);
    return st;
}

void apt_util_progress(size_t i, size_t total, const char *label) {
    const char *force = getenv("APT_DOWNGRADE_PROGRESS");
    int show = 0;
    if (force && force[0] != '\0' && strcmp(force, "0") != 0) {
        show = 1;
    } else if (isatty(STDERR_FILENO)) {
        show = 1;
    }
    if (!show || total == 0) {
        return;
    }
    if (i == 0 || i == total || (i % 25) == 0) {
        fprintf(stderr, "\r%s %zu/%zu", label ? label : "…", i, total);
        if (i == total) {
            fputc('\n', stderr);
        }
        fflush(stderr);
    }
}

int apt_util_log_apply(const char *line) {
    const char *dir = getenv("APT_DOWNGRADE_LOG_DIR");
    char path[768];
    if (dir && dir[0] != '\0') {
        snprintf(path, sizeof(path), "%s/apt-downgrade.log", dir);
        mkdir(dir, 0755);
    } else if (apt_util_is_root()) {
        mkdir("/var/log/apt-downgrade", 0755);
        snprintf(path, sizeof(path), "/var/log/apt-downgrade/apply.log");
    } else {
        snprintf(path, sizeof(path), "./apt-downgrade-apply.log");
    }
    FILE *fp = fopen(path, "a");
    if (!fp) {
        return -1;
    }
    time_t now = time(NULL);
    struct tm tm;
    localtime_r(&now, &tm);
    char ts[64];
    strftime(ts, sizeof(ts), "%Y-%m-%dT%H:%M:%S", &tm);
    fprintf(fp, "%s %s\n", ts, line ? line : "");
    fclose(fp);
    return 0;
}

int apt_util_mirror_ok(const char *codename) {
    const char *skip = getenv("APT_DOWNGRADE_SKIP_MIRROR_CHECK");
    if (skip && skip[0] != '\0' && strcmp(skip, "0") != 0) {
        return 1;
    }
    const char *custom = getenv("APT_DOWNGRADE_MIRROR_CHECK_CMD");
    char *out = NULL;
    int st;
    if (custom && custom[0] != '\0') {
        setenv("TARGET_SUITE", codename ? codename : "", 1);
        st = apt_util_run_capture_timeout(custom, &out);
        unsetenv("TARGET_SUITE");
    } else {
        char cmd[512];
        snprintf(cmd, sizeof(cmd),
                 "curl -fsI --max-time 8 "
                 "http://archive.ubuntu.com/ubuntu/dists/%s/InRelease "
                 ">/dev/null 2>&1 && echo OK",
                 codename ? codename : "");
        st = apt_util_run_capture_timeout(cmd, &out);
    }
    int ok = (st == 0 && out && strstr(out, "OK") != NULL);
    /* If curl missing, treat as ok (don't block offline builders) */
    if (st != 0 && system("command -v curl >/dev/null 2>&1") != 0) {
        ok = 1;
    }
    free(out);
    return ok;
}
