#!/bin/sh
#
#.Distributed under the terms of the GNU General Public License (GPL) version 2.0
#
# script for sending updates to godaddy.com
#.based on GoDaddy.sh v1.0 by Nazar78 @ TeaNazaR.com
#.2017-2018 Christian Schoenebeck <christian dot schoenebeck at gmail dot com>
# GoDaddy Documentation at https://developer.godaddy.com/doc
#
# This script is parsed by dynamic_dns_functions.sh inside send_update() function
#
# using following options from /etc/config/ddns
# option username - "key" as generated at https://developer.godaddy.com/keys/
# option password - "secret" as generated at https://developer.godaddy.com/keys/
# option domain   - "yourdomain.TLD" to update or "hostname@yourdomain.TLD"
#
# variable __IP already defined with the ip-address to use for update
#

# check parameters
[ -z "$CURL" ] && write_log 14 "GoDaddy communication require cURL with SSL support. Please install"
[ -z "$username" ] && write_log 14 "Service section not configured correctly! Missing key as 'username'"
[ -z "$password" ] && write_log 14 "Service section not configured correctly! Missing secret as 'password'"
[ "$use_https" -eq 0 ] && use_https=1	# force HTTPS
if ! is_valid_ip "$__IP"; then write_log 14 "Invalid IP address '$__IP'"; fi

# used variables
local __HOST __DOMAIN __TYPE __URL __PRGBASE __RUNPROG __DATA __IPV6
local __Q_DAT __Q_ERR __Q_CA __Q_DEV __Q_URL __STATUS __AUTH __STATUS_OK
__STATUS_OK=""

# split __HOST __DOMAIN from $domain
# given data:
# @example.com for "domain record"
# host.sub@example.com for a "host record"
__HOST=$(printf '%s' "$domain" | cut -d@ -f1)
__DOMAIN=$(printf '%s' "$domain" | cut -d@ -f2)

# GoDaddy needs:
# __DOMAIN = the base domain i.e. example.com
# __HOST   = host.sub if updating a host record or
# __HOST   = "@" urlencoded "%40" for a domain record
[ -z "$__HOST" -o "$__HOST" = "$__DOMAIN" ] && __HOST="%40"

case "$__DOMAIN" in
	''|*[!A-Za-z0-9._-]*) write_log 14 "Invalid domain '$__DOMAIN'" ;;
esac
case "$__HOST" in
	'%40'|[A-Za-z0-9._-]*) ;;
	*) write_log 14 "Invalid hostname '$__HOST'" ;;
esac
case "$__HOST" in
	*[!A-Za-z0-9._%-]*) write_log 14 "Invalid hostname '$__HOST'" ;;
esac

# set record type
[ "${use_ipv6:-0}" -eq 0 ] && __TYPE="A" || __TYPE="AAAA"

# now we know the url to use
# __URL="https://api.ote-godaddy.com/v1/domains/$__DOMAIN/records/$__TYPE/$__HOST"	# api test server
__URL="https://api.godaddy.com/v1/domains/$__DOMAIN/records/$__TYPE/$__HOST"		# production server

# transfer function to use for godaddy
# all needed variables are set local here
# so we can use them directly
godaddy_transfer() {
	local __CNT=0
	local __ERR __STATUS
	while : ; do
		write_log 7 "#> $__RUNPROG"
		__STATUS=$( set -f; eval "$__RUNPROG" )
		__ERR=$?			# save communication error
		if [ "$__ERR" -eq 0 ]; then
			__STATUS_OK="$__STATUS"
			break	# no error break while
		fi

		write_log 4 "cURL error: '$__ERR'"
		[ -f "$ERRFILE" ] && write_log 7 "$(cat "$ERRFILE")"		# report error

		[ "${VERBOSE:-0}" -gt 1 ] && {
			# VERBOSE > 1 then NO retry
			write_log 4 "Transfer failed - Verbose Mode: $VERBOSE - NO retry on error"
			return 1
		}

		__CNT=$(( __CNT + 1 ))	# increment error counter
		# if error count > retry_count leave here
		[ "${retry_count:-0}" -gt 0 -a "$__CNT" -gt "${retry_count:-0}" ] && \
			write_log 14 "Transfer failed after $retry_count retries"

		write_log 4 "Transfer failed - retry $__CNT/$retry_count in $RETRY_SECONDS seconds"
		sleep "$RETRY_SECONDS" &
		PID_SLEEP=$!
		wait "$PID_SLEEP"	# enable trap-handler
		PID_SLEEP=0
	done

	# handle HTTP error
	case "$__STATUS_OK" in
		''|*[!0-9]*) __STATUS_OK=0 ;;
	esac
	if [ "$__STATUS_OK" -ne 200 ]; then
		write_log 4 "GoDaddy reported an error:"
		[ -f "$DATFILE" ] && write_log 7 "$(cat "$DATFILE")"
		return 1
	fi
	return 0
}

__Q_DAT=$(shell_quote "$DATFILE")
__Q_ERR=$(shell_quote "$ERRFILE")
__Q_CA=$(shell_quote "$cacert")
__Q_URL=$(shell_quote "$__URL")
__AUTH=$(shell_quote "Authorization: sso-key $username:$password")

# Build base command to use
__PRGBASE="$CURL -RsS -w '%{http_code}' -o $__Q_DAT --stderr $__Q_ERR"
# force network/interface-device to use for communication
if [ -n "$bind_network" ]; then
	local __DEVICE
	network_get_physdev __DEVICE "$bind_network" || \
		write_log 13 "Can not detect local device using 'network_get_physdev $bind_network' - Error: '$?'"
	write_log 7 "Force communication via device '$__DEVICE'"
	__Q_DEV=$(shell_quote "$__DEVICE")
	__PRGBASE="$__PRGBASE --interface $__Q_DEV"
fi
# force ip version to use
if [ "${force_ipversion:-0}" -eq 1 ]; then
	[ "${use_ipv6:-0}" -eq 0 ] && __PRGBASE="$__PRGBASE -4" || __PRGBASE="$__PRGBASE -6"	# force IPv4/IPv6
fi
# set certificate parameters
if [ "$cacert" = "IGNORE" ]; then	# idea from Ticket #15327 to ignore server cert
	__PRGBASE="$__PRGBASE --insecure"	# but not empty better to use "IGNORE"
elif [ -f "$cacert" ]; then
	__PRGBASE="$__PRGBASE --cacert $__Q_CA"
elif [ -d "$cacert" ]; then
	__PRGBASE="$__PRGBASE --capath $__Q_CA"
elif [ -n "$cacert" ]; then		# it's not a file and not a directory but given
	write_log 14 "No valid certificate(s) found at '$cacert' for HTTPS communication"
fi
# disable proxy if no set (there might be .wgetrc or .curlrc or wrong environment set)
# or check if libcurl compiled with proxy support
if [ -z "$proxy" ]; then
	__PRGBASE="$__PRGBASE --noproxy $(shell_quote '*')"
elif [ -z "$CURL_PROXY" ]; then
	# if libcurl has no proxy support and proxy should be used then force ERROR
	write_log 13 "cURL: libcurl compiled without Proxy support"
fi
# set headers
__PRGBASE="$__PRGBASE --header $__AUTH"
__PRGBASE="$__PRGBASE --header 'Accept: application/json'"
__PRGBASE="$__PRGBASE --header 'Content-Type: application/json; charset=utf-8'"

# read data from godaddy.com
__RUNPROG="$__PRGBASE --request GET $__Q_URL"
godaddy_transfer || return 1

# HTTP 200 OK, now analyse data and check if update needed
__DATA=$(grep -o '"data"[[:space:]]*:[[:space:]]*"[^"]*"' "$DATFILE" | head -n 1 | sed 's/.*"\([^"]*\)"$/\1/')

# check data
if [ "${use_ipv6:-0}" -eq 0 ]; then
	__DATA=$(printf '%s' "$__DATA" | grep -m 1 -o "$IPV4_REGEX")
else
	__DATA=$(printf '%s' "$__DATA" | grep -m 1 -o "$IPV6_REGEX")
fi

# we got data so verify
if [ -n "$__DATA" ] && is_valid_ip "$__DATA"; then
	# expand IPv6 for compare
	if [ "${use_ipv6:-0}" -eq 1 ]; then
		local __EXP_IP __EXP_DATA
		__EXP_IP=""
		__EXP_DATA=""
		expand_ipv6 "$__IP" __EXP_IP
		expand_ipv6 "$__DATA" __EXP_DATA
		[ "$__EXP_DATA" = "$__EXP_IP" ] && {		# IPv6 no update needed
			write_log 7 "IPv6 at GoDaddy.com already up to date"
			return 0
		}
	else
		[ "$__DATA" = "$__IP" ] && {		# IPv4 no update needed
			write_log 7 "IPv4 at GoDaddy.com already up to date"
			return 0
		}
	fi
fi

# update is needed
# let's build data to send,
# use file to work around double quotes '"' needed for json
cat > "$DATFILE" << EOF
[{"data":"$__IP"}]
EOF

# let's complete transfer command
__RUNPROG="$__PRGBASE --request PUT --data @$__Q_DAT $__Q_URL"

godaddy_transfer || return 1

# HTTP 200 OK
return 0
