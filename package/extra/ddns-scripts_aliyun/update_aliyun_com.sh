#!/bin/sh
#
# 用于阿里云解析的DNS更新脚本
# 2017-2018 Sense <sensec at gmail dot com>
# 阿里云解析API文档 https://help.aliyun.com/document_detail/29739.html
#
# 本脚本由 dynamic_dns_functions.sh 内的函数 send_update() 调用
#
# 需要在 /etc/config/ddns 中设置的选项
# option username - 阿里云API访问账号 Access Key ID。可通过 aliyun.com 帐号管理的 accesskeys 获取, 或者访问 https://ak-console.aliyun.com
# option password - 阿里云API访问密钥 Access Key Secret
# option domain   - 完整的域名。建议主机与域名之间使用 @符号 分隔，否则将以第一个 .符号 之前的内容作为主机名
#

# 检查传入参数
[ -z "$username" ] && write_log 14 "Username can not be empty"
[ -z "$password" ] && write_log 14 "Password can not be empty"
[ -z "$domain" ] && write_log 14 "Domain can not be empty"
case "$username" in *[[:cntrl:]]*) write_log 14 "Invalid control character in username" ;; esac
case "$password" in *[[:cntrl:]]*) write_log 14 "Invalid control character in password" ;; esac

# 检查外部调用工具
__WGET=$(command -v wget)
[ -z "$__WGET" ] && write_log 13 "Wget is needed"
"$__WGET" -V 2>/dev/null | grep -F -q +https || write_log 13 "Wget with SSL support is needed"
command -v sed >/dev/null 2>&1 || write_log 13 "Sed is needed"
command -v openssl >/dev/null 2>&1 || write_log 13 "openssl-util is needed"

# 包含用于解析 JSON 格式返回值的函数
. /usr/share/libubox/jshn.sh

# 变量声明
local __HOST __DOMAIN __TYPE __URLBASE __CMDBASE __URLARGS __SEPARATOR __RECID
# Always use HTTPS to protect the API signature and credentials in transit
if [ "${use_https:-0}" -eq 0 ]; then
	use_https=1
fi
__URLBASE="https://alidns.aliyuncs.com/"
__SEPARATOR="&"

# 从 $domain 分离主机和域名
[ "${domain:0:2}" = "@." ] && domain="${domain/./}"      # 主域名处理
[ "$domain" = "${domain/@/}" ] && domain="${domain/./@}" # 未找到分隔符，兼容常用域名格式
__HOST="${domain%%@*}"
__DOMAIN="${domain#*@}"
if [ -z "$__HOST" ] || [ "$__HOST" = "$__DOMAIN" ]; then
	__HOST="@"
fi
case "$__DOMAIN" in
	''|*[!A-Za-z0-9._-]*) write_log 14 "Invalid domain '$__DOMAIN'" ;;
esac
case "$__HOST" in
	'@'|'') ;;
	*[!A-Za-z0-9._-]*) write_log 14 "Invalid hostname '$__HOST'" ;;
esac

# 设置记录类型
if [ $use_ipv6 -eq 0 ]; then
	__TYPE="A"
else
	__TYPE="AAAA"
fi

# 构造基本通信命令
build_command() {
	local __Q_DAT __Q_ERR __Q_BIND __Q_CA
	__CMDBASE="$__WGET --no-hsts -nv -t 1 -O $(shell_quote "$DATFILE") -o $(shell_quote "$ERRFILE")"
	# 绑定用于通信的主机/IP
	if [ -n "$bind_network" ]; then
		local bind_ip
		if ! check_charset "$bind_network" "$NET_CHARSET"; then
			write_log 14 "Invalid bind_network '$bind_network'"
		fi
		if [ "${use_ipv6:-0}" -eq 0 ]; then
			network_get_ipaddr bind_ip "$bind_network" ||
				write_log 13 "Can not detect local IP using 'network_get_ipaddr $bind_network' - Error: '$?'"
		else
			network_get_ipaddr6 bind_ip "$bind_network" ||
				write_log 13 "Can not detect local IP using 'network_get_ipaddr6 $bind_network' - Error: '$?'"
		fi
		write_log 7 "Force communication via IP '$bind_ip'"
		__Q_BIND=$(shell_quote "$bind_ip")
		__CMDBASE="$__CMDBASE --bind-address=$__Q_BIND"
	fi
	# 强制设定IP版本
	if [ "${force_ipversion:-0}" -eq 1 ]; then
		if [ "${use_ipv6:-0}" -eq 0 ]; then
			__CMDBASE="$__CMDBASE -4"
		else
			__CMDBASE="$__CMDBASE -6"
		fi
	fi
	# 设置CA证书参数
	if [ "${use_https:-0}" -eq 1 ]; then
		if [ "$cacert" = "IGNORE" ]; then
			__CMDBASE="$__CMDBASE --no-check-certificate"
		elif [ -f "$cacert" ]; then
			__Q_CA=$(shell_quote "$cacert")
			__CMDBASE="$__CMDBASE --ca-certificate=$__Q_CA"
		elif [ -d "$cacert" ]; then
			__Q_CA=$(shell_quote "$cacert")
			__CMDBASE="$__CMDBASE --ca-directory=$__Q_CA"
		elif [ -n "$cacert" ]; then
			write_log 14 "No valid certificate(s) found at '$cacert' for HTTPS communication"
		fi
	fi
	# 如果没有设置，禁用代理 (这可能是 .wgetrc 或环境设置错误)
	[ -z "$proxy" ] && __CMDBASE="$__CMDBASE --no-proxy"
}

# 用于阿里云API的通信函数
aliyun_transfer() {
	local __CNT=0
	local __RUNPROG __ERR __Q_URL

	[ $# -eq 0 ] && write_log 12 "Error in 'aliyun_transfer()' - wrong number of parameters"

	while :; do
		build_Request "$@"
		__Q_URL=$(shell_quote "${__URLBASE}?${__URLARGS}")
		__RUNPROG="$__CMDBASE $__Q_URL"

		write_log 7 "#> $__RUNPROG"
		(
			set -f
			eval "$__RUNPROG"
		)
		__ERR=$?
		[ "$__ERR" -eq 0 ] && return 0

		write_log 3 "Wget Error: '$__ERR'"
		[ -f "$ERRFILE" ] && write_log 7 "$(cat "$ERRFILE")"

		if [ "${VERBOSE:-0}" -gt 1 ]; then
			write_log 4 "Transfer failed - Verbose Mode: $VERBOSE - NO retry on error"
			return 1
		fi

		__CNT=$(( __CNT + 1 ))
		[ "${retry_count:-0}" -gt 0 ] && [ "$__CNT" -gt "${retry_count:-0}" ] &&
			write_log 14 "Transfer failed after $retry_count retries"

		write_log 4 "Transfer failed - retry $__CNT/$retry_count in $RETRY_SECONDS seconds"
		sleep "$RETRY_SECONDS" &
		PID_SLEEP=$!
		wait "$PID_SLEEP"
		PID_SLEEP=0
	done
}

# 百分号编码
percentEncode() {
	if [ -z "${1//[A-Za-z0-9_.~-]/}" ]; then
		echo -n "$1"
	else
		local string=$1
		local i=0
		local ret chr
		while [ $i -lt ${#string} ]; do
			chr=${string:$i:1}
			[ -z "${chr#[^A-Za-z0-9_.~-]}" ] && chr=$(printf '%%%02X' "'$chr")
			ret="$ret$chr"
			i=$((i + 1))
		done
		echo -n "$ret"
	fi
}

# 构造阿里云解析请求参数
build_Request() {
	local string
	local HTTP_METHOD="GET"

	# 添加请求参数
	__URLARGS=
	for string in "$@"; do
		case "${string%%=*}" in
		Format | TTL | Version | AccessKeyId | SignatureMethod | Timestamp | SignatureVersion | SignatureNonce | Signature) ;; # 过滤公共参数
		*) __URLARGS="$__URLARGS${__SEPARATOR}$(percentEncode "${string%%=*}")=$(percentEncode "${string#*=}")" ;;
		esac
	done
	__URLARGS="${__URLARGS#?}"

	# 附加公共参数
	string="Format=JSON"
	__URLARGS="$__URLARGS${__SEPARATOR}$(percentEncode "${string%%=*}")=$(percentEncode "${string#*=}")"
	string="TTL=600"
	__URLARGS="$__URLARGS${__SEPARATOR}$(percentEncode "${string%%=*}")=$(percentEncode "${string#*=}")"
	string="Version=2015-01-09"
	__URLARGS="$__URLARGS${__SEPARATOR}$(percentEncode "${string%%=*}")=$(percentEncode "${string#*=}")"
	string="AccessKeyId=$username"
	__URLARGS="$__URLARGS${__SEPARATOR}$(percentEncode "${string%%=*}")=$(percentEncode "${string#*=}")"
	string="SignatureMethod=HMAC-SHA1"
	__URLARGS="$__URLARGS${__SEPARATOR}$(percentEncode "${string%%=*}")=$(percentEncode "${string#*=}")"
	string="Timestamp=$(date -u '+%Y-%m-%dT%H:%M:%SZ')"
	__URLARGS="$__URLARGS${__SEPARATOR}$(percentEncode "${string%%=*}")=$(percentEncode "${string#*=}")"
	string="SignatureVersion=1.0"
	__URLARGS="$__URLARGS${__SEPARATOR}$(percentEncode "${string%%=*}")=$(percentEncode "${string#*=}")"
	if [ -r /proc/sys/kernel/random/uuid ]; then
		string="SignatureNonce=$(cat /proc/sys/kernel/random/uuid)"
	else
		string="SignatureNonce=$(date +%s)$$"
	fi
	__URLARGS="$__URLARGS${__SEPARATOR}$(percentEncode "${string%%=*}")=$(percentEncode "${string#*=}")"

	# 对请求参数进行排序，用于生成签名
	string=$(printf '%s' "$__URLARGS" | sed 's/\'"${__SEPARATOR}"'/\n/g' | LC_ALL=C sort | sed ':label; N; s/\n/\'"${__SEPARATOR}"'/g; b label')
	# 构造用于计算签名的字符串
	string="${HTTP_METHOD}${__SEPARATOR}$(percentEncode "/")${__SEPARATOR}$(percentEncode "$string")"
	# 字符串计算签名HMAC值
	# 直接通过管道进行base64编码，避免命令替换剥离二进制HMAC值的尾随换行字节(0x0A)
	local signature=$(printf '%s' "$string" | openssl dgst -sha1 -hmac "${password}&" -binary | openssl base64)

	# 附加签名参数
	string="Signature=$signature"
	__URLARGS="$__URLARGS${__SEPARATOR}$(percentEncode "${string%%=*}")=$(percentEncode "${string#*=}")"
}

# 添加解析记录
add_domain() {
	local value
	aliyun_transfer "Action=AddDomainRecord" "DomainName=${__DOMAIN}" "RR=${__HOST}" "Type=${__TYPE}" "Value=${__IP}" || write_log 14 "服务器通信失败"
	json_init
	[ -s "$DATFILE" ] || write_log 14 "API returned empty response"
	json_load "$(cat "$DATFILE")" >/dev/null 2>&1
	json_get_var value "Code"
	[ -n "$value" ] && write_log 14 "API 错误: ${value}"
	json_get_var value "RecordId"
	[ -z "$value" ] && write_log 14 "添加新解析记录失败"
	write_log 7 "添加新解析记录成功"
	return 0
}

# 修改解析记录
update_domain() {
	local value
	aliyun_transfer "Action=UpdateDomainRecord" "RecordId=${__RECID}" "RR=${__HOST}" "Type=${__TYPE}" "Value=${__IP}" || write_log 14 "服务器通信失败"
	json_init
	[ -s "$DATFILE" ] || write_log 14 "API returned empty response"
	json_load "$(cat "$DATFILE")" >/dev/null 2>&1
	json_get_var value "Code"
	[ -n "$value" ] && write_log 14 "API 错误: ${value}"
	json_get_var value "RecordId"
	[ -z "$value" ] && write_log 14 "修改解析记录失败"
	write_log 7 "修改解析记录成功"
	return 0
}

# 启用解析记录
enable_domain() {
	local value
	aliyun_transfer "Action=SetDomainRecordStatus" "RecordId=${__RECID}" "Status=Enable" || write_log 14 "服务器通信失败"
	json_init
	[ -s "$DATFILE" ] || write_log 14 "API returned empty response"
	json_load "$(cat "$DATFILE")" >/dev/null 2>&1
	json_get_var value "Code"
	[ -n "$value" ] && write_log 14 "API 错误: ${value}"
	json_get_var value "Status"
	[ "$value" != "Enable" ] && write_log 14 "启用解析记录失败"
	write_log 7 "启用解析记录成功"
	return 0
}

# 获取子域名解析记录列表
describe_domain() {
	local value
	local ret=0
	aliyun_transfer "Action=DescribeSubDomainRecords" "SubDomain=${__HOST}.${__DOMAIN}" "DomainName=${__DOMAIN}" "Type=${__TYPE}" "Line=default" || write_log 14 "服务器通信失败"
	json_init
	[ -s "$DATFILE" ] || write_log 14 "API returned empty response"
	json_load "$(cat "$DATFILE")" >/dev/null 2>&1
	json_get_var value "Code"
	[ -n "$value" ] && write_log 14 "API 错误: ${value}"
	json_get_var value "TotalCount"
	[ -z "$value" ] && write_log 14 "API 返回异常: 缺少 TotalCount 字段"
	is_uint "$value" || write_log 14 "API returned invalid TotalCount"
	if [ "$value" -eq 0 ]; then
		write_log 7 "解析记录不存在"
		ret=1
	else
		json_select "DomainRecords" >/dev/null 2>&1
		json_select "Record" >/dev/null 2>&1
		json_select 1 >/dev/null 2>&1
		json_get_var __RECID "RecordId"
		[ -z "$__RECID" ] && write_log 14 "API response missing RecordId"
		case "$__RECID" in
			''|*[!0-9]*) write_log 14 "API returned invalid RecordId" ;;
		esac
		write_log 7 "获得解析记录ID: ${__RECID}"
		json_get_var value "Locked"
		[ -z "$value" ] && write_log 14 "API 返回异常: 缺少 Locked 字段"
		is_uint "$value" || write_log 14 "API returned invalid Locked field"
		[ $value -ne 0 ] && write_log 14 "解析记录被锁定"
		json_get_var value "Status"
		[ "$value" != "ENABLE" ] && ret=$(($ret | 2)) && write_log 7 "解析记录被禁用"
		json_get_var value "Value"
		[ "$value" != "${__IP}" ] && ret=$((ret | 4)) && write_log 7 "地址需要修改"
	fi
	return $ret
}

build_command
describe_domain
ret=$?
if [ $ret -eq 1 ]; then
	sleep 3 && add_domain
else
	[ $((ret & 2)) -ne 0 ] && sleep 3 && enable_domain
	[ $((ret & 4)) -ne 0 ] && sleep 3 && update_domain
fi

return 0
