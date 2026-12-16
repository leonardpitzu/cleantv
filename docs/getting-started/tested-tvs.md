---
title: Tested LG webOS TVs and webOS versions
description: "LG OLED and LCD TVs the cleanTV server has run on, with webOS versions from 4 to 11."
---

# Tested TVs

cleanTV's server is the C++ daemon of the project it was made from
([credits](../index.md#credits)) with that project's own screens removed and
the firmware update block added, and it supports webOS 4 and later. No TV
report of cleanTV itself is in yet. The table below is of the TVs the upstream
server ran on, from 48 reports across 33 series on webOS 2.2 to 11 (LG's
webOS 26); webOS 2 and 3 were only ever run by its earlier Node release.
A [TV report](https://github.com/leonardpitzu/cleantv/issues/new?template=tv_report.md)
with the model and webOS version adds a TV.

Versions are the ones the TV reports itself (`/etc/issue`);
[webOS version numbers](#webos-version-numbers) below gives LG's names for
them. Sizes and regional variants of one series run the same software, so the
table has one row per series. Years are LG's model years; many TVs have since
been updated to a later webOS.

| Series        | Year | Panel | webOS seen        | Reports |
| :------------ | :--- | :---- | :---------------- | :------ |
| LF632V        | 2015 | LCD   | 2.2               | 1       |
| UH600V        | 2016 | LCD   | 2.2               | 1       |
| UH6030        | 2016 | LCD   | 3.4               | 1       |
| UH610V        | 2016 | LCD   | 3.4               | 1       |
| UH635V        | 2016 | LCD   | 3.x               | 1       |
| B7            | 2017 | OLED  | 3.9               | 1       |
| B8            | 2018 | OLED  | 4.4               | 1       |
| C8            | 2018 | OLED  | 4.4               | 1       |
| LM57          | 2019 | LCD   | 4.5               | 1       |
| UM73          | 2019 | LCD   | 4.10              | 1       |
| C9            | 2019 | OLED  | 4.9 – 4.10        | 3       |
| CX            | 2020 | OLED  | 5.5 – 5.6         | 4       |
| GX            | 2020 | OLED  | 5.6               | 1       |
| C1            | 2021 | OLED  | 6.x               | 2       |
| UP80          | 2021 | LCD   | 6.5               | 1       |
| UP81          | 2021 | LCD   | 6.5               | 1       |
| C2            | 2022 | OLED  | 9.2, 10.3         | 2       |
| G2            | 2022 | OLED  | 7.4               | 1       |
| QNED82        | 2022 | LCD   | 7.6               | 1       |
| LX3           | 2022 | OLED  | —                 | 1       |
| CS            | 2022 | OLED  | 10                | 1       |
| C3            | 2023 | OLED  | 10 – 11           | 3       |
| G3            | 2023 | OLED  | 11                | 1       |
| B4            | 2024 | OLED  | 9                 | 1       |
| C4            | 2024 | OLED  | 9 – 10            | 4       |
| G4            | 2024 | OLED  | 10                | 2       |
| UT73          | 2024 | LCD   | —                 | 1       |
| UT81          | 2024 | LCD   | 10                | 1       |
| C5            | 2025 | OLED  | 10                | 3       |
| G5            | 2025 | OLED  | 10 – 11           | 2       |
| UA73          | 2025 | LCD   | 10.3.1            | 1       |
| C6            | 2026 | OLED  | 11.2              | 1       |
| NU80          | 2026 | LCD   | 11                | 1       |

## webOS version numbers

LG names webOS versions two ways. The TV itself, and this project, use the version it reports (`/etc/issue`): 3.4, 4.4, 9.2 and so on. From 2022 LG markets them by year instead, so the same software is also called webOS 22, 23, 24 and so on: always the reported major version plus 15.

| The TV reports | LG calls it    | First shipped on |
| :------------- | :------------- | :--------------- |
| 1.x            | webOS 1.0      | 2014 TVs         |
| 2.x            | webOS 2.0      | 2015 TVs         |
| 3.x            | webOS 3.0, 3.5 | 2016–2017 TVs    |
| 4.x            | webOS 4.0, 4.5 | 2018–2019 TVs    |
| 5.x            | webOS 5.0      | 2020 TVs         |
| 6.x            | webOS 6.0      | 2021 TVs         |
| 7.x            | webOS 22       | 2022 TVs         |
| 8.x            | webOS 23       | 2023 TVs         |
| 9.x            | webOS 24       | 2024 TVs         |
| 10.x           | webOS 25       | 2025 TVs         |
| 11.x           | webOS 26       | 2026 TVs         |

LG's updates have moved some TVs to a later version than they shipped with, so a TV's model year does not give its webOS: a 2022 C2 updated to webOS 24 reports 9.2.

A [TV report](https://github.com/leonardpitzu/cleantv/issues/new?template=tv_report.md) with the model, the webOS version and `/tmp/cleantv/cleantv.log` (read before a reboot, which clears it), whether everything worked or something broke, adds a row.
