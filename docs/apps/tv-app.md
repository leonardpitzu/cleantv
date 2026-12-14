---
description: "The cleanTV app on an LG webOS TV: four tabs for firmware updates, privacy, background services and MQTT, driven by the remote."
---

# The TV app

The cleanTV app opens from its tile on LG's home screen and is driven by the
remote. The tabs are a rail on the left: Up and Down change the tab, Right
goes into it, the arrows move between its controls and OK changes the focused
one. Left from the edge, or Back, returns to the rail; Back on the rail closes
the app. A change that is hard to undo (switching the update block off,
**Everything** in the ad blocker, deleting the own list, resetting the
advertising ID or clearing ad cookies) asks first, with **Cancel** focused;
Back cancels too. It is a web page the TV's own browser shows,
served by the server on 127.0.0.1, so it works only on the TV itself.

## Updates

**Block LG software updates** switches every layer of the firmware update
block on or off ([what each layer does](../administration/tv-changes.md#firmware-updates)).
Under it, **Layers** shows each layer as the TV has it now, and **What LG's
updater has left** shows any update the TV has found or started to download.
**Check now** runs the check at once instead of waiting for the next one,
which comes every 10 minutes.

An update the TV is already installing is never stopped.

## Privacy

* **Ad and tracking blocker**: **Off**, **Ads and tracking** or
  **Everything**, applied as a hosts table on the TV.
* **Your own list**: names to block, one per line, either **Added to
  cleanTV's list** or **In place of cleanTV's list**.
* **Block list for a router or DNS server**: the same names as a hosts file,
  for Pi-hole or for AdGuard, to block them on the network as well, including
  in the seconds before cleanTV starts.
* **LG ads and promotions**, **Data the TV sends to LG**, **Content
  recognition** and **User agreements**: LG's own settings, switched in LG's
  settings service ([Screen recognition](../administration/acr.md)).
* **Advertising**: **Reset advertising ID** and **Clear ad cookies**.

## Services

LG's background services that the TV does not need, each with a switch. A
service switched off is stopped and held off, also after the TV restarts.

## MQTT

The broker (address, port, TLS, user name and password), the topic and
discovery prefixes, and the device id and name that Home Assistant shows.
**Save and restart** saves them and restarts the server
([Home Assistant](../integrations/home-assistant.md)).
