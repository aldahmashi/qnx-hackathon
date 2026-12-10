#!/bin/bash
# Restart QuakeStop on the QNX VM (stops any running copy first).
#   scripts/qs-restart.sh [route] [start_pos_m] [kmh]
#   e.g. scripts/qs-restart.sh city.route 300 60
#        scripts/qs-restart.sh baybridge.route 700 60
# Output goes to /tmp/qs.log on QNX:  ssh qnx tail -f /tmp/qs.log
# Uses the target's documented sudo (qnxuser): superd needs root only to
# register /dev/quakestop/status, then drops it.
ROUTE=${1:-city.route}; POS=${2:-300}; KMH=${3:-60}
D=/data/home/qnxuser/qnx-hackathon
ssh qnx "echo qnxuser | sudo -S slay -f superd >/dev/null 2>&1; sleep 0.5;
  for p in vehicled smrmd alertd sensord aid telemd; do echo qnxuser | sudo -S slay -f \$p >/dev/null 2>&1; done; sleep 0.5;
  cd $D/bin && (echo qnxuser | sudo -S nohup ./superd -b $D/bin -r ../assets/maps/$ROUTE -p $POS -s $KMH > /tmp/qs.log 2>&1 &);
  sleep 1.5; grep -E 'ready|listening|sending' /tmp/qs.log" 2>&1 | grep -v -i password
