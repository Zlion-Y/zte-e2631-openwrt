#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-only

. /lib/functions/e2631-leds.sh

set_state() {
	e2631_led_init
	case "$1" in
		preinit|preinit_regular) e2631_led_set boot ;;
		failsafe) e2631_led_set failsafe ;;
		done)
			rm -f "$E2631_LED_UPGRADE"
			e2631_led_set "$(e2631_led_network_state)"
			;;
		upgrade)
			: > "$E2631_LED_UPGRADE"
			e2631_led_set upgrade
			;;
	esac
}
