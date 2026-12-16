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

With cleanTV's repository added to the Homebrew Channel
([Installing](install.md#install-from-the-homebrew-channel)), the Channel
offers each new release as an update on cleanTV's page; it does not install
updates by itself. The Channel replaces the app's files only: the new server
is set up when the app is next opened, or at the next TV start, whichever
comes first. A server that does not come up is replaced by the previous one
again, with the reason in `/var/lib/cleantv/.update-failed`.

A package installed by hand is updated the same way, by installing the newer
`.ipk`; a source install by building again and running `deploy.sh`. Every way
keeps `config.json` and the settings.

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
      /var/luna-service2-dev/manifests.d/io.github.leonardpitzu.cleantv.hbchannel.json \
      /var/luna-service2-dev/*/io.github.leonardpitzu.cleantv.daemon.json
```

A Homebrew Channel install is removed from the Homebrew Channel afterwards.
The Privacy tab's changes to LG's settings stay
([what stays](../administration/tv-changes.md#changes-that-stay)). Anything
else left mounted ends with the next reboot.
