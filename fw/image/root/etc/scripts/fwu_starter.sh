#!/bin/sh
# omci_app runs this for an OMCI software download. Refused: only
# `odi system firmware install` changes banks (docs/custom-firmware.md,
# Decisions).
logger -t fwu_starter "refused OMCI software download to bank ${1:-?} ($2)"
echo "fwu_starter: OMCI software download is disabled on this firmware" >&2
exit 1
