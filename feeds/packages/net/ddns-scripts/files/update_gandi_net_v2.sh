#!/bin/sh
#.Distributed under the terms of the GNU General Public License (GPL) version 2.0
#.Thanks goes to Alex Griffin who provided the original script.
# Gandi LiveDNS v5 API with a Personal Access Token (PAT)
#
# This script is parsed by dynamic_dns_functions.sh inside send_update() function
#
# using following options from /etc/config/ddns
# option domain   - the zone/domain name managed by Gandi (e.g. example.com)
# option username - the record name / subdomain (e.g. myrouter or @)
# option password - Gandi Personal Access Token
#
# variable __IP already defined with the ip-address to use for update
#

[ -z "$CURL" ] && write_log 14 "Gandi communication require cURL. Please install"
[ -z "$domain" ] && write_log 14 "Service section not configured correctly! Missing domain as 'domain'"
[ -z "$username" ] && write_log 14 "Service section not configured correctly! Missing subdomain as 'username'"
[ -z "$password" ] && write_log 14 "Service section not configured correctly! Missing PAT as 'password'"
if ! is_valid_ip "$__IP"; then write_log 14 "Invalid IP address '$__IP'"; fi

local __TTL=600 __RRTYPE __ENDPOINT __URL __PAYLOAD __STATUS __ERR __CNT

case "$domain" in
	''|*[!A-Za-z0-9._-]*) write_log 14 "Invalid domain '$domain'" ;;
esac
case "$username" in
	''|*[!A-Za-z0-9._@*-]*) write_log 14 "Invalid record name '$username'" ;;
esac

if [ "${use_ipv6:-0}" -ne 0 ]; then __RRTYPE="AAAA"; else __RRTYPE="A"; fi
__ENDPOINT="https://api.gandi.net/v5/livedns"
__URL="$__ENDPOINT/domains/$domain/records/$username/$__RRTYPE"
__PAYLOAD="{\"rrset_ttl\":$__TTL,\"rrset_values\":[\"$__IP\"]}"

if [ "$cacert" = "IGNORE" ]; then
	:
elif [ -f "$cacert" ] || [ -d "$cacert" ]; then
	:
elif [ -n "$cacert" ]; then
	write_log 14 "No valid certificate(s) found at '$cacert' for HTTPS communication"
fi

do_gandi_call() {
	set -- "$CURL" -sS -X PUT \
		-H "Authorization: Bearer $password" \
		-H "Content-Type: application/json" \
		-o "$DATFILE" --stderr "$ERRFILE" \
		-w '%{http_code}' \
		-d "$__PAYLOAD"
	if [ "${force_ipversion:-0}" -eq 1 ]; then
		if [ "${use_ipv6:-0}" -eq 0 ]; then set -- "$@" -4; else set -- "$@" -6; fi
	fi
	if [ -n "$bind_network" ]; then
		local __DEVICE
		network_get_physdev __DEVICE "$bind_network" || return 1
		set -- "$@" --interface "$__DEVICE"
	fi
	if [ "$cacert" = "IGNORE" ]; then
		set -- "$@" --insecure
	elif [ -f "$cacert" ]; then
		set -- "$@" --cacert "$cacert"
	elif [ -d "$cacert" ]; then
		set -- "$@" --capath "$cacert"
	fi
	[ -z "$proxy" ] && set -- "$@" --noproxy '*'
	set -- "$@" "$__URL"
	"$@"
}

__CNT=0
while : ; do
	write_log 7 "#> PUT $__URL"
	__STATUS=$(do_gandi_call)
	__ERR=$?
	if [ "$__ERR" -eq 0 ]; then
		break
	fi
	write_log 3 "cURL error: '$__ERR'"
	[ -f "$ERRFILE" ] && write_log 7 "$(cat "$ERRFILE")"
	[ "${VERBOSE:-0}" -gt 1 ] && { write_log 4 "Transfer failed - Verbose Mode: $VERBOSE - NO retry on error"; return 1; }
	__CNT=$(( __CNT + 1 ))
	[ "${retry_count:-0}" -gt 0 -a "$__CNT" -gt "${retry_count:-0}" ] && \
		write_log 14 "Transfer failed after $retry_count retries"
	write_log 4 "Transfer failed - retry $__CNT/$retry_count in $RETRY_SECONDS seconds"
	sleep "$RETRY_SECONDS" &
	PID_SLEEP=$!
	wait "$PID_SLEEP"
	PID_SLEEP=0
done

case "$__STATUS" in
	*201*) ;;
	*)
		write_log 4 "Gandi reported an error: $__STATUS"
		[ -f "$DATFILE" ] && write_log 7 "$(cat "$DATFILE")"
		return 1
		;;
esac
write_log 7 "Gandi LiveDNS update successful"
return 0
