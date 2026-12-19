# Builder image for the DFP-34X-2IY3 firmware: the MIPS-I musl cross
# toolchain (/opt/tc), host tools for BusyBox/dropbear builds, squashfs-tools
# and qemu-user for smoke tests, python3-unicorn for the byte patches'
# functional tests (fw/scripts/patch-emu.py). Build context: fw/build/. fw/build.sh tags it
# with a hash of every file in fw/build/, so any change here rebuilds it.

ARG BASE=debian:trixie-20261123-slim@sha256:8aa5a7bf5a1955bddbe7d74fcdd0b91ab30e74362a8b73af672b0481b35b44a0

FROM ${BASE} AS toolchain
RUN apt-get update -qq \
	&& apt-get install -y -qq --no-install-recommends \
		build-essential bzip2 ca-certificates curl file patch rsync texinfo xz-utils \
		> /dev/null \
	&& rm -rf /var/lib/apt/lists/*
COPY fetch.sh toolchain.sources toolchain.sh audit.sh gcc-rlx-no-lwl-lwr.patch musl-rlx-tp.patch /src/
RUN sh /src/toolchain.sh /src

FROM ${BASE}
RUN apt-get update -qq \
	&& apt-get install -y -qq --no-install-recommends \
		bzip2 ca-certificates curl file gcc libc6-dev make patch python3-minimal \
		python3-unicorn qemu-user squashfs-tools xz-utils \
		> /dev/null \
	&& rm -rf /var/lib/apt/lists/*
COPY --from=toolchain /opt/tc /opt/tc
ENV PATH=/opt/tc/bin:/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin
