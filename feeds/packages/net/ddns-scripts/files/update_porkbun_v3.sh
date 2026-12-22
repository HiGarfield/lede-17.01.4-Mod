#
#.Distributed under the terms of the GNU General Public License (GPL) version 2.0
#.2024 Ansel Horn <dev@cahorn.net>
#
# Script for DDNS support via Porkbun's v3 API for the OpenWrt ddns-scripts package.
# "username" and "password" must be set to the Porkbun API key and secret key.
# Existing CNAME and ALIAS records are never modified or deleted.
#
# This script is parsed by dynamic_dns_functions.sh inside send_update() function
#
# variable __IP already defined with the ip-address to use for update
#

. /usr/share/libubox/jshn.sh

__API="https://api.porkbun.com/api/json/v3"

[ -z "$CURL" ] && write_log 14 "Porkbun communication require cURL. Please install"
[ -z "$domain" ] && write_log 14 "Service section not configured correctly! Missing 'domain'"
[ -z "$username" ] && write_log 14 "Service section not configured correctly! Missing 'username'"
[ -z "$password" ] && write_log 14 "Service section not configured correctly! Missing 'password'"

local __DOMAIN __SUBDOMAIN __TYPE __ADDR __STATUS __ERR __CNT __ID __REQUEST __RESPONSE
local __RNAME __RTYPE __RID __RCONTENT __KEYS __KEY __FOUND __CMP

case "$domain" in
	''|*[!A-Za-z0-9._-]*) write_log 14 "Invalid domain '$domain'" ;;
esac
case "$domain" in
	*.*) ;;
	*) write_log 14 "Invalid domain '$domain' - must contain a dot" ;;
esac
case "$domain" in
	.*|*.|*..*) write_log 14 "Invalid domain '$domain'" ;;
esac

# split FQDN into registrable domain and subdomain (last two labels)
__REST="${domain%.*}"
__LAST="${domain##*.}"
__PREV="${__REST##*.}"
__DOMAIN="${__PREV}.${__LAST}"
if [ "$domain" = "$__DOMAIN" ]; then
	__SUBDOMAIN=""
else
	__SUBDOMAIN="${domain%.${__DOMAIN}}"
fi
case "$__DOMAIN" in
	*[!A-Za-z0-9.-]*) write_log 14 "Invalid domain '$__DOMAIN'" ;;
esac
case "$__SUBDOMAIN" in
	*[!A-Za-z0-9._-]*) write_log 14 "Invalid subdomain '$__SUBDOMAIN'" ;;
esac

if [ "${use_ipv6:-0}" -eq 1 ]; then
	__ADDR=""
	expand_ipv6 "$__IP" __ADDR || write_log 14 "Invalid IPv6 address '$__IP'"
	__TYPE="AAAA"
else
	__ADDR="$__IP"
	__TYPE="A"
fi

# validate certificate configuration before transfers
if [ "$cacert" = "IGNORE" ]; then
	:
elif [ -f "$cacert" ] || [ -d "$cacert" ]; then
	:
elif [ -n "$cacert" ]; then
	write_log 14 "No valid certificate(s) found at '$cacert' for HTTPS communication"
fi

do_api_request() {
	local __EP="$1" __DATA="$2"
	set -- "$CURL" -sS -X POST \
		-H "Content-Type: application/json" \
		-o "$DATFILE" --stderr "$ERRFILE" \
		-w '%{http_code}' \
		--data "$__DATA"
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
	set -- "$@" "$__API$__EP"
	"$@"
}

api_call() {
	local __EP="$1" __DATA="$2"
	__CNT=0
	while : ; do
		write_log 7 "Porkbun API endpoint: $__API$__EP"
		__STATUS=$(do_api_request "$__EP" "$__DATA")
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
			write_log 4 "Porkbun reported HTTP error: $__STATUS"
			[ -f "$DATFILE" ] && write_log 7 "$(cat "$DATFILE")"
			return 1
			;;
	esac
	json_init
	json_load "$(cat "$DATFILE")" >/dev/null 2>&1
	json_get_var __STATUS status
	[ "$__STATUS" = "SUCCESS" ] || {
		write_log 4 "Porkbun API request failed: $__STATUS"
		[ -f "$DATFILE" ] && write_log 7 "$(cat "$DATFILE")"
		return 1
	}
	return 0
}

json_auth() {
	json_init
	json_add_string apikey "$username"
	json_add_string secretapikey "$password"
}

# look up existing A/AAAA record
json_auth
__REQUEST=$(json_dump)
api_call "/dns/retrieve/$__DOMAIN" "$__REQUEST" || return 1

__ID=""
__FOUND=0
__KEYS=""
json_select records >/dev/null 2>&1 && {
	json_get_keys __KEYS
	for __KEY in $__KEYS; do
		json_select "$__KEY" >/dev/null 2>&1 || continue
		json_get_var __RNAME name
		json_get_var __RTYPE type
		json_get_var __RID id
		json_get_var __RCONTENT content
		json_select .. >/dev/null 2>&1
		if [ "$__RNAME" = "$domain" -a "$__RTYPE" = "$__TYPE" ]; then
			__ID="$__RID"
			__FOUND=1
			break
		fi
	done
}

if [ -n "$__ID" ]; then
	case "$__ID" in
		*[!A-Za-z0-9_-]*) write_log 14 "Invalid Porkbun record id '$__ID'" ;;
	esac
	if [ "${use_ipv6:-0}" -eq 1 ]; then
		__CMP=""
		expand_ipv6 "$__RCONTENT" __CMP >/dev/null 2>&1
		if [ "$__CMP" = "$__ADDR" ]; then
			write_log 7 "Porkbun record already up to date"
			return 0
		fi
	else
		[ "$__RCONTENT" = "$__ADDR" ] && {
			write_log 7 "Porkbun record already up to date"
			return 0
		}
	fi
fi

# build update/create payload
json_auth
json_add_string name "$__SUBDOMAIN"
json_add_string type "$__TYPE"
json_add_string content "$__ADDR"
__REQUEST=$(json_dump)

if [ -n "$__ID" ]; then
	write_log 7 "Updating existing Porkbun record $__ID"
	api_call "/dns/edit/$__DOMAIN/$__ID" "$__REQUEST" || return 1
else
	write_log 7 "Creating new Porkbun $__TYPE record"
	api_call "/dns/create/$__DOMAIN" "$__REQUEST" || return 1
fi

write_log 7 "Porkbun update successful"
return 0
