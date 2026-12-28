# bash completion for apt-downgrade
_apt_downgrade() {
  local cur prev
  COMPREPLY=()
  cur="${COMP_WORDS[COMP_CWORD]}"
  prev="${COMP_WORDS[COMP_CWORD - 1]}"

  local cmds="package phasing proposed release"
  local opts="--help --current --downgrade --map --dry-run --json --yes --include --exclude --package"
  local ph_opts="--help --dry-run --json --yes --include --exclude --package --show-pending --hold-phased --unhold"
  local prop_opts="--help --dry-run --json --yes --include --exclude --package"
  local rel_opts="--help --to --list-targets --dry-run --json --yes --apply --i-understand-this-can-break-ubuntu --allow-essential-changes --restore-sources --write-plan --include --exclude --package"

  if [[ ${COMP_CWORD} -eq 1 ]]; then
    COMPREPLY=($(compgen -W "${cmds} ${opts}" -- "$cur"))
    return 0
  fi

  case "${COMP_WORDS[1]}" in
    phasing)
      COMPREPLY=($(compgen -W "${ph_opts}" -- "$cur"))
      ;;
    proposed)
      COMPREPLY=($(compgen -W "${prop_opts}" -- "$cur"))
      ;;
    release)
      COMPREPLY=($(compgen -W "${rel_opts}" -- "$cur"))
      ;;
    *)
      COMPREPLY=($(compgen -W "${opts}" -- "$cur"))
      ;;
  esac
}
complete -F _apt_downgrade apt-downgrade
