#compdef apt-downgrade

_arguments -C \
  '1:command:(package phasing proposed release)' \
  '--help' '--dry-run' '--json' '--yes' \
  '--current[installed version]:version:' \
  '--downgrade[target version]:version:' \
  '--map[current=target]:map:' \
  '--include[name or glob]:pattern:' \
  '--exclude[name or glob]:pattern:' \
  '--package[alias of --include]:pattern:' \
  '--to[target Ubuntu series]:codename:' \
  '--list-targets' \
  '--apply' \
  '--i-understand-this-can-break-ubuntu' \
  '--allow-essential-changes' \
  '--restore-sources' \
  '--write-plan[path]:file:_files' \
  '--show-pending' \
  '--hold-phased' \
  '--unhold'
