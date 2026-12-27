#!/bin/sh

platform_check_image() {
	echo "This build is an E2631 RAM diagnostic image."
	return 1
}

platform_do_upgrade() {
	return 1
}
