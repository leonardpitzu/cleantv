---
description: "Set an LG webOS TV's clock from a time server on the local network (NTP) instead of LG's servers, for networks that block LG's time servers."
---

# Network time (NTP)

cleanTV can set the TV's clock from a time server on the local network, instead of leaving it to LG's time servers.

Most TVs don't need this. It is for a network that already runs its own time server: some routers do, as do many NAS boxes and home servers (chrony, ntpd, or the one built into a router's firmware). If none is set, the TV keeps setting its own clock from LG, as it always has.

## Why use it

The TV needs the right date for apps and streaming to work: with a wrong date, secure connections fail, and apps refuse to load or install.

The TV normally gets its time from LG's servers. The ad blocker's **Everything** level blocks those servers, and only leaves them reachable for a while after a power cut so that the TV can set its clock. With a time server set here, the TV no longer needs LG's at all, and the clock is right from the first answer after cleanTV starts.

## Setting it

The time server is set in `/var/lib/cleantv/config.json` on the TV, which the server picks up within a few seconds, with no restart. `server` is a name such as `time.lan` or an address such as `192.168.1.1`; `port` is 123 unless given; `enabled` is optional, and on unless it is `false`:

```json
"ntp": { "server": "time.lan", "port": 123, "enabled": true }
```

A server that does not answer is asked again every 30 seconds, and the TV keeps the time it has. A TV's time service can accept a time and leave the clock where it was: after each set the clock is read back, and one still 5 seconds or more out is logged as not taking the time, not counted as set, and tried again every hour. `"enabled": false` stops it and keeps the address.

## How it works

The server is asked when cleanTV starts, every hour, and whenever the TV switches on. The TV's clock is only changed when it is out by a second or more, and the time is handed to the TV's own time service, so the TV treats it exactly as it treats LG's.

NTP is not encrypted or authenticated: anything that can answer in the server's place can set the TV's clock. Use a server on a network you trust. [Security](security.md) has the details.
