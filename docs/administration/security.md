---
description: "What cleanTV exposes on a rooted LG webOS TV, and how to harden the TV and the MQTT bridge."
---

# Security

## The server

The server listens on 127.0.0.1 port 8080 only, whatever `config.json` says,
so nothing on the network can reach it. It has no password or token: every
request must also come from a loopback address and name a loopback host
(`localhost`, a 127.x.x.x address or `[::1]`) in its `Host` header, or it is refused
with 403. The second check stops a web page whose own name has been pointed at
127.0.0.1 from reaching the server through the TV's browser.

Every POST that changes something takes `application/json` only, so a form on
another page cannot send one. `allowControl: false` in `config.json` makes the
server read only; `allowPower: false` refuses power off, power on and reboot.

The server runs as root, as everything it changes needs it. It calls LG's
services over the bus itself, under a role with OEM trust that names its
executable alone; `luna-send`, which it used before and run as root, can call
the same services. Apps on the TV can reach 127.0.0.1 too, so any app
installed on the TV can use the server.

## Moving from telnet to SSH

A rooted webOS TV often exposes an **unauthenticated root shell on port 23**.
Anyone on the network gets root with no credentials, which makes every other
measure here mitigation rather than a fix: nothing stored on the TV is secret
while it is open.

The Homebrew Channel ships dropbear, so this needs no extra software.

**The order matters.** The Homebrew Channel sets a placeholder root password
(`alpine`, a publicly known default) *unless* `/home/root/.ssh/authorized_keys`
already exists. Enabling SSH without a key installed therefore allows password
login as root with a password everybody knows.

1. In the Homebrew Channel, turn **SSH** on.
2. **Reboot.** The flag is only read at boot.
3. Install a key over telnet:
   ```bash
   mkdir -p /home/root/.ssh
   echo 'ssh-ed25519 AAAA...' >> /home/root/.ssh/authorized_keys
   chmod 700 /home/root/.ssh && chmod 600 /home/root/.ssh/authorized_keys
   ```
   or with the placeholder password this once: `ssh-copy-id root@<tv-ip>`.
4. **Reboot again.** With a key present the placeholder password is no longer
   set, and only key login works.
5. Confirm it: `ssh root@<tv-ip>`.
6. Turn **telnet** off in the Homebrew Channel.

**Do not turn telnet off before step 5.** If SSH does not come up there is no
root access left, and recovery means rooting the TV again.

`deploy.sh` prefers SSH and falls back to telnet. It uses the computer's own
SSH keys and `known_hosts`; a key or `known_hosts` file of its own for the TV
is set as `CLEANTV_SSH_KEY` and `CLEANTV_KNOWN_HOSTS`, in the environment or
in `~/.config/cleantv/deploy.env`.

## Hardening the MQTT bridge

The broker credentials live in `config.json` on the TV, which the server keeps
at mode `0600`. While the TV has an open root shell, anything stored there is
readable by anyone on the network. The question that matters is what that
credential is allowed to do: with the main Home Assistant MQTT user, a
compromised TV can publish to any topic on the broker, including the ones
driving lights, locks or alarms.

**1. Give the TV its own broker user with a restricted ACL.** A compromised TV
can then only lie about its own state:

```conf
# /etc/mosquitto/aclfile
user lgtv
topic write  lgtv/#
topic read   lgtv/command/#
topic write  homeassistant/+/lg_tv/#
```

The last line is deliberately narrow: write access to all of
`homeassistant/#` would let a compromised TV register arbitrary entities
through MQTT Discovery.

**2. Encrypt the connection.** Without TLS the user name and password cross
the network in cleartext in every CONNECT packet:

```json
"mqtt": { "tls": true, "port": 8883 }
```

If the connection fails with "unable to get local issuer certificate", the TV
does not trust the broker's CA (Let's Encrypt's ISRG Root X1 is missing on
older firmware). Copy the root that signs the broker's chain to
`/var/lib/cleantv/mqtt-ca.pem` and restart the server; the broker is then
verified against that file. The same file works for a self-signed certificate
or a private CA. `"tlsRejectUnauthorized": false` keeps the traffic encrypted
but no longer authenticates the broker.

**3. Network segmentation.** A VLAN on which the TV can reach only the broker
is sound defence in depth, but it does not replace the ACL: the TV must reach
the broker, so a stolen credential still works from inside the segment.

## NTP and syslog

Neither is encrypted or authenticated. Anything that can answer in the time
server's place can set the TV's clock, and anything on the network path can
read the forwarded logs. Use both only on a trusted network.
