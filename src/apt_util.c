#include "apt_util.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <fnmatch.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/utsname.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

extern char **environ;

static int timeout_is_numeric(const char *to);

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
    "systemd",         "udev",            "sudo",
    "passwd",          "login",           "libpam0g",
    "libpam-runtime",  "libpam-modules",
};

int apt_util_is_root(void) {
    const char *force = getenv("APT_DOWNGRADE_FORCE_NONROOT");
    if (force != NULL && force[0] != '\0' && strcmp(force, "0") != 0) {
        return 0;
    }
    return geteuid() == 0;
}

static int hook_has_meta(const char *s) {
    for (; s && *s; ++s) {
        unsigned char c = (unsigned char)*s;
        if (c == '|' || c == '&' || c == ';' || c == '<' || c == '>' ||
            c == '$' || c == '`' || c == '\n' || c == '\r' || c == '(' ||
            c == ')' || c == '{' || c == '}' || c == '\'' || c == '"' ||
            c == '\\' || c == '*' || c == '?' || c == '[' || c == ']' ||
            c == '~' || c == '#') {
            return 1;
        }
    }
    return 0;
}

static int find_executable(const char *file, char *out, size_t out_len) {
    const char *path;
    const char *p;
    if (!file || file[0] == '\0' || !out || out_len == 0) {
        return -1;
    }
    if (strchr(file, '/')) {
        if (access(file, X_OK) != 0) {
            return -1;
        }
        if (strlen(file) >= out_len) {
            return -1;
        }
        snprintf(out, out_len, "%s", file);
        return 0;
    }
    path = getenv("PATH");
    if (!path || path[0] == '\0') {
        path = "/usr/bin:/bin";
    }
    p = path;
    while (*p) {
        const char *colon = strchr(p, ':');
        size_t dlen = colon ? (size_t)(colon - p) : strlen(p);
        int n;
        /* Un componente vacío de PATH no implica el directorio actual. */
        if (dlen == 0) {
            if (!colon) {
                break;
            }
            p = colon + 1;
            continue;
        }
        n = snprintf(out, out_len, "%.*s/%s", (int)dlen, p, file);
        if (n > 0 && (size_t)n < out_len && access(out, X_OK) == 0) {
            return 0;
        }
        if (!colon) {
            break;
        }
        p = colon + 1;
    }
    return -1;
}

static int split_hook(char *buf, char **argv, size_t argv_cap) {
    size_t argc = 0;
    char *p = buf;
    if (!buf || !argv || argv_cap < 2 || hook_has_meta(buf)) {
        return -1;
    }
    while (*p) {
        while (*p == ' ' || *p == '\t') {
            p++;
        }
        if (*p == '\0') {
            break;
        }
        if (argc + 1 >= argv_cap) {
            return -1;
        }
        argv[argc++] = p;
        while (*p && *p != ' ' && *p != '\t') {
            p++;
        }
        if (*p) {
            *p++ = '\0';
        }
    }
    argv[argc] = NULL;
    return argc > 0 ? (int)argc : -1;
}

static int read_fd_all(int fd, char **out) {
    size_t cap = 4096;
    size_t len = 0;
    char *buf = malloc(cap);
    if (!buf) {
        return -1;
    }
    for (;;) {
        char tmp[1024];
        ssize_t n = read(fd, tmp, sizeof(tmp));
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            free(buf);
            return -1;
        }
        if (n == 0) {
            break;
        }
        if (len + (size_t)n + 1 >= cap) {
            char *nb;
            cap = (len + (size_t)n + 1) * 2;
            nb = realloc(buf, cap);
            if (!nb) {
                free(buf);
                return -1;
            }
            buf = nb;
        }
        memcpy(buf + len, tmp, (size_t)n);
        len += (size_t)n;
        buf[len] = '\0';
    }
    *out = buf;
    return 0;
}

int apt_util_spawn(char *const argv[], int flags, char **out) {
    char resolved[PATH_MAX];
    int pipefd[2] = {-1, -1};
    pid_t pid;
    int status = 0;
    if (out) {
        *out = NULL;
    }
    if (!argv || !argv[0] || find_executable(argv[0], resolved, sizeof(resolved)) != 0) {
        return -1;
    }
    if (flags & APT_UTIL_SPAWN_CAPTURE) {
        if (pipe(pipefd) != 0) {
            return -1;
        }
        if (fcntl(pipefd[0], F_SETFD, FD_CLOEXEC) != 0 ||
            fcntl(pipefd[1], F_SETFD, FD_CLOEXEC) != 0) {
            close(pipefd[0]);
            close(pipefd[1]);
            return -1;
        }
    }
    pid = fork();
    if (pid < 0) {
        if (pipefd[0] >= 0) {
            close(pipefd[0]);
            close(pipefd[1]);
        }
        return -1;
    }
    if (pid == 0) {
        int nullfd;
        if (flags & APT_UTIL_SPAWN_CAPTURE) {
            close(pipefd[0]);
            if (dup2(pipefd[1], STDOUT_FILENO) < 0) {
                _exit(127);
            }
            close(pipefd[1]);
        } else if (flags & APT_UTIL_SPAWN_NULL_STDOUT) {
            nullfd = open("/dev/null", O_WRONLY | O_CLOEXEC);
            if (nullfd < 0 || dup2(nullfd, STDOUT_FILENO) < 0) {
                _exit(127);
            }
            close(nullfd);
        }
        if (flags & APT_UTIL_SPAWN_NULL_STDERR) {
            nullfd = open("/dev/null", O_WRONLY | O_CLOEXEC);
            if (nullfd < 0 || dup2(nullfd, STDERR_FILENO) < 0) {
                _exit(127);
            }
            close(nullfd);
        }
        execve(resolved, argv, environ);
        _exit(127);
    }
    if (flags & APT_UTIL_SPAWN_CAPTURE) {
        close(pipefd[1]);
        if (!out || read_fd_all(pipefd[0], out) != 0) {
            close(pipefd[0]);
            waitpid(pid, &status, 0);
            return -1;
        }
        close(pipefd[0]);
    }
    while (waitpid(pid, &status, 0) < 0) {
        if (errno != EINTR) {
            return -1;
        }
    }
    return status;
}

int apt_util_spawn_timeout(char *const argv[], int flags, char **out) {
    const char *to = getenv("APT_DOWNGRADE_CMD_TIMEOUT");
    char *timed[66];
    size_t i = 0;
    size_t n = 0;
    if (!to || to[0] == '\0' || strcmp(to, "0") == 0 || !timeout_is_numeric(to)) {
        return apt_util_spawn(argv, flags, out);
    }
    timed[n++] = "timeout";
    timed[n++] = (char *)to;
    while (argv && argv[i] && n + 1 < sizeof(timed) / sizeof(timed[0])) {
        timed[n++] = argv[i++];
    }
    if (argv && argv[i]) {
        return -1;
    }
    timed[n] = NULL;
    return apt_util_spawn(timed, flags, out);
}

static int wait_to_exitcode(int st) {
    if (st == -1) {
        return -1;
    }
    if (WIFEXITED(st)) {
        return WEXITSTATUS(st);
    }
    return -1;
}

int apt_util_run_capture(const char *cmd, char **out) {
    char *copy;
    char *argv[64];
    int st;
    if (out) {
        *out = NULL;
    }
    if (!cmd || cmd[0] == '\0') {
        return -1;
    }
    copy = strdup(cmd);
    if (!copy) {
        return -1;
    }
    if (split_hook(copy, argv, 64) < 0) {
        free(copy);
        return -1;
    }
    st = apt_util_spawn(argv, APT_UTIL_SPAWN_CAPTURE, out);
    free(copy);
    return wait_to_exitcode(st);
}

int apt_util_version_compare(const char *a, const char *op, const char *b) {
    if (!apt_util_pkg_ver_ok(a) || !apt_util_pkg_ver_ok(b) || !op) {
        return -1;
    }
    if (strcmp(op, "lt") != 0 && strcmp(op, "le") != 0 && strcmp(op, "eq") != 0 &&
        strcmp(op, "ne") != 0 && strcmp(op, "ge") != 0 && strcmp(op, "gt") != 0) {
        return -1;
    }
    {
        char *argv[] = {"dpkg", "--compare-versions", (char *)a, (char *)op,
                        (char *)b, NULL};
        int st = apt_util_spawn(argv, 0, NULL);
        if (st == -1 || !WIFEXITED(st)) {
            return -1;
        }
        if (WEXITSTATUS(st) == 0) {
            return 1;
        }
        if (WEXITSTATUS(st) == 1) {
            return 0;
        }
        return -1;
    }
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

int apt_util_load_installed(const char *list_hook, const char *target_version,
                            AptPackage **packages, size_t *count) {
    char *text = NULL;
    char *line;
    char *next;
    int st;
    size_t capacity = 0;

    *packages = NULL;
    *count = 0;

    if (list_hook && list_hook[0] != '\0') {
        st = apt_util_run_capture(list_hook, &text);
    } else {
        char *argv[] = {"apt", "list", "--installed", NULL};
        st = wait_to_exitcode(apt_util_spawn(
            argv, APT_UTIL_SPAWN_CAPTURE | APT_UTIL_SPAWN_NULL_STDERR, &text));
    }
    if (st != 0 || !text) {
        free(text);
        return -1;
    }

    line = text;
    while (line && *line) {
        size_t len;
        AptPackage pkg;
        next = strchr(line, '\n');
        if (next) {
            *next = '\0';
        }
        len = strlen(line);
        if (len > 0 && line[len - 1] == '\r') {
            line[len - 1] = '\0';
            len--;
        }
        if (strncmp(line, "Listing", 7) == 0 || line[0] == '\0') {
            line = next ? next + 1 : NULL;
            continue;
        }
        if (len >= 2047) {
            line = next ? next + 1 : NULL;
            continue;
        }
        if (!apt_util_parse_list_line(line, target_version, &pkg) ||
            !apt_util_pkg_name_ok(pkg.name) || !apt_util_pkg_ver_ok(pkg.version)) {
            line = next ? next + 1 : NULL;
            continue;
        }
        if (*count == capacity) {
            AptPackage *tmp;
            capacity = capacity ? capacity * 2 : 32;
            tmp = realloc(*packages, capacity * sizeof(AptPackage));
            if (!tmp) {
                free(*packages);
                *packages = NULL;
                *count = 0;
                free(text);
                return -1;
            }
            *packages = tmp;
        }
        (*packages)[(*count)++] = pkg;
        line = next ? next + 1 : NULL;
    }
    free(text);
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
    const char *path = apt_util_env_hook("APT_DOWNGRADE_OS_RELEASE");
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

static int timeout_is_numeric(const char *to) {
    size_t i;
    if (!to || to[0] == '\0') {
        return 0;
    }
    for (i = 0; to[i] != '\0'; ++i) {
        if (to[i] < '0' || to[i] > '9') {
            return 0;
        }
    }
    return 1;
}

int apt_util_run_capture_timeout(const char *cmd, char **out) {
    char *copy;
    char *argv[64];
    int st;
    if (out) {
        *out = NULL;
    }
    if (!cmd || cmd[0] == '\0') {
        return -1;
    }
    copy = strdup(cmd);
    if (!copy) {
        return -1;
    }
    if (split_hook(copy, argv, 64) < 0) {
        free(copy);
        return -1;
    }
    st = apt_util_spawn_timeout(argv, APT_UTIL_SPAWN_CAPTURE, out);
    free(copy);
    return wait_to_exitcode(st);
}

int apt_util_apt_install_specs(char **specs, size_t count, int assume_yes) {
    char **argv;
    size_t n = 0;
    size_t i;
    int st;
    if (!specs || count == 0) {
        return -1;
    }
    argv = calloc(count + 5, sizeof(char *));
    if (!argv) {
        return -1;
    }
    argv[n++] = "apt";
    argv[n++] = "install";
    argv[n++] = "--allow-downgrades";
    if (assume_yes) {
        argv[n++] = "-y";
    }
    for (i = 0; i < count; ++i) {
        if (!specs[i]) {
            free(argv);
            return -1;
        }
        argv[n++] = specs[i];
    }
    argv[n] = NULL;
    st = apt_util_spawn(argv, 0, NULL);
    free(argv);
    return st;
}

int apt_util_capture_policy(const char *pkg, char **out) {
    const char *hook = apt_util_env_hook("APT_DOWNGRADE_POLICY_CMD");
    if (!pkg || !apt_util_pkg_name_ok(pkg)) {
        if (out) {
            *out = NULL;
        }
        return -1;
    }
    if (hook && hook[0] != '\0') {
        setenv("PACKAGE", pkg, 1);
        return apt_util_run_capture_timeout(hook, out);
    }
    {
        char *argv[] = {"apt-cache", "policy", (char *)pkg, NULL};
        return wait_to_exitcode(apt_util_spawn_timeout(
            argv, APT_UTIL_SPAWN_CAPTURE | APT_UTIL_SPAWN_NULL_STDERR, out));
    }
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

static int log_dir_ok(const char *dir) {
    if (!dir || dir[0] != '/' || strstr(dir, "..") != NULL) {
        return 0;
    }
    return 1;
}

int apt_util_log_apply(const char *line) {
    const char *dir = NULL;
    char path[768];
    int fd;
    FILE *fp;
    if (apt_util_env_hook("APT_DOWNGRADE_LOG_DIR")) {
        dir = apt_util_env_hook("APT_DOWNGRADE_LOG_DIR");
    }
    if (dir && log_dir_ok(dir)) {
        snprintf(path, sizeof(path), "%s/apt-downgrade.log", dir);
        mkdir(dir, 0755);
    } else if (apt_util_is_root()) {
        mkdir("/var/log/apt-downgrade", 0755);
        snprintf(path, sizeof(path), "/var/log/apt-downgrade/apply.log");
    } else {
        snprintf(path, sizeof(path), "./apt-downgrade-apply.log");
    }
    fd = open(path, O_WRONLY | O_CREAT | O_APPEND | O_NOFOLLOW | O_CLOEXEC, 0644);
    if (fd < 0) {
        return -1;
    }
    fp = fdopen(fd, "a");
    if (!fp) {
        close(fd);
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
    const char *custom = apt_util_env_hook("APT_DOWNGRADE_MIRROR_CHECK_CMD");
    char *out = NULL;
    int st;
    if (custom && custom[0] != '\0') {
        setenv("TARGET_SUITE", codename ? codename : "", 1);
        st = apt_util_run_capture_timeout(custom, &out);
        unsetenv("TARGET_SUITE");
        {
            int ok = (st == 0 && out && strstr(out, "OK") != NULL);
            free(out);
            return ok;
        }
    }
    {
        char url[512];
        char *argv[] = {"curl", "-fsI", "--max-time", "8", url, NULL};
        snprintf(url, sizeof(url), "https://%s/ubuntu/dists/%s/InRelease",
                 apt_util_ubuntu_archive_host(),
                 codename ? codename : "");
        st = wait_to_exitcode(apt_util_spawn_timeout(
            argv, APT_UTIL_SPAWN_NULL_STDOUT | APT_UTIL_SPAWN_NULL_STDERR,
            NULL));
        return st == 0;
    }
}

const char *apt_util_env_hook(const char *name) {
    const char *allow;
    const char *val;
    if (!name) {
        return NULL;
    }
    allow = getenv("APT_DOWNGRADE_ALLOW_HOOKS");
    if (!allow || strcmp(allow, "1") != 0) {
        return NULL;
    }
    val = getenv(name);
    if (!val || val[0] == '\0') {
        return NULL;
    }
    return val;
}

int apt_util_pkg_name_ok(const char *name) {
    size_t i;
    if (!name || name[0] == '\0') {
        return 0;
    }
    if (!((name[0] >= 'a' && name[0] <= 'z') ||
          (name[0] >= '0' && name[0] <= '9'))) {
        return 0;
    }
    for (i = 1; name[i] != '\0'; ++i) {
        unsigned char c = (unsigned char)name[i];
        if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '+' ||
            c == '.' || c == '-') {
            continue;
        }
        /* optional architecture qualifier: pkg:amd64 */
        if (c == ':') {
            size_t j;
            if (name[i + 1] == '\0') {
                return 0;
            }
            for (j = i + 1; name[j] != '\0'; ++j) {
                unsigned char a = (unsigned char)name[j];
                if (!((a >= 'a' && a <= 'z') || (a >= '0' && a <= '9'))) {
                    return 0;
                }
            }
            return 1;
        }
        return 0;
    }
    return 1;
}

int apt_util_pkg_ver_ok(const char *ver) {
    size_t i;
    if (!ver || ver[0] == '\0') {
        return 0;
    }
    for (i = 0; ver[i] != '\0'; ++i) {
        unsigned char c = (unsigned char)ver[i];
        if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
            (c >= '0' && c <= '9') || c == '.' || c == '+' || c == ':' ||
            c == '~' || c == '-') {
            continue;
        }
        return 0;
    }
    return 1;
}

const char *apt_util_ubuntu_archive_host(void) {
    struct utsname u;
    if (uname(&u) != 0) {
        return "archive.ubuntu.com";
    }
    if (strcmp(u.machine, "x86_64") == 0 || strcmp(u.machine, "amd64") == 0 ||
        strcmp(u.machine, "i386") == 0 || strcmp(u.machine, "i686") == 0) {
        return "archive.ubuntu.com";
    }
    return "ports.ubuntu.com";
}

static int suite_char(unsigned char c) {
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
           (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.';
}

int apt_util_suite_token_in(const char *line, const char *token) {
    size_t tlen;
    const char *p;
    if (!line || !token || token[0] == '\0') {
        return 0;
    }
    tlen = strlen(token);
    p = line;
    while ((p = strstr(p, token)) != NULL) {
        int left_ok = (p == line) || !suite_char((unsigned char)p[-1]);
        int right_ok = !suite_char((unsigned char)p[tlen]);
        if (left_ok && right_ok) {
            return 1;
        }
        p++;
    }
    return 0;
}
