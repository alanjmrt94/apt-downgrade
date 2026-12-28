#ifndef APT_DOWNGRADE_MODE_MSGS_H
#define APT_DOWNGRADE_MODE_MSGS_H

#include "i18n.h"

/* Strings for phasing/release/extras. EN/ES/PT/FR/DE; others → EN. */
typedef struct {
    const char *modes_header;
    const char *modes_package;
    const char *modes_phasing;
    const char *modes_release;
    const char *modes_proposed;
    const char *opt_map;
    const char *opt_to;
    const char *opt_list_targets;
    const char *opt_understand;
    const char *opt_allow_essential;
    const char *opt_restore_sources;
    const char *opt_write_plan;
    const char *opt_include;
    const char *opt_exclude;
    const char *opt_package;
    const char *opt_hold_phased;
    const char *opt_unhold;
    const char *opt_show_pending;
    const char *packages_map_header;
    const char *phasing_header;
    const char *phasing_none;
    const char *phasing_item;
    const char *phasing_pending_header;
    const char *phasing_pending_item;
    const char *phasing_hold_done;
    const char *release_warn;
    const char *release_header;
    const char *release_need_flag;
    const char *release_blocked;
    const char *release_comment;
    const char *release_pin;
    const char *release_remove;
    const char *release_targets;
    const char *release_restored;
    const char *release_probe_empty;
    const char *release_mirror_fail;
    const char *release_simulate_fail;
    const char *release_partial_state;
    const char *release_temp_left;
    const char *err_comment_source;
    const char *err_unknown_cmd;
    const char *err_codename;
    const char *err_not_older;
    const char *err_os_release;
    const char *err_policy;
    const char *err_write_plan;
    const char *plan_written;
    const char *simulate_header;
    const char *log_written;
    const char *progress_label;
    const char *proposed_header;
    const char *proposed_none;
    const char *proposed_item;
    const char *release_identity;
    const char *release_sources_kept;
} ModeMessages;

const ModeMessages *mode_msgs(Lang lang);

#endif
