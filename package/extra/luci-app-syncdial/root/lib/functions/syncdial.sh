#!/bin/sh

syncdial_is_number() {
	case "$1" in
		''|*[!0-9]*) return 1 ;;
		*) return 0 ;;
	esac
}

generate_rand_mac() {
	local hex_raw ouipart euipart full_mac byte1 byte1_hex
	local oldIFS="$IFS"
	while :; do
		hex_raw=$(head -c6 /dev/urandom | hexdump -v -e '/1 "%02x "') || continue

		IFS=' '
		set -- $hex_raw
		IFS="$oldIFS"
		[ $# -ne 6 ] && continue

		byte1=$((0x$1 & 0xFC))
		byte1_hex="$(printf "%02x" "$byte1")"

		ouipart="$byte1_hex:$2:$3"
		euipart="$4:$5:$6"
		full_mac="$byte1_hex:$2:$3:$4:$5:$6"

		case "$ouipart" in
		"00:00:00" | \
			"ff:ff:ff" | \
			"00:00:0c" | \
			"01:00:5e" | \
			"33:33:"*)
			continue
			;;
		esac

		case "$euipart" in
		"00:00:00" | \
			"ff:ff:f"*)
			continue
			;;
		esac

		echo "$full_mac" | grep -qE '^([0-9a-f]{2}:){5}[0-9a-f]{2}$' || continue
		break
	done

	echo "$full_mac"
}
