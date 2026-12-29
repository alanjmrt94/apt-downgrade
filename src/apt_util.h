#ifndef APT_DOWNGRADE_APT_UTIL_H
#define APT_DOWNGRADE_APT_UTIL_H

#include <stddef.h>
#include <stdio.h>

typedef struct {
    char name[256];
    char distribution[256];
    char version[256];
} AptPackage;

/* True if process should be treated as root (honours APT_DOWNGRADE_FORCE_NONROOT). */
int apt_util_is_root(void);

/* Spawn flags for apt_util_spawn. */
#define APT_UTIL_SPAWN_CAPTURE 1
#define APT_UTIL_SPAWN_NULL_STDOUT 2
#define APT_UTIL_SPAWN_NULL_STDERR 4

/* fork + execve (PATH lookup). Returns wait status like waitpid, or -1. */
int apt_util_spawn(char *const argv[], int flags, char **out);

/* Same as spawn, honouring APT_DOWNGRADE_CMD_TIMEOUT when numeric. */
int apt_util_spawn_timeout(char *const argv[], int flags, char **out);

/* Run a test hook without a shell (whitespace argv; rejects metacharacters). */
int apt_util_run_capture(const char *cmd, char **out);

/* apt-cache policy for pkg, or POLICY_CMD hook. */
int apt_util_capture_policy(const char *pkg, char **out);

/* apt install --allow-downgrades [ -y ] specs...  specs are name=ver. */
int apt_util_apt_install_specs(char **specs, size_t count, int assume_yes);

/* dpkg --compare-versions a op b → 1 if true, 0 if false, -1 on error. */
int apt_util_version_compare(const char *a, const char *op, const char *b);

/* Parse one apt list --installed line. If target_version is NULL, accept any. */
int apt_util_parse_list_line(const char *line, const char *target_version,
                             AptPackage *out);

/* list_hook NULL → apt list --installed. Otherwise a no-shell hook. */
int apt_util_load_installed(const char *list_hook, const char *target_version,
                            AptPackage **packages, size_t *count);

void apt_util_json_escape_print(FILE *out, const char *s);

/* Ubuntu series helpers (older index = older release). */
int apt_util_series_index(const char *codename);
const char *apt_util_series_name(int index);
int apt_util_series_count(void);
const char *apt_util_series_version_id(const char *codename);
const char *apt_util_series_pretty(const char *codename);
int apt_util_read_os_codename(char *buf, size_t buflen);

/* Essential / critical package names that must not be auto-removed. */
int apt_util_is_essential_name(const char *name);

/* True if URI/source line looks like Ubuntu archive. */
int apt_util_source_is_ubuntu(const char *line);

/* Exact or fnmatch(3) glob match (FNM_PATHNAME off). */
int apt_util_name_match(const char *pattern, const char *name);

/* include/exclude filters; empty include = allow all. Supports globs. */
int apt_util_name_allowed(char **include, size_t n_inc, char **exclude,
                          size_t n_exc, const char *name);

/* Capture a no-shell hook; wraps with timeout when CMD_TIMEOUT is set. */
int apt_util_run_capture_timeout(const char *cmd, char **out);

/* Progress on stderr when APT_DOWNGRADE_PROGRESS=1 or stderr is a TTY. */
void apt_util_progress(size_t i, size_t total, const char *label);

/* Append apply log line; dir from APT_DOWNGRADE_LOG_DIR or /var/log/... or . */
int apt_util_log_apply(const char *line);

/* Mirror reachability for suite (skip if APT_DOWNGRADE_SKIP_MIRROR_CHECK=1). */
int apt_util_mirror_ok(const char *codename);

/* Test-only env hooks: honoured only if APT_DOWNGRADE_ALLOW_HOOKS=1. */
const char *apt_util_env_hook(const char *name);

/* Debian package name / version tokens safe to pass to apt. */
int apt_util_pkg_name_ok(const char *name);
int apt_util_pkg_ver_ok(const char *ver);

/* archive.ubuntu.com on amd64/i386; ports.ubuntu.com otherwise. */
const char *apt_util_ubuntu_archive_host(void);

/* True if `token` appears as a suite/pocket name, not a substring. */
int apt_util_suite_token_in(const char *line, const char *token);

#endif
