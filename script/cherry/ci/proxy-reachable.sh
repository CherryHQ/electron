#!/usr/bin/env bash
# Exit 0 when the host HTTP proxy ($CHERRY_HOST_PROXY, e.g. http://127.0.0.1:6152)
# is set and accepting connections; the Linux container and Windows VM reach the
# same proxy port through their host gateway addresses.
[ -n "${CHERRY_HOST_PROXY:-}" ] || exit 1
hostport=${CHERRY_HOST_PROXY#*://}
hostport=${hostport%%/*}
nc -z -G 2 "${hostport%:*}" "${hostport##*:}" >/dev/null 2>&1
