#!/bin/sh
#
#.Distributed under the terms of the GNU General Public License (GPL) version 2.0
#
# script for sending updates to cloudflare.com
#.based on Ben Kulbertis cloudflare-update-record.sh found at http://gist.github.com/benkulbertis
#.and on George Johnson's cf-ddns.sh found at https://github.com/gstuartj/cf-ddns.sh
#.2016-2018 Christian Schoenebeck <christian dot schoenebeck at gmail dot com>
# CloudFlare API documentation at https://api.cloudflare.com/
#
# This script is parsed by dynamic_dns_functions.sh inside send_update() function
#
# using following options from /etc/config/ddns
# option username  - your cloudflare e-mail or "Bearer" for API Token authentication
# option password  - cloudflare api key or API Token, you can get it from cloudflare.com/my-account/
# option domain    - "hostname@yourdomain.TLD"	# syntax changed to remove split_FQDN() function and tld_names.dat.gz
# option param_opt - Whether the record is receiving the performance and security benefits of Cloudflare (not empty => false)
#                    Optional: zone_id=<id> dns_record_id=<id> may be given to skip API lookups
#
# variable __IP already defined with the ip-address to use for update
#

# check parameters
[ -z "$CURL" ] && write_log 14 "Cloudflare communication require cURL with SSL support. Please install"
[ -z "$username" ] && write_log 14 "Service section not configured correctly! Missing key as 'username'"
[ -z "$password" ] && write_log 14 "Service section not configured correctly! Missing secret as 'password'"
[ "$use_https" -eq 0 ] && use_https=1	# force HTTPS
if ! is_valid_ip "$__IP"; then write_log 14 "Invalid IP address '$__IP'"; fi

# used variables
local __HOST __DOMAIN __TYPE __URLBASE __PRGBASE __RUNPROG __DATA __IPV6 __ZONEID __RECID __PROXIED
local __Q_DAT __Q_ERR __Q_DEV __Q_CA __Q_URL __USER_ZONE __USER_REC __PAIR
local __URLBASE="https://api.cloudflare.com/client/v4"

# optional user provided record identifiers via param_opt
__USER_ZONE=""
__USER_REC=""
if [ -n "$param_opt" ]; then
	for __PAIR in $param_opt; do
		case "$__PAIR" in
			zone_id=*)
				__USER_ZONE="${__PAIR#*=}"
				;;
			dns_record_id=*)
				__USER_REC="${__PAIR#*=}"
				;;
		esac
	done
fi
if [ -n "$__USER_REC" -a -z "$__USER_ZONE" ]; then
	write_log 4 "zone_id cannot be empty if dns_record_id is specified"
	return 127
fi
for __PAIR in "$__USER_ZONE" "$__USER_REC"; do
	if [ -n "$__PAIR" ]; then
		case "$__PAIR" in
			*[!A-Za-z0-9_-]*) write_log 4 "Invalid record identifier '$__PAIR'"; return 127 ;;
		esac
	fi
done

# split __HOST __DOMAIN from $domain
# given data:
# @example.com for "domain record"
# host.sub@example.com for a "host record"
__HOST=$(printf '%s' "$domain" | cut -d@ -f1)
__DOMAIN=$(printf '%s' "$domain" | cut -d@ -f2)

# Cloudflare v4 needs:
# __DOMAIN = the base domain i.e. example.com
# __HOST   = the FQDN of record to modify
# i.e. example.com for the "domain record" or host.sub.example.com for "host record"

# handling domain record then set __HOST = __DOMAIN
[ -z "$__HOST" ] && __HOST="$__DOMAIN"
# handling host record then rebuild fqdn host@domain.tld => host.domain.tld
[ "$__HOST" != "$__DOMAIN" ] && __HOST="${__HOST}.${__DOMAIN}"

case "$__DOMAIN" in
	''|*[!A-Za-z0-9._-]*) write_log 14 "Invalid domain '$__DOMAIN'" ;;
esac
case "$__HOST" in
	''|*[!A-Za-z0-9._-]*) write_log 14 "Invalid hostname '$__HOST'" ;;
esac

# set record type
if [ "${use_ipv6:-0}" -eq 0 ]; then __TYPE="A"; else __TYPE="AAAA"; fi

# transfer function to use for cloudflare
# all needed variables are set local here
# so we can use them directly
cloudflare_transfer() {
	local __CNT=0
	local __ERR
	while : ; do
		write_log 7 "#> $__RUNPROG"
		(
			set -f
			eval "$__RUNPROG"
		)
		__ERR=$?
		[ "$__ERR" -eq 0 ] && break	# no error break while

		write_log 3 "cURL Error: '$__ERR'"
		[ -f "$ERRFILE" ] && write_log 7 "$(cat "$ERRFILE")"

		[ "${VERBOSE:-0}" -gt 1 ] && {
			# VERBOSE > 1 then NO retry
			write_log 4 "Transfer failed - Verbose Mode: $VERBOSE - NO retry on error"
			break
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

	# check for error
	grep -q '"success"[[:space:]]*:[[:space:]]*true' "$DATFILE" || {
		write_log 4 "CloudFlare reported an error:"
		write_log 7 "$(cat "$DATFILE")"		# report error
		return 1	# HTTP error
	}
	return 0
}

__Q_DAT=$(shell_quote "$DATFILE")
__Q_ERR=$(shell_quote "$ERRFILE")
__Q_CA=$(shell_quote "$cacert")

# Build base command to use
__PRGBASE="$CURL -RsS -o $__Q_DAT --stderr $__Q_ERR"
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
# disable proxy if not set (there might be .wgetrc or .curlrc or wrong environment set)
# or check if libcurl compiled with proxy support
if [ -z "$proxy" ]; then
	__PRGBASE="$__PRGBASE --noproxy $(shell_quote '*')"
elif [ -z "$CURL_PROXY" ]; then
	# if libcurl has no proxy support and proxy should be used then force ERROR
	write_log 13 "cURL: libcurl compiled without Proxy support"
fi
# set headers
if [ "$username" = "Bearer" ]; then
	write_log 7 "Found Username 'Bearer' using Password as Bearer Authorization Token"
	__PRGBASE="$__PRGBASE --header $(shell_quote "Authorization: Bearer $password")"
else
	__PRGBASE="$__PRGBASE --header $(shell_quote "X-Auth-Email: $username")"
	__PRGBASE="$__PRGBASE --header $(shell_quote "X-Auth-Key: $password")"
fi
__PRGBASE="$__PRGBASE --header 'Content-Type: application/json'"

# read zone id for registered domain.TLD
if [ -n "$__USER_ZONE" ]; then
	__ZONEID="$__USER_ZONE"
else
	__Q_URL=$(shell_quote "$__URLBASE/zones?name=$__DOMAIN")
	__RUNPROG="$__PRGBASE --request GET $__Q_URL"
	cloudflare_transfer || return 1
	# extract zone id
	__ZONEID=$(grep -o '"id"[[:space:]]*:[[:space:]]*"[^"]*"' "$DATFILE" | head -n 1 | sed 's/.*"\([^"]*\)"$/\1/')
	[ -z "$__ZONEID" ] && {
		write_log 4 "Could not detect 'zone id' for domain.tld: '$__DOMAIN'"
		return 127
	}
fi
case "$__ZONEID" in
	''|*[!A-Za-z0-9_-]*) write_log 4 "Invalid zone id '$__ZONEID'"; return 127 ;;
esac

# read record id for A or AAAA record of host.domain.TLD
__DATA=""
if [ -n "$__USER_REC" ]; then
	__RECID="$__USER_REC"
else
	__Q_URL=$(shell_quote "$__URLBASE/zones/$__ZONEID/dns_records?name=$__HOST&type=$__TYPE")
	__RUNPROG="$__PRGBASE --request GET $__Q_URL"
	cloudflare_transfer || return 1
	# extract record id and current content
	__RECID=$(grep -o '"id"[[:space:]]*:[[:space:]]*"[^"]*"' "$DATFILE" | head -n 1 | sed 's/.*"\([^"]*\)"$/\1/')
	[ -z "$__RECID" ] && {
		write_log 4 "Could not detect 'record id' for host.domain.tld: '$__HOST'"
		return 127
	}
	# extract current stored IP
	__DATA=$(grep -o '"content"[[:space:]]*:[[:space:]]*"[^"]*"' "$DATFILE" | head -n 1 | sed 's/.*"\([^"]*\)"$/\1/')
fi
case "$__RECID" in
	''|*[!A-Za-z0-9_-]*) write_log 4 "Invalid record id '$__RECID'"; return 127 ;;
esac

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
			write_log 7 "IPv6 at CloudFlare.com already up to date"
			return 0
		}
	else
		[ "$__DATA" = "$__IP" ] && {		# IPv4 no update needed
			write_log 7 "IPv4 at CloudFlare.com already up to date"
			return 0
		}
	fi
fi

# update is needed
# let's build data to send
# set proxied parameter (default "true")
[ -z "$param_opt" ] && __PROXIED="true" || {
	__PROXIED="false"
	write_log 7 "Cloudflare 'proxied' disabled"
}

# use file to work around " needed for json
cat > "$DATFILE" << EOF
{"id":"$__ZONEID","type":"$__TYPE","name":"$__HOST","content":"$__IP","proxied":$__PROXIED}
EOF

# let's complete transfer command
__Q_URL=$(shell_quote "$__URLBASE/zones/$__ZONEID/dns_records/$__RECID")
__RUNPROG="$__PRGBASE --request PUT --data @$__Q_DAT $__Q_URL"
cloudflare_transfer || return 1

return 0
