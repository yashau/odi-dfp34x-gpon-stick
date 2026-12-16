# Lint image for fw/odi: the host compilers and analysers its checks use
# (fw/lint.sh, `make -C fw/odi check`). Build context: fw/lint/. fw/lint.sh
# tags it with a hash of every file in fw/lint/, so any change here rebuilds
# it.
#
# Everything is pinned: the base by tag and digest, the packages by version
# from a dated snapshot of the Ubuntu archive (snapshot.ubuntu.com keeps every
# snapshot, so the pinned versions stay installable). The snapshot needs
# HTTPS, so ca-certificates comes first from the release pocket, which never
# changes after release.

ARG BASE=ubuntu:resolute-20261123@sha256:a8417def3fc37c2d8cf513fe69ef871d415a45a27847779fae461c5047710edd
FROM ${BASE}

ARG SNAPSHOT=20261215T000000Z
ARG LLVM=21
ARG LLVM_VERSION=1:21.1.8-6ubuntu1

RUN set -eu; \
	src=/etc/apt/sources.list.d/ubuntu.sources; \
	key=/usr/share/keyrings/ubuntu-archive-keyring.gpg; \
	printf 'Types: deb\nURIs: http://archive.ubuntu.com/ubuntu/\nSuites: resolute\nComponents: main\nSigned-By: %s\n' \
		"$key" > "$src"; \
	apt-get update -qq; \
	apt-get install -y -qq --no-install-recommends ca-certificates=20260223 > /dev/null; \
	printf 'Types: deb\nURIs: https://snapshot.ubuntu.com/ubuntu/%s/\nSuites: resolute resolute-updates resolute-security\nComponents: main universe\nSigned-By: %s\n' \
		"$SNAPSHOT" "$key" > "$src"; \
	apt-get update -qq; \
	apt-get install -y -qq --no-install-recommends \
		make=4.4.1-3 \
		gcc-15=15.2.0-16ubuntu1 \
		gcc=4:15.2.0-5ubuntu1 \
		libc6-dev=2.43-2ubuntu2.8 \
		libc6-dbg=2.43-2ubuntu2.8 \
		clang-${LLVM}=${LLVM_VERSION} \
		clang-tidy-${LLVM}=${LLVM_VERSION} \
		clang-tools-${LLVM}=${LLVM_VERSION} \
		libclang-rt-${LLVM}-dev=${LLVM_VERSION} \
		llvm-${LLVM}=${LLVM_VERSION} \
		cppcheck=2.19.0-3 \
		valgrind=1:3.26.0-0ubuntu1 \
		afl++=4.33c-1.1ubuntu1 \
		> /dev/null; \
	rm -rf /var/lib/apt/lists/*

# clang, clang-tidy, scan-build, llvm-cov, llvm-profdata, llvm-symbolizer
# under their plain names.
ENV PATH=/usr/lib/llvm-${LLVM}/bin:/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin
