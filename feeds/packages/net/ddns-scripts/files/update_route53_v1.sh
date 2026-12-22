#!/bin/sh
#.Distributed under the terms of the GNU General Public License (GPL) version 2.0
#.based on Yuval Adam's route53.sh found at https://github.com/yuvadm/route53-ddns/blob/master/route53.sh
#.2017 Max Berger <max at berger dot name>
[ -z "$CURL" ] && write_log 14 "Amazon AWS Route53 communication require cURL with SSL support. Please install"
[ -z "$username" ] && write_log 14 "Service section not configured correctly! Missing key as 'username'"
[ -z "$password" ] && write_log 14 "Service section not configured correctly! Missing secret as 'password'"
[ -z "$domain" ] && write_log 14 "Service section not configured correctly! Missing zone id as 'domain'"
[ -z "$lookup_host" ] && write_log 14 "Service section not configured correctly! Missing 'lookup_host'"

local ENDPOINT="route53.amazonaws.com"
local RECORD_TTL=300
local RECORD_TYPE RECORD_NAME RECORD_VALUE HOSTED_ZONE_ID API_PATH
local AWS_ACCESS_KEY_ID AWS_SECRET_ACCESS_KEY AWS_REGION AWS_SERVICE
local request_body fulldate shortdate signed_headers request_hash canonical_request
local date_key region_key service_key signing_key credential sigmsg signature authorization
local ANSWER __ERR __MSG

case "$domain" in
	''|*[!A-Za-z0-9_-]*) write_log 14 "Invalid Route53 hosted zone id '$domain'" ;;
esac
if ! check_charset "$lookup_host" "$DNS_CHARSET"; then
	write_log 14 "Invalid lookup_host '$lookup_host'"
fi
case "${use_ipv6:-0}" in
	0) RECORD_TYPE="A" ;;
	*) RECORD_TYPE="AAAA" ;;
esac
RECORD_VALUE="${__IP:-$LOCAL_IP}"
if [ -z "$RECORD_VALUE" ] || ! is_valid_ip "$RECORD_VALUE"; then
	write_log 14 "Invalid record value '$RECORD_VALUE'"
fi
HOSTED_ZONE_ID="$domain"
API_PATH="/2013-04-01/hostedzone/${HOSTED_ZONE_ID}/rrset/"

AWS_ACCESS_KEY_ID="$username"
AWS_SECRET_ACCESS_KEY="$password"
AWS_REGION='us-east-1'
AWS_SERVICE='route53'

xml_escape() {
	printf '%s' "$1" | sed -e 's/&/\&amp;/g' -e 's/</\&lt;/g' -e 's/>/\&gt;/g' -e 's/"/\&quot;/g' -e "s/'/\&apos;/g"
}

hash() {
	local msg="$1"
	printf '%s' "$msg" | openssl dgst -sha256 | sed 's/^.* //'
}

sign_plain() {
	# Sign message using a plaintext key
	local key="$1" msg="$2"
	printf '%s' "$msg" | openssl dgst -hex -sha256 -hmac "$key" | sed 's/^.* //'
}

sign() {
	# Sign message using a hex formatted key
	local key="$1" msg="$2"
	printf '%s' "$msg" | openssl dgst -hex -sha256 -mac HMAC -macopt "hexkey:${key}" | sed 's/^.* //'
}

RECORD_NAME="$(xml_escape "$lookup_host")."
request_body="<?xml version=\"1.0\" encoding=\"UTF-8\"?> \
<ChangeResourceRecordSetsRequest xmlns=\"https://route53.amazonaws.com/doc/2013-04-01/\"> \
<ChangeBatch> \
   <Changes> \
      <Change> \
         <Action>UPSERT</Action> \
         <ResourceRecordSet> \
            <Name>${RECORD_NAME}</Name> \
            <Type>${RECORD_TYPE}</Type> \
            <TTL>${RECORD_TTL}</TTL> \
            <ResourceRecords> \
               <ResourceRecord> \
                  <Value>${RECORD_VALUE}</Value> \
               </ResourceRecord> \
            </ResourceRecords> \
         </ResourceRecordSet> \
      </Change> \
   </Changes> \
</ChangeBatch> \
</ChangeResourceRecordSetsRequest>"

fulldate=$(date -u +%Y%m%dT%H%M%SZ)
shortdate=$(date -u +%Y%m%d)
signed_headers="host;x-amz-date"
request_hash=$(hash "$request_body")
canonical_request="POST
${API_PATH}

host:route53.amazonaws.com
x-amz-date:${fulldate}

${signed_headers}
${request_hash}"

date_key=$(sign_plain "AWS4${AWS_SECRET_ACCESS_KEY}" "${shortdate}")
region_key=$(sign "$date_key" "$AWS_REGION")
service_key=$(sign "$region_key" "$AWS_SERVICE")
signing_key=$(sign "$service_key" aws4_request)

credential="${shortdate}/${AWS_REGION}/${AWS_SERVICE}/aws4_request"
sigmsg="AWS4-HMAC-SHA256
${fulldate}
${credential}
$(hash "$canonical_request")"

signature=$(sign "$signing_key" "$sigmsg")

authorization="AWS4-HMAC-SHA256 Credential=${AWS_ACCESS_KEY_ID}/${credential}, SignedHeaders=${signed_headers}, Signature=${signature}"

ANSWER=$("$CURL" -sS \
    -X "POST" \
    -H "Host: route53.amazonaws.com" \
    -H "X-Amz-Date: ${fulldate}" \
    -H "Authorization: ${authorization}" \
    -H "Content-Type: text/xml" \
    -d "$request_body" \
    "https://${ENDPOINT}${API_PATH}" 2>&1)
__ERR=$?
write_log 7 "${ANSWER}"
[ "$__ERR" -ne 0 ] && return 1

printf '%s' "$ANSWER" | grep -q 'Error' && return 1
printf '%s' "$ANSWER" | grep -q 'ChangeInfo' && return 0
return 2
