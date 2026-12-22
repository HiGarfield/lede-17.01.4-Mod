#
# Script for sending updates using the DigitalOcean API v2
#.2015 Artem Yakimenko <code at temik dot me>
#.2021 George Giannou <giannoug at gmail dot com>
#
# This script is parsed by dynamic_dns_functions.sh inside send_update() function
#
# using following options from /etc/config/ddns
# option domain   - the domain name managed by DigitalOcean (e.g. example.com)
# option username - the hostname of the domain (e.g. myrouter)
# option password - DigitalOcean personal access token (API key)
# option param_opt - the API domain record ID of the hostname (e.g. 21694203)
#
# variable __IP already defined with the ip-address to use for update
#

[ -z "$CURL" ] && write_log 14 "DigitalOcean communication require cURL. Please install"
[ -z "$domain" ] && write_log 14 "Service section not configured correctly! Missing domain name as 'Domain'"
[ -z "$username" ] && write_log 14 "Service section not configured correctly! Missing hostname as 'Username'"
[ -z "$password" ] && write_log 14 "Service section not configured correctly! Missing personal access token as 'Password'"
[ -z "$param_opt" ] && write_log 14 "Service section not configured correctly! Missing API domain record ID as 'Optional Parameter'"
if ! is_valid_ip "$__IP"; then write_log 14 "Invalid IP address '$__IP'"; fi

local __TYPE __URL __PAYLOAD __STATUS __ERR __CNT __Q_REC
case "$domain" in
	''|*[!A-Za-z0-9._-]*) write_log 14 "Invalid domain '$domain'" ;;
esac
case "$username" in
	''|*[!A-Za-z0-9._@*-]*) write_log 14 "Invalid hostname '$username'" ;;
esac
case "$param_opt" in
	''|*[!A-Za-z0-9_-]*) write_log 14 "Invalid record id '$param_opt'" ;;
esac

if [ "${use_ipv6:-0}" -ne 0 ]; then __TYPE="AAAA"; else __TYPE="A"; fi
__URL="https://api.digitalocean.com/v2/domains/${domain}/records/${param_opt}"
__PAYLOAD="{\"name\":\"$username\",\"data\":\"$__IP\",\"type\":\"$__TYPE\"}"

# validate certificate configuration before starting transfers
if [ "$cacert" = "IGNORE" ]; then
	:
elif [ -f "$cacert" ] || [ -d "$cacert" ]; then
	:
elif [ -n "$cacert" ]; then
	write_log 14 "No valid certificate(s) found at '$cacert' for HTTPS communication"
fi

do_api_call() {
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
	write_log 7 "#> PUT https://api.digitalocean.com/v2/domains/$domain/records/$param_opt"
	__STATUS=$(do_api_call)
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
	*200*) ;;
	*)
		write_log 4 "DigitalOcean reported an error: $__STATUS"
		[ -f "$DATFILE" ] && write_log 7 "$(cat "$DATFILE")"
		return 1
		;;
esac
write_log 7 "DigitalOcean update successful"
return 0
