#!/bin/bash
# Give a reviewer an ordinary account on the machine, or take it away. Run as
# root, after `setup.sh install`.
#
#   sudo ae/admin/reviewer.sh add USER < public-keys
#   sudo ae/admin/reviewer.sh remove USER       deletes the account and its home
#
# "add" creates USER without a password, in the group vecmap-ae. SSH accepts only
# the public keys from the input (one per line) and forwards no ports. Run it
# again to replace the keys. The account gets its own copy of this repository in
# ~/vecmap-artifact that uses our programs (build/bin) and data. The group may
# read the data and write the two stores that the servers open read-write.
set -euo pipefail
export PATH=/usr/sbin:/usr/bin:/sbin:/bin
GROUP=vecmap-ae
source "$(dirname "$0")/../lib.sh"

[[ $EUID -eq 0 ]] || die "run this as root"
[[ $# -eq 2 && $2 =~ ^[a-z][a-z0-9-]{0,30}$ ]] || { sed -n '2,13p' "$0" >&2; exit 2; }
ACTION=$1 NAME=$2
getent group "$GROUP" >/dev/null || die "run ae/admin/setup.sh install first"

# Only accounts that this script created: they carry this comment.
COMMENT="VecMap artifact evaluation"
if id "$NAME" >/dev/null 2>&1; then
  [[ $(getent passwd "$NAME" | cut -d: -f5) == "$COMMENT"* ]] || die "$NAME exists and is not a reviewer account"
  EXISTS=1
else
  EXISTS=0
fi

# Let the group pass through the directories above a path, without listing them.
open_path() {
  local dir
  dir=$(dirname "$(realpath "$1")")
  while [[ $dir != / ]]; do
    runuser -u "$NAME" -- test -x "$dir" || setfacl -m "g:$GROUP:x" "$dir"
    dir=$(dirname "$dir")
  done
}
grant() {  # PERMISSIONS PATH
  [[ -e $2 ]] || die "$2 does not exist; see ae/config.env"
  open_path "$2"
  if [[ $1 == rX ]] && runuser -u "$NAME" -- test -r "$2" && [[ ! -d $2 ]]; then return; fi
  setfacl -R -m "g:$GROUP:$1" "$2"
  # Files that a server creates later stay accessible to the group.
  if [[ $1 == rwX && -d $2 ]]; then find "$2" -type d -exec setfacl -d -m "g:$GROUP:rwX" {} +; fi
}

add() {
  local keys home copy
  keys=$(grep -E '^(ssh-ed25519|ssh-rsa|ecdsa-sha2-[a-z0-9-]+|sk-[a-z0-9@.-]+) [A-Za-z0-9+/=]+( .*)?$') ||
    die "no public key on the input"
  load_config
  if [[ $EXISTS == 0 ]]; then useradd --create-home --shell /bin/bash --comment "$COMMENT" "$NAME"; fi
  usermod -aG "$GROUP" "$NAME"
  home=$(getent passwd "$NAME" | cut -d: -f6) copy=$home/vecmap-artifact
  chmod 700 "$home"
  install -d -m 700 -o "$NAME" -g "$NAME" "$home/.ssh"
  # Key type and key only: the comment of a key often names a person.
  awk '{print "restrict,pty", $1, $2}' <<< "$keys" > "$home/.ssh/authorized_keys"
  chown "$NAME:$NAME" "$home/.ssh/authorized_keys"
  chmod 600 "$home/.ssh/authorized_keys"
  loginctl enable-linger "$NAME"   # runs in tmux survive a lost connection

  grant rX "$AE_BIN"
  grant rX "$AE_GRAPH_RW_DATA"; grant rX "$AE_GRAPH_RW_CACHE.0"
  grant rX "$AE_M_INTERP_BTF"; grant rX "$AE_M_INTERP_INPUT"
  grant rX "$AE_GRAPH_DB_SNB"; grant rX "$AE_EMBED_LOOKUP_QUERY_DIR/query.bin"
  grant rwX "$AE_GRAPH_DB_STORE"; grant rwX "$AE_EMBED_LOOKUP_STORE"

  if [[ ! -e $copy ]]; then
    git clone --quiet --depth 1 --upload-pack "git -c safe.directory='*' upload-pack" \
      "file://$AE_ROOT" "$copy"
    # The programs and the data are ours; results stay in the reviewer's copy.
    printf '%s\n' "AE_DATA=$AE_DATA" "AE_EMBED_LOOKUP_QUERY_DIR=$AE_EMBED_LOOKUP_QUERY_DIR" \
      ": \"\${AE_BIN:=$AE_BIN}\"" > "$copy/ae/config.env"
    chown -R "$NAME:$NAME" "$copy"
  fi
  say "$NAME can log in with $(wc -l < "$home/.ssh/authorized_keys") key(s)"
}

remove() {
  [[ $EXISTS == 1 ]] || die "no account $NAME"
  loginctl disable-linger "$NAME" || true
  loginctl terminate-user "$NAME" 2>/dev/null || true
  sleep 1
  userdel --remove "$NAME"
  say "removed $NAME; the group $GROUP keeps its access to the data"
}

case "$ACTION" in
  add) add ;;
  remove) remove ;;
  *) die "unknown action $ACTION" ;;
esac
