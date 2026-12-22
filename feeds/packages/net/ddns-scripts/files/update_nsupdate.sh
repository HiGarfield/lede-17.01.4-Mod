#
#.Distributed under the terms of the GNU General Public License (GPL) version 2.0
#
# The script directly updates a PowerDNS (or maybe bind server) via nsupdate from bind-client package.
#.based on github request #957 by Jan Riechers <de at r-jan dot de>
#.2015 Christian Schoenebeck <christian dot schoenebeck at gmail dot com>
#
# This script is parsed by dynamic_dns_functions.sh inside send_update() function
#
# using following options from /etc/config/ddns
# option username   - keyname
# option password   - shared secret (base64 encoded)
# option domain     - full qualified domain to update
# option dns_server - DNS server to update
#
# variable __IP already defined with the ip-address to use for update
#
local __TTL=600		#.preset DNS TTL (in seconds)
local __RRTYPE __TCP __ERR
local __PROG=$(command -v nsupdate)			# BIND nsupdate ?
[ -z "$__PROG" ] && __PROG=$(command -v knsupdate)	# Knot nsupdate ?

[ -z "$__PROG" ]     && write_log 14 "'nsupdate' or 'knsupdate' not installed !"
[ -z "$username" ]   && write_log 14 "Service section not configured correctly! Missing 'username'"
[ -z "$password" ]   && write_log 14 "Service section not configured correctly! Missing 'password'"
[ -z "$dns_server" ] && write_log 14 "Service section not configured correctly! Missing 'dns_server'"
[ -z "$domain" ]     && write_log 14 "Service section not configured correctly! Missing 'domain'"
if ! is_valid_ip "$__IP"; then write_log 14 "Invalid IP address '$__IP'"; fi

case "$username" in
	*[!A-Za-z0-9._-]*) write_log 14 "Invalid key name '$username'" ;;
esac
case "$password" in
	*[!A-Za-z0-9+/=_-]*) write_log 14 "Invalid shared secret in 'password'" ;;
esac
case "$domain" in
	*[!A-Za-z0-9._-]*) write_log 14 "Invalid domain '$domain'" ;;
esac
if ! check_charset "$dns_server" "$DNS_CHARSET"; then
	write_log 14 "Invalid dns_server '$dns_server'"
fi

[ "${use_ipv6:-0}" -ne 0 ] && __RRTYPE="AAAA" || __RRTYPE="A"
[ "${force_dnstcp:-0}" -ne 0 ] && __TCP="-v" || __TCP=""

# create command file
cat > "$DATFILE" <<-EOF
server $dns_server
key $username $password
update del $domain $__RRTYPE
update add $domain $__TTL $__RRTYPE $__IP
show
send
answer
quit
EOF

if [ -n "$__TCP" ]; then
	"$__PROG" -d "$__TCP" "$DATFILE" >"$ERRFILE" 2>&1
else
	"$__PROG" -d "$DATFILE" >"$ERRFILE" 2>&1
fi
__ERR=$?

# nsupdate always return success
write_log 7 "(k)nsupdate reports:\n$(cat "$ERRFILE")"
if [ "$__ERR" -ne 0 ]; then
	write_log 4 "(k)nsupdate failed with exit code '$__ERR'"
	return 1
fi
if grep -qiE 'update failed|TSIG error|NOTAUTH|SERVFAIL|REFUSED|FORMERR|NOTIMP|YXDOMAIN|YXRRSET|NOTZONE|BADKEY|BADTIME' "$ERRFILE" >/dev/null 2>&1; then
	write_log 4 "(k)nsupdate reported an error"
	return 1
fi

return 0
