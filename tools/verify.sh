#!/bin/sh

if [ "$#" -lt 2 ]; then
    printf '%s\n' 'Usage: tools/verify.sh build|test BUILD_DIR [arguments...]' >&2
    exit 2
fi

action=$1
directory=$2
shift 2
case "$action" in
    build) set -- cmake --build "$directory" "$@" ;;
    test) set -- ctest --test-dir "$directory" --output-on-failure --no-tests=error "$@" ;;
    *)
        printf 'Unknown verification action: %s\n' "$action" >&2
        exit 2
        ;;
esac

log_dir=${TMPDIR:-/tmp}
log=$(mktemp "${log_dir%/}/mitten-$action.XXXXXXXX") || exit
"$@" >"$log" 2>&1
status=$?
if [ "$status" -ne 0 ]; then
    printf '%s failed (exit %s). Log: %s\n' "$action" "$status" "$log" >&2
elif [ "$action" = test ]; then
    summary=$(grep -E '^100% tests passed([, ]|$)' "$log")
    printf '%s Log: %s\n' "${summary:-Tests passed.}" "$log"
else
    printf 'Build succeeded. Log: %s\n' "$log"
fi
exit "$status"
