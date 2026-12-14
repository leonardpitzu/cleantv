---
description: "Start, stop, update and uninstall cleanTV on an LG webOS TV."
---

# Managing the server

## Starting and stopping

On the TV, as root:

```bash
/var/lib/cleantv/cleantvctl status    # the server and its watchdog
/var/lib/cleantv/cleantvctl restart
/var/lib/cleantv/cleantvctl stop
/var/lib/cleantv/cleantvctl start
```

`start` also starts a watchdog, which restarts the server if it stops
answering. The boot hook starts it about 30 seconds after the TV boots.

## Updating

cleanTV does not update itself. A Homebrew Channel install is updated by
installing the newer `.ipk` and opening the app once; a source install by
building again and running `deploy.sh`. Both keep `config.json` and the
settings.

## Uninstalling

In the cleanTV app first:

1. On the Updates tab, switch **Block LG software updates** off. This puts
   back LG's update settings as they were found, unmounts the phone update
   interface, removes the `CLEANTV_UPDATES` chain and takes the update
   servers out of the hosts table.
2. On the Privacy tab, set the ad blocker to **Off**.
3. On the Services tab, switch every background service back on.

Then, as root on the TV:

```bash
/var/lib/cleantv/cleantvctl stop
sh /var/lib/cleantv/install-app.sh remove   # a deploy.sh install only
rm -rf /var/lib/cleantv
rm -f /var/lib/webosbrew/init.d/50-cleantv* /var/lib/webosbrew/init.d/20-cleantv-services
rm -f /var/lib/webosbrew/cleantv-boot.log
rm -f /var/luna-service2-dev/client-permissions.d/io.github.leonardpitzu.cleantv.hbchannel.json \
      /var/luna-service2-dev/manifests.d/io.github.leonardpitzu.cleantv.hbchannel.json
```

A Homebrew Channel install is removed from the Homebrew Channel afterwards.
The Privacy tab's changes to LG's settings stay
([what stays](../administration/tv-changes.md#changes-that-stay)). Anything
else left mounted ends with the next reboot.
