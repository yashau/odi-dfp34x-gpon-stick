# net-snmp and libsmi, pinned, for tests/snmp-interop.sh: smilint checks
# mib/ODI-MIB.txt against net-snmp's copies of the IETF MIBs; snmpwalk,
# snmpbulkwalk, snmpget and snmptrapd talk to odi-host's agent. Host-side
# only: nothing here runs on the stick.
ARG BASE=alpine:3.22@sha256:49340b346798875b5592e5d420241f2f9cfba5f47e62ebb1446a1b34734e898f
FROM ${BASE}
RUN apk add --no-cache -q net-snmp=5.9.4-r1 net-snmp-tools=5.9.4-r1 libsmi=0.5.0-r4
ENV SMIPATH=/usr/share/snmp/mibs
