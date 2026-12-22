#
#.Distributed under the terms of the GNU General Public License (GPL) version 2.0
#
# script for sending updates to no-ip.com / noip.com
#.2014-2015 Christian Schoenebeck <christian dot schoenebeck at gmail dot com>
#
# This script is parsed by dynamic_dns_functions.sh inside send_update() function
#
# provider did not reactivate records, if no IP change was recognized
# so we send a dummy (localhost) and a seconds later we send the correct IP addr
#
local __DUMMY
local __UPDURL="https://[USERNAME]:[PASSWORD]@dynupdate.no-ip.com/nic/update?hostname=[DOMAIN]&myip=[IP]"
# inside url we need username and password
[ -z "$username" ] && write_log 14 "Service section not configured correctly! Missing 'username'"
[ -z "$password" ] && write_log 14 "Service section not configured correctly! Missing 'password'"
[ -n "$domain" ] || write_log 14 "Service section not configured correctly! Missing 'domain'"
if ! is_valid_ip "$__IP"; then write_log 14 "Invalid IP address '$__IP'"; fi
case "$domain" in
	*[!A-Za-z0-9._-]*) write_log 14 "Invalid domain '$domain'" ;;
esac

# set IP version dependend dummy (localhost)
[ "${use_ipv6:-0}" -eq 0 ] && __DUMMY="127.0.0.1" || __DUMMY="::1"

# build URL without sed replacement semantics
build_url() {
	local __R="$__UPDURL"
	__R=$(replace_placeholder "$__R" "[USERNAME]" "$URL_USER")
	__R=$(replace_placeholder "$__R" "[PASSWORD]" "$URL_PASS")
	__R=$(replace_placeholder "$__R" "[DOMAIN]" "$domain")
	__R=$(replace_placeholder "$__R" "[IP]" "$1")
	printf '%s' "$__R"
}

# lets do DUMMY transfer
write_log 7 "sending dummy IP to 'no-ip.com'"
__URL=$(build_url "$__DUMMY")
[ "${use_https:-0}" -ne 0 ] && {
	case "$__URL" in
		http://*) __URL="https://${__URL#http://}" ;;
	esac
}

do_transfer "$__URL" || return 1

write_log 7 "'no-ip.com' answered:\n$(cat "$DATFILE")"
# analyse provider answers
# "good [IP_ADR]"	= successful
# "nochg [IP_ADR]"	= no change but OK
grep -E "good|nochg" "$DATFILE" >/dev/null 2>&1 || return 1

# lets wait a seconds
sleep 1

# now send the correct data
write_log 7 "sending real IP to 'no-ip.com'"
__URL=$(build_url "$__IP")
[ "${use_https:-0}" -ne 0 ] && {
	case "$__URL" in
		http://*) __URL="https://${__URL#http://}" ;;
	esac
}

do_transfer "$__URL" || return 1

write_log 7 "'no-ip.com' answered:\n$(cat "$DATFILE")"
# analyse provider answers
# "good [IP_ADR]"	= successful
# "nochg [IP_ADR]"	= no change but OK
grep -E "good|nochg" "$DATFILE" >/dev/null 2>&1
return $?	# "0" if "good" or "nochg" found
