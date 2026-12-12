#!/bin/sh
# EtherCAT-on-E907 test on the Luckfox Lume without a slave: the E907 sends one
# EtherCAT frame per 1 ms cycle on GMAC1 (eth1) and the PHY (or the MAC) loops
# it back. Needs /lib/firmware/ehmi_e907.elf (luckfox/e907, install_sdk.sh).
#
# eth1 is down while it runs (SSH over eth1 drops), so start it detached:
#   setsid sh test_loopback.sh [command ...] </dev/null >/dev/null 2>&1 &
# and read /tmp/e907_test.log afterwards. Commands go to the E907 one by one
# (default: "run 10000" "regs"); "bmcr <hex>" writes PHY 2's BMCR from Linux
# instead (0x6100 = loopback 100 full, 0x4140 = loopback 1000 full).
# Everything is restored at the end; a fallback brings eth1 up whatever happens.
[ $# -eq 0 ] && set -- "bmcr 0x6100" "run 10000" "regs"
LOG=/tmp/e907_test.log
DEV=/sys/bus/platform/devices/4510000.ethernet
R=/sys/class/remoteproc/remoteproc0
C=/sys/class/rpmsg/rpmsg_ctrl-e907_rproc@1a00000
exec >$LOG 2>&1
echo "== $(date): $*"

T=60
for c in "$@"; do case "$c" in run*) n=${c#run}; T=$((T + ${n:-10000} / 1000 + 2));; esac; done
( sleep $((T + 30)); ip link set eth1 up; echo "fallback: eth1 up" ) &
FB=$!
# LOAD=1: keep the four A7 cores and the DRAM busy while the E907 runs
LP=""
if [ "$LOAD" = 1 ]; then
    for i in 1 2 3 4; do dd if=/dev/zero of=/dev/null bs=1M count=100000000 2>/dev/null & LP="$LP $!"; done
    echo "load: dd x4 ($LP)"
fi

[ "$(cat $R/state)" = running ] && echo stop > $R/state
echo ehmi_e907.elf > $R/firmware
# keep GMAC1's bus clocks on after ifdown (stmmac runtime PM would gate them)
echo on > $DEV/power/control
ip link set eth1 down
sleep 1

echo start > $R/state
sleep 2
echo ehmi > $C/open
sleep 1
D=/dev/$(ls -t /dev | grep '^rpmsg[0-9]' | head -1)
echo "endpoint $D"
cat $D &
CP=$!
sleep 0.5
echo info > $D
sleep 0.3
# phy_detach() on ifdown holds PHY 2 in reset (PC8): the E907 releases it
echo "phy on" > $D
sleep 0.5
echo "phy2 id $(phytool read eth0/2/2) $(phytool read eth0/2/3)"

for c in "$@"; do
    echo "-- $c"
    case "$c" in
    bmcr*)
        # PHY 2 is on GMAC0's MDIO bus
        phytool write eth0/2/0 ${c#bmcr }
        sleep 1
        echo "phy2 bmcr $(phytool read eth0/2/0) bmsr $(phytool read eth0/2/1)"
        ;;
    run*)
        n=${c#run}; n=${n:-10000}
        echo "$c" > $D
        sleep $((n / 1000 + 2))
        ;;
    *)
        echo "$c" > $D
        sleep 0.5
        ;;
    esac
done

echo down > $D
sleep 0.5
kill $CP
[ -n "$LP" ] && { uptime; kill $LP; }

echo stop > $R/state
phytool write eth0/2/0 0x9140      # PHY soft reset: loopback off, autoneg on
sleep 1
ip link set eth1 up
echo auto > $DEV/power/control
kill $FB 2>/dev/null
sleep 4
ip -br addr show eth1
echo "== done $(date)"
