#!/bin/sh
# /usr/lib/ddns/dynamic_dns_functions.sh
#
#.Distributed under the terms of the GNU General Public License (GPL) version 2.0
# Original written by Eric Paul Bishop, January 2008
# (Loosely) based on the script on the one posted by exobyte in the forums here:
# http://forum.openwrt.org/viewtopic.php?id=14040
# extended and partial rewritten
#.2014-2018 Christian Schoenebeck <christian dot schoenebeck at gmail dot com>
#
# function timeout
# copied from http://www.ict.griffith.edu.au/anthony/software/timeout.sh
# @author Anthony Thyssen  6 April 2011
#
# variables in small chars are read from /etc/config/ddns
# variables in big chars are defined inside these scripts as global vars
# variables in big chars beginning with "__" are local defined inside functions only
# set -vx  	#script debugger

. /lib/functions.sh
. /lib/functions/network.sh

# GLOBAL VARIABLES #
VERSION="2.7.7-8"
SECTION_ID=""		# hold config's section name
VERBOSE=0		# default mode is log to console, but easily changed with parameter
MYPROG=$(basename "$0")	# my program call name

LOGFILE=""		# logfile - all files are set in dynamic_dns_updater.sh
PIDFILE=""		# pid file
UPDFILE=""		# store UPTIME of last update
DATFILE=""		# save stdout data of WGet and other external programs called
ERRFILE=""		# save stderr output of WGet and other external programs called
IPFILE=""		# store registered IP for read by LuCI status
TLDFILE=/usr/share/public_suffix_list.dat.gz	# TLD file used by split_FQDN

CHECK_SECONDS=0		# calculated seconds out of given
FORCE_SECONDS=0		# interval and unit
RETRY_SECONDS=0		# in configuration

LAST_TIME=0		# holds the uptime of last successful update
CURR_TIME=0		# holds the current uptime
NEXT_TIME=0		# calculated time for next FORCED update
EPOCH_TIME=0		# seconds since 1.1.1970 00:00:00

REGISTERED_IP=""	# holds the IP read from DNS
LOCAL_IP=""		# holds the local IP read from the box

URL_USER=""		# url encoded $username from config file
URL_PASS=""		# url encoded $password from config file
URL_PENC=""		# url encoded $param_enc from config file

UPD_ANSWER=""		# Answer given by service on success

ERR_LAST=0		# used to save $? return code of program and function calls
ERR_UPDATE=0		# error counter on different local and registered ip

PID_SLEEP=0		# ProcessID of current background "sleep"

# regular expression to detect IPv4 / IPv6
# IPv4       0-9   1-3x "." 0-9  1-3x "." 0-9  1-3x "." 0-9  1-3x
IPV4_REGEX="[0-9]\{1,3\}\.[0-9]\{1,3\}\.[0-9]\{1,3\}\.[0-9]\{1,3\}"
# IPv6       ( ( 0-9a-f  1-4char ":") min 1x) ( ( 0-9a-f  1-4char   )optional) ( (":" 0-9a-f 1-4char  ) min 1x)
IPV6_REGEX="\(\([0-9A-Fa-f]\{1,4\}:\)\{1,\}\)\(\([0-9A-Fa-f]\{1,4\}\)\{0,1\}\)\(\(:[0-9A-Fa-f]\{1,4\}\)\{1,\}\)"

# characters that are dangerous to pass to a shell command line
SHELL_ESCAPE="[\"\'\`\$\!\(\);><{}?|\[\]*\\]"

# dns character set. "-" must be the last character
DNS_CHARSET="[@a-zA-Z0-9._:-]"

# domains can have * for wildcard. "-" must be the last character
DNS_CHARSET_DOMAIN="[@a-zA-Z0-9._*-]"

# safe path component / section name character set
SECTION_CHARSET="[a-zA-Z0-9._-]"

# safe interface / network name character set
NET_CHARSET="[a-zA-Z0-9._:@-]"

# detect if called by ddns-lucihelper.sh script, disable retrys (empty variable == false)
LUCI_HELPER=$(printf %s "$MYPROG" | grep -i "luci")

# Name Server Lookup Programs
BIND_HOST=$(command -v host)
KNOT_HOST=$(command -v khost)
DRILL=$(command -v drill)
HOSTIP=$(command -v hostip)
NSLOOKUP=$(command -v nslookup)

# Transfer Programs
WGET=$(command -v wget)
WGET_SSL=$(command -v wget-ssl)

CURL=$(command -v curl)

# CURL_PROXY not empty then Proxy support available
CURL_PROXY=$(find /lib /usr/lib -name libcurl.so* -exec strings {} 2>/dev/null \; | grep -im1 "all_proxy")

UCLIENT_FETCH=$(command -v uclient-fetch)

# Global configuration settings
# allow NON-public IP's
upd_privateip=$(uci -q get ddns.global.upd_privateip) || upd_privateip=0
case "$upd_privateip" in
	0|1) ;;
	*) upd_privateip=0 ;;
esac

# directory to store run information to.
ddns_rundir=$(uci -q get ddns.global.ddns_rundir) || ddns_rundir="/var/run/ddns"
[ -n "$ddns_rundir" ] || ddns_rundir="/var/run/ddns"
[ -d "$ddns_rundir" ] || mkdir -p -m755 "$ddns_rundir"

# directory to store log files
ddns_logdir=$(uci -q get ddns.global.ddns_logdir) || ddns_logdir="/var/log/ddns"
[ -n "$ddns_logdir" ] || ddns_logdir="/var/log/ddns"
[ -d "$ddns_logdir" ] || mkdir -p -m755 "$ddns_logdir"

# number of lines to before rotate logfile
ddns_loglines=$(uci -q get ddns.global.ddns_loglines) || ddns_loglines=250
case "$ddns_loglines" in
	''|*[!0-9]*) ddns_loglines=250 ;;
esac
ddns_loglines=$((ddns_loglines + 1))	# correct sed handling

# format to show date information in log and luci-app-ddns default ISO 8601 format
ddns_dateformat=$(uci -q get ddns.global.ddns_dateformat) || ddns_dateformat="%F %R"

# Print the current date using the configured format.
# Do not turn this into a command string that is run through "eval": the format
# is read from UCI and a single quote inside it would start a new shell word.
date_prog() {
	date +"$ddns_dateformat"
}

# USE_CURL if GNU Wget and cURL installed normally Wget is used by do_transfer()
# to change this global option use global option use_curl '1'
USE_CURL=$(uci -q get ddns.global.use_curl) || USE_CURL=0	# read config
case "$USE_CURL" in
	0|1) ;;
	*) USE_CURL=0 ;;
esac
[ -n "$CURL" ] || USE_CURL=0					# check for cURL

# quote a string for safe use as one shell word
shell_quote() {
	local __SQ_STR="${1:-}" __SQ_OUT="" __SQ_PRE
	while :; do
		case "$__SQ_STR" in
			*\'*)
				__SQ_PRE=${__SQ_STR%%\'*}
				__SQ_OUT="$__SQ_OUT$__SQ_PRE'\\''"
				__SQ_STR=${__SQ_STR#*\'}
				;;
			*)
				__SQ_OUT="$__SQ_OUT$__SQ_STR"
				break
				;;
		esac
	done
	printf "'%s'" "$__SQ_OUT"
}

# replace all literal occurrences of a placeholder inside a string
replace_placeholder() {
	local __RP_STR="$1" __RP_PLACE="$2" __RP_VALUE="$3"
	local __RP_OUT="" __RP_PRE
	while :; do
		case "$__RP_STR" in
			*"$__RP_PLACE"*)
				__RP_PRE=${__RP_STR%%"$__RP_PLACE"*}
				__RP_OUT="$__RP_OUT$__RP_PRE$__RP_VALUE"
				__RP_STR=${__RP_STR#*"$__RP_PLACE"}
				;;
			*)
				__RP_OUT="$__RP_OUT$__RP_STR"
				break
				;;
		esac
	done
	printf '%s' "$__RP_OUT"
}

# return 0 if the value is an unsigned integer fitting into 10 digits
is_uint() {
	case "${1:-}" in
		''|*[!0-9]*) return 1 ;;
	esac
	[ ${#1} -le 10 ] || return 1
	return 0
}

# return 0 if the value is a valid shell variable name
is_varname() {
	case "${1:-}" in
		''|[0-9]*|*[!A-Za-z0-9_]*) return 1 ;;
	esac
	return 0
}

# return 0 if value only contains characters from the given bracket class
check_charset() {
	local __CS_VALUE="${1:-}" __CS_SET="${2:-}"
	__CS_SET=${__CS_SET#\[}
	__CS_SET=${__CS_SET%\]}
	[ -n "$__CS_SET" ] || return 1
	case "$__CS_VALUE" in
		*[!$__CS_SET]*) return 1 ;;
	esac
	return 0
}

# return 0 if value contains shell metacharacters or control characters
shell_unsafe() {
	local __SU_VALUE="${1:-}"
	case "$__SU_VALUE" in
		*[[:cntrl:]]*) return 0 ;;
		*\"*|*\'*|*\`*|*\$*|*\!*|*\(*|*\)*|*\;*|*\<*|*\>*|*\{*|*\}*|*\?*|*\|*|*\[*|*\]*|*\**|*\\*) return 0 ;;
	esac
	return 1
}

# return 0 if value is a valid dotted-quad IPv4 address
is_ipv4() {
	local __IPV4_VALUE="${1:-}" __IPV4_OCTET __IPV4_OLD_IFS
	case "$__IPV4_VALUE" in
		''|*[!0-9.]*|.*|*.|*..*) return 1 ;;
	esac
	__IPV4_OLD_IFS="$IFS"
	IFS='.'
	# shellcheck disable=SC2086
	set -- $__IPV4_VALUE
	IFS="$__IPV4_OLD_IFS"
	[ $# -eq 4 ] || return 1
	for __IPV4_OCTET in "$@"; do
		[ -n "$__IPV4_OCTET" ] || return 1
		[ ${#__IPV4_OCTET} -le 3 ] || return 1
		case "$__IPV4_OCTET" in
			0*) [ "$__IPV4_OCTET" = "0" ] || return 1 ;;
		esac
		[ "$__IPV4_OCTET" -ge 0 ] 2>/dev/null || return 1
		[ "$__IPV4_OCTET" -le 255 ] 2>/dev/null || return 1
	done
	return 0
}

# return 0 if value is a public IPv4 address
is_public_ipv4() {
	local __PIP4_VALUE="${1:-}" __PIP4_A __PIP4_B __PIP4_C __PIP4_D __PIP4_OLD_IFS
	is_ipv4 "$__PIP4_VALUE" || return 1
	__PIP4_OLD_IFS="$IFS"
	IFS='.'
	# shellcheck disable=SC2086
	set -- $__PIP4_VALUE
	IFS="$__PIP4_OLD_IFS"
	__PIP4_A="$1" __PIP4_B="$2" __PIP4_C="$3" __PIP4_D="$4"
	[ "$__PIP4_A" -eq 0 ] && return 1
	[ "$__PIP4_A" -eq 10 ] && return 1
	[ "$__PIP4_A" -eq 100 -a "$__PIP4_B" -ge 64 -a "$__PIP4_B" -le 127 ] && return 1
	[ "$__PIP4_A" -eq 127 ] && return 1
	[ "$__PIP4_A" -eq 169 -a "$__PIP4_B" -eq 254 ] && return 1
	[ "$__PIP4_A" -eq 172 -a "$__PIP4_B" -ge 16 -a "$__PIP4_B" -le 31 ] && return 1
	[ "$__PIP4_A" -eq 192 -a "$__PIP4_B" -eq 168 ] && return 1
	return 0
}

# return 0 if value is a syntactically valid IPv6 address
is_ipv6() {
	local __IPV6_VALUE="${1:-}" __IPV6_OUT=""
	[ -n "$__IPV6_VALUE" ] || return 1
	[ ${#__IPV6_VALUE} -le 45 ] || return 1
	case "$__IPV6_VALUE" in
		*[!0-9A-Fa-f:]*) return 1 ;;
	esac
	case "$__IPV6_VALUE" in
		*:*:*) ;;
		*) return 1 ;;
	esac
	expand_ipv6 "$__IPV6_VALUE" __IPV6_OUT >/dev/null 2>&1 || return 1
	[ "$__IPV6_OUT" != "invalid" ] || return 1
	return 0
}

# return 0 if value is a valid IP address for the selected IP version
is_valid_ip() {
	if [ "${use_ipv6:-0}" -eq 1 ]; then
		is_ipv6 "$1"
	else
		is_ipv4 "$1"
	fi
}

# return 0 if value is a public/updatable IP address
is_public_ip() {
	if [ "${use_ipv6:-0}" -eq 1 ]; then
		case "${1:-}" in
			[0-9a-eA-E]*) return 0 ;;
			*) return 1 ;;
		esac
	else
		is_public_ipv4 "$1"
	fi
}

# sanitize a variable
# $1	variable name
# $2	allowed shell pattern
# $3	disallowed shell pattern
sanitize_variable() {
	local __SV_NAME="$1" __SV_VALUE __SV_ALLOWED="${2:-}" __SV_REJECT="${3:-}"
	case "$__SV_NAME" in
		''|*[!A-Za-z0-9_]*) return 1 ;;
	esac
	eval "__SV_VALUE=\${$__SV_NAME}"

	if [ -n "$__SV_ALLOWED" ] && ! check_charset "$__SV_VALUE" "$__SV_ALLOWED"; then
		write_log 12 "sanitize on $__SV_NAME found characters outside allowed subset"
		return 1
	fi
	if [ -n "$__SV_REJECT" ] && shell_unsafe "$__SV_VALUE"; then
		write_log 12 "sanitize on $__SV_NAME found rejected characters"
		return 1
	fi
	return 0
}

# mask stored credentials in a log message
mask_secrets() {
	DDNS_MASK_PW="${password:-}" DDNS_MASK_URLPW="${URL_PASS:-}" \
	DDNS_MASK_PROXY="${__PROXY_PASS:-}" awk '
		function subst(str, find, repl, pos, out) {
			if (find == "")
				return str
			out = ""
			while ((pos = index(str, find)) > 0) {
				out = out substr(str, 1, pos - 1) repl
				str = substr(str, pos + length(find))
			}
			return out str
		}
		{
			line = $0
			line = subst(line, ENVIRON["DDNS_MASK_PW"], "*password*")
			line = subst(line, ENVIRON["DDNS_MASK_URLPW"], "*URL_PASS*")
			line = subst(line, ENVIRON["DDNS_MASK_PROXY"], "*proxy_password*")
			print line
		}
	'
}

# loads all options for a given package and section
# also, sets all_option_variables to a list of the variable names
# $1 = ddns, $2 = SECTION_ID
load_all_config_options()
{
	local __PKGNAME="$1"
	local __SECTIONID="$2"
	local __VAR
	local __ALL_OPTION_VARIABLES=""

	# this callback loads all the variables in the __SECTIONID section when we do
	# config_load. We need to redefine the option_cb for different sections
	# so that the active one isn't still active after we're done with it.  For reference
	# the $1 variable is the name of the option and $2 is the name of the section
	config_cb()
	{
		if [ ."$2" = ."$__SECTIONID" ]; then
			option_cb()
			{
				# only accept valid shell variable names as option names
				case "$1" in
					''|*[!A-Za-z0-9_]*) return 0 ;;
				esac
				case "$1" in
					[0-9]*) return 0 ;;
				esac
				__ALL_OPTION_VARIABLES="$__ALL_OPTION_VARIABLES $1"
			}
		else
			option_cb() { return 0; }
		fi
	}

	config_load "$__PKGNAME"

	# Given SECTION_ID not found so no data, so return 1
	[ -z "$__ALL_OPTION_VARIABLES" ] && return 1

	for __VAR in $__ALL_OPTION_VARIABLES
	do
		config_get "$__VAR" "$__SECTIONID" "$__VAR"
	done
	return 0
}

# read's all service sections from ddns config
# $1 = Name of variable to store
load_all_service_sections() {
	local __DATA=""
	is_varname "$1" || { write_log 12 "Error calling 'load_all_service_sections()' - invalid variable name"; return 1; }
	config_cb()
	{
		# only look for section type "service", ignore everything else
		[ "$1" = "service" ] && __DATA="$__DATA $2"
	}
	config_load "ddns"

	eval "$1=\"\$__DATA\""
	return
}

# starts updater script for all given sections or only for the one given
# $1 = interface (Optional: when given only scripts are started
# configured for that interface)
# used by /etc/hotplug.d/iface/95-ddns on IFUP
# and by /etc/init.d/ddns start
start_daemon_for_all_ddns_sections()
{
	local __EVENTIF="$1"
	local __SECTIONS=""
	local __SECTIONID=""
	local __IFACE=""

	load_all_service_sections __SECTIONS
	for __SECTIONID in $__SECTIONS; do
		config_get __IFACE "$__SECTIONID" interface "wan"
		[ -z "$__EVENTIF" -o "$__IFACE" = "$__EVENTIF" ] || continue
		if [ "$VERBOSE" -eq 0 ]; then	# start in background
			/usr/lib/ddns/dynamic_dns_updater.sh -v 0 -S "$__SECTIONID" -- start &
		else
			/usr/lib/ddns/dynamic_dns_updater.sh -v "$VERBOSE" -S "$__SECTIONID" -- start
		fi
	done
}

# stop sections process incl. childs (sleeps)
# $1 = section
stop_section_processes() {
	local __PID=0 __PIDFILE __CMD
	[ $# -ne 1 ] && write_log 12 "Error calling 'stop_section_processes()' - wrong number of parameters"
	case "$1" in
		''|*[!a-zA-Z0-9._-]*|*..*|.*) return 1 ;;
	esac
	__PIDFILE="$ddns_rundir/$1.pid"

	[ -e "$__PIDFILE" ] && {
		__PID=$(cat "$__PIDFILE" 2>/dev/null)
		case "$__PID" in
			''|*[!0-9]*) __PID=0 ;;
		esac
		# never kill ourselves (e.g. after SIGHUP reload)
		[ "$__PID" -eq "$$" ] && __PID=0
		if [ "$__PID" -gt 0 ]; then
			__CMD=$(tr '\0' ' ' < "/proc/$__PID/cmdline" 2>/dev/null)
			case "$__CMD" in
				*dynamic_dns_updater.sh*)
					if ps | awk -v p="$__PID" 'NR > 1 { gsub(/^[ \t]+/, "", $1); if ($1 == p) found=1 } END { exit !found }'; then
						kill "$__PID" 2>/dev/null
					else
						__PID=0
					fi
					;;
				*) __PID=0 ;;
			esac
		fi
	}
	[ "$__PID" -eq 0 ] # report if process was running
}

# stop updater script for all defines sections or only for one given
# $1 = interface (optional)
# used by /etc/hotplug.d/iface/95-ddns on 'ifdown'
# and by /etc/init.d/ddns stop
# needed because we also need to kill "sleep" child processes
stop_daemon_for_all_ddns_sections() {
	local __EVENTIF="$1"
	local __SECTIONS=""
	local __SECTIONID=""
	local __IFACE=""

	load_all_service_sections __SECTIONS
	for __SECTIONID in $__SECTIONS;	do
		config_get __IFACE "$__SECTIONID" interface "wan"
		[ -z "$__EVENTIF" -o "$__IFACE" = "$__EVENTIF" ] || continue
		stop_section_processes "$__SECTIONID"
	done
}

# reports to console, logfile, syslog
# $1	loglevel 7 == Debug to 0 == EMERG
#	value +10 will exit the scripts
# $2..n	text to report
write_log() {
	local __LEVEL __EXIT __MSG __PRI __US __PROXY_PASS __PP
	local __TIME=$(date +%H%M%S)
	[ "$1" -ge 10 ] && {
		__LEVEL=$(($1 - 10))
		__EXIT=1
	} || {
		__LEVEL=$1
		__EXIT=0
	}
	shift	# remove loglevel
	[ "$__EXIT" -eq 0 ] && __MSG="$*" || __MSG="$* - TERMINATE"
	case "$__LEVEL" in		# create log message depending on loglevel
		0)	__PRI="user.emerg";  __MSG=" $__TIME EMERG : $__MSG" ;;
		1)	__PRI="user.alert";  __MSG=" $__TIME ALERT : $__MSG" ;;
		2)	__PRI="user.crit";   __MSG=" $__TIME  CRIT : $__MSG" ;;
		3)	__PRI="user.err";    __MSG=" $__TIME ERROR : $__MSG" ;;
		4)	__PRI="user.warn";   __MSG=" $__TIME  WARN : $__MSG" ;;
		5)	__PRI="user.notice"; __MSG=" $__TIME  note : $__MSG" ;;
		6)	__PRI="user.info";   __MSG=" $__TIME  info : $__MSG" ;;
		7)	__PRI="";            __MSG=" $__TIME       : $__MSG" ;;
		*)	return ;;
	esac

	# mask stored credentials before writing anywhere
	__PROXY_PASS=""
	case "${proxy:-}" in
		*@*)
			__PP="${proxy%%@*}"
			case "$__PP" in
				*:*) __PROXY_PASS="${__PP#*:}" ;;
			esac
			;;
	esac
	if [ -n "${password:-}" -o -n "${URL_PASS:-}" -o -n "$__PROXY_PASS" ]; then
		__MSG=$(printf '%s' "$__MSG" | mask_secrets)
	fi

	# verbose echo
	[ "${VERBOSE:-0}" -gt 0 -o "$__EXIT" -gt 0 ] && printf '%b\n' "$__MSG"
	# write to logfile
	__US="${use_logfile:-1}"
	case "$__US" in ''|*[!0-9]*) __US=1 ;; esac
	if [ "$__US" -eq 1 -o "${VERBOSE:-0}" -gt 1 ]; then
		if [ -n "$LOGFILE" ]; then
			printf '%s\n' "$__MSG" >> "$LOGFILE"
			# VERBOSE > 1 then NO loop so NO truncate log to $ddns_loglines lines
			if [ "${VERBOSE:-0}" -le 1 ]; then
				sed -i -e :a -e '$q;N;'"$ddns_loglines"',$D;ba' "$LOGFILE"
			fi
		fi
	fi
	[ -n "$LUCI_HELPER" ] && return	# nothing else todo when running LuCI helper script
	[ "$__LEVEL" -eq 7 ] && return	# no syslog for debug messages
	[ "$__EXIT" -eq 1 ] && {
		# force syslog before exit
		[ -n "$__PRI" ] && logger -p "$__PRI" -t "ddns-scripts[$$]" "$SECTION_ID: $__MSG" 2>/dev/null
		exit 1
	}
	__US="${use_syslog:-2}"
	case "$__US" in ''|*[!0-9]*) __US=2 ;; esac
	[ "$__US" -eq 0 ] && return
	[ $((__US + __LEVEL)) -le 7 ] && logger -p "$__PRI" -t "ddns-scripts[$$]" "$SECTION_ID: $__MSG" 2>/dev/null

	return
}

# replace all special chars to their %hex value
# used for USERNAME and PASSWORD in update_url
# unchanged: "-"(minus) "_"(underscore) "."(dot) "~"(tilde)
# to verify: "'"(single quote) '"'(double quote)	# because shell delimiter
#            "$"(Dollar)				# because used as variable output
# tested with the following string stored via Luci Application as password / username
# A B!"#AA$1BB%&'()*+,-./:;<=>?@[\]^_`{|}~	without problems at Dollar or quotes
urlencode() {
	# $1	Name of Variable to store encoded string to
	# $2	string to encode
	local __STR __LEN __CHAR __OUT
	local __ENC=""
	local __POS=1

	[ $# -ne 2 ] && write_log 12 "Error calling 'urlencode()' - wrong number of parameters"
	is_varname "$1" || write_log 12 "Error calling 'urlencode()' - invalid variable name"

	__STR="$2"		# read string to encode
	__LEN=${#__STR}		# get string length

	while [ $__POS -le $__LEN ]; do
		# read one chat of the string
		__CHAR=$(expr substr "$__STR" $__POS 1)

		case "$__CHAR" in
		        [-_.~a-zA-Z0-9] )
				# standard char
				__OUT="${__CHAR}"
				;;
		        * )
				# special char get %hex code
		               __OUT=$(printf '%%%02x' "'$__CHAR" )
				;;
		esac
		__ENC="${__ENC}${__OUT}"	# append to encoded string
		__POS=$(( $__POS + 1 ))		# increment position
	done

	eval "$1=\"\$__ENC\""	# transfer back to variable
	return 0
}

# extract url or script for given DDNS Provider from
# file /etc/ddns/services for IPv4 or from
# file /etc/ddns/services_ipv6 for IPv6
# $1	Name of Variable to store url to
# $2	Name of Variable to store script to
# $3	Name of Variable to store service answer to
get_service_data() {
	local __FILE __SERVICE __DATA __ANSWER __URL __SCRIPT __TMP
	local __DEST_URL="$1" __DEST_SCRIPT="$2" __DEST_ANSWER="$3"
	[ $# -ne 3 ] && write_log 12 "Error calling 'get_service_data()' - wrong number of parameters"
	is_varname "$__DEST_URL" && is_varname "$__DEST_SCRIPT" && is_varname "$__DEST_ANSWER" || \
		write_log 12 "Error calling 'get_service_data()' - invalid variable name"

	__FILE="/etc/ddns/services"				# IPv4
	[ "${use_ipv6:-0}" -ne 0 ] && __FILE="/etc/ddns/services_ipv6"	# IPv6

	# use a private temporary file instead of a fifo to avoid races in cwd
	__TMP="$ddns_rundir/services.$$"
	( umask 077; sed '/^#/d; /^[ \t]*$/d; s/\"//g' "$__FILE" > "$__TMP" ) 2>/dev/null || {
		rm -f "$__TMP"
		eval "$__DEST_URL=\"\""
		eval "$__DEST_SCRIPT=\"\""
		eval "$__DEST_ANSWER=\"\""
		return 1
	}

	while read -r __SERVICE __DATA __ANSWER; do
		if [ "$__SERVICE" = "$service_name" ]; then
			# check if URL or SCRIPT is given
			case "$__DATA" in
				http://*|https://*) __URL="$__DATA"; __SCRIPT="" ;;
				*) __URL=""; __SCRIPT="/usr/lib/ddns/$__DATA" ;;
			esac

			eval "$__DEST_URL=\"\$__URL\""
			eval "$__DEST_SCRIPT=\"\$__SCRIPT\""
			eval "$__DEST_ANSWER=\"\$__ANSWER\""
			rm -f "$__TMP"
			return 0
		fi
	done < "$__TMP"
	rm -f "$__TMP"

	eval "$__DEST_URL=\"\""	# no service match clear variables
	eval "$__DEST_SCRIPT=\"\""
	eval "$__DEST_ANSWER=\"\""
	return 1
}

# Calculate seconds from interval and unit
# $1	Name of Variable to store result in
# $2	Number and
# $3	Unit of time interval
get_seconds() {
	[ $# -ne 3 ] && write_log 12 "Error calling 'get_seconds()' - wrong number of parameters"
	is_varname "$1" || write_log 12 "Error calling 'get_seconds()' - invalid variable name"
	if ! is_uint "$2"; then
		write_log 14 "Invalid interval value '$2' for variable '$1'"
		eval "$1=0"
		return 1
	fi
	case "$3" in
		"days" )	eval "$1=$(( $2 * 86400 ))";;
		"hours" )	eval "$1=$(( $2 * 3600 ))";;
		"minutes" )	eval "$1=$(( $2 * 60 ))";;
		"seconds" )	eval "$1=$2";;
		* )
			write_log 14 "Invalid interval unit '$3' for variable '$1'"
			eval "$1=0"
			return 1
			;;
	esac
	return 0
}

timeout() {
	#.copied from http://www.ict.griffith.edu.au/anthony/software/timeout.sh
	# only did the following changes
	#	- commented out "#!/bin/bash" and usage section
	#	- replace exit by return for usage as function
	#	- some reformatting
	#
	# timeout [-SIG] time [--] command args...
	#
	# Run the given command until completion, but kill it if it runs too long.
	# Specifically designed to exit immediately (no sleep interval) and clean up
	# nicely without messages or leaving any extra processes when finished.
	#
	# Example use
	#    timeout 5 countdown
	#
	# Based on notes in my "Shell Script Hints", section "Command Timeout"
	#   http://www.ict.griffith.edu.au/~anthony/info/shell/script.hints
	#
	# This script uses a lot of tricks to terminate both the background command,
	# the timeout script, and even the sleep process.  It also includes trap
	# commands to prevent sub-shells reporting expected "Termination Errors".
	#
	# It took years of occasional trials, errors and testing to get a pure bash
	# timeout command working as well as this does.
	#
	#.Anthony Thyssen     6 April 2011
	#
#	PROGNAME=$(type $0 | awk '{print $3}')	# search for executable on path
#	PROGDIR=$(dirname $PROGNAME)		# extract directory of program
#	PROGNAME=$(basename $PROGNAME)		# base name of program

	# output the script comments as docs
#	Usage() {
#		echo >&2 "$PROGNAME:" "$@"
#		sed >&2 -n '/^###/q; /^#/!q; s/^#//; s/^ //; 3s/^/Usage: /; 2,$ p' "$PROGDIR/$PROGNAME"
#		exit 10;
#	}

	SIG=-TERM

	while [ $# -gt 0 ]; do
		case "$1" in
			--)
				# forced end of user options
				shift;
				break ;;
#			-\?|--help|--doc*)
#				Usage ;;
			[0-9]*)
				TIMEOUT="$1" ;;
			-*)
				SIG="$1" ;;
			*)
				# unforced  end of user options
				break ;;
		esac
		shift	# next option
	done

	# run main command in backgrounds and get its pid
	"$@" &
	command_pid=$!

	# timeout sub-process abort countdown after ABORT seconds! also backgrounded
	sleep_pid=0
	(
		# cleanup sleep process
		trap 'kill -TERM $sleep_pid; return 1' 1 2 3 15
		# sleep timeout period in background
		sleep $TIMEOUT &
		sleep_pid=$!
		wait $sleep_pid
		# Abort the command
		kill $SIG $command_pid >/dev/null 2>&1
		return 1
	) &
	timeout_pid=$!

	# Wait for main command to finished or be timed out
	wait $command_pid
	status=$?

	# Clean up timeout sub-shell - if it is still running!
	kill $timeout_pid 2>/dev/null
	wait $timeout_pid 2>/dev/null

	# Uncomment to check if a LONG sleep still running (no sleep should be)
	# sleep 1
	# echo "-----------"
	# /bin/ps j  # uncomment to show if abort "sleep" is still sleeping

	return $status
}

# verify given host and port is connectable
# $1	Host/IP to verify
# $2	Port to verify
verify_host_port() {
	local __HOST="$1" __PORT="$2" __NC __NCEXT __IP __IPV4 __IPV6 __PROG __ERR __OLD_IFS
	# return codes
	# 1	system specific error
	# 2	nslookup/host error
	# 3	nc (netcat) error
	# 4	unmatched IP version

	[ $# -ne 2 ] && write_log 12 "Error calling 'verify_host_port()' - wrong number of parameters"
	if [ -z "$__HOST" ] || ! is_uint "$__PORT" || [ "$__PORT" -lt 1 -o "$__PORT" -gt 65535 ]; then
		write_log 3 "Invalid host or port '$__HOST:$__PORT'"
		return 1
	fi

	__NC=$(command -v nc)
	case "$__HOST" in
		-*) write_log 3 "Invalid host '$__HOST'"; return 2 ;;
	esac
	if ! check_charset "$__HOST" "[a-zA-Z0-9._:-]"; then
		write_log 3 "Invalid host '$__HOST'"
		return 2
	fi

	# check if ip or FQDN was given
	if is_ipv4 "$__HOST"; then
		__IPV4="$__HOST"
	elif is_ipv6 "$__HOST"; then
		__IPV6="$__HOST"
	else
		# if FQDN given get IP address
		if [ -n "$BIND_HOST" ]; then	# use BIND host if installed
			__PROG="BIND host"
			"$BIND_HOST" "$__HOST" >"$DATFILE" 2>"$ERRFILE"
			__ERR=$?
		elif [ -n "$KNOT_HOST" ]; then	# use Knot host if installed
			__PROG="Knot host"
			"$KNOT_HOST" "$__HOST" >"$DATFILE" 2>"$ERRFILE"
			__ERR=$?
		elif [ -n "$DRILL" ]; then	# use drill if installed
			__PROG="drill"
			"$DRILL" -V0 "$__HOST" A >"$DATFILE" 2>"$ERRFILE"
			__ERR=$?
			"$DRILL" -V0 "$__HOST" AAAA >>"$DATFILE" 2>>"$ERRFILE" || [ "$__ERR" -ne 0 ] || __ERR=$?
		elif [ -n "$HOSTIP" ]; then	# use hostip if installed
			__PROG="hostip"
			"$HOSTIP" "$__HOST" >"$DATFILE" 2>"$ERRFILE"
			__ERR=$?
			"$HOSTIP" -6 "$__HOST" >>"$DATFILE" 2>>"$ERRFILE" || [ "$__ERR" -ne 0 ] || __ERR=$?
		elif [ -n "$NSLOOKUP" ]; then	# use BusyBox nslookup
			__PROG="BusyBox nslookup"
			"$NSLOOKUP" "$__HOST" >"$DATFILE" 2>"$ERRFILE"
			__ERR=$?
		else
			write_log 3 "No supported DNS resolver installed"
			return 2
		fi
		write_log 7 "#> $__PROG lookup for '$__HOST'"
		# command error
		[ "$__ERR" -gt 0 ] && {
			write_log 3 "DNS Resolver Error - $__PROG Error '$__ERR'"
			write_log 7 "$(cat "$ERRFILE")"
			return 2
		}
		# extract IP address
		if [ -n "$BIND_HOST" -o -n "$KNOT_HOST" ]; then	# use BIND host or Knot host if installed
			__IPV4=$(awk -F "address " '/has address/ {print $2; exit}' "$DATFILE")
			__IPV6=$(awk -F "address " '/has IPv6/ {print $2; exit}' "$DATFILE")
		elif [ -n "$DRILL" ]; then	# use drill if installed
			__IPV4=$(awk -v h="$__HOST" 'index($0, h) == 1 {print $5}' "$DATFILE" | grep -m 1 -o "$IPV4_REGEX")
			__IPV6=$(awk -v h="$__HOST" 'index($0, h) == 1 {print $5}' "$DATFILE" | grep -m 1 -o "$IPV6_REGEX")
		elif [ -n "$HOSTIP" ]; then	# use hostip if installed
			__IPV4=$(grep -m 1 -o "$IPV4_REGEX" "$DATFILE")
			__IPV6=$(grep -m 1 -o "$IPV6_REGEX" "$DATFILE")
		else	# use BusyBox nslookup
			__IPV4=$(sed -ne "/^Name:/,\$ { s/^Address[0-9 ]\{0,\}: \($IPV4_REGEX\).*$/\\1/p }" "$DATFILE")
			__IPV6=$(sed -ne "/^Name:/,\$ { s/^Address[0-9 ]\{0,\}: \($IPV6_REGEX\).*$/\\1/p }" "$DATFILE")
		fi
		__IPV4=$(printf '%s\n' "$__IPV4" | head -n 1)
		__IPV6=$(printf '%s\n' "$__IPV6" | head -n 1)
		is_ipv4 "$__IPV4" || __IPV4=""
		is_ipv6 "$__IPV6" || __IPV6=""
	fi

	# check IP version if forced
	if [ "${force_ipversion:-0}" -ne 0 ]; then
		__ERR=0
		[ "${use_ipv6:-0}" -eq 0 -a -z "$__IPV4" ] && __ERR=4
		[ "${use_ipv6:-0}" -eq 1 -a -z "$__IPV6" ] && __ERR=6
		[ "$__ERR" -gt 0 ] && {
			[ -n "$LUCI_HELPER" ] && return 4
			write_log 14 "Verify host Error '4' - Forced IP Version IPv$__ERR don't match"
			return 4
		}
	fi

	if [ -z "$__NC" ]; then
		write_log 3 "Netcat (nc) command not found"
		return 3
	fi
	# busybox nc compiled without -l option "NO OPT l!" -> critical error
	"$__NC" --help 2>&1 | grep -i "NO OPT l!" >/dev/null 2>&1 && \
		write_log 12 "Busybox nc (netcat) compiled without '-l' option, error 'NO OPT l!'"
	# busybox nc compiled with extensions
	__NCEXT=$("$__NC" --help 2>&1 | grep "\-w" 2>/dev/null)

	# connectivity test
	# run busybox nc to HOST PORT
	# busybox might be compiled with "FEATURE_PREFER_IPV4_ADDRESS=n"
	# then nc will try to connect via IPv6 if there is any IPv6 available on any host interface
	# not worrying, if there is an IPv6 wan address
	# so if not "force_ipversion" to use_ipv6 then connect test via ipv4, if available
	if [ "${force_ipversion:-0}" -ne 0 -a "${use_ipv6:-0}" -ne 0 ] || [ -z "$__IPV4" ]; then
		__IP="$__IPV6"
	else
		__IP="$__IPV4"
	fi
	[ -n "$__IP" ] || {
		write_log 3 "No usable IP address for '$__HOST'"
		return 2
	}

	if [ -n "$__NCEXT" ]; then	# BusyBox nc compiled with extensions (timeout support)
		"$__NC" -w 1 "$__IP" "$__PORT" </dev/null >"$DATFILE" 2>"$ERRFILE"
		__ERR=$?
		[ "$__ERR" -eq 0 ] && return 0
		write_log 3 "Connect error - BusyBox nc (netcat) Error '$__ERR'"
		write_log 7 "$(cat "$ERRFILE")"
		return 3
	else		# nc compiled without extensions (no timeout support)
		timeout 2 -- "$__NC" "$__IP" "$__PORT" </dev/null >"$DATFILE" 2>"$ERRFILE"
		__ERR=$?
		[ "$__ERR" -eq 0 ] && return 0
		write_log 3 "Connect error - BusyBox nc (netcat) timeout Error '$__ERR'"
		return 3
	fi
}

# verify given DNS server if connectable
# $1	DNS server to verify
verify_dns() {
	local __ERR=255	# last error buffer
	local __CNT=0	# error counter

	[ $# -ne 1 ] && write_log 12 "Error calling 'verify_dns()' - wrong number of parameters"
	if [ -z "$1" ] || ! check_charset "$1" "$DNS_CHARSET"; then
		write_log 14 "Invalid DNS server '$1'"
		return 2
	fi
	case "$1" in
		-*) write_log 14 "Invalid DNS server '$1'"; return 2 ;;
	esac
	write_log 7 "Verify DNS server '$1'"

	while [ "$__ERR" -ne 0 ]; do
		# DNS uses port 53
		verify_host_port "$1" "53"
		__ERR=$?
		if [ -n "$LUCI_HELPER" ]; then	# no retry if called by LuCI helper script
			return "$__ERR"
		elif [ "$__ERR" -ne 0 -a "$VERBOSE" -gt 1 ]; then	# VERBOSE > 1 then NO retry
			write_log 4 "Verify DNS server '$1' failed - Verbose Mode: $VERBOSE - NO retry on error"
			return "$__ERR"
		elif [ "$__ERR" -ne 0 ]; then
			__CNT=$(( __CNT + 1 ))	# increment error counter
			# if error count > retry_count leave here
			[ "${retry_count:-0}" -gt 0 -a "$__CNT" -gt "${retry_count:-0}" ] && \
				write_log 14 "Verify DNS server '$1' failed after $retry_count retries"

			write_log 4 "Verify DNS server '$1' failed - retry $__CNT/$retry_count in $RETRY_SECONDS seconds"
			sleep "$RETRY_SECONDS" &
			PID_SLEEP=$!
			wait "$PID_SLEEP"	# enable trap-handler
			PID_SLEEP=0
		fi
	done
	return 0
}

# analyze and verify given proxy string
# $1	Proxy-String to verify
verify_proxy() {
	#	complete entry		user:password@host:port
	# 				inside user and password NO '@' of ":" allowed
	#	host and port only	host:port
	#	host only		host		ERROR unsupported
	#	IPv4 address instead of host	123.234.234.123
	#	IPv6 address instead of host	[xxxx:....:xxxx]	in square bracket
	local __TMP __HOST __PORT __ERR=255 __CNT=0
	local __PROXY_PART

	[ $# -ne 1 ] && write_log 12 "Error calling 'verify_proxy()' - wrong number of parameters"
	case "${1:-}" in
		*[[:cntrl:]]*) write_log 14 "Invalid Proxy server"; [ -n "$LUCI_HELPER" ] && return 5; return 5 ;;
	esac
	write_log 7 "Verify Proxy server 'http://$1'"

	# try to split user:password "@" host:port
	case "$1" in
		*@*) __PROXY_PART="${1##*@}" ;;
		*) __PROXY_PART="$1" ;;
	esac
	case "$__PROXY_PART" in
		\[*\]:*)
			__HOST="${__PROXY_PART#\[}"
			__HOST="${__HOST%%\]*}"
			__PORT="${__PROXY_PART##*\]:}"
			;;
		\[*\])
			__HOST="${__PROXY_PART#\[}"
			__HOST="${__HOST%%\]*}"
			__PORT=""
			;;
		*:*)
			__HOST="${__PROXY_PART%:*}"
			__PORT="${__PROXY_PART##*:}"
			;;
		*)
			__HOST="$__PROXY_PART"
			__PORT=""
			;;
	esac
	# No Port detected / invalid port - EXITING
	if [ -z "$__PORT" ] || ! is_uint "$__PORT" || [ "$__PORT" -lt 1 -o "$__PORT" -gt 65535 ]; then
		[ -n "$LUCI_HELPER" ] && return 5
		write_log 14 "Invalid Proxy server Error '5' - proxy port missing or invalid"
		return 5
	fi
	if [ -z "$__HOST" ] || ! check_charset "$__HOST" "[a-zA-Z0-9._:-]"; then
		[ -n "$LUCI_HELPER" ] && return 5
		write_log 14 "Invalid Proxy server Error '5' - invalid proxy host"
		return 5
	fi
	case "$__HOST" in
		-*) [ -n "$LUCI_HELPER" ] && return 5; write_log 14 "Invalid Proxy server Error '5' - invalid proxy host"; return 5 ;;
	esac

	while [ "$__ERR" -gt 0 ]; do
		verify_host_port "$__HOST" "$__PORT"
		__ERR=$?
		if [ -n "$LUCI_HELPER" ]; then	# no retry if called by LuCI helper script
			return "$__ERR"
		elif [ "$__ERR" -gt 0 -a "$VERBOSE" -gt 1 ]; then	# VERBOSE > 1 then NO retry
			write_log 4 "Verify Proxy server '$1' failed - Verbose Mode: $VERBOSE - NO retry on error"
			return "$__ERR"
		elif [ "$__ERR" -gt 0 ]; then
			__CNT=$(( __CNT + 1 ))	# increment error counter
			# if error count > retry_count leave here
			[ "${retry_count:-0}" -gt 0 -a "$__CNT" -gt "${retry_count:-0}" ] && \
				write_log 14 "Verify Proxy server '$1' failed after $retry_count retries"

			write_log 4 "Verify Proxy server '$1' failed - retry $__CNT/$retry_count in $RETRY_SECONDS seconds"
			sleep "$RETRY_SECONDS" &
			PID_SLEEP=$!
			wait "$PID_SLEEP"	# enable trap-handler
			PID_SLEEP=0
		fi
	done
	return 0
}

do_transfer() {
	# $1	# URL to use
	local __URL="$1"
	local __ERR=0
	local __CNT=0	# error counter
	local __PROG __RUNPROG __HTTPS="${use_https:-0}"
	local __Q_DAT __Q_ERR __Q_URL

	[ $# -ne 1 ] && write_log 12 "Error in 'do_transfer()' - wrong number of parameters"
	[ -n "$__URL" ] || {
		write_log 3 "No URL given for transfer"
		return 1
	}
	case "$__URL" in
		https://*) __HTTPS=1 ;;
		http://*) ;;
		*)
			write_log 14 "Invalid URL scheme in '$__URL'"
			return 1
			;;
	esac
	case "$__HTTPS" in
		1) ;;
		*) __HTTPS=0 ;;
	esac

	__Q_DAT=$(shell_quote "$DATFILE")
	__Q_ERR=$(shell_quote "$ERRFILE")
	__Q_URL=$(shell_quote "$__URL")

	# lets prefer GNU Wget because it does all for us - IPv4/IPv6/HTTPS/PROXY/force IP version
	if [ -n "$WGET_SSL" -a "${USE_CURL:-0}" -eq 0 ]; then	# except global option use_curl is set to "1"
		__PROG="$WGET_SSL -nv -t 1 -O $__Q_DAT -o $__Q_ERR"	# non_verbose no_retry outfile errfile
		# force network/ip to use for communication
		if [ -n "$bind_network" ]; then
			local __BINDIP __BIND_FN
			if ! check_charset "$bind_network" "$NET_CHARSET"; then
				write_log 14 "Invalid bind_network '$bind_network'"
			fi
			# set correct program to detect IP
			if [ "${use_ipv6:-0}" -eq 0 ]; then
				network_get_ipaddr __BINDIP "$bind_network" || \
					write_log 13 "Can not detect local IP using 'network_get_ipaddr $bind_network' - Error: '$?'"
			else
				network_get_ipaddr6 __BINDIP "$bind_network" || \
					write_log 13 "Can not detect local IP using 'network_get_ipaddr6 $bind_network' - Error: '$?'"
			fi
			write_log 7 "Force communication via IP '$__BINDIP'"
			__PROG="$__PROG --bind-address=$(shell_quote "$__BINDIP")"
		fi
		# force ip version to use
		if [ "${force_ipversion:-0}" -eq 1 ]; then
			[ "${use_ipv6:-0}" -eq 0 ] && __PROG="$__PROG -4" || __PROG="$__PROG -6"	# force IPv4/IPv6
		fi
		# set certificate parameters
		if [ "$__HTTPS" -eq 1 ]; then
			if [ "$cacert" = "IGNORE" ]; then	# idea from Ticket #15327 to ignore server cert
				__PROG="$__PROG --no-check-certificate"
			elif [ -f "$cacert" ]; then
				__PROG="$__PROG --ca-certificate=$(shell_quote "$cacert")"
			elif [ -d "$cacert" ]; then
				__PROG="$__PROG --ca-directory=$(shell_quote "$cacert")"
			elif [ -n "$cacert" ]; then		# it's not a file and not a directory but given
				write_log 14 "No valid certificate(s) found at '$cacert' for HTTPS communication"
			fi
		fi
		# disable proxy if no set (there might be .wgetrc or .curlrc or wrong environment set)
		[ -z "$proxy" ] && __PROG="$__PROG --no-proxy"

		__RUNPROG="$__PROG $__Q_URL"	# build final command
		__PROG="GNU Wget"		# reuse for error logging

	# 2nd choice is cURL IPv4/IPv6/HTTPS
	# libcurl might be compiled without Proxy or HTTPS Support
	elif [ -n "$CURL" ]; then
		# CURL_SSL not empty then SSL support available
		local __CURL_SSL=""
		__CURL_SSL=$("$CURL" -V 2>/dev/null | grep "Protocols:" | grep -F "https")
		__PROG="$CURL -RsS -o $__Q_DAT --stderr $__Q_ERR"
		# check HTTPS support
		[ -z "$__CURL_SSL" -a "$__HTTPS" -eq 1 ] && \
			write_log 13 "cURL: libcurl compiled without https support"
		# force network/interface-device to use for communication
		if [ -n "$bind_network" ]; then
			local __DEVICE
			if ! check_charset "$bind_network" "$NET_CHARSET"; then
				write_log 14 "Invalid bind_network '$bind_network'"
			fi
			network_get_physdev __DEVICE "$bind_network" || \
				write_log 13 "Can not detect local device using 'network_get_physdev $bind_network' - Error: '$?'"
			write_log 7 "Force communication via device '$__DEVICE'"
			__PROG="$__PROG --interface $(shell_quote "$__DEVICE")"
		fi
		# force ip version to use
		if [ "${force_ipversion:-0}" -eq 1 ]; then
			[ "${use_ipv6:-0}" -eq 0 ] && __PROG="$__PROG -4" || __PROG="$__PROG -6"	# force IPv4/IPv6
		fi
		# set certificate parameters
		if [ "$__HTTPS" -eq 1 ]; then
			if [ "$cacert" = "IGNORE" ]; then	# idea from Ticket #15327 to ignore server cert
				__PROG="$__PROG --insecure"	# but not empty better to use "IGNORE"
			elif [ -f "$cacert" ]; then
				__PROG="$__PROG --cacert $(shell_quote "$cacert")"
			elif [ -d "$cacert" ]; then
				__PROG="$__PROG --capath $(shell_quote "$cacert")"
			elif [ -n "$cacert" ]; then		# it's not a file and not a directory but given
				write_log 14 "No valid certificate(s) found at '$cacert' for HTTPS communication"
			fi
		fi
		# disable proxy if no set (there might be .wgetrc or .curlrc or wrong environment set)
		# or check if libcurl compiled with proxy support
		if [ -z "$proxy" ]; then
			__PROG="$__PROG --noproxy $(shell_quote '*')"
		elif [ -z "$CURL_PROXY" ]; then
			# if libcurl has no proxy support and proxy should be used then force ERROR
			write_log 13 "cURL: libcurl compiled without Proxy support"
		fi

		__RUNPROG="$__PROG $__Q_URL"	# build final command
		__PROG="cURL"			# reuse for error logging

	# uclient-fetch possibly with ssl support if /lib/libustream-ssl.so installed
	elif [ -n "$UCLIENT_FETCH" ]; then
		# UCLIENT_FETCH_SSL not empty then SSL support available
		local __UCLIENT_FETCH_SSL
		__UCLIENT_FETCH_SSL=$(find /lib /usr/lib -name libustream-ssl.so* 2>/dev/null)
		__PROG="$UCLIENT_FETCH -q -O $__Q_DAT"
		# force network/ip not supported
		[ -n "$bind_network" ] && \
			write_log 14 "uclient-fetch: FORCE binding to specific address not supported"
		# force ip version to use
		if [ "${force_ipversion:-0}" -eq 1 ]; then
			[ "${use_ipv6:-0}" -eq 0 ] && __PROG="$__PROG -4" || __PROG="$__PROG -6"       # force IPv4/IPv6
		fi
		# https possibly not supported
		[ "$__HTTPS" -eq 1 -a -z "$__UCLIENT_FETCH_SSL" ] && \
			write_log 14 "uclient-fetch: no HTTPS support! Additional install one of ustream-ssl packages"
		# proxy support
		[ -z "$proxy" ] && __PROG="$__PROG -Y off" || __PROG="$__PROG -Y on"
		# https & certificates
		if [ "$__HTTPS" -eq 1 ]; then
			if [ "$cacert" = "IGNORE" ]; then
				__PROG="$__PROG --no-check-certificate"
			elif [ -f "$cacert" ]; then
				__PROG="$__PROG --ca-certificate=$(shell_quote "$cacert")"
			elif [ -n "$cacert" ]; then		# it's not a file; nothing else supported
				write_log 14 "No valid certificate file '$cacert' for HTTPS communication"
			fi
		fi
		__RUNPROG="$__PROG $__Q_URL 2>$__Q_ERR"		# build final command
		__PROG="uclient-fetch"				# reuse for error logging

	# Busybox Wget or any other wget in search $PATH (did not support neither IPv6 nor HTTPS)
	elif [ -n "$WGET" ]; then
		__PROG="$WGET -q -O $__Q_DAT"
		# force network/ip not supported
		[ -n "$bind_network" ] && \
			write_log 14 "BusyBox Wget: FORCE binding to specific address not supported"
		# force ip version not supported
		[ "${force_ipversion:-0}" -eq 1 ] && \
			write_log 14 "BusyBox Wget: Force connecting to IPv4 or IPv6 addresses not supported"
		# https not supported
		[ "$__HTTPS" -eq 1 ] && \
			write_log 14 "BusyBox Wget: no HTTPS support"
		# disable proxy if no set (there might be .wgetrc or .curlrc or wrong environment set)
		[ -z "$proxy" ] && __PROG="$__PROG -Y off"

		__RUNPROG="$__PROG $__Q_URL 2>$__Q_ERR"		# build final command
		__PROG="Busybox Wget"				# reuse for error logging

	else
		write_log 13 "Neither 'Wget' nor 'cURL' nor 'uclient-fetch' installed or executable"
	fi

	while : ; do
		write_log 7 "#> $__RUNPROG"
		(
			set -f
			eval "$__RUNPROG"	# DO transfer
		)
		__ERR=$?			# save error code
		[ "$__ERR" -eq 0 ] && return 0	# no error leave
		[ -n "$LUCI_HELPER" ] && return 1	# no retry if called by LuCI helper script

		write_log 3 "$__PROG Error: '$__ERR'"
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
	# we should never come here there must be a programming error
	write_log 12 "Error in 'do_transfer()' - program coding error"
}

send_update() {
	# $1	# IP to set at DDNS service provider
	local __IP

	[ $# -ne 1 ] && write_log 12 "Error calling 'send_update()' - wrong number of parameters"

	if ! is_valid_ip "$1"; then
		write_log 3 "No or invalid IP '$1' given! Please check your configuration"
		return 127
	fi
	__IP="$1"
	if [ "${upd_privateip:-0}" -eq 0 ] && ! is_public_ip "$__IP"; then
		write_log 3 "No or private or invalid IP '$__IP' given! Please check your configuration"
		return 127
	fi

	if [ -n "$update_script" ]; then
		if [ ! -f "$update_script" ] || [ ! -r "$update_script" ]; then
			write_log 14 "Custom update_script '$update_script' not found or not readable!"
		fi
		write_log 7 "parsing script '$update_script'"
		. "$update_script"
		return $?
	else
		local __URL

		[ -n "$update_url" ] || {
			write_log 14 "No update_url found/defined or no update_script found/defined!"
		}
		case "$update_url" in
			http://*|https://*) ;;
			*)
				write_log 14 "Invalid update_url scheme in '$update_url'"
				return 1
				;;
		esac

		# do literal replaces in URL
		__URL="$update_url"
		__URL=$(replace_placeholder "$__URL" "[USERNAME]" "$URL_USER")
		__URL=$(replace_placeholder "$__URL" "[PASSWORD]" "$URL_PASS")
		__URL=$(replace_placeholder "$__URL" "[PARAMENC]" "$URL_PENC")
		__URL=$(replace_placeholder "$__URL" "[PARAMOPT]" "$param_opt")
		__URL=$(replace_placeholder "$__URL" "[DOMAIN]" "$domain")
		__URL=$(replace_placeholder "$__URL" "[IP]" "$__IP")
		if [ "${use_https:-0}" -ne 0 ]; then
			case "$__URL" in
				http://*) __URL="https://${__URL#http://}" ;;
			esac
		fi

		do_transfer "$__URL" || return 1

		write_log 7 "DDNS Provider answered:\n$(cat "$DATFILE")"

		[ -z "$UPD_ANSWER" ] && return 0	# not set then ignore

		grep -i -E "$UPD_ANSWER" "$DATFILE" >/dev/null 2>&1
		return $?	# "0" if found
	fi
}

get_local_ip () {
	# $1	Name of Variable to store local IP (LOCAL_IP)
	local __DEST="$1"
	local __CNT=0	# error counter
	local __DATA __URL __ERR __DATA4 __DATA6 __TYP __ADR __TIME __TIME4 __TIME6

	[ $# -ne 1 ] && write_log 12 "Error calling 'get_local_ip()' - wrong number of parameters"
	is_varname "$__DEST" || write_log 12 "Error calling 'get_local_ip()' - invalid variable name"
	write_log 7 "Detect local IP on '$ip_source'"

	while : ; do
		__DATA=""
		case "$ip_source" in
		network)
			[ -n "$ip_network" ] || write_log 12 "No ip_network set for ip_source 'network'"
			if ! check_charset "$ip_network" "$NET_CHARSET"; then
				write_log 14 "Invalid ip_network '$ip_network'"
			fi
			# set correct program
			network_flush_cache	# force re-read data from ubus
			if [ "${use_ipv6:-0}" -eq 0 ]; then
				network_get_ipaddr __DATA "$ip_network" || \
					write_log 13 "Can not detect local IP using network_get_ipaddr '$ip_network' - Error: '$?'"
			else
				network_get_ipaddr6 __DATA "$ip_network" || \
					write_log 13 "Can not detect local IP using network_get_ipaddr6 '$ip_network' - Error: '$?'"
			fi
			[ -n "$__DATA" ] && write_log 7 "Local IP '$__DATA' detected on network '$ip_network'"
			;;
		interface)
			[ -n "$ip_interface" ] || write_log 12 "No ip_interface set for ip_source 'interface'"
			if ! check_charset "$ip_interface" "$NET_CHARSET"; then
				write_log 14 "Invalid ip_interface '$ip_interface'"
			fi
			__DATA4=""
			__DATA6=""
			if [ -n "$(command -v ip)" ]; then		# ip program installed
				write_log 7 "#> ip -o addr show dev $ip_interface scope global >$DATFILE 2>$ERRFILE"
				ip -o addr show dev "$ip_interface" scope global >"$DATFILE" 2>"$ERRFILE"
				__ERR=$?
				if [ "$__ERR" -eq 0 ]; then
					# DATFILE (sample)
					# 10: l2tp-inet: <POINTOPOINT,MULTICAST,NOARP,UP,LOWER_UP> mtu 1456 qdisc fq_codel state UNKNOWN qlen 3\    link/ppp
					# 10: l2tp-inet    inet 95.30.176.51 peer 95.30.176.1/32 scope global l2tp-inet\       valid_lft forever preferred_lft forever
					# 5: eth1: <BROADCAST,MULTICAST,UP,LOWER_UP> mtu 1500 qdisc fq_codel state UP qlen 1000\    link/ether 08:00:27:d0:10:32 brd ff:ff:ff:ff:ff:ff
					# 5: eth1    inet 172.27.10.128/24 brd 172.27.10.255 scope global eth1\       valid_lft forever preferred_lft forever
					# 5: eth1    inet 172.55.55.155/24 brd 172.27.10.255 scope global eth1\       valid_lft 12345sec preferred_lft 12345sec
					# 5: eth1    inet6 2002:b0c7:f326::806b:c629:b8b9:433/128 scope global dynamic \       valid_lft 8026sec preferred_lft 8026sec
					# 5: eth1    inet6 fd43:5368:6f6d:6500:806b:c629:b8b9:433/128 scope global dynamic \       valid_lft 8026sec preferred_lft 8026sec
					# 5: eth1    inet6 fd43:5368:6f6d:6500:a00:27ff:fed0:1032/64 scope global dynamic \       valid_lft 14352sec preferred_lft 14352sec
					# 5: eth1    inet6 2002:b0c7:f326::a00:27ff:fed0:1032/64 scope global dynamic \       valid_lft 14352sec preferred_lft 14352sec

					#    remove      remove     remove      replace     replace
					#     link     inet6 fxxx    sec      forever=>-1   / => ' ' to separate subnet from ip
					sed "/link/d; /inet6 f/d; s/sec//g; s/forever/-1/g; s/\// /g" "$DATFILE" | \
						awk '{ print $3" "$4" "$NF }' > "$ERRFILE"	# temp reuse ERRFILE
					# we only need    inet?   IP  prefered time

					__TIME4=0
					__TIME6=0
					while read -r __TYP __ADR __TIME; do
						__TIME=${__TIME:-0}	# supress shell errors on last (empty) line of DATFILE
						#    IPversion       no "-1" record stored - now "-1" record or new time > oldtime
						[ "$__TYP" = "inet6" -a "$__TIME6" -ge 0 -a \( "$__TIME" -lt 0 -o "$__TIME" -gt "$__TIME6" \) ] && {
							__DATA6="$__ADR"
							__TIME6="$__TIME"
						}
						[ "$__TYP" = "inet" -a "$__TIME4" -ge 0 -a \( "$__TIME" -lt 0 -o "$__TIME" -gt "$__TIME4" \) ] && {
							__DATA4="$__ADR"
							__TIME4="$__TIME"
						}
					done < "$ERRFILE"
				else
					write_log 3 "ip Error: '$__ERR'"
					write_log 7 "$(cat "$ERRFILE")"		# report error
				fi
			else					# use deprecated ifconfig
				write_log 7 "#> ifconfig $ip_interface >$DATFILE 2>$ERRFILE"
				ifconfig "$ip_interface" >"$DATFILE" 2>"$ERRFILE"
				__ERR=$?
				if [ "$__ERR" -eq 0 ]; then
					__DATA4=$(awk '
						/inet addr:/ {	# Filter IPv4
						#   inet addr:192.168.1.1  Bcast:192.168.1.255  Mask:255.255.255.0
						$1="";		# remove inet
						$3="";		# remove Bcast: ...
						$4="";		# remove Mask: ...
						FS=":";		# separator ":"
						$0=$0;		# reread to activate separator
						$1="";		# remove addr
						FS=" ";		# set back separator to default " "
						$0=$0;		# reread to activate separator (remove whitespaces)
						print $1;	# print IPv4 addr
						}' "$DATFILE"
					)
					__DATA6=$(awk '
						/inet6/ && /: [0-9a-eA-E]/ {	# Filter IPv6 exclude fxxx
						#   inet6 addr: 2001:db8::xxxx:xxxx/32 Scope:Global
						FS="/";		# separator "/"
						$0=$0;		# reread to activate separator
						$2="";		# remove everything behind "/"
						FS=" ";		# set back separator to default " "
						$0=$0;		# reread to activate separator
						print $3;	# print IPv6 addr
						}' "$DATFILE"
					)
				else
					write_log 3 "ifconfig Error: '$__ERR'"
					write_log 7 "$(cat "$ERRFILE")"		# report error
				fi
			fi
			[ "${use_ipv6:-0}" -eq 0 ] && __DATA="$__DATA4" || __DATA="$__DATA6"
			if [ -n "$__DATA" ] && ! is_valid_ip "$__DATA"; then
				write_log 4 "Invalid IP '$__DATA' detected on interface '$ip_interface'"
				__DATA=""
			fi
			[ -n "$__DATA" ] && write_log 7 "Local IP '$__DATA' detected on interface '$ip_interface'"
			;;
		script)
			[ -n "$ip_script" ] || write_log 12 "No ip_script set for ip_source 'script'"
			write_log 7 "#> $ip_script >$DATFILE 2>$ERRFILE"
			set -f
			# shellcheck disable=SC2086
			set -- $ip_script
			set +f
			if [ $# -eq 0 ]; then
				__ERR=1
			else
				"$@" >"$DATFILE" 2>"$ERRFILE"
				__ERR=$?
			fi
			if [ "$__ERR" -eq 0 ]; then
				__DATA=$(cat "$DATFILE")
				if [ -n "$__DATA" ] && ! is_valid_ip "$__DATA"; then
					write_log 4 "Script '$ip_script' returned invalid IP '$__DATA'"
					__DATA=""
				fi
				[ -n "$__DATA" ] && write_log 7 "Local IP '$__DATA' detected via script '$ip_script'"
			else
				write_log 3 "$ip_script Error: '$__ERR'"
				write_log 7 "$(cat "$ERRFILE")"		# report error
			fi
			;;
		web)
			if [ -z "$ip_url" ]; then
				write_log 12 "No ip_url set for ip_source 'web'"
			fi
			if do_transfer "$ip_url"; then
				# use correct regular expression
				if [ "${use_ipv6:-0}" -eq 0 ]; then
					__DATA=$(grep -m 1 -o "$IPV4_REGEX" "$DATFILE")
				else
					__DATA=$(grep -m 1 -o "$IPV6_REGEX" "$DATFILE")
				fi
				if [ -n "$__DATA" ] && ! is_valid_ip "$__DATA"; then
					__DATA=""
				fi
				[ -n "$__DATA" ] && write_log 7 "Local IP '$__DATA' detected on web at '$ip_url'"
			fi
			;;
		*)
			write_log 12 "Error in 'get_local_ip()' - unhandled ip_source '$ip_source'"
			return 1
			;;
		esac
		# valid data found return here
		[ -n "$__DATA" ] && {
			eval "$__DEST=\"\$__DATA\""
			return 0
		}

		[ -n "$LUCI_HELPER" ] && return 1	# no retry if called by LuCI helper script

		write_log 7 "Data detected:"
		[ -f "$DATFILE" ] && write_log 7 "$(cat "$DATFILE")"

		[ "${VERBOSE:-0}" -gt 1 ] && {
			# VERBOSE > 1 then NO retry
			write_log 4 "Get local IP via '$ip_source' failed - Verbose Mode: $VERBOSE - NO retry on error"
			return 1
		}

		__CNT=$(( __CNT + 1 ))	# increment error counter
		# if error count > retry_count leave here
		[ "${retry_count:-0}" -gt 0 -a "$__CNT" -gt "${retry_count:-0}" ] && \
			write_log 14 "Get local IP via '$ip_source' failed after $retry_count retries"
		write_log 4 "Get local IP via '$ip_source' failed - retry $__CNT/$retry_count in $RETRY_SECONDS seconds"
		sleep "$RETRY_SECONDS" &
		PID_SLEEP=$!
		wait "$PID_SLEEP"	# enable trap-handler
		PID_SLEEP=0
	done
	# we should never come here there must be a programming error
	write_log 12 "Error in 'get_local_ip()' - program coding error"
}

get_registered_ip() {
	# $1	Name of Variable to store public IP (REGISTERED_IP)
	# $2	(optional) if set, do not retry on error
	local __DEST="$1"
	local __NORETRY="${2:-}"
	local __CNT=0	# error counter
	local __ERR=255
	local __REGEX __PROG __DATA __IP __ARG __LOGCMD
	# return codes
	# 1	no IP detected

	[ $# -lt 1 -o $# -gt 2 ] && write_log 12 "Error calling 'get_registered_ip()' - wrong number of parameters"
	is_varname "$__DEST" || write_log 12 "Error calling 'get_registered_ip()' - invalid variable name"
	if [ "${is_glue:-0}" -eq 1 -a -z "$BIND_HOST" ]; then
		write_log 14 "Lookup of glue records is only supported using BIND host"
	fi
	if [ -z "$lookup_host" ]; then
		write_log 14 "Missing 'lookup_host' for DNS lookup"
		return 1
	fi
	if ! check_charset "$lookup_host" "$DNS_CHARSET"; then
		write_log 14 "Invalid 'lookup_host' '$lookup_host'"
		return 1
	fi
	case "$lookup_host" in
		-*) write_log 14 "Invalid 'lookup_host' '$lookup_host'"; return 1 ;;
	esac
	if [ -n "$dns_server" ]; then
		if ! check_charset "$dns_server" "$DNS_CHARSET"; then
			write_log 14 "Invalid 'dns_server' '$dns_server'"
			return 1
		fi
		case "$dns_server" in
			-*) write_log 14 "Invalid 'dns_server' '$dns_server'"; return 1 ;;
		esac
	fi
	write_log 7 "Detect registered/public IP"

	# set correct regular expression
	if [ "${use_ipv6:-0}" -eq 0 ]; then
		__REGEX="$IPV4_REGEX"
	else
		__REGEX="$IPV6_REGEX"
	fi

	if [ -n "$BIND_HOST" ]; then
		__PROG="BIND host"
		set -- "$BIND_HOST"
		if [ "${use_ipv6:-0}" -eq 0 ]; then
			set -- "$@" -t A
		else
			set -- "$@" -t AAAA
		fi
		if [ "${force_ipversion:-0}" -eq 1 ]; then	# force IP version
			if [ "${use_ipv6:-0}" -eq 0 ]; then set -- "$@" -4; else set -- "$@" -6; fi
		fi
		[ "${force_dnstcp:-0}" -eq 1 ] && set -- "$@" -T	# force TCP
		[ "${is_glue:-0}" -eq 1 ] && set -- "$@" -v # use verbose output to get additional section
		set -- "$@" "$lookup_host"
		[ -n "$dns_server" ] && set -- "$@" "$dns_server"
	elif [ -n "$KNOT_HOST" ]; then
		__PROG="Knot host"
		set -- "$KNOT_HOST"
		if [ "${use_ipv6:-0}" -eq 0 ]; then
			set -- "$@" -t A
		else
			set -- "$@" -t AAAA
		fi
		if [ "${force_ipversion:-0}" -eq 1 ]; then	# force IP version
			if [ "${use_ipv6:-0}" -eq 0 ]; then set -- "$@" -4; else set -- "$@" -6; fi
		fi
		[ "${force_dnstcp:-0}" -eq 1 ] && set -- "$@" -T	# force TCP
		set -- "$@" "$lookup_host"
		[ -n "$dns_server" ] && set -- "$@" "$dns_server"
	elif [ -n "$DRILL" ]; then
		__PROG="drill"
		set -- "$DRILL" -V0			# drill options name @server type
		if [ "${force_ipversion:-0}" -eq 1 ]; then			# force IP version
			if [ "${use_ipv6:-0}" -eq 0 ]; then set -- "$@" -4; else set -- "$@" -6; fi
		fi
		[ "${force_dnstcp:-0}" -eq 1 ] && set -- "$@" -t || set -- "$@" -u	# force TCP
		set -- "$@" "$lookup_host"
		[ -n "$dns_server" ] && set -- "$@" "@$dns_server"
		if [ "${use_ipv6:-0}" -eq 0 ]; then set -- "$@" A; else set -- "$@" AAAA; fi
	elif [ -n "$HOSTIP" ]; then	# hostip package installed
		__PROG="hostip"
		[ "${force_dnstcp:-0}" -ne 0 ] && \
			write_log 14 "hostip - no support for 'DNS over TCP'"
		set -- "$HOSTIP"
		if [ -n "$dns_server" ]; then
			if is_ipv4 "$dns_server" || is_ipv6 "$dns_server"; then
				__IP="$dns_server"
			else
				if [ "${use_ipv6:-0}" -eq 1 -a "${force_ipversion:-0}" -eq 1 ]; then
					__IP=$("$HOSTIP" -6 "$dns_server" 2>/dev/null | grep -m 1 -o "$IPV6_REGEX")
				else
					__IP=$("$HOSTIP" "$dns_server" 2>/dev/null | grep -m 1 -o "$IPV4_REGEX")
				fi
			fi
			if [ -z "$__IP" ]; then
				write_log 14 "Can not resolve dns_server '$dns_server'"
				return 1
			fi
			set -- "$@" -r "$__IP"
		fi
		[ "${use_ipv6:-0}" -eq 1 ] && set -- "$@" -6
		set -- "$@" "$lookup_host"
	elif [ -n "$NSLOOKUP" ]; then	# last use BusyBox nslookup
		__PROG="BusyBox nslookup"
		local __NSLOOKUP_MUSL
		__NSLOOKUP_MUSL=$("$NSLOOKUP" localhost 2>&1 | grep -F "(null)")	# not empty busybox compiled with musl
		[ "${force_dnstcp:-0}" -ne 0 ] && \
			write_log 14 "Busybox nslookup - no support for 'DNS over TCP'"
		[ -n "$__NSLOOKUP_MUSL" -a -n "$dns_server" ] && \
			write_log 14 "Busybox compiled with musl - nslookup don't support the use of DNS Server"
		[ "${force_ipversion:-0}" -ne 0 ] && \
			write_log 5 "Busybox nslookup - no support to 'force IP Version' (ignored)"
		set -- "$NSLOOKUP" "$lookup_host"
		[ -n "$dns_server" ] && set -- "$@" "$dns_server"
	else	# there must be an error
		write_log 12 "Error in 'get_registered_ip()' - no supported Name Server lookup software accessible"
	fi

	__LOGCMD=""
	for __ARG in "$@"; do
		__LOGCMD="$__LOGCMD $(shell_quote "$__ARG")"
	done

	while : ; do
		write_log 7 "#>$__LOGCMD"
		"$@" >"$DATFILE" 2>"$ERRFILE"
		__ERR=$?
		if [ "$__ERR" -ne 0 ]; then
			write_log 3 "$__PROG error: '$__ERR'"
			write_log 7 "$(cat "$ERRFILE")"
		else
			__DATA=""
			if [ -n "$BIND_HOST" -o -n "$KNOT_HOST" ]; then
				if [ "${is_glue:-0}" -eq 1 ]; then
					__DATA=$(awk -v h="$lookup_host" 'index($0, h) == 1' "$DATFILE" | grep -om1 "$__REGEX")
				else
					__DATA=$(awk -F "address " '/has/ {print $2}' "$DATFILE" | grep -om1 "$__REGEX")
				fi
			elif [ -n "$DRILL" ]; then
				__DATA=$(awk -v h="$lookup_host" 'index($0, h) == 1 {print $5}' "$DATFILE" | grep -om1 "$__REGEX")
			elif [ -n "$HOSTIP" ]; then
				__DATA=$(grep -om1 "$__REGEX" "$DATFILE")
			elif [ -n "$NSLOOKUP" ]; then
				__DATA=$(sed -ne "/^Name:/,\$ { s/^Address[0-9 ]\{0,\}: \($__REGEX\).*$/\\1/p }" "$DATFILE")
			fi
			if [ -n "$__DATA" ] && ! is_valid_ip "$__DATA"; then
				__DATA=""
			fi
			[ -n "$__DATA" ] && {
				write_log 7 "Registered IP '$__DATA' detected"
				[ -z "$IPFILE" ] || printf '%s\n' "$__DATA" > "$IPFILE"
				eval "$__DEST=\"\$__DATA\""	# valid data found
				return 0		# leave here
			}
			write_log 4 "NO valid IP found"
			__ERR=127
		fi
		[ -z "$IPFILE" ] || printf '\n' > "$IPFILE"

		[ -n "$LUCI_HELPER" ] && return "$__ERR"	# no retry if called by LuCI helper script
		[ -n "$__NORETRY" ] && return "$__ERR"		# $2 is given -> no retry
		[ "${VERBOSE:-0}" -gt 1 ] && {
			# VERBOSE > 1 then NO retry
			write_log 4 "Get registered/public IP for '$lookup_host' failed - Verbose Mode: $VERBOSE - NO retry on error"
			return "$__ERR"
		}

		__CNT=$(( __CNT + 1 ))	# increment error counter
		# if error count > retry_count leave here
		[ "${retry_count:-0}" -gt 0 -a "$__CNT" -gt "${retry_count:-0}" ] && \
			write_log 14 "Get registered/public IP for '$lookup_host' failed after $retry_count retries"

		write_log 4 "Get registered/public IP for '$lookup_host' failed - retry $__CNT/$retry_count in $RETRY_SECONDS seconds"
		sleep "$RETRY_SECONDS" &
		PID_SLEEP=$!
		wait "$PID_SLEEP"	# enable trap-handler
		PID_SLEEP=0
	done
	# we should never come here there must be a programming error
	write_log 12 "Error in 'get_registered_ip()' - program coding error"
}

get_uptime() {
	# $1	Variable to store result in
	[ $# -ne 1 ] && write_log 12 "Error calling 'get_uptime()' - wrong number of parameters"
	is_varname "$1" || write_log 12 "Error calling 'get_uptime()' - invalid variable name"
	local __UPTIME=""
	{ read -r __UPTIME < /proc/uptime; } 2>/dev/null
	__UPTIME="${__UPTIME%%.*}"
	case "$__UPTIME" in
		''|*[!0-9]*) __UPTIME=0 ;;
	esac
	eval "$1=\"\$__UPTIME\""
}

# create a per-section lock directory to prevent concurrent updater instances
acquire_lock() {
	local __LOCKDIR __LPID __TRY=0
	[ -n "$SECTION_ID" ] || return 0
	__LOCKDIR="$ddns_rundir/$SECTION_ID.lock"
	while [ "$__TRY" -lt 5 ]; do
		if mkdir "$__LOCKDIR" 2>/dev/null; then
			( umask 077; printf '%s\n' "$$" > "$__LOCKDIR/pid" ) 2>/dev/null
			LOCKDIR="$__LOCKDIR"
			return 0
		fi
		__LPID=$(cat "$__LOCKDIR/pid" 2>/dev/null)
		case "$__LPID" in
			''|*[!0-9]*) __LPID=0 ;;
		esac
		if [ "$__LPID" -gt 0 ] && [ "$__LPID" -ne "$$" ] && kill -0 "$__LPID" 2>/dev/null; then
			return 1
		fi
		if [ "$__LPID" -eq "$$" ]; then
			LOCKDIR="$__LOCKDIR"
			return 0
		fi
		rm -rf "$__LOCKDIR" 2>/dev/null
		__TRY=$(( __TRY + 1 ))
	done
	return 1
}

release_lock() {
	local __LOCKDIR="${LOCKDIR:-$ddns_rundir/$SECTION_ID.lock}" __LPID
	[ -n "$SECTION_ID" -a -d "$__LOCKDIR" ] || return 0
	__LPID=$(cat "$__LOCKDIR/pid" 2>/dev/null)
	[ "$__LPID" = "$$" ] && rm -rf "$__LOCKDIR" 2>/dev/null
	LOCKDIR=""
	return 0
}

trap_handler() {
	# $1	trap signal
	# $2	optional (exit status)
	local __PIDS __PID
	local __ERR=${2:-0}
	local __OLD_IFS=$IFS
	local __NEWLINE_IFS='
' # __NEWLINE_IFS

	[ "$PID_SLEEP" -ne 0 ] && kill "-$1" "$PID_SLEEP" 2>/dev/null	# kill pending sleep if exist

	case "$1" in
		 0)	if [ "$__ERR" -eq 0 ]; then
				write_log 5 "PID '$$' exit normal at $(date_prog)\n"
			else
				write_log 4 "PID '$$' exit WITH ERROR '$__ERR' at $(date_prog)\n"
			fi ;;
		 1)	write_log 6 "PID '$$' received 'SIGHUP' at $(date_prog)"
			# reload config via starting the script again
			__PIDS=$(pgrep -P $$)	# get my childs (pgrep prints with "newline")
			IFS=$__NEWLINE_IFS
			for __PID in $__PIDS; do
				kill "-1" "$__PID" 2>/dev/null
			done
			IFS=$__OLD_IFS
			[ -f "$DATFILE" ] && rm -f "$DATFILE"
			[ -f "$ERRFILE" ] && rm -f "$ERRFILE"
			release_lock
			trap - 0 1 2 3 15
			/usr/lib/ddns/dynamic_dns_updater.sh -v "0" -S "$SECTION_ID" -- start >/dev/null 2>&1 &
			exit 0 ;;	# and leave this one
		 2)	write_log 5 "PID '$$' terminated by 'SIGINT' at $(date_prog)\n";;
		 3)	write_log 5 "PID '$$' terminated by 'SIGQUIT' at $(date_prog)\n";;
		15)	write_log 5 "PID '$$' terminated by 'SIGTERM' at $(date_prog)\n";;
		 *)	write_log 13 "Unhandled signal '$1' in 'trap_handler()'";;
	esac

	__PIDS=$(pgrep -P $$)	# get my childs (pgrep prints with "newline")
	IFS=$__NEWLINE_IFS
	for __PID in $__PIDS; do
		kill "-$1" "$__PID" 2>/dev/null	# terminate it
	done
	IFS=$__OLD_IFS

	# remove out and err file
	[ -f "$DATFILE" ] && rm -f "$DATFILE"
	[ -f "$ERRFILE" ] && rm -f "$ERRFILE"
	release_lock

	# exit with correct handling:
	# remove trap handling settings and send kill to myself
	trap - 0 1 2 3 15
	[ "$1" -gt 0 ] && kill "-$1" "$$"
}

split_FQDN() {
	# $1	FQDN to split
	# $2	name of variable to store TLD
	# $3	name of variable to store (reg)Domain
	# $4	name of variable to store Host/Subdomain

	[ $# -ne 4 ] && write_log 12 "Error calling 'split_FQDN()' - wrong number of parameters"
	[ -z "$1"  ] && write_log 12 "Error calling 'split_FQDN()' - missing FQDN to split"
	[ -f "$TLDFILE" ] || write_log 12 "Error calling 'split_FQDN()' - missing file '$TLDFILE'"
	if ! check_charset "$1" "[a-zA-Z0-9._-]"; then
		write_log 12 "Error calling 'split_FQDN()' - invalid FQDN '$1'"
	fi

	local __OUT_TLD="$2" __OUT_DOM="$3" __OUT_HOST="$4"
	is_varname "$__OUT_TLD" && is_varname "$__OUT_DOM" && is_varname "$__OUT_HOST" || \
		write_log 12 "Error calling 'split_FQDN()' - invalid variable name"
	local _HOST="" _FDOM="" _CTLD="" _FTLD=""
	local _PAR

	_PAR=$(printf '%s' "$1" | tr 'A-Z' 'a-z' | tr '.' ' ')	# to lower and replace DOT with SPACE
	set -- $_PAR					# set new as function parameters
	_PAR=""						# clear variable for later reuse
	while [ -n "$1" ] ; do				# as long we have parameters
		_PAR="$1 $_PAR"				# invert order of parameters
		shift
	done
	set -- $_PAR					# use new as function parameters
	_PAR=""						# clear variable

	while [ -n "$1" ] ; do				# as long we have parameters
		if [ -z "$_CTLD" ]; then 		# first loop
			_CTLD="$1"			# CURRENT TLD to look at
			shift
		else
			_CTLD="$1.$_CTLD"		# Next TLD to look at
			shift
		fi
		# check if TLD exact match in tld_names.dat, save TLD
		zcat "$TLDFILE" | grep -Fxq -- "$_CTLD" && {
			_FTLD="$_CTLD"		# save found
			_FDOM="$1"		# save domain next step might be invalid
			continue
		}
		# check if match any "*" in tld_names.dat,
		zcat "$TLDFILE" | grep -Fxq -- "*.$_CTLD" && {
			[ -z "$1" ] && break	# no more data break
			# check if next level TLD match excludes "!" in tld_names.dat
			if zcat "$TLDFILE" | grep -Fxq -- "!$1.$_CTLD" ; then
				_FTLD="$_CTLD"	# Yes
			else
				_FTLD="$1.$_CTLD"
				shift
			fi
			_FDOM="$1"; shift
		}
		[ -n "$_FTLD" ] && break	# we have something valid, break
	done

	# the leftover parameters are the HOST/SUBDOMAIN
	while [ -n "$1" ]; do
		_HOST="$1 $_HOST"		# remember we need to invert
		shift
	done
	_HOST=$(printf '%s' "$_HOST" | tr ' ' '.')	# insert DOT

	[ -n "$_FTLD" ] && {
		eval "$__OUT_TLD=\"\$_FTLD\""		# set TLD
		eval "$__OUT_DOM=\"\$_FDOM\""		# set registrable domain
		eval "$__OUT_HOST=\"\$_HOST\""		# set HOST/SUBDOMAIN
		return 0
	}
	eval "$__OUT_TLD=''"		# clear TLD
	eval "$__OUT_DOM=''"		# clear registrable domain
	eval "$__OUT_HOST=''"		# clear HOST/SUBDOMAIN
	return 1
}

expand_ipv6() {
	# Original written for bash by
	#.Author:  Florian Streibelt <florian@f-streibelt.de>
	# Date:    08.04.2012
	# License: Public Domain, but please be fair and
	#          attribute the original author(s) and provide
	#          a link to the original source for corrections:
	#.         https://github.com/mutax/IPv6-Address-checks

	# $1	IPv6 to expand
	# $2	name of variable to store expanded IPv6
	[ $# -ne 2 ] && write_log 12 "Error calling 'expand_ipv6()' - wrong number of parameters"

	is_varname "$2" || write_log 12 "Error calling 'expand_ipv6()' - invalid variable name"
	local INPUT O ZEROES GRPS MISSING
	INPUT=$(printf '%s' "$1" | tr 'A-F' 'a-f')
	if [ -z "$INPUT" ] || [ ${#INPUT} -gt 45 ] || ! check_charset "$INPUT" "[0-9a-f:]"; then
		write_log 4 "Error in 'expand_ipv6()' - invalid IPv6 found: '$1'"
		eval "$2='invalid'"
		return 1
	fi
	[ "$INPUT" = "::" ] && INPUT="::0"	# special case ::

	O=""

	while [ "$O" != "$INPUT" ]; do
		O="$INPUT"

		# fill all words with zeroes
		INPUT=$( printf '%s' "$INPUT" | sed	-e 's|:\([0-9a-f]\{3\}\):|:0\1:|g' \
						-e 's|:\([0-9a-f]\{3\}\)$|:0\1|g' \
						-e 's|^\([0-9a-f]\{3\}\):|0\1:|g' \
						-e 's|:\([0-9a-f]\{2\}\):|:00\1:|g' \
						-e 's|:\([0-9a-f]\{2\}\)$|:00\1|g' \
						-e 's|^\([0-9a-f]\{2\}\):|00\1:|g' \
						-e 's|:\([0-9a-f]\):|:000\1:|g' \
						-e 's|:\([0-9a-f]\)$|:000\1|g' \
						-e 's|^\([0-9a-f]\):|000\1:|g' )

	done

	# now expand the ::
	ZEROES=""

	printf '%s' "$INPUT" | grep -qs "::"
	if [ "$?" -eq 0 ]; then
		GRPS="$( printf '%s\n' "$INPUT" | sed  's|[0-9a-f]||g' | wc -m )"
		GRPS=$(( GRPS - 1 ))		# remove carriage return
		MISSING=$(( 8 - GRPS ))
		while [ "$MISSING" -gt 0 ]; do
			ZEROES="$ZEROES:0000"
			MISSING=$(( MISSING - 1 ))
		done

		# be careful where to place the :
		INPUT=$( printf '%s' "$INPUT" | sed	-e 's|\(.\)::\(.\)|\1'$ZEROES':\2|g' \
						-e 's|\(.\)::$|\1'$ZEROES':0000|g' \
						-e 's|^::\(.\)|'$ZEROES':0000:\1|g;s|^:||g' )
	fi

	# an expanded address has 39 chars
	if [ ${#INPUT} -ne 39 ] || ! check_charset "$INPUT" "[0-9a-f:]"; then
		write_log 4 "Error in 'expand_ipv6()' - invalid IPv6 found: '$1' expanded: '$INPUT'"
		eval "$2='invalid'"
		return 1
	fi

	# echo the fully expanded version of the address
	eval "$2=\"\$INPUT\""
	return 0
}
