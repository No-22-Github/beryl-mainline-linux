# Debian 13 (Trixie) ARM64 rootfs for beryl, systemd edition.
#
# Runs natively on an Apple Silicon / arm64 Docker host.  The result is
# exported and turned into prebuilt/userdata-debian.img by build_debian.sh.
FROM --platform=linux/arm64 debian:trixie-slim

ENV DEBIAN_FRONTEND=noninteractive

# Keep package postinsts from trying to start services during the image build.
RUN printf '#!/bin/sh\nexit 101\n' > /usr/sbin/policy-rc.d && chmod +x /usr/sbin/policy-rc.d

RUN apt-get update && apt-get install -y --no-install-recommends \
        systemd \
        systemd-sysv \
        systemd-timesyncd \
        systemd-zram-generator \
        udev \
        dbus \
        network-manager \
        wpasupplicant \
        python3 \
        iw \
        rfkill \
        docker.io \
        openssh-server \
        udhcpd \
        busybox-static \
        iproute2 \
        iputils-ping \
        net-tools \
        dnsutils \
        e2fsprogs \
        btrfs-progs \
        f2fs-tools \
        dmsetup \
        libwayland-client0 \
        libwayland-egl1 \
        libwayland-server0 \
        iio-sensor-proxy \
        libiio-utils \
        libinput10 \
        libinih1 \
        console-setup \
        console-setup-linux \
        kbd \
        nfs-kernel-server \
        nfs-common \
        rpcbind \
        cifs-utils \
        open-iscsi \
        targetcli-fb \
        kmod \
        procps \
        htop \
        vim-tiny \
        curl \
        wget \
        ca-certificates \
        sudo \
        tmux \
        fastfetch \
        usbutils \
        pciutils \
        locales \
    && rm -rf /var/lib/apt/lists/*

# Seamless root SSH over USB/LAN (key is added by build_debian.sh).
RUN mkdir -p /run/sshd /root/.ssh && chmod 700 /root/.ssh && \
    passwd -d root && \
    ssh-keygen -A

# en_US.UTF-8 for a sane console/tooling environment.
RUN sed -i 's/^# *en_US.UTF-8/en_US.UTF-8/' /etc/locale.gen && locale-gen

# No NTP daemon besides timesyncd, no separate wpa_supplicant daemon (NM owns it).
RUN systemctl disable wpa_supplicant.service 2>/dev/null || true

# systemd will generate /etc/machine-id on first boot.
RUN : > /etc/machine-id

RUN rm -f /usr/sbin/policy-rc.d

CMD ["/bin/true"]
